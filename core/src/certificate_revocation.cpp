#include <qkvm/core/certificate_revocation.h>

#include <QByteArray>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QHttp1Configuration>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslConfiguration>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <iterator>
#include <ranges>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/vnc_device.h>

#include "revocation_list.h"

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// So many addresses and certificates are kept at the most: twice what a wall holds. What comes on top is not asked of.
constexpr qsizetype mostPlaces = 4096;
constexpr qsizetype mostCertificates = 8192;
// Makers above one certificate that are asked of. (A chain has two or three.)
constexpr qsizetype mostInAChain = 8;

QString placeOf(const QUrl& address)
{
    return address.host().toLower() + u':' + QString::number(address.port(443));
}

// Whether Windows finds an address for a name. It gives no time for it, and keeps what it found for whoever asks next.
bool isThere(const std::wstring& name)
{
    WSADATA started{};
    if (WSAStartup(MAKEWORD(2, 2), &started) != 0) {
        return false;
    }
    ADDRINFOW want{};
    want.ai_family = AF_UNSPEC;
    want.ai_socktype = SOCK_STREAM;
    PADDRINFOW found = nullptr;
    const bool there = GetAddrInfoW(name.c_str(), nullptr, &want, &found) == 0 && found != nullptr;
    if (found != nullptr) {
        FreeAddrInfoW(found);
    }
    WSACleanup();
    return there;
}

} // namespace

// What asks, on a thread of its own: everything of it, but the making and the letting go.
class CertificateRevocation::Asker : public QObject {
public:
    Asker(const Pace& pace, CertificateRevocation& owner) : m_pace(pace), m_owner(owner) {}

    // What is told by the lines, from any thread: whoever asks now, and what each address was last told with. One that
    // shows the same again tells nothing new: what is known of it is asked for again by itself.
    struct Door {
        QMutex mutex;
        Asker* asker = nullptr;
        QHash<QString, QByteArray> last;
    };
    static Door& door()
    {
        static Door one;
        return one;
    }

    void begin()
    {
        m_due = std::make_unique<QTimer>();
        m_due->setSingleShot(true);
        connect(m_due.get(), &QTimer::timeout, this, [this] { next(); });
        m_whole = std::make_unique<QTimer>();
        m_whole->setSingleShot(true);
        connect(m_whole.get(), &QTimer::timeout, this, [this] {
            if (m_reply != nullptr) {
                m_reply->abort();
            } else if (m_lookingUp != nullptr) {
                noLongerLookedUp();
                nothingCame();
            }
        });
        m_network = std::make_unique<QNetworkAccessManager>();
        m_network->setProxy(QNetworkProxy::NoProxy);
    }

    // Said before end, from the thread that waits for it: a list that is being read holds that up no longer than it
    // takes to look at one certificate.
    void ending() { m_ending.store(true); }

    void end()
    {
        noLongerLookedUp();
        if (QNetworkReply* const reply = std::exchange(m_reply, nullptr)) {
            disconnect(reply, nullptr, this, nullptr);
            reply->abort();
        }
        m_network.reset();
        m_due.reset();
        m_whole.reset();
    }

    void shown(const QString& place, const QList<QByteArray>& chain)
    {
        if (m_network == nullptr || (!m_places.contains(place) && m_places.size() >= mostPlaces)) {
            return;
        }
        QList<QByteArray> itsOwn;
        for (qsizetype at = 0; at + 1 < chain.size() && at < mostInAChain; ++at) {
            const QByteArray& certificate = chain.at(at);
            const QByteArray& maker = chain.at(at + 1);
            const QByteArray key = QCryptographicHash::hash(certificate + maker, QCryptographicHash::Sha256);
            if (!m_certificates.contains(key)) {
                if (m_certificates.size() >= mostCertificates) {
                    break;
                }
                Certificate one{certificate, QCryptographicHash::hash(certificate, QCryptographicHash::Sha256), maker,
                                revocationListsOf(certificate)};
                one.again.setRemainingTime(std::chrono::milliseconds(m_pace.firstAfterMs));
                m_certificates.insert(key, one);
            }
            itsOwn.append(key);
        }
        m_places.insert(place, itsOwn);
        tell();
        wait();
    }

private:
    struct Certificate {
        QByteArray der;
        QByteArray sha256;
        QByteArray maker;
        QList<QUrl> lists;      // none: nobody can be asked
        qsizetype list = 0;     // the one that is asked for next
        int notLearnt = 0;      // how often in a row none of them said anything
        QDeadlineTimer again{}; // when it is asked of next
        std::optional<Revoked> revoked{};
        QDateTime from{}; // when the list was made that was last taken for its maker's word
    };

    // One that no address shows any more is let go of once it would be asked of again, and not before: of two that are
    // shown at one address in turn, what is known holds as long as any other's. One that was revoked is kept, and asked
    // of, for as long as the program runs: whoever has its key may show it again.
    void letGoOfWhatNobodyShows()
    {
        QSet<QByteArray> there;
        for (const QList<QByteArray>& one : std::as_const(m_places)) {
            there.unite(QSet<QByteArray>(one.cbegin(), one.cend()));
        }
        m_certificates.removeIf([&there](const auto& one) {
            return one.value().again.hasExpired() && !one.value().revoked && !there.contains(one.key());
        });
    }

    // Until the next certificate is due. (One at a time: while a list comes, nothing else is asked for.)
    void wait()
    {
        if (m_reply != nullptr || m_lookingUp != nullptr) {
            return;
        }
        std::optional<std::chrono::milliseconds> soonest;
        for (const Certificate& one : std::as_const(m_certificates)) {
            if (!one.lists.isEmpty()) {
                const auto in = std::chrono::ceil<std::chrono::milliseconds>(one.again.remainingTimeAsDuration());
                soonest = soonest ? std::min(*soonest, in) : in;
            }
        }
        if (soonest) {
            m_due->start(*soonest);
        } else {
            m_due->stop();
        }
    }

    void next()
    {
        letGoOfWhatNobodyShows();
        const auto due = std::ranges::find_if(std::as_const(m_certificates), [](const Certificate& one) {
            return !one.lists.isEmpty() && one.again.hasExpired();
        });
        if (due == m_certificates.cend()) {
            wait();
            return;
        }
        lookUp(due->lists.at(due->list));
    }

    // Whom the thread that looks a name up tells of it: none any more, once nobody waits for it.
    struct LookingUp {
        QMutex mutex;
        Asker* asker = nullptr;
    };

    // The name of the list's place, by Windows, on a thread that is let go of and that nothing waits for: Windows gives
    // no time for it (many seconds, where the gateway takes everything and answers nothing), and what Qt has begun to
    // look up it does not give up, and the program's end waits for that. Where the name was found Qt asks for it again,
    // and has it from what Windows keeps.
    void lookUp(const QUrl& list)
    {
        m_list = list;
        const QString name = list.host();
        if (!QHostAddress(name).isNull()) {
            ask(list);
            return;
        }
        m_lookingUp = std::make_shared<LookingUp>();
        m_lookingUp->asker = this;
        auto by = m_pace.placeIsThere;
        if (!by) {
            by = [](const QString& one) { return isThere(one.toStdWString()); };
        }
        try {
            std::thread([asking = m_lookingUp, by, name] {
                const bool there = by(name);
                const QMutexLocker locked(&asking->mutex);
                if (asking->asker != nullptr) {
                    QMetaObject::invokeMethod(
                        asking->asker, [asker = asking->asker, asking, there] { asker->lookedUp(asking, there); },
                        Qt::QueuedConnection);
                }
            }).detach();
        } catch (const std::system_error&) { // (Windows gives no thread: nothing is learnt this time)
            noLongerLookedUp();
            nothingCame();
            return;
        }
        m_whole->start(std::chrono::milliseconds(m_pace.silentMs));
    }

    void lookedUp(const std::shared_ptr<LookingUp>& asking, bool there)
    {
        if (asking != m_lookingUp) {
            return; // (given up meanwhile)
        }
        m_whole->stop();
        noLongerLookedUp();
        if (there) {
            ask(m_list);
        } else {
            nothingCame();
        }
    }

    void noLongerLookedUp()
    {
        if (const std::shared_ptr<LookingUp> asking = std::exchange(m_lookingUp, nullptr)) {
            const QMutexLocker locked(&asking->mutex);
            asking->asker = nullptr;
        }
    }

    void ask(const QUrl& list)
    {
        QNetworkRequest request(list);
        // Whoever answers here gets no sign-on, no cookie and no second address out of it.
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        // (Nor what asks: the name Qt gives everybody, said here so that it stays that.)
        request.setRawHeader("User-Agent", "Mozilla/5.0");
        request.setRawHeader("Accept-Encoding", "identity");
        request.setTransferTimeout(std::chrono::milliseconds(m_pace.silentMs));
        m_list = list;
        m_came.clear();
        m_tooMuch = false;
        QNetworkReply* const reply = m_network->get(request);
        m_reply = reply;
        reply->setReadBufferSize(256LL * 1024);
        connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
            const QVariant length = reply->header(QNetworkRequest::ContentLengthHeader);
            if (length.isValid() && length.toLongLong() > m_pace.largest) {
                m_tooMuch = true;
                reply->abort();
            }
        });
        connect(reply, &QNetworkReply::readyRead, this, [this, reply] { take(*reply); });
        connect(reply, &QNetworkReply::finished, this, [this, reply] { came(*reply); });
        m_whole->start(std::chrono::milliseconds(m_pace.wholeMs));
    }

    void take(QNetworkReply& reply)
    {
        if (m_tooMuch || !reply.isOpen()) {
            return;
        }
        m_came += reply.readAll();
        if (m_came.size() > m_pace.largest) {
            m_tooMuch = true;
            m_came.clear();
            reply.abort();
        }
    }

    void came(QNetworkReply& reply)
    {
        take(reply);
        m_whole->stop();
        m_reply = nullptr;
        const QByteArray packing = reply.rawHeader("Content-Encoding").trimmed().toLower();
        const bool whole = !m_tooMuch && reply.error() == QNetworkReply::NoError &&
                           reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 &&
                           (packing.isEmpty() || packing == "identity");
        reply.deleteLater();
        if (!whole) {
            nothingCame();
            return;
        }
        // (Whoever has this waits for this thread: nothing more is begun once it is ending.)
        if (m_ending.load()) {
            return;
        }
        const RevocationList list(std::exchange(m_came, {}));
        for (Certificate& one : m_certificates) {
            if (m_ending.load()) {
                return;
            }
            if (one.lists.contains(m_list)) {
                learn(one, list.of(one.der, one.maker));
            }
        }
        tell();
        wait();
    }

    // The list that was asked for did not come, or its place was not found.
    void nothingCame()
    {
        m_came.clear();
        for (Certificate& one : m_certificates) {
            if (one.lists.contains(m_list)) {
                learn(one, RevocationList::Said());
            }
        }
        tell();
        wait();
    }

    // What the list that was fetched said of a certificate that names it.
    void learn(Certificate& one, const RevocationList::Said& said)
    {
        const auto after = [&one](std::chrono::milliseconds ms) { one.again.setRemainingTime(ms); };
        const bool names = said.says == RevocationList::Says::Revoked;
        // (One that is good, and older than the last that was read, says nothing: whoever hands it out can neither shut
        // anybody out by it nor have one let in again.)
        if ((names || said.says == RevocationList::Says::NotRevoked) &&
            (!one.from.isValid() || said.from >= one.from)) {
            one.revoked = names ? std::optional(Revoked{said.since}) : std::nullopt;
            one.from = said.from;
            one.notLearnt = 0;
            one.list = 0;
            after(std::chrono::milliseconds(m_pace.againMs));
            return;
        }
        // Nothing learnt: what was known stands. The next of its lists at once, or all of them anew later. (Of one that
        // was not due, whose own list was fetched for another: nothing.)
        if (!one.again.hasExpired() || one.lists.at(one.list) != m_list) {
            return;
        }
        if (++one.list < one.lists.size()) {
            return;
        }
        one.list = 0;
        auto later = std::chrono::milliseconds(m_pace.notLearntAgainMs);
        for (int doubled = 0; doubled < one.notLearnt && later < std::chrono::milliseconds(m_pace.againMs); ++doubled) {
            later *= 2;
        }
        ++one.notLearnt;
        after(std::min(later, std::chrono::milliseconds(m_pace.againMs)));
    }

    // Which certificates are refused, to the lines; and which addresses show one that was revoked, to whoever has this,
    // where it is another than before.
    void tell()
    {
        QHash<QString, Revoked> revoked;
        for (auto place = m_places.cbegin(); place != m_places.cend(); ++place) {
            // (Its own first, then its makers'.)
            for (qsizetype above = 0; above < place.value().size(); ++above) {
                const auto one = m_certificates.constFind(place.value().at(above));
                const std::optional<Revoked> known = one == m_certificates.cend() ? std::nullopt : one->revoked;
                if (known) {
                    revoked.insert(place.key(), {known->since, above == 0});
                    break;
                }
            }
        }
        const bool another = tellTheLines();
        if (!another && revoked == m_told) {
            return;
        }
        m_told = revoked;
        // (The owner waits for this thread before it goes.)
        QMetaObject::invokeMethod(
            &m_owner,
            [owner = &m_owner, revoked, another] {
                const bool others = std::exchange(owner->m_revoked, revoked) != revoked;
                if (another) {
                    emit RevokedCertificates::all().another();
                }
                if (others) {
                    emit owner->changed();
                }
            },
            Qt::QueuedConnection);
    }

    // Whether there is one among them that was not refused before.
    bool tellTheLines()
    {
        QHash<QByteArray, QSslCertificate> refused;
        for (const Certificate& one : std::as_const(m_certificates)) {
            if (one.revoked) {
                refused.insert(one.sha256, QSslCertificate(one.der, QSsl::Der));
            }
        }
        const QMutexLocker locked(&door().mutex);
        // (Another one is asked by now, or none: this one is ending.)
        return door().asker == this && RevokedCertificates::all().take(refused);
    }

    const Pace m_pace;
    CertificateRevocation& m_owner;
    std::atomic<bool> m_ending{false};
    std::unique_ptr<QNetworkAccessManager> m_network;
    std::unique_ptr<QTimer> m_due;
    std::unique_ptr<QTimer> m_whole;
    QHash<QByteArray, Certificate> m_certificates;
    QHash<QString, QList<QByteArray>> m_places;
    QHash<QString, Revoked> m_told;
    // The list that is fetched now, whose place is looked up first, and what came of it.
    std::shared_ptr<LookingUp> m_lookingUp;
    QNetworkReply* m_reply = nullptr;
    QUrl m_list;
    QByteArray m_came;
    bool m_tooMuch = false;
};

bool letInOnWindowsWord(const QUrl& address, const QList<QSslCertificate>& chain)
{
    if (chain.isEmpty()) {
        return true;
    }
    const QString place = placeOf(address);
    const QByteArray shown = chain.constFirst().digest(QCryptographicHash::Sha256);
    CertificateRevocation::Asker::Door& door = CertificateRevocation::Asker::door();
    const QMutexLocker locked(&door.mutex);
    const bool mayGoOn = !RevokedCertificates::all().has(shown);
    // (One alone was signed by nobody but itself: there is no maker to ask.)
    if (door.asker == nullptr || chain.size() < 2 || door.last.value(place) == shown) {
        return mayGoOn;
    }
    if (door.last.size() < mostPlaces || door.last.contains(place)) {
        door.last.insert(place, shown);
    }
    QList<QByteArray> all;
    all.reserve(chain.size());
    for (const QSslCertificate& one : chain) {
        all.append(one.toDer());
    }
    // (Posted under the lock, under which it is taken away before it goes.)
    QMetaObject::invokeMethod(
        door.asker, [asker = door.asker, place, all] { asker->shown(place, all); }, Qt::QueuedConnection);
    return mayGoOn;
}

bool mayBeMadeOutTo(const QSslCertificate& certificate, const QString& host)
{
    // (Qt compares names in their ASCII form. Of what is no name, a person's or a device's in words, there is none.)
    const auto inAscii = [](QStringView name) {
        while (name.endsWith(u'.')) {
            name.chop(1);
        }
        return QString::fromLatin1(QUrl::toAce(name.toString())).toLower();
    };
    const auto same = [&inAscii](QStringView one, QStringView other) {
        const QString ascii = inAscii(other);
        return one.compare(other, Qt::CaseInsensitive) == 0 || (!ascii.isEmpty() && inAscii(one) == ascii);
    };
    if (certificate.isNull() || host.isEmpty()) {
        return true;
    }
    if (!kvm::nobodysName(host).isEmpty()) {
        // (Nothing there to compare for Qt, which objects to every certificate: only one with that very address among
        // its IP entries is let in, kvm::objectedTo.)
        return kvm::madeOutTo(certificate, QHostAddress(host));
    }
    const QHostAddress address(host);
    const QStringList names = certificate.subjectInfo(QSslCertificate::CommonName) +
                              QStringList(certificate.subjectAlternativeNames().values());
    return std::ranges::any_of(names, [&](const QString& name) {
        if (const qsizetype star = name.indexOf(u'*'); star >= 0) {
            // (A star stands for one label, the first, or for the end of it, and for no address. Any other: maybe.)
            const qsizetype dot = name.indexOf(u'.');
            return dot < star || (address.isNull() &&
                                  same(QStringView(name).mid(dot + 1), QStringView(host).mid(host.indexOf(u'.') + 1)));
        }
        const QHostAddress of(name);
        return same(name, host) ||
               (!address.isNull() && !of.isNull() && of.isEqual(address, QHostAddress::TolerantConversion));
    });
}

RevokedCertificates& RevokedCertificates::all()
{
    static RevokedCertificates one;
    return one;
}

bool RevokedCertificates::has(const QByteArray& sha256) const
{
    const QMutexLocker locked(&m_mutex);
    return m_all.contains(sha256);
}

bool RevokedCertificates::mayBeShownAt(const QUrl& address) const
{
    const QMutexLocker locked(&m_mutex);
    return std::ranges::any_of(
        m_all, [host = address.host()](const QSslCertificate& one) { return mayBeMadeOutTo(one, host); });
}

bool RevokedCertificates::take(const QHash<QByteArray, QSslCertificate>& now)
{
    const QMutexLocker locked(&m_mutex);
    const bool more =
        std::any_of(now.keyBegin(), now.keyEnd(), [this](const QByteArray& sha256) { return !m_all.contains(sha256); });
    m_all = now;
    return more;
}

LinesOnWindowsWord::LinesOnWindowsWord(OwnNetwork& usual, void (*prepare)(QNetworkAccessManager&), QObject* owner)
    : m_usual(usual), m_prepare(prepare), m_owner(owner)
{}

QNetworkAccessManager& LinesOnWindowsWord::forTheNext(const QUrl& address, QNetworkRequest& request, int most)
{
    const bool mayBeShown = RevokedCertificates::all().mayBeShownAt(address);
    // (Its owner may not have been told of it yet: RevokedCertificates::another is said a turn later.)
    if (haveARevokedOne() || (!mayBeShown && !m_singles.empty())) {
        goOnNewLines();
    }
    if (!mayBeShown) {
        return *m_usual;
    }
    if (m_singles.empty()) {
        // (Not while one is coming up either: whether anybody looks at it is not known before it has.)
        if (m_lines->notLookedAt == 0 && !m_lines->givenUp) {
            return *m_usual;
        }
        goOnNewLines();
    }
    // (A question that was given up on may have left a line that comes up with nobody looking. And of those that were
    // more than `most` while something held the others, below, no more stay than that: who was asked last stays.)
    auto notHeld = std::ranges::count_if(
        m_singles, [this](const Single& one) { return !one.lines->givenUp && outOn(one) < moreThanAny; });
    for (auto one = m_singles.begin(); one != m_singles.end();) {
        const bool oneTooMany = !one->lines->givenUp && notHeld > most && outOn(*one) == 0;
        if (!one->lines->givenUp && !oneTooMany) {
            ++one;
            continue;
        }
        notHeld -= oneTooMany ? 1 : 0;
        endWithItsLastQuestion(std::move(one->network), m_owner);
        one = m_singles.erase(one);
    }
    // (Of several alike the one that was asked last, which goes to the end: its line is the likeliest to be up, and
    // what is out on it the likeliest to be answered soon.)
    const auto fewestOut = [this](const Single& one) { return outOn(one); };
    const auto its = std::ranges::min_element(m_singles | std::views::reverse, {}, fewestOut);
    // (Behind one that takes long it would wait for as long as that does, and give up, since Qt moves no question from
    // one manager to another. So where each has such a one there is one more, but for who keeps to a single line.)
    const bool eachIsHeld = its != m_singles.rend() && most > 1 && outOn(*its) >= moreThanAny;
    if (its == m_singles.rend() || eachIsHeld || (outOn(*its) > 0 && std::ssize(m_singles) < most)) {
        m_singles.push_back({ownNetwork(), std::make_shared<Lines>()});
        m_prepare(*m_singles.back().network);
    } else {
        std::rotate(std::prev(its.base()), its.base(), m_singles.end());
    }
    QHttp1Configuration single;
    single.setNumberOfConnectionsPerHost(1);
    request.setHttp1Configuration(single);
    return *m_singles.back().network;
}

void LinesOnWindowsWord::goOnNewLines()
{
    for (OwnNetwork& one : takeAll()) {
        endWithItsLastQuestion(std::move(one), m_owner);
    }
}

std::vector<OwnNetwork> LinesOnWindowsWord::leave()
{
    m_asked.clear();
    return takeAll();
}

void LinesOnWindowsWord::asked(QNetworkReply* question, bool takesLong)
{
    m_asked.removeIf([](const auto& one) { return one->reply == nullptr || one->reply->isFinished(); });
    const auto single = std::ranges::find_if(
        m_singles, [on = question->manager()](const Single& its) { return its.network.get() == on; });
    const std::shared_ptr<Lines> lines = single == m_singles.end() ? m_lines : single->lines;
    const auto one = std::make_shared<Question>(Question{question, lines, lines->last});
    one->takesLong = takesLong;
    m_asked.append(one);
    // (What these know outlives the lines' owner: a reply may be let go of after it.)
    // A line is begun: said of the question Qt takes to go next, which may go on another. (Qt 6.12 says it of each line
    // it begins while any question waits for one, before anything of that line; and of none it begins for a question
    // that was out already, on a line that fell: letIn.)
    QObject::connect(question, &QNetworkReply::socketStartedConnecting, question, [one] {
        ++one->lines->notLookedAt;
        one->with.clear();
    });
    QObject::connect(question, &QNetworkReply::requestSent, question, [one] { one->went = true; });
    QObject::connect(question, &QNetworkReply::metaDataChanged, question, [one] { one->answered = true; });
    const auto over = [one] { one->lines->givenUp = one->lines->givenUp || !one->answered; };
    QObject::connect(question, &QNetworkReply::finished, question, over);
    QObject::connect(question, &QObject::destroyed, over);
}

QList<QPointer<QNetworkReply>> LinesOnWindowsWord::out() const
{
    QList<QPointer<QNetworkReply>> those;
    for (const auto& one : m_asked) {
        // (Nor one that has failed by itself, and only has not said so yet: it is left to say it, and Qt complains of
        // a second end to it.)
        if (one->reply != nullptr && !one->reply->isFinished() && one->reply->error() == QNetworkReply::NoError) {
            those.append(one->reply);
        }
    }
    return those;
}

QList<LinesOnWindowsWord::ToEnd> LinesOnWindowsWord::outOnARevokedOne() const
{
    QList<ToEnd> those;
    for (const QPointer<QNetworkReply>& reply : out()) {
        // (One a line was begun for, that has not come up: it may go on another that is up, or went there already, and
        // that one showed the last. It is not left to go there.)
        const std::shared_ptr<Question> one = find(reply);
        if (RevokedCertificates::all().has(one->with.isEmpty() ? one->lines->last : one->with)) {
            those.append({reply, one->went && !one->with.isEmpty()});
        }
    }
    return those;
}

bool LinesOnWindowsWord::letIn(const QUrl& address, const QNetworkReply* question)
{
    const QList<QSslCertificate> chain = question->sslConfiguration().peerCertificateChain();
    const std::shared_ptr<Question> one = find(question);
    // One line of those begun is looked at, whichever question it was said of. (Not where this question was on a line
    // before: Qt asks it once more on one whose beginning it said to nobody, and to take that off would hide another
    // that came up with nobody looking.)
    if (one != nullptr && !std::exchange(one->went, true) && one->lines->notLookedAt > 0) {
        --one->lines->notLookedAt;
    }
    if (!letInOnWindowsWord(address, chain)) {
        return false;
    }
    if (one != nullptr && !chain.isEmpty()) {
        one->with = chain.constFirst().digest(QCryptographicHash::Sha256);
        one->lines->last = one->with;
        one->lines->with.insert(one->with);
    }
    return true;
}

bool LinesOnWindowsWord::mayAnswer(const QUrl& address, const QNetworkReply* question)
{
    const QList<QSslCertificate> chain = question->sslConfiguration().peerCertificateChain();
    const std::shared_ptr<Question> one = find(question);
    if (one == nullptr || chain.isEmpty()) {
        return true;
    }
    one->with = chain.constFirst().digest(QCryptographicHash::Sha256);
    if (one->lines->with.contains(one->with)) {
        return !RevokedCertificates::all().has(one->with);
    }
    one->lines->with.insert(one->with);
    return letInOnWindowsWord(address, chain);
}

bool LinesOnWindowsWord::haveARevokedOne() const
{
    return m_lines->haveARevokedOne() ||
           std::ranges::any_of(m_singles, [](const Single& one) { return one.lines->haveARevokedOne(); });
}

bool LinesOnWindowsWord::Lines::haveARevokedOne() const
{
    return std::ranges::any_of(with, [](const QByteArray& one) { return RevokedCertificates::all().has(one); });
}

std::shared_ptr<LinesOnWindowsWord::Question> LinesOnWindowsWord::find(const QNetworkReply* reply) const
{
    const auto there = std::ranges::find_if(m_asked, [reply](const auto& one) { return one->reply == reply; });
    return there == m_asked.cend() ? nullptr : *there;
}

qsizetype LinesOnWindowsWord::outOn(const Single& one) const
{
    qsizetype out = 0;
    for (const auto& question : m_asked) {
        if (question->lines == one.lines && question->reply != nullptr && !question->reply->isFinished()) {
            out += question->takesLong ? moreThanAny : 1;
        }
    }
    return out;
}

std::vector<OwnNetwork> LinesOnWindowsWord::takeAll()
{
    std::vector<OwnNetwork> all;
    all.push_back(std::exchange(m_usual, ownNetwork()));
    m_prepare(*m_usual);
    m_lines = std::make_shared<Lines>();
    for (Single& one : std::exchange(m_singles, {})) {
        all.push_back(std::move(one.network));
    }
    return all;
}

CertificateRevocation::CertificateRevocation(const Pace& pace, QObject* parent)
    : QObject(parent), m_asker(std::make_unique<Asker>(pace, *this))
{
    // (Before anything of Qt's that could speak TLS is made, though this speaks none: tls.h.)
    static_cast<void>(useWindowsOwnTls());
    m_thread.setObjectName(u"qKVM revocation lists"_s);
    m_asker->moveToThread(&m_thread);
    // (Not below the others: it holds the lock that the window's thread and every line wait for as they tell what was
    // shown, and Windows would leave it standing there while anything else has work for every core.)
    m_thread.start(QThread::NormalPriority);
    QMetaObject::invokeMethod(m_asker.get(), [asker = m_asker.get()] { asker->begin(); }, Qt::QueuedConnection);
    Asker::Door& door = Asker::door();
    const QMutexLocker locked(&door.mutex);
    door.asker = m_asker.get();
    door.last.clear();
    RevokedCertificates::all().take({});
}

CertificateRevocation::~CertificateRevocation()
{
    {
        Asker::Door& door = Asker::door();
        const QMutexLocker locked(&door.mutex);
        if (door.asker == m_asker.get()) {
            door.asker = nullptr;
            door.last.clear();
            RevokedCertificates::all().take({});
        }
    }
    // (It waits for no answer: at the most for the reading of a list that came, under a second for the largest.)
    m_asker->ending();
    QMetaObject::invokeMethod(
        m_asker.get(),
        [this] {
            m_asker->end();
            m_thread.quit();
        },
        Qt::QueuedConnection);
    m_thread.wait();
}

std::optional<CertificateRevocation::Revoked> CertificateRevocation::at(const QUrl& address) const
{
    const auto there = m_revoked.constFind(placeOf(address));
    return there == m_revoked.cend() ? std::nullopt : std::optional(there.value());
}

std::optional<CertificateRevocation::Revoked> CertificateRevocation::of(const OwnKvm& kvm) const
{
    if (kvm.knownByCertificate || kvm.isInTheClear()) {
        return std::nullopt;
    }
    return at(kvm.kind == "vnc"_L1 ? vnc::lineAddress(kvm.address) : QUrl(kvm.address));
}

} // namespace qkvm::core
