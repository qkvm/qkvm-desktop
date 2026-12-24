#include "server_lines.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <QHostInfo>
#include <QIODevice>
#include <QNetworkReply>
#include <QPointer>

#include <qkvm/core/kept_with.h>
#include <qkvm/core/server_types.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// What a line of these is held to. It carries no input, and what is said on it is this program's own, held whole here
// already or read a piece at a time: none of it is too much, or too late, of itself. What bounds a question is its
// reply's (its quiet, its answer's size) and its caller's (the whole of a call).
DeviceLine::Limits limitsOfALine()
{
    DeviceLine::Limits limits;
    limits.letInWithinMs = ServerLines::provenWithinMs;
    limits.mostUnsentBytes = qint64{1} << 30;
    limits.lateAfterMs = 25 * 3600 * 1000;
    limits.largestFrameBytes = qint64{256} * 1024;
    limits.mostBytesASecond = qint64{4} << 30;
    limits.mostMessagesASecond = 1'000'000;
    limits.roomWithWindowsBytes = 0;
    limits.readsOutItsEnd = true;
    limits.saysWhatLeft = true;
    return limits;
}

// Ends a line, and lets go of it a turn later: this may be said from inside what the line itself says.
void letGoOf(std::unique_ptr<DeviceLine> line)
{
    if (line == nullptr) {
        return;
    }
    line->cut();
    line.release()->deleteLater();
}

// The addresses of a name in the order they are called: the one that let a call in last, then as Windows gave them, one
// of each kind (IPv6, IPv4) after the other, so that a kind that leads nowhere holds up nothing but one step.
QList<QHostAddress> inTurn(const QList<QHostAddress>& found, const QHostAddress& last)
{
    QList<QHostAddress> of[2]; // NOLINT(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays): the two kinds
    for (const QHostAddress& one : found) {
        of[found.constFirst().protocol() == one.protocol() ? 0 : 1].append(one);
    }
    QList<QHostAddress> order;
    for (qsizetype at = 0; at < std::max(of[0].size(), of[1].size()); ++at) {
        for (const QList<QHostAddress>& kind : of) {
            if (at < kind.size()) {
                order.append(kind.at(at));
            }
        }
    }
    if (const qsizetype before = order.indexOf(last); before > 0) {
        order.move(before, 0);
    }
    return order;
}

} // namespace

// One line being made: its server's name looked up, its addresses called one after the other until one lets the call
// in, and what answers there asked what it is. (For a question that asks just that, the line alone: that one's answer
// is its proof.) Told to `m_lines` once, which ends it (letGo).
class ServerLines::Call final : public QObject {
public:
    Call(ServerLines& lines, const Question& question)
        : QObject(&lines), number(question.number), asks(!question.sends && !question.itself), m_lines(lines),
          m_itself(question.itself)
    {
        m_whole.setSingleShot(true);
        connect(&m_whole, &QTimer::timeout, this, [this] {
            m_lines.notReached(*this, QNetworkReply::TimeoutError, u"The server did not answer in time"_s);
        });
        m_next.setSingleShot(true);
        connect(&m_next, &QTimer::timeout, this, [this] { callNext(); });
    }

    void begin()
    {
        m_whole.start(provenWithinMs);
        const QString host = m_lines.m_address.host();
        if (QHostAddress itself; itself.setAddress(host)) {
            m_byName = false;
            m_order = {itself};
            callNext();
            return;
        }
        auto& waiting = keeperOf(*this, std::function<void(QList<QHostAddress>)>([this](const QList<QHostAddress>& at) {
            if (m_letGo) {
                return; // (`m_lines` may be gone)
            }
            if (at.isEmpty()) {
                m_lines.notReached(*this, QNetworkReply::HostNotFoundError,
                                   u"Host %1 not found"_s.arg(m_lines.m_address.host()));
                return;
            }
            m_order = inTurn(at, m_lines.m_reachedLast);
            callNext();
        }));
        const auto heard = [waiting = &waiting](const QList<QHostAddress>& at) { waiting->value(at); };
        if (m_lines.m_lookUp) {
            m_lines.m_lookUp(host, &waiting, heard);
            return;
        }
        QHostInfo::lookupHost(host, &waiting, [heard](const QHostInfo& info) { heard(info.addresses()); });
    }

    // Nothing more comes of it: its lines end now, and it goes a turn later (this may be said from inside what one of
    // them says). An answer to its lookup may be on its way by then, and is heard no more.
    void letGo()
    {
        m_letGo = true;
        m_whole.stop();
        m_next.stop();
        endTheOthers();
        if (m_proof != nullptr) {
            disconnect(m_proof, nullptr, this, nullptr);
            m_proof->abort();
        }
        setParent(nullptr);
        deleteLater();
    }

    // Something let it in, and was asked what it is.
    [[nodiscard]] bool reached() const { return m_proof != nullptr; }

    const quint64 number; // the question's that it was made for
    const bool asks;      // that one only asks

private:
    void callNext()
    {
        m_next.stop();
        if (m_at >= m_order.size()) {
            return;
        }
        const QHostAddress at = m_order.at(m_at++);
        DeviceLine::Where where;
        where.address = m_lines.m_address;
        if (m_byName && at.scopeId().isEmpty()) {
            where.at = at;
        } else if (m_byName) {
            where.address.setHost(at.toString()); // (one with a zone, which a line is not held to: Where::at)
        }
        auto line = std::make_unique<DeviceLine>(where, m_lines.m_limits);
        DeviceLine* const called = line.get();
        called->receiveRaw();
        connect(called, &DeviceLine::letIn, this, [this, called, at] { letIn(called, at); });
        connect(called, &DeviceLine::ended, this, [this, called](DeviceLine::End why) { ended(called, why); });
        m_out.push_back(std::move(line));
        called->open();
        if (m_at < m_order.size()) {
            m_next.start(nextAddressAfterMs);
        }
    }

    std::unique_ptr<DeviceLine> taken(const DeviceLine* line)
    {
        const auto at = std::ranges::find_if(m_out, [line](const auto& one) { return one.get() == line; });
        if (at == m_out.end()) {
            return nullptr;
        }
        std::unique_ptr<DeviceLine> found = std::move(*at);
        m_out.erase(at);
        disconnect(found.get(), nullptr, this, nullptr);
        return found;
    }

    void endTheOthers()
    {
        for (std::unique_ptr<DeviceLine>& line : std::exchange(m_out, {})) {
            disconnect(line.get(), nullptr, this, nullptr);
            letGoOf(std::move(line));
        }
    }

    void letIn(const DeviceLine* called, const QHostAddress& at)
    {
        std::unique_ptr<DeviceLine> line = taken(called);
        m_next.stop();
        endTheOthers();
        if (m_byName) {
            m_lines.m_reachedLast = at;
        }
        if (m_itself) {
            m_lines.letIn(*this, std::move(line));
            return;
        }
        prove(std::move(line));
    }

    void ended(const DeviceLine* called, DeviceLine::End why)
    {
        letGoOf(taken(called));
        if (m_at < m_order.size()) {
            callNext();
        } else if (m_out.empty()) {
            const bool silent = why == DeviceLine::End::Silent;
            m_lines.notReached(*this, silent ? QNetworkReply::TimeoutError : QNetworkReply::ConnectionRefusedError,
                               silent ? u"The server did not answer in time"_s
                                      : u"No connection to the server came about"_s);
        }
    }

    // What answers on the line is asked what it is: the first that is said on it, and with nothing that says who asks.
    void prove(std::unique_ptr<DeviceLine> line)
    {
        QNetworkRequest request(m_lines.m_address.resolved(QUrl(u"healthz"_s)));
        request.setRawHeader("Accept"_ba, "application/json"_ba);
        std::optional<QByteArray> asking = OwnLineReply::askingOf("GET"_ba, request.url(), request, {}, true);
        OwnLineReply::Asked asked{request.url(),    m_lines.m_address, asking ? std::move(*asking) : QByteArray(),
                                  m_lines.m_limits, "GET"_ba,          true};
        asked.onlyOnThisLine = true;
        asked.of = u"server"_s;
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this call's child
        m_proof = new OwnLineReply(std::move(asked), OwnLineReply::Handed{std::move(line), 0}, this);
        m_proof->setReadBufferSize(largestHealthBytes + 1);
        connect(m_proof, &QNetworkReply::readyRead, this, [this] {
            if (m_proof->unreadBody().size() > largestHealthBytes) {
                m_tooLarge = true;
                m_proof->abort();
            }
        });
        connect(m_proof, &QNetworkReply::finished, this, [this] { answered(); });
    }

    void answered()
    {
        const int status = m_proof->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0) {
            m_lines.notReached(*this, m_proof->error(), m_proof->errorString());
            return;
        }
        // (An answer that is not a yes, or too large, is read as one that says nothing: no qKVM's.)
        base::Result<QByteArray> said = QByteArray();
        if (!m_tooLarge && m_proof->error() != QNetworkReply::NoError) {
            said = base::Error{"broke_off", "What answers there broke off before it had said what it is."};
        } else if (!m_tooLarge && status >= 200 && status < 300) {
            said = m_proof->unreadBody().toByteArray();
        }
        Judged judged = m_lines.m_judge(said);
        if (judged.refused) {
            m_lines.refused(*this, std::move(*judged.refused));
            return;
        }
        m_lines.proven(*this, m_proof->takeLine(), m_proof->answeredFrom(), judged.acts);
    }

    ServerLines& m_lines;
    bool m_itself = false;
    bool m_byName = true;
    QTimer m_whole;
    QTimer m_next;
    QList<QHostAddress> m_order;
    qsizetype m_at = 0;
    std::vector<std::unique_ptr<DeviceLine>> m_out; // called, and not let in yet
    OwnLineReply* m_proof = nullptr;
    bool m_tooLarge = false;
    bool m_letGo = false;
};

ServerLines::ServerLines(QUrl address, Judge judge, QObject* parent)
    : QObject(parent), m_address(std::move(address)), m_judge(std::move(judge)), m_limits(limitsOfALine())
{
    m_clock.start();
    m_idle.setSingleShot(true);
    connect(&m_idle, &QTimer::timeout, this, [this] { letGoOfTheIdle(); });
    m_serve.setSingleShot(true);
    connect(&m_serve, &QTimer::timeout, this, [this] { serve(); });
}

ServerLines::~ServerLines()
{
    m_questions.clear();
    for (Call* const call : std::exchange(m_calls, {})) {
        call->letGo();
    }
    for (Kept& one : std::exchange(m_kept, {})) {
        disconnect(one.line.get(), nullptr, this, nullptr);
        letGoOf(std::move(one.line));
    }
    // Its questions end here with it, untold. One that is over is told of just now, perhaps, from inside what its line
    // says: it goes a turn later.
    const auto replies = findChildren<OwnLineReply*>(Qt::FindDirectChildrenOnly);
    for (OwnLineReply* const reply : replies) {
        disconnect(reply, nullptr, this, nullptr);
        if (reply->isFinished()) {
            reply->setParent(nullptr);
            reply->deleteLater();
        } else {
            delete reply; // NOLINT(cppcoreguidelines-owning-memory): this one's child
        }
    }
}

OwnLineReply* ServerLines::get(const QNetworkRequest& request)
{
    return made("GET"_ba, request, {}, false, false, nullptr, 0);
}

OwnLineReply* ServerLines::whatItIsNow(const QNetworkRequest& request)
{
    return made("GET"_ba, request, {}, false, true, nullptr, 0);
}

OwnLineReply* ServerLines::send(const QByteArray& method, const QNetworkRequest& request, const QByteArray& body)
{
    return made(method, request, body, true, false, nullptr, 0);
}

OwnLineReply* ServerLines::sendFrom(const QNetworkRequest& request, QIODevice& from, qint64 bytes)
{
    return made("POST"_ba, request, {}, true, false, &from, bytes);
}

OwnLineReply* ServerLines::made(const QByteArray& method, const QNetworkRequest& request, const QByteArray& body,
                                bool sends, bool itself, QIODevice* from, qint64 bytes)
{
    std::optional<QByteArray> asking = OwnLineReply::askingOf(
        method, request.url(), request, body, true, from == nullptr ? std::nullopt : std::optional<qint64>(bytes));
    const bool fit = asking && DeviceLine::mayCarry(asking->size(), m_limits);
    OwnLineReply::Asked asked{request.url(), m_address, asking ? std::move(*asking) : QByteArray(),
                              m_limits,      method,    !sends};
    asked.quietMs = request.transferTimeout();
    asked.againOnce = !sends;
    asked.request = request;
    asked.of = u"server"_s;
    asked.from = from;
    asked.fromBytes = bytes;
    const quint64 number = ++m_numbered;
    const auto byNumber = [this, number]() -> Question* {
        const auto at = std::ranges::find_if(m_questions, [number](const Question& q) { return q.number == number; });
        return at == m_questions.end() ? nullptr : &*at;
    };
    if (!itself) {
        // (What asks what answers there makes itself another line: it proves whichever it is answered on.)
        asked.another = [this, byNumber](bool went) {
            Question* const question = byNumber();
            if (question == nullptr) {
                return;
            }
            question->waits = true;
            question->waitsSinceMs = m_clock.elapsed();
            question->provenAnew = true;
            question->endedUnderIt += !went && question->onOneProven ? 1 : 0;
            if (question->patience->interval() > 0) {
                question->patience->start();
            }
            serveSoon();
        };
    }
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this one's child, and its caller's to end, as Qt's replies are
    auto* reply = new OwnLineReply(std::move(asked), OwnLineReply::Waiting{}, this);
    Question question;
    question.reply = reply;
    question.number = number;
    question.sends = sends;
    question.itself = itself;
    question.waits = fit;
    question.waitsSinceMs = m_clock.elapsed();
    // (As long as it may be silent for, it may wait for its line, as Qt has it.)
    question.patience = new QTimer(reply); // NOLINT(cppcoreguidelines-owning-memory): the reply's
    question.patience->setSingleShot(true);
    question.patience->setInterval(request.transferTimeout());
    connect(question.patience, &QTimer::timeout, reply,
            [reply] { reply->endWithoutALine(QNetworkReply::TimeoutError, u"The server did not answer in time"_s); });
    if (fit && question.patience->interval() > 0) {
        question.patience->start();
    }
    m_questions.push_back(std::move(question));
    // (Before whoever asks hears it: the line it was answered on is kept by then.)
    connect(reply, &QNetworkReply::finished, this, [this, reply] { over(reply); });
    connect(reply, &QObject::destroyed, this, [this, reply] {
        std::erase_if(m_questions, [reply](const Question& q) { return q.reply == reply; });
        serveSoon();
        endIfLeft();
    });
    reply->askFirst([byNumber]() -> std::optional<OwnLineReply::Unsent> {
        const Question* const question = byNumber();
        return question != nullptr && question->mayGo ? question->mayGo(question->acts) : std::nullopt;
    });
    if (!fit) {
        QTimer::singleShot(0, reply, [reply] {
            reply->endWithoutALine(QNetworkReply::ProtocolInvalidOperationError,
                                   u"The question could not be written as one"_s);
        });
    }
    serveSoon();
    return reply;
}

void ServerLines::askFirst(const OwnLineReply* reply, MayGo mayGo)
{
    if (Question* const question = found(reply); question != nullptr) {
        question->mayGo = std::move(mayGo);
    }
}

ServerLines::Question* ServerLines::found(const OwnLineReply* reply)
{
    const auto at = std::ranges::find_if(m_questions, [reply](const Question& q) { return q.reply == reply; });
    return at == m_questions.end() ? nullptr : &*at;
}

void ServerLines::serveSoon()
{
    if (!m_serve.isActive()) {
        m_serve.start(0);
    }
}

void ServerLines::serve()
{
    // (Nothing said here comes back to whoever asks from inside it: a question handed a line goes a turn later.)
    for (Question& question : m_questions) {
        if (!question.waits || (m_left && !question.sends)) {
            continue;
        }
        if (std::optional<Kept> kept = keptFor(question)) {
            question.onOneProven = false;
            hand(question, std::move(kept->line), {}, kept->acts);
            continue;
        }
        if (std::ranges::any_of(m_calls, [&](const Call* one) { return one->number == question.number; })) {
            continue;
        }
        const auto asking =
            std::ranges::count_if(m_calls, [](const Call* one) { return one->asks; }) +
            std::ranges::count_if(m_questions, [](const Question& q) { return !q.sends && !q.itself && !q.waits; });
        if (!question.sends && !question.itself && asking >= mostAsking) {
            continue;
        }
        call(question);
    }
}

std::optional<ServerLines::Kept> ServerLines::keptFor(const Question& question)
{
    if (question.itself || question.provenAnew) {
        return std::nullopt;
    }
    const qint64 now = m_clock.elapsed();
    for (auto at = m_kept.rbegin(); at != m_kept.rend(); ++at) {
        const bool fits = question.sends ? !at->carried && now - at->atMs <= freshMs : now - at->atMs < idleMs;
        if (fits && at->line->isIn()) {
            Kept found = std::move(*at);
            m_kept.erase(std::next(at).base());
            disconnect(found.line.get(), nullptr, this, nullptr);
            return found;
        }
    }
    return std::nullopt;
}

void ServerLines::call(Question& question)
{
    auto* const made = new Call(*this, question); // NOLINT(cppcoreguidelines-owning-memory): ended by endCall
    m_calls.push_back(made);
    made->begin();
}

void ServerLines::endCall(Call& call)
{
    std::erase(m_calls, &call);
    call.letGo();
}

void ServerLines::letIn(Call& call, std::unique_ptr<DeviceLine> line)
{
    const auto at = std::ranges::find_if(m_questions, [&](const Question& q) { return q.number == call.number; });
    if (at != m_questions.end() && at->waits) {
        hand(*at, std::move(line), {}, false);
    } else {
        letGoOf(std::move(line));
    }
    endCall(call);
    serveSoon();
}

void ServerLines::proven(Call& call, std::unique_ptr<DeviceLine> line, const QHostAddress& at, bool acts)
{
    // To the question it was called for; where that has gone on another meanwhile, or is over, to the one that has
    // waited longest.
    const auto mayTake = [this](const Question& q) { return q.waits && !q.itself && (q.sends || !m_left); };
    auto to =
        std::ranges::find_if(m_questions, [&](const Question& q) { return q.number == call.number && mayTake(q); });
    if (to == m_questions.end()) {
        to = std::ranges::find_if(m_questions, mayTake);
    }
    endCall(call);
    if (to != m_questions.end()) {
        // On that line, and on no other. But what answers there may end each of its lines with its answer: it says so,
        // or has done so under this question once already. Then the question goes on a line made anew to the very
        // address that has just said what it is.
        const bool endsThem = line == nullptr || to->endedUnderIt > 0;
        to->onOneProven = true;
        hand(*to, std::move(line), endsThem ? at : QHostAddress(), acts);
    } else if (line != nullptr) {
        keep(std::move(line), acts, false);
    }
    serveSoon();
}

void ServerLines::refused(Call& call, OwnLineReply::Unsent why)
{
    const auto at = std::ranges::find_if(m_questions, [&](const Question& q) { return q.number == call.number; });
    if (at != m_questions.end() && at->waits) {
        at->waits = false;
        // (A turn later: whoever hears it may end everything here.)
        QTimer::singleShot(0, at->reply, [reply = at->reply, why = std::move(why)] { reply->endUnsent(why); });
    }
    endCall(call);
    serveSoon();
}

void ServerLines::notReached(Call& call, QNetworkReply::NetworkError error, const QString& said)
{
    const auto at = std::ranges::find_if(m_questions, [&](const Question& q) { return q.number == call.number; });
    const bool its = at != m_questions.end() && at->waits;
    const bool nobodyThere = its && !call.reached();
    const qint64 sinceMs = its ? at->waitsSinceMs : 0;
    std::vector<Call*> calls = {&call};
    for (Question& question : m_questions) {
        // The one it was called for; and where nobody let the call in, those that only ask and have waited for a line
        // as long (togetherMs), as with Qt, whose lines these were. Each told by its own call alone, whoever heard the
        // first counted contact as lost, took the others back a moment before they heard the same, and they were told
        // only once what answers there now was not reached either: the wall said that contact was lost after twice the
        // time. (One asked later is taken back, and asked anew behind what answers there by then. Not where a line
        // fell that was let in: the others may have theirs. What sends something is told by its own call: whether it
        // went is no other's to say. So is the question for what answers there now, which may find the server back.)
        const bool own = question.number == call.number;
        const bool beside =
            question.waits && !question.sends && !question.itself && question.waitsSinceMs <= sinceMs + togetherMs;
        if (!(own && its) && !(nobodyThere && beside)) {
            continue;
        }
        question.waits = false;
        QTimer::singleShot(0, question.reply,
                           [reply = question.reply, error, said] { reply->endWithoutALine(error, said); });
        const auto called = std::ranges::find_if(
            m_calls, [&](const Call* one) { return one != &call && one->number == question.number; });
        if (called != m_calls.end()) {
            calls.push_back(*called);
        }
    }
    for (Call* const one : calls) {
        endCall(*one);
    }
    serveSoon();
}

void ServerLines::hand(Question& question, std::unique_ptr<DeviceLine> line, const QHostAddress& at, bool acts)
{
    question.waits = false;
    question.patience->stop();
    question.acts = acts;
    question.keptAsOf = m_keptAsOf;
    question.reply->start(std::move(line), 0, at);
}

void ServerLines::over(OwnLineReply* reply)
{
    const auto at = std::ranges::find_if(m_questions, [reply](const Question& q) { return q.reply == reply; });
    if (at == m_questions.end()) {
        return;
    }
    const Question question = std::move(*at);
    m_questions.erase(at);
    if (std::unique_ptr<DeviceLine> line = reply->takeLine(); line != nullptr) {
        bool stays = !m_left && question.keptAsOf == m_keptAsOf;
        bool acts = question.acts;
        if (question.itself) {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool saidYes = status >= 200 && status < 300;
            const Judged judged = m_judge(saidYes ? reply->unreadBody().toByteArray() : QByteArray());
            stays = stays && !judged.refused;
            acts = judged.acts;
        }
        if (stays) {
            keep(std::move(line), acts, !question.itself);
        } else {
            letGoOf(std::move(line));
        }
    }
    serveSoon();
    endIfLeft();
}

void ServerLines::keep(std::unique_ptr<DeviceLine> line, bool acts, bool carried)
{
    // Anything that comes on it now is no answer to anything: it goes, as one that ends does.
    const auto drop = [this, kept = line.get()] {
        const auto at = std::ranges::find_if(m_kept, [kept](const Kept& one) { return one.line.get() == kept; });
        if (at != m_kept.end()) {
            Kept gone = std::move(*at);
            m_kept.erase(at);
            disconnect(kept, nullptr, this, nullptr);
            letGoOf(std::move(gone.line));
        }
    };
    connect(line.get(), &DeviceLine::bytesCame, this, drop);
    connect(line.get(), &DeviceLine::ended, this, drop);
    m_kept.push_back(Kept{std::move(line), acts, carried, m_clock.elapsed()});
    if (!m_idle.isActive()) {
        m_idle.start(idleMs);
    }
}

void ServerLines::letGoOfTheIdle()
{
    const qint64 now = m_clock.elapsed();
    std::vector<Kept> kept;
    for (Kept& one : std::exchange(m_kept, {})) {
        if (now - one.atMs < idleMs) {
            kept.push_back(std::move(one));
            continue;
        }
        disconnect(one.line.get(), nullptr, this, nullptr);
        letGoOf(std::move(one.line));
    }
    m_kept = std::move(kept);
    if (!m_kept.empty()) {
        m_idle.start(static_cast<int>(std::max<qint64>(1, m_kept.front().atMs + idleMs - now)));
    }
}

void ServerLines::letGoOfWhatIsKept()
{
    ++m_keptAsOf;
    for (Kept& one : std::exchange(m_kept, {})) {
        disconnect(one.line.get(), nullptr, this, nullptr);
        letGoOf(std::move(one.line));
    }
}

QList<OwnLineReply*> ServerLines::leave()
{
    m_left = true;
    letGoOfWhatIsKept();
    QList<OwnLineReply*> asking;
    for (const Question& question : m_questions) {
        if (!question.sends) {
            asking.append(question.reply);
            const auto of =
                std::ranges::find_if(m_calls, [&](const Call* one) { return one->number == question.number; });
            if (of != m_calls.end()) {
                endCall(**of);
            }
        }
    }
    endIfLeft();
    return asking;
}

void ServerLines::endIfLeft()
{
    if (m_left && m_questions.empty()) {
        deleteLater();
    }
}

} // namespace qkvm::core
