#include "own_line_reply.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

#include <QList>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>

#include <qkvm/core/wiped.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// A raw line takes nothing of its Where but the address (DeviceLine::receiveRaw), and the one address it is held to,
// where it is held to one.
DeviceLine::Where lineTo(const QUrl& address, const QHostAddress& at)
{
    DeviceLine::Where where;
    where.address = address;
    where.at = at;
    return where;
}

// The number of the next line made (OwnLineReply::lineNumber): every line of this program's own, one after the other.
quint64 nextLineNumber()
{
    static std::atomic<quint64> last{0};
    return ++last;
}

// Where the head of an answer ends in `head`, looked for from `from` on: behind the empty line after its last header
// (CRLF CRLF, LF LF, or the two mixed). -1 where it does not end there yet.
qsizetype endOfHead(const QByteArray& head, qsizetype from)
{
    for (qsizetype at = head.indexOf('\n', from); at >= 0; at = head.indexOf('\n', at + 1)) {
        if (at + 1 < head.size() && head.at(at + 1) == '\n') {
            return at + 2;
        }
        if (at + 2 < head.size() && head.at(at + 1) == '\r' && head.at(at + 2) == '\n') {
            return at + 3;
        }
    }
    return -1;
}

bool isDigit(char sign)
{
    return sign >= '0' && sign <= '9';
}

// What a question asked so is, in Qt's words (operation()).
QNetworkAccessManager::Operation operationOf(const QByteArray& method)
{
    if (method == "GET") {
        return QNetworkAccessManager::GetOperation;
    }
    if (method == "POST") {
        return QNetworkAccessManager::PostOperation;
    }
    if (method == "PUT") {
        return QNetworkAccessManager::PutOperation;
    }
    if (method == "DELETE") {
        return QNetworkAccessManager::DeleteOperation;
    }
    return QNetworkAccessManager::CustomOperation;
}

// A length as Content-Length says one: decimal digits alone. None where it is no length, or more than any body is.
std::optional<qint64> lengthIn(QByteArrayView said)
{
    if (said.isEmpty() || said.size() > 15 || !std::ranges::all_of(said, isDigit)) {
        return std::nullopt;
    }
    qint64 length = 0;
    for (const char digit : said) {
        length = length * 10 + (digit - '0');
    }
    return length;
}

// How long a piece of a body in pieces says it is: hexadecimal digits, and behind them blanks and what follows a ";"
// (extensions, passed over). None where it says no length, or more than any piece is (fifteen digits at the most).
std::optional<qint64> pieceSizeIn(QByteArrayView line)
{
    qint64 size = 0;
    qsizetype digits = 0;
    for (; digits < line.size(); ++digits) {
        const char sign = line.at(digits);
        const int value = isDigit(sign)                ? sign - '0'
                          : sign >= 'a' && sign <= 'f' ? sign - 'a' + 10
                          : sign >= 'A' && sign <= 'F' ? sign - 'A' + 10
                                                       : -1;
        if (value < 0) {
            break;
        }
        if (digits == 15) {
            return std::nullopt;
        }
        size = size * 16 + value;
    }
    if (digits == 0) {
        return std::nullopt;
    }
    QByteArrayView after = line.sliced(digits);
    if (const qsizetype extensions = after.indexOf(';'); extensions >= 0) {
        after = after.first(extensions);
    }
    if (!std::ranges::all_of(after, [](char sign) { return sign == ' ' || sign == '\t'; })) {
        return std::nullopt;
    }
    return size;
}

} // namespace

bool isOneLine(const QByteArray& value)
{
    return std::ranges::all_of(value, [](char sign) { return sign >= ' ' && sign <= '~'; });
}

std::optional<QByteArray> OwnLineReply::askingOf(const QByteArray& method, const QUrl& url,
                                                 const QNetworkRequest& request, const QByteArray& body, bool keeps,
                                                 std::optional<qint64> fromBytes)
{
    // The question as Qt sends it (its place, the name and port of its address as Qt says them, or as the request says
    // them where it is held to one address, and the request's own headers), and its body of the length it says. Each
    // part goes on the line as it is, so each is held to what cannot split it: the place visible ASCII, every value one
    // line that prints. Otherwise nothing goes. Its line ends with it, or is kept (`keeps`: HTTP/1.1's own way).
    const auto visible = [](char sign) { return sign > ' ' && sign < '\x7F'; };
    QByteArray target = url.path(QUrl::FullyEncoded).toLatin1();
    if (target.isEmpty()) {
        target = "/"_ba;
    }
    if (url.hasQuery()) {
        target += '?' + url.query(QUrl::FullyEncoded).toLatin1();
    }
    QByteArray host = request.rawHeader("Host"_ba);
    if (host.isEmpty()) {
        host = url.host(QUrl::FullyEncoded).toLatin1();
        if (host.contains(':')) {
            host = '[' + host + ']';
        }
        if (const int port = url.port(-1); port != -1 && port != 80) {
            host += ':' + QByteArray::number(port);
        }
    }
    if (!std::ranges::all_of(target, visible) || host.isEmpty() || !std::ranges::all_of(host, visible)) {
        return std::nullopt;
    }
    QByteArray head = method + ' ' + target + " HTTP/1.1\r\nHost: " + host + "\r\n";
    QList<std::pair<QByteArray, QByteArray>> headers;
    qsizetype size = head.size();
    for (const QByteArray& name : request.rawHeaderList()) {
        if (name.compare("Host"_ba, Qt::CaseInsensitive) == 0 ||
            name.compare("Content-Length"_ba, Qt::CaseInsensitive) == 0) {
            continue; // (said above, and below)
        }
        const QByteArray value = request.rawHeader(name);
        if (name.isEmpty() || !std::ranges::all_of(name, visible) || name.contains(':') || !isOneLine(value)) {
            return std::nullopt;
        }
        headers.append({name, value});
        size += name.size() + 2 + value.size() + 2;
    }
    QByteArray tail;
    if (method == "POST"_ba || method == "PATCH"_ba || method == "PUT"_ba) {
        tail = "Content-Length: " + QByteArray::number(fromBytes.value_or(body.size())) + "\r\n";
    }
    tail += keeps ? "\r\n"_ba : "Connection: close\r\n\r\n"_ba;
    // One block, of its whole size from the first, each part appended to it as it is: no part that holds a session or a
    // password is put together on the way, and the block is never moved as it grows, so no copy of them is left behind
    // unwritten over; the reply writes that one over once nothing else holds it (OwnLineReply). (The outside review of
    // 0.2.1, 1.6: the headers put together on the way, and the block moved as it grew, left copies of a session's pass
    // and of a sign-in's password.)
    QByteArray asking;
    asking.reserve(size + tail.size() + body.size());
    asking.append(head);
    for (const auto& [name, value] : std::as_const(headers)) {
        asking.append(name).append(": ").append(value).append("\r\n");
    }
    asking.append(tail);
    asking.append(body);
    return asking;
}

OwnLineReply::OwnLineReply(Asked asked, QObject* parent) : OwnLineReply(std::move(asked), Handed{}, parent) {}

OwnLineReply::OwnLineReply(Asked asked, Handed handed, QObject* parent)
    : OwnLineReply(std::move(asked), Waiting{}, parent)
{
    start(std::move(handed.line), handed.number);
}

OwnLineReply::OwnLineReply(Asked asked, Waiting /*waiting*/, QObject* parent)
    : QNetworkReply(parent), m_to(asked.to), m_limits(asked.limits), m_quietMs(asked.quietMs),
      m_againOnce(asked.againOnce), m_onlyOnThisLine(asked.onlyOnThisLine), m_of(asked.of), m_another(asked.another),
      m_from(asked.from), m_fromBytes(asked.from == nullptr ? 0 : asked.fromBytes),
      m_fromAt(asked.from == nullptr ? 0 : asked.from->pos()), m_fromLeft(m_fromBytes), m_heldTo(asked.at),
      m_endless(asked.endless), m_outBy(asked.outBy), m_asking(std::move(asked.asking)), m_keeps(asked.keeps),
      m_piece(asked.limits.largestFrameBytes)
{
    connect(&m_quiet, &QTimer::timeout, this, [this] {
        if (!m_over) {
            endBy(TimeoutError, u"The device did not answer in time"_s);
        }
    });
    if (m_from != nullptr) {
        // (Something more of it can be read: the file is read beside this thread, ReadAhead.)
        connect(m_from, &QIODevice::readyRead, this, [this] { sayMore(); });
    }
    m_asksNothing = !prepare(asked);
}

void OwnLineReply::start(std::unique_ptr<DeviceLine> line, quint64 number, const QHostAddress& at)
{
    if (m_begun || m_over || m_asksNothing) {
        // (Let go of while it waited, or nothing is asked: whoever asked was told. The line goes, a turn later: this
        // may be said from inside what it says.)
        if (line != nullptr) {
            line.release()->deleteLater();
        }
        return;
    }
    m_begun = true;
    if (!at.isNull()) {
        m_heldTo = at;
    }
    if (m_quietMs > 0) {
        // Nothing for that long, from the question on and from each piece of the answer: given up (TimeoutError), as
        // Qt gives up a question held to its transfer timeout.
        m_quiet.setSingleShot(true);
        m_quiet.setInterval(m_quietMs);
        m_quiet.start();
    }
    if (line == nullptr) {
        onALineMadeForIt();
        return;
    }
    m_handed = true;
    m_line = std::move(line);
    m_lineNumber = number;
    listen();
    // On the line handed on: asked a turn of the loop later, as on a line of its own once it is up (nothing is said
    // from inside this). One that has ended meanwhile, or by then, or on which anything came, takes nothing, and
    // nothing went anywhere (nothingWent). It is that line alone this is said of: where it ended before this turn, the
    // question has been asked on a line made for it by now, which is not in, and says nothing of its own.
    QTimer::singleShot(0, this, [this, handed = QPointer<DeviceLine>(m_line.get())] {
        if (!handed.isNull() && m_line.get() == handed.data()) {
            letIn();
        }
    });
}

void OwnLineReply::listen()
{
    connect(m_line.get(), &DeviceLine::bytesCame, this, [this](const QByteArray& bytes) { came(bytes); });
    connect(m_line.get(), &DeviceLine::ended, this, [this](DeviceLine::End why) { lineEnded(why); });
    // (Of a line that says so alone: Limits::saysWhatLeft.)
    connect(m_line.get(), &DeviceLine::left, this, [this] {
        if (m_over || !m_asking.isEmpty()) {
            return;
        }
        if (m_quiet.isSingleShot()) {
            m_quiet.start(); // (some of it went: its quiet counted anew)
        }
        sayMore();
    });
}

void OwnLineReply::onALineMadeForIt()
{
    m_handed = false;
    m_line = std::make_unique<DeviceLine>(lineTo(m_to, m_heldTo), m_limits);
    m_lineNumber = nextLineNumber();
    m_line->receiveRaw();
    connect(m_line.get(), &DeviceLine::letIn, this, [this] { letIn(); });
    listen();
    m_line->open(); // (says nothing from inside: `ended` comes a turn of the loop later at the soonest)
}

void OwnLineReply::refuse()
{
    if (m_over || m_begun) {
        return;
    }
    wipeInPlace(m_asking);
    m_asking = {};
    setProperty("gaveUp", "lineMadeAnew"_ba);
    QTimer::singleShot(0, this, [this] {
        if (!m_over) {
            endBy(RemoteHostClosedError, u"The device closed the connection"_s);
        }
    });
}

bool OwnLineReply::prepare(const Asked& asked)
{
    setOperation(operationOf(asked.method));
    QNetworkRequest request = asked.request.value_or(QNetworkRequest(asked.url));
    if (operation() == QNetworkAccessManager::CustomOperation) {
        request.setAttribute(QNetworkRequest::CustomVerbAttribute, asked.method);
    }
    setRequest(request);
    setUrl(asked.url);
    // (Read straight from what came, as Qt's reply is: nothing is read ahead into another buffer.)
    QIODevice::open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    // In the clear alone: its line is given the address and nothing else (lineTo), no certificate a device is known by
    // among it, so that over TLS it would trust what Windows trusts and not the device's own. Asked to go elsewhere, it
    // asks nothing, and says a turn of the loop later that no line came about. (DeviceAsker asks it over plain HTTP
    // alone.)
    if (asked.to.scheme() != u"http"_s) {
        wipeInPlace(m_asking);
        m_asking = {};
        QTimer::singleShot(0, this, [this] { lineEnded(DeviceLine::End::NotAsked); });
        return false;
    }
    return true;
}

// (The line goes with it, reset where it still stands: DeviceLine's own end. What went is written over where nothing
// else holds it by now: the line lets go of what it handed to Windows.)
OwnLineReply::~OwnLineReply()
{
    wipeInPlace(m_asking);
    wipeInPlace(m_sent);
}

std::unique_ptr<DeviceLine> OwnLineReply::takeLine()
{
    if (!std::exchange(m_kept, false)) {
        return nullptr;
    }
    return std::move(m_line);
}

void OwnLineReply::letIn()
{
    if (m_over) {
        return;
    }
    if (!m_line->isIn()) {
        nothingWent(); // (a line handed on that has ended since)
        return;
    }
    if (m_mayGo) {
        if (std::optional<Unsent> why = m_mayGo()) {
            endUnsent(std::move(*why)); // (whoever asks holds it back, at the last moment there is)
            return;
        }
    }
    // The question, once the line is up, and nothing else ever: it is not kept here after that, but for writing it
    // over once nothing else holds it (m_sent). It goes only where nothing came on the line before it
    // (DeviceLine::askBytes): what a device says before it is asked is no answer.
    m_sent = std::exchange(m_asking, {});
    m_saidAt = m_line->mark();
    if (!m_line->askBytes(m_sent, m_outBy)) {
        return; // (the line has ended by that, and says why: lineEnded)
    }
    if (m_quiet.isSingleShot()) {
        m_quiet.start(); // (counted anew once it went)
    }
    m_fromMayGo = m_from != nullptr;
    emit requestSent();
    if (!m_over) {
        sayMore();
    }
}

void OwnLineReply::sayMore()
{
    while (m_fromMayGo && !m_over && m_fromLeft > 0 && m_from != nullptr) {
        if (m_line->waitsToLeave() >= mostAheadBytes) {
            return; // (more as some of it leaves: DeviceLine::left)
        }
        QByteArray piece(static_cast<qsizetype>(std::min(pieceOfABody, m_fromLeft)), Qt::Uninitialized);
        const qint64 read = m_from->read(piece.data(), piece.size());
        if (read < 0) {
            // (What it was to carry cannot be read any more: the question never ends as it said it would, and its line
            // with it. Why, whoever gave it knows: ReadAhead::failure.)
            endBy(OperationCanceledError, u"What was to be sent could not be read"_s);
            return;
        }
        if (read == 0) {
            return; // (more as it comes: readyRead)
        }
        piece.truncate(static_cast<qsizetype>(read));
        m_fromLeft -= read;
        if (!m_line->sayBytes(piece)) {
            return; // (the line has ended by that, and says why: lineEnded)
        }
    }
}

bool OwnLineReply::bodyFromItsBeginning()
{
    // (The question is said anew, and none of it had gone: what was read of its body meanwhile went nowhere either.)
    m_fromMayGo = false;
    if (m_from == nullptr || m_fromLeft == m_fromBytes) {
        return true;
    }
    m_fromLeft = m_fromBytes;
    if (m_from->seek(m_fromAt)) {
        return true;
    }
    endBy(OperationCanceledError, u"What was to be sent could not be read"_s);
    return false;
}

void OwnLineReply::endUnsent(Unsent why)
{
    if (m_over) {
        return;
    }
    wipeInPlace(m_asking);
    m_asking = {};
    m_unsent = std::move(why);
    endBy(OperationCanceledError, u"The question was not sent"_s);
}

void OwnLineReply::nothingWent()
{
    // The line handed on ended before the question went, or something came on it before that: not a byte of it went,
    // so whatever it asks, it is asked on a line made for it, once, where it may go on any. One that goes only on that
    // line ends as one whose line was gone before it went (DeviceAsker's mark: lineMadeAnew); but one held to the
    // address the answer before it came from (Asked::at) goes on a line made anew there. (Once: a line made for it is
    // no line handed on.) One whose lines are another's to make waits for the next of those (Asked::another), but
    // where it is held to an address.
    if (m_another && m_heldTo.isNull()) {
        waitForAnother(false);
        return;
    }
    if (!m_onlyOnThisLine || !m_heldTo.isNull()) {
        askAnew();
        return;
    }
    wipeInPlace(m_asking);
    m_asking = {};
    setProperty("gaveUp", "lineMadeAnew"_ba);
    endBy(RemoteHostClosedError, u"The device closed the connection"_s);
}

void OwnLineReply::waitForAnother(bool went)
{
    if (!bodyFromItsBeginning()) {
        return;
    }
    m_quiet.stop();
    setProperty("saidToItsLine", false);
    setProperty("wentOut", false);
    if (m_asking.isEmpty()) {
        m_asking = std::exchange(m_sent, {});
    }
    // (Let go of a turn later: this is said from inside what it says.)
    DeviceLine* const before = m_line.release();
    disconnect(before, nullptr, this, nullptr);
    before->cut();
    before->deleteLater();
    m_begun = false;
    m_handed = false;
    m_lineNumber = 0;
    m_heldTo = {};
    emit askedAnew();
    m_another(went);
}

void OwnLineReply::askAnew()
{
    m_againOnce = false;
    if (m_outBy.hasExpired()) {
        // (Its time is over, and nothing of it went: no line is made that it could not go on.)
        wipeInPlace(m_asking);
        m_asking = {};
        setProperty("gaveUp", "tooLate"_ba);
        endBy(TimeoutError, u"The question would have gone out later than it may, so it was not sent"_s);
        return;
    }
    if (!bodyFromItsBeginning()) {
        return;
    }
    // (What was said of it holds of the line before alone. Said anew to whoever holds it to its time: DeviceAsker's
    // timer at its time lets go of one not said to its line. And it has not gone on the line made for it: where that is
    // not let in, the device is not there.)
    setProperty("saidToItsLine", false);
    setProperty("wentOut", false);
    if (m_asking.isEmpty()) {
        m_asking = std::exchange(m_sent, {});
    }
    // (Let go of a turn later: this is said from inside what it says.)
    DeviceLine* before = m_line.release();
    disconnect(before, nullptr, this, nullptr);
    before->cut();
    before->deleteLater();
    onALineMadeForIt();
    emit askedAnew();
}

bool OwnLineReply::anewWhereNoneWent()
{
    // Of a question on a line handed on (the read of a KVM's switch's, for keys after it; a sign-in on the line its
    // root was asked on), where that line ended once the question was said on it and before any of it went: never
    // given its socket (DeviceLine::givenPast, counted there before the socket has it). Asked on a line made anew, and
    // by the same time where it has one: where that is over by the time the line is up, nothing goes there either
    // (DeviceLine::askBytes' `by`). Not told that it may have gone: nothing of it did (the outside review of 0.2.1,
    // 1.8: one with no time, a POST, was, and a sign-in made again for it). (Where the line ended, or carried
    // anything, before the question was said: nothingWent. One that goes only on that line goes nowhere else.)
    if (!m_handed || m_at != At::Head || !m_head.isEmpty() || m_line->givenPast(m_saidAt)) {
        return false;
    }
    // (One that goes only on that line goes nowhere else, and ends as one whose line was gone before it went, never as
    // one that may have gone: the outside review of 0.2.1, 1.8, where a password said to a line that ended before a
    // byte of it was given to its socket was told "dropped".)
    nothingWent();
    return true;
}

void OwnLineReply::came(const QByteArray& bytes)
{
    if (!m_asking.isEmpty()) {
        nothingWent(); // (on a line handed on, before the question went on it: no answer to that, and nobody's)
        return;
    }
    if (m_quiet.isSingleShot() && !m_over) {
        m_quiet.start(); // (something came: its quiet counted anew)
    }
    QByteArrayView rest(bytes);
    while (!rest.isEmpty() && !m_over && !m_whole) {
        if (m_at == At::Head) {
            readHead(rest);
        } else {
            readBody(rest);
        }
    }
    // (What came behind a whole answer is nothing that was asked: the line carries no other question.)
    m_moreCame = m_moreCame || (m_whole && !rest.isEmpty());
    // (Whoever hears what is said here may abort this, or let go of it: nothing is done after that.)
    if (m_over) {
        return;
    }
    holdIfFull();
    if (std::exchange(m_appended, 0) > 0) {
        emit readyRead();
        if (m_over) {
            return;
        }
    }
    if (m_whole) {
        endWell();
    }
}

void OwnLineReply::readHead(QByteArrayView& bytes)
{
    // (The words before the answer that were passed over count with its own head: mostHeadBytes of all of them.)
    const qsizetype before = m_head.size();
    const qsizetype taken = std::min(bytes.size(), mostHeadBytes - m_passedOver - before);
    m_head.append(bytes.first(taken));
    const qsizetype end = endOfHead(m_head, std::max<qsizetype>(0, before - 2));
    if (end < 0) {
        if (m_passedOver + m_head.size() >= mostHeadBytes) {
            endBy(ProtocolFailure, u"The device's answer begins with more than this program reads"_s);
            return;
        }
        bytes = bytes.sliced(taken);
        return;
    }
    // (The end of the head lies in what came now: what came before did not hold it.)
    bytes = bytes.sliced(end - before);
    m_head.truncate(end);
    headWhole();
}

void OwnLineReply::headWhole()
{
    const qsizetype size = m_head.size();
    QList<QByteArray> lines = std::exchange(m_head, {}).split('\n');
    for (QByteArray& line : lines) {
        if (line.endsWith('\r')) {
            line.chop(1);
        }
    }
    // The status line: HTTP/1.0 or HTTP/1.1, a number of three digits, and its words, if any.
    const QByteArray& first = lines.constFirst();
    const bool statusLine = (first.startsWith("HTTP/1.0 ") || first.startsWith("HTTP/1.1 ")) && first.size() >= 12 &&
                            std::ranges::all_of(first.mid(9, 3), isDigit) &&
                            (first.size() == 12 || first.at(12) == ' ');
    if (!statusLine) {
        endBy(ProtocolFailure, u"The device's answer is not one of HTTP"_s);
        return;
    }
    const int status = first.mid(9, 3).toInt();
    m_http11 = first.startsWith("HTTP/1.1 ");
    if (status == 100 || (status >= 102 && status <= 199)) {
        // (A word before the answer, passed over as Qt passes it over: the answer's own head follows. It counts against
        // that head's bound, so that words without end before it end it as a head without end does.)
        m_passedOver += size;
        return;
    }
    // Its headers, each "name: value", a line that begins with a blank going on the one above it: on the value of the
    // header that line said, which is the one before it where that name was said already.
    QList<std::pair<QByteArray, QByteArray>> headers;
    qsizetype above = -1;
    int fields = 0;
    for (qsizetype index = 1; index < lines.size() && !lines.at(index).isEmpty(); ++index) {
        const QByteArray& line = lines.at(index);
        if (line.front() == ' ' || line.front() == '\t') {
            if (above < 0) {
                endBy(ProtocolFailure, u"The device's answer is not one of HTTP"_s);
                return;
            }
            headers[above].second += ' ' + line.trimmed();
            continue;
        }
        // No more headers than Qt 6.12 reads (QHttpHeaderParser, 100 fields, each said twice as well): some three
        // thousand fit in a head, and each was looked for among those before it, here and in Qt's own headers (outside
        // review of 0.2.1).
        if (++fields > mostHeaders) {
            endBy(ProtocolFailure, u"The device's answer says more of itself than this program reads"_s);
            return;
        }
        const qsizetype colon = line.indexOf(':');
        if (colon <= 0 || line.first(colon).contains(' ') || line.first(colon).contains('\t')) {
            endBy(ProtocolFailure, u"The device's answer is not one of HTTP"_s);
            return;
        }
        const QByteArray name = line.first(colon);
        const QByteArray value = line.sliced(colon + 1).trimmed();
        // A header said twice is one, its values joined as Qt joins them.
        const auto said = std::ranges::find_if(headers, [&name](const std::pair<QByteArray, QByteArray>& one) {
            return one.first.compare(name, Qt::CaseInsensitive) == 0;
        });
        if (said == headers.end()) {
            above = headers.size();
            headers.append({name, value});
        } else {
            above = said - headers.begin();
            said->second += (name.compare("set-cookie", Qt::CaseInsensitive) == 0 ? "\n"_ba : ", "_ba) + value;
        }
    }
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
    setAttribute(QNetworkRequest::HttpReasonPhraseAttribute, first.size() > 13 ? first.sliced(13) : QByteArray());
    for (const auto& [name, value] : headers) {
        setRawHeader(name, value);
    }
    // How its body is framed: in pieces wherever it says so, whatever its length says (and the line is not kept after
    // an answer that says both); else by its length, where it says one; else up to the line's end. None after 204 and
    // 304. A framing said that is not in pieces alone ("chunked", as a word of its own, nothing beside it) is none this
    // program reads: the answer ends there (the outside review of 0.2.1, 1.9: "chunked" found anywhere in it was taken
    // for pieces, "xchunked" and "gzip, chunked" among it).
    m_at = At::Body;
    const bool framedSaid = hasRawHeader("Transfer-Encoding"_ba);
    const bool inPiecesAlone =
        rawHeader("Transfer-Encoding"_ba).trimmed().compare("chunked"_ba, Qt::CaseInsensitive) == 0;
    if (status == 204 || status == 304) {
        m_whole = true;
        // (An answer with no body that says both ways of framing one is not one a line is kept after, as one with a
        // body: the outside review of 0.2.1, 1.9.)
        m_lengthBeside = framedSaid && hasRawHeader("Content-Length"_ba);
    } else if (framedSaid && !inPiecesAlone) {
        endBy(ProtocolFailure, u"The device's answer is framed in a way this program does not read"_s);
        return;
    } else if (framedSaid) {
        m_framed = Framed::InPieces;
        m_lengthBeside = hasRawHeader("Content-Length"_ba);
    } else if (hasRawHeader("Content-Length"_ba)) {
        const std::optional<qint64> length = lengthIn(rawHeader("Content-Length"_ba));
        if (!length) {
            endBy(ProtocolFailure, u"The device's answer says a length that is none"_s);
            return;
        }
        m_framed = Framed::ByLength;
        m_left = *length;
        m_whole = *length == 0;
    }
    emit metaDataChanged();
}

void OwnLineReply::readBody(QByteArrayView& bytes)
{
    switch (m_framed) {
    case Framed::UntilTheEnd:
        take(bytes, bytes.size());
        return;
    case Framed::ByLength: {
        const qint64 now = std::min<qint64>(m_left, bytes.size());
        take(bytes, now);
        m_left -= now;
        m_whole = m_left == 0;
        return;
    }
    case Framed::InPieces:
        readInPieces(bytes);
        return;
    }
}

void OwnLineReply::readInPieces(QByteArrayView& bytes)
{
    while (!bytes.isEmpty() && !m_over && !m_whole) {
        if (m_inPiece == Piece::Data) {
            const qint64 now = std::min<qint64>(m_left, bytes.size());
            take(bytes, now);
            m_left -= now;
            if (m_left == 0) {
                m_inPiece = Piece::DataEnd;
            }
            continue;
        }
        // A line of the framing: how long the next piece is, the line end behind a piece, or what follows the last.
        const std::optional<bool> whole = framingLine(bytes);
        if (!whole || !*whole) {
            return; // (over, or more of it is to come)
        }
        const QByteArray line = std::exchange(m_framing, {});
        if (m_inPiece == Piece::Size) {
            const std::optional<qint64> size = pieceSizeIn(line);
            if (!size) {
                endBy(ProtocolFailure, u"The device's answer in pieces does not say how long a piece is"_s);
                return;
            }
            m_left = *size;
            m_inPiece = *size == 0 ? Piece::Trailer : Piece::Data;
        } else if (m_inPiece == Piece::DataEnd) {
            if (!line.isEmpty()) {
                endBy(ProtocolFailure, u"The device's answer in pieces does not set them apart as pieces are"_s);
                return;
            }
            m_inPiece = Piece::Size;
        } else if (line.isEmpty()) {
            m_whole = true; // (the empty line behind the last piece, and what may stand between the two)
        } else {
            m_trailerSeen += line.size();
            if (m_trailerSeen > mostHeadBytes) {
                endBy(ProtocolFailure, u"The device's answer ends with more than this program reads"_s);
                return;
            }
        }
    }
}

std::optional<bool> OwnLineReply::framingLine(QByteArrayView& bytes)
{
    const qsizetype end = bytes.indexOf('\n');
    const QByteArrayView part = end < 0 ? bytes : bytes.first(end);
    if (m_framing.size() + part.size() > mostFramingBytes) {
        endBy(ProtocolFailure, u"The device's answer in pieces says more of a piece than this program reads"_s);
        return std::nullopt;
    }
    m_framing.append(part);
    bytes = bytes.sliced(end < 0 ? bytes.size() : end + 1);
    if (end < 0) {
        return false;
    }
    if (m_framing.endsWith('\r')) {
        m_framing.chop(1);
    }
    return true;
}

void OwnLineReply::take(QByteArrayView& bytes, qint64 most)
{
    const auto now = static_cast<qsizetype>(most);
    if (m_bodyAt > 0) {
        m_body.remove(0, m_bodyAt);
        m_bodyAt = 0;
    }
    m_body.append(bytes.first(now));
    m_appended += now;
    bytes = bytes.sliced(now);
}

void OwnLineReply::lineEnded(DeviceLine::End why)
{
    if (m_over) {
        return;
    }
    if (m_handed && (!m_asking.isEmpty() || why == DeviceLine::End::Unasked)) {
        nothingWent();
        return;
    }
    if (why == DeviceLine::End::Fell && m_againOnce && m_outBy.isForever() && m_at == At::Head && m_head.isEmpty() &&
        !m_sent.isEmpty()) {
        // (Once, where nothing of the answer came: as Qt asks a GET again once on a line made anew. One that goes out
        // by a time is asked again only where none of it went: below.)
        if (m_another) {
            m_againOnce = false;
            waitForAnother(true);
            return;
        }
        askAnew();
        return;
    }
    if (why == DeviceLine::End::Late && m_line->pastItsTime()) {
        // Its socket was to be given the question past its time (Asked::outBy): none of it went (DeviceLine::askBytes).
        setProperty("gaveUp", "tooLate"_ba);
        endBy(TimeoutError, u"The question would have gone out later than it may, so it was not sent"_s);
        return;
    }
    if (anewWhereNoneWent()) {
        return; // (a line handed on that ended before any of its question went: asked on a line made anew)
    }
    switch (why) {
    case DeviceLine::End::Fell:
        // A body up to the line's end ends well there; any other end before the answer is whole is a line that fell,
        // and so is that of a body up to the line's end whose whole matters, where the last of it was not handed here.
        // A line reset is not told apart from one closed here (Qt reads Windows' reset as the far end's close): a body
        // up to the line's end that a reset cut short ends well, and is found short only by its own form, as JSON that
        // does not parse (the outside review of 0.2.1, 1.10; the devices this program asks frame what they answer).
        if (m_at == At::Body && m_framed == Framed::UntilTheEnd && (m_endless || !m_line->fellUnread())) {
            endWell();
        } else {
            endBy(RemoteHostClosedError, u"The device closed the connection"_s);
        }
        return;
    case DeviceLine::End::NotReached:
    case DeviceLine::End::NotAsked:
        endBy(ConnectionRefusedError, u"No connection to the device came about"_s);
        return;
    case DeviceLine::End::Silent:
    case DeviceLine::End::Late:
        endBy(TimeoutError, u"The device did not take the connection, or the question, in time"_s);
        return;
    case DeviceLine::End::Unasked:
        // (On a line made for the question: a device that speaks before it is asked. Nothing of the question went, and
        // it is not asked on another: there it would speak first as well. One that goes out by a time says that it was
        // not sent.)
        if (!m_outBy.isForever()) {
            setProperty("gaveUp", "spokeFirst"_ba);
        }
        endBy(RemoteHostClosedError, u"The device sent something before it was asked"_s);
        return;
    case DeviceLine::End::Misbehaved:
        // More in a second than its line takes: as an answer too large (DeviceAsker::whyNoAnswer reads the mark).
        setProperty("tooMuch", true);
        endBy(ProtocolFailure, u"The device sent more in a second than this program takes"_s);
        return;
    case DeviceLine::End::TlsDamaged:
    case DeviceLine::End::CertificateUnread:
    case DeviceLine::End::CertificateChanged:
    case DeviceLine::End::CertificateUntrusted:
    case DeviceLine::End::CertificateChainNotSent:
    case DeviceLine::End::CertificateRevoked:
    case DeviceLine::End::CertificateOfUnknownSigner:
    case DeviceLine::End::SignedOut:
    case DeviceLine::End::Refused:
    case DeviceLine::End::NotLetIn:
    case DeviceLine::End::TakesNothing:
        break; // (none of these on a line in the clear that asks nothing of its own: said as an end of the line)
    }
    endBy(UnknownNetworkError, u"The connection to the device ended"_s);
}

bool OwnLineReply::mayKeep() const
{
    // Its whole answer came (by the length it said, in pieces, or with no body), and nothing behind it; HTTP/1.1, which
    // keeps a line unless it says otherwise; it did not say otherwise; and the line stands.
    const QList<QByteArray> options = rawHeader("Connection"_ba).split(',');
    const bool ends = std::ranges::any_of(options, [](const QByteArray& option) {
        return option.trimmed().compare("close"_ba, Qt::CaseInsensitive) == 0;
    });
    return m_keeps && m_whole && m_http11 && !ends && !m_moreCame && !m_lengthBeside && m_line->isIn();
}

void OwnLineReply::endWell()
{
    m_over = true;
    m_quiet.stop();
    m_answeredFrom = m_line->reached(); // (for a question that may follow it there: DeviceAsker::Ask::anewToItsPeer)
    if (mayKeep()) {
        // Handed on to whoever asks next on it (takeLine): nothing of this listens to it any more, and it is not held
        // back for what waits here.
        disconnect(m_line.get(), nullptr, this, nullptr);
        m_line->holdBack(false);
        m_held = false;
        m_kept = true;
    } else {
        m_line->cut(); // (all of the answer has come: nothing more is taken off the line)
    }
    setFinished(true);
    emit readChannelFinished();
    emit finished();
}

void OwnLineReply::endBy(NetworkError error, const QString& said)
{
    endSaying(error, QString(said).replace(u"device"_s, m_of));
}

void OwnLineReply::endWithoutALine(NetworkError error, const QString& said)
{
    if (!m_over) {
        endSaying(error, said);
    }
}

void OwnLineReply::endSaying(NetworkError error, const QString& said)
{
    m_over = true;
    m_quiet.stop();
    if (m_line != nullptr) { // (none while it waits)
        m_line->cut();
    }
    setError(error, said);
    setFinished(true);
    emit errorOccurred(error);
    emit finished();
}

void OwnLineReply::abort()
{
    if (m_over) {
        return;
    }
    m_over = true;
    m_quiet.stop();
    if (m_line != nullptr) { // (none while it waits)
        m_line->cut();
    }
    // Nothing more is read of it, as of Qt's when it is aborted; and it says so at once, as Qt's does.
    m_body.clear();
    m_bodyAt = 0;
    QNetworkReply::close();
    setError(OperationCanceledError, u"Operation canceled"_s);
    setFinished(true);
    emit errorOccurred(OperationCanceledError);
    emit finished();
}

qint64 OwnLineReply::bytesAvailable() const
{
    return unread() + QNetworkReply::bytesAvailable();
}

void OwnLineReply::setReadBufferSize(qint64 size)
{
    QNetworkReply::setReadBufferSize(size);
    holdIfFull();
}

qint64 OwnLineReply::readData(char* data, qint64 most)
{
    const qint64 now = std::min(most, unread());
    if (now <= 0) {
        return isFinished() ? -1 : 0;
    }
    std::memcpy(data, m_body.constData() + m_bodyAt, static_cast<std::size_t>(now));
    m_bodyAt += static_cast<qsizetype>(now);
    if (m_bodyAt == m_body.size()) {
        m_body.clear();
        m_bodyAt = 0;
    }
    holdIfFull();
    return now;
}

void OwnLineReply::holdIfFull()
{
    // Of an answer without end: full where one more of the line's pieces would not fit beside what waits, so what waits
    // here never grows past the size it may (but where that is less than a piece, by one piece, once all of it has
    // been read). Of any other (Asked::endless says which), whose reader takes nothing until it is whole: full where
    // the bound is full, which it is as whoever asked finds it too large, by a piece more at the most.
    const qint64 most = readBufferSize();
    const bool full = !m_over && most > 0 && unread() > 0 && (m_endless ? unread() + m_piece > most : unread() >= most);
    if (full != m_held) {
        m_held = full;
        if (m_line != nullptr) { // (none while it waits)
            m_line->holdBack(full);
        }
    }
}

} // namespace qkvm::core
