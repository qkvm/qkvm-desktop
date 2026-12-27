// Whether a certificate taken on Windows' word was revoked by its maker (certificate_revocation.h, revocation_list.h):
// what a list says, what is asked of whom and when, that no line waits for it, and that one which is known to be
// revoked is refused, by nothing but its own maker's good list. Makers, certificates and lists are made as this runs,
// in memory (certificates_by_hand.h), and served at this PC's own address.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <QBuffer>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QNetworkProxy>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTest>

#include <qkvm/core/certificate_fetches.h>
#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/device_asker.h>
#include <qkvm/core/device_line.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/server_client.h>
#include <qkvm/core/vnc_device.h>
#include <qkvm/core/wall_feed.h>

#include "certificates_by_hand.h"
#include "revocation_by_hand.h"
#include "revocation_list.h"
#include "slow_way.h"
#include "stand_in.h"

#include <tlhelp32.h>

using namespace qkvm::core;
using namespace qkvm::core::testing;
using namespace Qt::StringLiterals;

namespace {

using Says = RevocationList::Says;

const QUrl here(u"https://kvm.example:8443"_s);

// A line that is let in with these at an address, and whether it may go on.
bool shows(const QUrl& address, const QList<QSslCertificate>& chain)
{
    return letInOnWindowsWord(address, chain);
}

Tls ofItsOwnMaking()
{
    return {QStringLiteral(QKVM_TESTDATA "/tls/second.crt"), QStringLiteral(QKVM_TESTDATA "/tls/second.key")};
}

// What talks to a device or a server over TLS as the program does, on Windows' word or known by its certificate, and
// what it was told of the last thing it asked.
class Talking {
public:
    enum Kind { Questions, Line, Server };
    Talking(int kind, const QUrl& address, const QByteArray& knownBy = {}) : m_kind(kind)
    {
        if (kind == Questions) {
            DeviceAsker::Where where;
            where.address = address;
            where.knownByCertificate = !knownBy.isEmpty();
            where.certificate = knownBy;
            asker = std::make_unique<DeviceAsker>(where, DeviceAsker::Times{5000, 5000, 5000}, "auth_token"_ba);
        } else if (kind == Line) {
            m_where.address = address;
            m_where.asking = "/ws";
            m_where.withoutCookie = true;
            m_where.knownByCertificate = !knownBy.isEmpty();
            m_where.certificate = knownBy;
        } else {
            client = std::make_unique<ServerClient>();
            if (client->setAddress(address.toString()) && !knownBy.isEmpty()) {
                client->setKnownCertificate(knownBy);
            }
        }
    }

    // Something is asked, of which the answer is waited for elsewhere (over, said).
    void asks(const char* what = "/what")
    {
        over = false;
        said.clear();
        if (m_kind == Questions) {
            DeviceAsker::Ask ask;
            ask.path = QLatin1StringView(what);
            ask.largest = 1000;
            ask.quietMs = 20'000;
            asker->send(ask, "kept", [this](const auto& answer) {
                over = true;
                said = answer ? std::string("answered") : answer.error().message;
            });
        } else if (m_kind == Line) {
            line = std::make_unique<DeviceLine>(m_where, DeviceLine::Limits());
            QObject::connect(line.get(), &DeviceLine::letIn, line.get(), [this] {
                over = true;
                said = "answered";
            });
            QObject::connect(line.get(), &DeviceLine::ended, line.get(), [this](DeviceLine::End why) {
                over = true;
                said = why == DeviceLine::End::CertificateRevoked ? std::string(kvm::revokedSentence)
                                                                  : "ended: " + std::to_string(static_cast<int>(why));
            });
            line->open();
        } else {
            client->askHealth([this](const auto& answer) {
                over = true;
                said = answer ? std::string("answered") : answer.error().message;
            });
        }
    }
    std::string hears()
    {
        return turnUntil([this] { return over; }, 25'000) ? said : std::string("nothing in time");
    }
    std::string talks()
    {
        asks();
        return hears();
    }
    std::string refusal() const
    {
        return m_kind == Server ? std::string(ServerClient::revokedSentence) : std::string(kvm::revokedSentence);
    }

    std::unique_ptr<DeviceAsker> asker;
    std::unique_ptr<DeviceLine> line;
    std::unique_ptr<ServerClient> client;
    bool over = false;
    std::string said;

private:
    int m_kind;
    DeviceLine::Where m_where;
};

void everyKind()
{
    QTest::addColumn<int>("kind");
    QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
    QTest::newRow("a device's line") << static_cast<int>(Talking::Line);
    QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
}

// The thread that asks for the lists, by its name; none while Windows has none of it.
std::unique_ptr<void, decltype(&CloseHandle)> theThreadThatAsks()
{
    const std::unique_ptr<void, decltype(&CloseHandle)> all(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0),
                                                            &CloseHandle);
    THREADENTRY32 one{};
    one.dwSize = sizeof(one);
    for (BOOL more = Thread32First(all.get(), &one); more != FALSE; more = Thread32Next(all.get(), &one)) {
        if (one.th32OwnerProcessID != GetCurrentProcessId()) {
            continue;
        }
        std::unique_ptr<void, decltype(&CloseHandle)> thread(
            OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_LIMITED_INFORMATION, FALSE, one.th32ThreadID),
            &CloseHandle);
        PWSTR name = nullptr;
        if (thread == nullptr || FAILED(GetThreadDescription(thread.get(), &name))) {
            continue;
        }
        const bool isIt = QStringView(name) == u"qKVM revocation lists";
        LocalFree(name);
        if (isIt) {
            return thread;
        }
    }
    return {nullptr, &CloseHandle};
}

// Answers as a qKVM server does where it is asked what it is, and as a device anywhere else; at "/held" nothing.
Answered answersAll(const Asked& asked)
{
    if (asked.path == "/healthz") {
        return {200, R"({"status": "ok", "version": "0.5.0", "api": ["v1"], "page": "3f2a9c", "locked": false})"};
    }
    Answered answer(200, "{}");
    answer.never = asked.path == "/held";
    return answer;
}

// The same, and a wall with nothing on it, each answer held for as long as `hold` says so.
std::function<Answered(const Asked&)> answersHeldBy(const std::shared_ptr<std::atomic<bool>>& hold)
{
    return [hold](const Asked& asked) {
        Answered answer =
            asked.path == "/api/v1/wall" ? Answered(200, R"({"interval": 1, "devices": []})") : answersAll(asked);
        answer.held = hold;
        return answer;
    };
}

// What a second stand-in shows another certificate of the same maker's by.
Tls filesOf(const ShownByHand& shown, const QSslCertificate& another)
{
    const Tls its{shown.files.filePath(u"another.crt"_s), shown.files.filePath(u"another.key"_s)};
    QFile chain(its.certificateFile);
    QFile key(its.keyFile);
    if (chain.open(QIODevice::WriteOnly) && key.open(QIODevice::WriteOnly)) {
        chain.write(another.toPem() + shown.maker.certificate().toPem());
        key.write(shown.key.forAServer().toPem());
    }
    return its;
}

// A question that goes with the session, on the lines a device's or a server's questions share, beside any other that
// is out there: what was said of it, once it was.
void asksWithTheSession(Talking& talking, std::optional<std::string>& said)
{
    if (talking.client != nullptr) {
        talking.client->askWall(
            [&said](const auto& wall) { said = wall ? std::string("answered") : wall.error().message; });
        return;
    }
    DeviceAsker::Ask ask;
    ask.path = u"/what"_s;
    ask.largest = 1000;
    ask.quietMs = 20'000;
    talking.asker->send(
        ask, "kept", [&said](const auto& answer) { said = answer ? std::string("answered") : answer.error().message; });
}

} // namespace

class TestCertificateRevocation : public QObject {
    Q_OBJECT

private:
    // One maker and one key for the cases that need no more: a key takes a moment to make.
    std::unique_ptr<MakerByHand> m_maker;
    std::unique_ptr<KeyByHand> m_key;

    QSslCertificate one(int serial, const QString& list) const
    {
        return m_maker->certifies(*m_key, serial, {list, {}});
    }
    QList<QSslCertificate> chainOf(const QSslCertificate& leaf) const { return {leaf, m_maker->certificate()}; }

private slots:
    void initTestCase()
    {
        m_maker = std::make_unique<MakerByHand>(u"qKVM test maker"_s);
        m_key = std::make_unique<KeyByHand>();
        QVERIFY(!m_maker->certificate().isNull());
    }

    // --- What a list says ---------------------------------------------------------------------------------------

    void aListSaysOfACertificate_data()
    {
        QTest::addColumn<QByteArray>("list");
        QTest::addColumn<int>("says");
        const auto row = [](const char* name, const QByteArray& list, Says says) {
            QTest::newRow(name) << list << static_cast<int>(says);
        };
        const QString at = u"http://lists.example/part.crl"_s;
        const QDateTime anHourAgo = QDateTime::currentDateTimeUtc().addSecs(-3600);
        const QDateTime tomorrow = QDateTime::currentDateTimeUtc().addDays(1);
        const QDateTime good = MakerByHand::inAWeek();
        const QDateTime from = MakerByHand::aDayAgo();
        const MakerByHand sameName(u"qKVM test maker"_s);
        const MakerByHand another(u"qKVM test maker, another"_s);
        QByteArray changed = m_maker->listOf({5}, good);
        changed[changed.size() - 1] = static_cast<char>(changed.back() ^ 1);

        row("names it", m_maker->listOf({3, 5}, good), Says::Revoked);
        row("names it among many", m_maker->listOf({5}, good, from, 3000), Says::Revoked);
        row("names it and has run out", m_maker->listOf({5}, anHourAgo), Says::RunOut);
        row("names it and is not good yet", m_maker->listOf({5}, good, tomorrow), Says::RunOut);
        row("names it and does not say until when", m_maker->listOf({5}, {}), Says::RunOut);
        row("names others", m_maker->listOf({3, 6}, good), Says::NotRevoked);
        row("names none", m_maker->listOf({}, good), Says::NotRevoked);
        row("names others and has run out", m_maker->listOf({3}, anHourAgo), Says::RunOut);
        row("names others and is not good yet", m_maker->listOf({3}, good, tomorrow), Says::RunOut);
        // (As the great public makers have them: one part of many, said critically.)
        row("the part it is in", m_maker->listOf({5}, good, from, 0, MakerByHand::partAt(at)), Says::Revoked);
        row("the part it is in, naming others", m_maker->listOf({3}, good, from, 0, MakerByHand::partAt(at)),
            Says::NotRevoked);
        row("another part", m_maker->listOf({3}, good, from, 0, MakerByHand::partAt(at + u"2"_s)), Says::Nothing);
        row("the part of makers", m_maker->listOf({3}, good, from, 0, MakerByHand::partAt(at, true)), Says::Nothing);
        row("what changed alone", m_maker->listOf({3}, good, from, 0, MakerByHand::changesAlone()), Says::Nothing);
        row("something critical nobody knows", m_maker->listOf({3}, good, from, 0, MakerByHand::somethingCritical()),
            Says::Nothing);
        row("where it is kept, said twice", m_maker->listOf({5}, good, from, 0, MakerByHand::partAt(at).repeated(2)),
            Says::Nothing);
        const auto noncritical = [](quint32 count) {
            QByteArray all;
            for (quint32 one = 1; one <= count; ++one) {
                all += der::extension({1, 3, 6, 1, 4, 1, 99999, one}, false, der::number(1));
            }
            return all;
        };
        row("much that need not be known", m_maker->listOf({5}, good, from, 0, noncritical(20)), Says::Revoked);
        row("more than any list has", m_maker->listOf({5}, good, from, 0, noncritical(40)), Says::Nothing);
        // (Naming it, none of these refuses it either.)
        row("another part, naming it", m_maker->listOf({5}, good, from, 0, MakerByHand::partAt(at + u"2"_s)),
            Says::Nothing);
        row("the part of makers, naming it", m_maker->listOf({5}, good, from, 0, MakerByHand::partAt(at, true)),
            Says::Nothing);
        row("what changed alone, naming it", m_maker->listOf({5}, good, from, 0, MakerByHand::changesAlone()),
            Says::Nothing);
        row("something critical nobody knows, naming it",
            m_maker->listOf({5}, good, from, 0, MakerByHand::somethingCritical()), Says::Nothing);
        row("names it with something critical nobody knows",
            m_maker->listOf({5}, good, from, 0, {}, MakerByHand::somethingCritical()), Says::Nothing);
        row("signed by another of its maker's name", sameName.listOf({5}, good), Says::Nothing);
        row("another maker's", another.listOf({5}, good), Says::Nothing);
        row("changed on the way", changed, Says::Nothing);
        row("cut short", m_maker->listOf({5}, good).chopped(40), Says::Nothing);
        row("no list", "<html>Sign in to this network</html>", Says::Nothing);
        row("empty", {}, Says::Nothing);
    }
    void aListSaysOfACertificate()
    {
        QFETCH(const QByteArray, list);
        QFETCH(const int, says);
        const QSslCertificate certificate = one(5, u"http://lists.example/part.crl"_s);
        const RevocationList::Said said = RevocationList(list).of(certificate.toDer(), m_maker->certificate().toDer());
        QCOMPARE(static_cast<int>(said.says), says);
        QCOMPARE(said.since.isValid(), said.says == Says::Revoked);
        QCOMPARE(said.from.isValid(), said.says == Says::Revoked || said.says == Says::NotRevoked);
        if (said.says == Says::Revoked) {
            QVERIFY(qAbs(said.since.secsTo(MakerByHand::aDayAgo())) < 600);
        }
    }

    void aMakerThatMaySignNoListsSaysNothing()
    {
        // (Its certificate says what its key is for: other certificates alone.)
        const MakerByHand noMaker(u"qKVM test maker that signs no lists"_s, nullptr, 1, {}, false);
        const QSslCertificate certificate = noMaker.certifies(*m_key, 5, {});
        const RevocationList list(noMaker.listOf({5}, MakerByHand::inAWeek()));
        QCOMPARE(list.of(certificate.toDer(), noMaker.certificate().toDer()).says, Says::Nothing);
    }

    void onlyListsKeptOverPlainHttpAreAskedFor_data()
    {
        QTest::addColumn<QString>("at");
        QTest::addColumn<bool>("asked");
        QTest::newRow("http") << u"http://lists.example/a.crl"_s << true;
        QTest::newRow("https") << u"https://lists.example/a.crl"_s << false;
        QTest::newRow("ldap") << u"ldap://lists.example/cn=a?certificateRevocationList"_s << false;
        QTest::newRow("file") << u"file://lists.example/a.crl"_s << false;
        QTest::newRow("somebody's name in it") << u"http://user:word@lists.example/a.crl"_s << false;
        QTest::newRow("no host") << u"http:///a.crl"_s << false;
        QTest::newRow("too long") << u"http://lists.example/"_s + QString(2048, u'a') << false;
        QTest::newRow("none") << QString() << false;
    }
    void onlyListsKeptOverPlainHttpAreAskedFor()
    {
        QFETCH(const QString, at);
        QFETCH(const bool, asked);
        QCOMPARE(revocationListsOf(one(5, at).toDer()), asked ? QList<QUrl>{QUrl(at)} : QList<QUrl>{});
    }

    // --- Who is asked, and what is known then -------------------------------------------------------------------

    void aRevokedCertificateIsToldWhereItWasShown()
    {
        ListPlace lists;
        lists.keep("/a.crl", m_maker->listOf({5}, MakerByHand::inAWeek()));
        CertificateRevocation revocation(askedAtOnce());
        const QSignalSpy changed(&revocation, &CertificateRevocation::changed);

        shows(here, chainOf(one(5, lists.at("/a.crl"))));
        QVERIFY(!revocation.at(here));
        QTRY_VERIFY(revocation.at(here).has_value());
        QVERIFY(
            qAbs(revocation.at(here).value_or(CertificateRevocation::Revoked{}).since.secsTo(MakerByHand::aDayAgo())) <
            600);
        QVERIFY(revocation.at(here).value_or(CertificateRevocation::Revoked{}).itsOwn);
        QCOMPARE(changed.size(), 1);
        // The place is the host and the port, however the address is written; and no other place's.
        QVERIFY(revocation.at(QUrl(u"https://KVM.example:8443/"_s)).has_value());
        QVERIFY(!revocation.at(QUrl(u"https://kvm.example"_s)));

        // Asked once, for the list and nothing else, with nobody's name and nothing to remember.
        QCOMPARE(lists.asked(), 1);
        const Asked& asked = lists.stand.asked.first();
        QCOMPARE(asked.method, "GET");
        QCOMPARE(asked.path, "/a.crl");
        QVERIFY(!asked.headers.contains("authorization") && !asked.headers.contains("cookie") &&
                !asked.headers.contains("referer"));
        QVERIFY2(!asked.headers.value("user-agent").toLower().contains("qkvm"), asked.headers.value("user-agent"));

        // Of a KVM of the wall: one that is let in on Windows' word alone.
        OwnKvm kvm;
        kvm.address = here.toString();
        QVERIFY(revocation.of(kvm).has_value());
        kvm.knownByCertificate = true;
        QVERIFY(!revocation.of(kvm));
        kvm.knownByCertificate = false;
        kvm.address = u"http://kvm.example:8443"_s;
        QVERIFY(!revocation.of(kvm));
        kvm.kind = u"vnc"_s;
        kvm.address = u"vncs://kvm.example:8443"_s;
        QVERIFY(revocation.of(kvm).has_value());
        kvm.address = u"vnc://kvm.example:8443"_s;
        QVERIFY(!revocation.of(kvm));
    }

    void ofOneThatIsNotNothingIsSaid()
    {
        ListPlace lists;
        lists.keep("/a.crl", m_maker->listOf({3}, MakerByHand::inAWeek()));
        CertificateRevocation revocation(askedAtOnce());
        const QSignalSpy changed(&revocation, &CertificateRevocation::changed);
        shows(here, chainOf(one(5, lists.at("/a.crl"))));
        QTRY_COMPARE(lists.asked(), 1);
        QTest::qWait(300);
        QVERIFY(!revocation.at(here));
        QCOMPARE(changed.size(), 0);
        QCOMPARE(lists.asked(), 1);
    }

    void aCertificateThatNamesNoListIsAskedOfNobody()
    {
        ListPlace lists;
        CertificateRevocation revocation(askedAtOnce());
        // (An address that answers about one certificate is told which: it is not asked.)
        shows(here, chainOf(m_maker->certifies(*m_key, 5, {{}, lists.at("/ocsp")})));
        shows(QUrl(u"https://other.example"_s), chainOf(one(6, {})));
        // (One that nobody signed but itself has no maker to ask.)
        shows(QUrl(u"https://third.example"_s), {one(7, lists.at("/a.crl"))});
        QTest::qWait(400);
        QCOMPARE(lists.asked(), 0);
        QVERIFY(!revocation.at(here));
    }

    void oneFetchAnswersForAllThatNameTheList()
    {
        ListPlace lists;
        lists.keep("/a.crl", m_maker->listOf({12}, MakerByHand::inAWeek()));
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.firstAfterMs = 300;
        CertificateRevocation revocation(pace);
        const auto address = [](int serial) { return QUrl(u"https://kvm%1.example"_s.arg(serial)); };
        QList<QList<QSslCertificate>> chains;
        for (int serial = 10; serial < 30; ++serial) {
            chains.append(chainOf(one(serial, lists.at("/a.crl"))));
        }
        for (int serial = 10; serial < 30; ++serial) {
            shows(address(serial), chains.at(serial - 10));
        }
        QTRY_VERIFY(revocation.at(address(12)).has_value());
        QTest::qWait(500);
        QCOMPARE(lists.asked(), 1);
        QVERIFY(!revocation.at(address(11)) && !revocation.at(address(29)));
        // The same shown again, on every line of the day: nothing is asked again.
        for (int again = 0; again < 5; ++again) {
            shows(address(12), chains.at(2));
        }
        QTest::qWait(500);
        QCOMPARE(lists.asked(), 1);
    }

    // Whatever comes in the place of a list says nothing: nothing is shown, nobody else is asked, and nothing is asked
    // for again before its time. (No internet, a hotel's sign-in page, a proxy that wants a sign-on.)
    void whatIsNoListSaysNothing_data()
    {
        QTest::addColumn<int>("which");
        QTest::newRow("not there") << 0;
        QTest::newRow("wants a sign-on") << 1;
        QTest::newRow("says it is elsewhere") << 2;
        QTest::newRow("never answers") << 3;
        QTest::newRow("comes a byte at a time") << 4;
        QTest::newRow("says it is too large") << 5;
        QTest::newRow("is too large and does not say") << 6;
        QTest::newRow("a page") << 7;
        QTest::newRow("packed") << 8;
        QTest::newRow("another maker's") << 9;
        QTest::newRow("cut off") << 10;
        QTest::newRow("says it is too large, and is slow to come") << 11;
        QTest::newRow("says it is a part") << 12;
    }
    void whatIsNoListSaysNothing()
    {
        QFETCH(const int, which);
        ListPlace lists;
        CertificateRevocation::Pace pace = askedAtOnce();
        const QByteArray list = m_maker->listOf({5}, MakerByHand::inAWeek());
        const QByteArray large = m_maker->listOf({5}, MakerByHand::inAWeek(), MakerByHand::aDayAgo(), 4000);
        lists.keep("/elsewhere.crl", list);
        Answered answer(200, list, "application/pkix-crl");
        switch (which) {
        case 0:
            answer = Answered(404, list);
            break;
        case 1:
            answer = Answered(401, list, "text/html", {"WWW-Authenticate: Negotiate", "WWW-Authenticate: NTLM"});
            break;
        case 2:
            // (With the list itself as what it says beside that: an answer that is none is not read.)
            answer =
                Answered(302, list, "application/pkix-crl", {"Location: " + lists.at("/elsewhere.crl").toLatin1()});
            break;
        case 3:
            // (Given up by its silence, long before the whole would have to be there.)
            answer.never = true;
            pace.silentMs = 3000;
            break;
        case 4:
            answer.byteEveryMs = 100;
            pace.wholeMs = 3000;
            break;
        case 5:
            QVERIFY(large.size() > askedAtOnce().largest);
            answer = Answered(200, large, "application/pkix-crl");
            break;
        case 6:
            answer = Answered(200, large, "application/pkix-crl");
            answer.streams = true;
            break;
        case 7:
            answer = Answered(200, "<html>Sign in to this network</html>", "text/html");
            break;
        case 8:
            answer = Answered(200, list, "application/pkix-crl", {"Content-Encoding: x-other"});
            break;
        case 9:
            answer = Answered(200, MakerByHand(u"qKVM test maker"_s).listOf({5}, MakerByHand::inAWeek()));
            break;
        case 11:
            // (Given up by what it says of itself: nobody waits for what does not come.)
            answer.moreToCome = static_cast<int>(pace.largest);
            break;
        case 12:
            answer = Answered(206, list, "application/pkix-crl", {"Content-Range: bytes 0-99/100"});
            break;
        default:
            answer.shortBy = 20;
            break;
        }
        lists.answers.insert("/a.crl", answer);
        lists.keep("/next.crl", m_maker->listOf({6}, MakerByHand::inAWeek()));
        CertificateRevocation revocation(pace);
        const QSignalSpy changed(&revocation, &CertificateRevocation::changed);
        shows(here, chainOf(one(5, lists.at("/a.crl"))));
        QTRY_COMPARE(lists.asked(), 1);
        if (which == 6) {
            lists.stand.endStream(); // (whole, had anybody taken all of it)
        }
        // One after it: that it is learnt says that the first is over.
        const QUrl next(u"https://next.example"_s);
        shows(next, chainOf(one(6, lists.at("/next.crl"))));
        QTRY_VERIFY_WITH_TIMEOUT(revocation.at(next).has_value(), 20'000);
        QVERIFY(!revocation.at(here));
        QCOMPARE(changed.size(), 1);
        QCOMPARE(lists.asked(), 2);
        QCOMPARE(lists.stand.asked.last().path, "/next.crl");
    }

    // Straight to where the list is, whatever proxy the program or Windows names: none hears what is asked for. (An
    // address Qt would go to through it: to this PC's own it never does.)
    void noProxyIsAsked()
    {
        const NobodyThere nobody;
        ListPlace lists;
        lists.keep("/next.crl", m_maker->listOf({6}, MakerByHand::inAWeek()));
        const ListPlace proxy;
        const QNetworkProxy before = QNetworkProxy::applicationProxy();
        const auto putBack = qScopeGuard([&before] { QNetworkProxy::setApplicationProxy(before); });
        QNetworkProxy::setApplicationProxy(
            QNetworkProxy(QNetworkProxy::HttpProxy, u"127.0.0.1"_s, proxy.stand.serverPort()));
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.silentMs = 3000; // (Windows goes on trying there for some twenty seconds)
        CertificateRevocation revocation(pace);
        shows(here, chainOf(one(5, u"http://0.0.0.0:%1/a.crl"_s.arg(nobody.port()))));
        const QUrl next(u"https://next.example"_s);
        QTest::qWait(100); // (the one before it is asked for first)
        shows(next, chainOf(one(6, lists.at("/next.crl"))));
        QTRY_VERIFY_WITH_TIMEOUT(revocation.at(next).has_value(), 20'000);
        QCOMPARE(proxy.asked(), 0);
    }

    void nobodyThereSaysNothing()
    {
        const NobodyThere nobody;
        ListPlace lists;
        lists.keep("/next.crl", m_maker->listOf({6}, MakerByHand::inAWeek()));
        CertificateRevocation revocation(askedAtOnce());
        shows(here, chainOf(one(5, nobody.address() + u"/a.crl"_s)));
        const QUrl next(u"https://next.example"_s);
        shows(next, chainOf(one(6, lists.at("/next.crl"))));
        QTRY_VERIFY_WITH_TIMEOUT(revocation.at(next).has_value(), 10'000);
        QVERIFY(!revocation.at(here));
    }

    void askedAgainLaterAndLaterUntilItIsLearnt()
    {
        ListPlace lists;
        QList<qint64> askedAt;
        QElapsedTimer clock;
        clock.start();
        lists.stand.beforeAnswer = [&] { askedAt.append(clock.elapsed()); };
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.notLearntAgainMs = 100;
        pace.againMs = 350;
        CertificateRevocation revocation(pace);
        shows(here, chainOf(one(5, lists.at("/a.crl"))));
        QTRY_VERIFY_WITH_TIMEOUT(askedAt.size() >= 5, 15'000);
        // (At the least so long after the one before: a busy PC only takes longer. The clock here counts in whole
        // milliseconds.)
        QVERIFY2(askedAt.at(1) - askedAt.at(0) >= 99, qPrintable(QString::number(askedAt.at(1) - askedAt.at(0))));
        QVERIFY2(askedAt.at(2) - askedAt.at(1) >= 199, qPrintable(QString::number(askedAt.at(2) - askedAt.at(1))));
        QVERIFY2(askedAt.at(3) - askedAt.at(2) >= 349, qPrintable(QString::number(askedAt.at(3) - askedAt.at(2))));
        QVERIFY2(askedAt.at(4) - askedAt.at(3) >= 349, qPrintable(QString::number(askedAt.at(4) - askedAt.at(3))));
        QVERIFY(!revocation.at(here));
        // The list is there now.
        lists.keep("/a.crl", m_maker->listOf({5}, MakerByHand::inAWeek()));
        QTRY_VERIFY(revocation.at(here).has_value());
    }

    void revokedStandsUntilAGoodListSaysOtherwise()
    {
        ListPlace lists;
        const QByteArray names = m_maker->listOf({5}, MakerByHand::inAWeek());
        lists.keep("/a.crl", names);
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.notLearntAgainMs = 60;
        pace.againMs = 60;
        CertificateRevocation revocation(pace);
        const QSignalSpy changed(&revocation, &CertificateRevocation::changed);
        const QList<QSslCertificate> revoked = chainOf(one(5, lists.at("/a.crl")));
        QVERIFY(shows(here, revoked));
        QTRY_VERIFY(revocation.at(here).has_value());
        const auto askedTwiceMore = [&lists] {
            const qsizetype before = lists.asked();
            return QTest::qWaitFor([&lists, before] { return lists.asked() >= before + 3; });
        };
        // No list any more; one that has run out and does not name it; another maker's.
        lists.answers.remove("/a.crl");
        QVERIFY(askedTwiceMore());
        lists.keep("/a.crl", m_maker->listOf({}, QDateTime::currentDateTimeUtc().addSecs(-60)));
        QVERIFY(askedTwiceMore());
        lists.keep("/a.crl", MakerByHand(u"qKVM test maker"_s).listOf({}, MakerByHand::inAWeek()));
        QVERIFY(askedTwiceMore());
        QVERIFY(revocation.at(here).has_value());
        QCOMPARE(changed.size(), 1);
        // One that is good and does not name it, and is older than the one that did.
        lists.keep("/a.crl", m_maker->listOf({}, MakerByHand::inAWeek(), MakerByHand::aDayAgo().addSecs(-600)));
        QVERIFY(askedTwiceMore());
        QVERIFY(revocation.at(here).has_value());
        QVERIFY(!shows(here, revoked));
        QCOMPARE(changed.size(), 1);
        // One of its maker's that is good and newer, and does not name it (a hold that was taken back).
        lists.keep("/a.crl", m_maker->listOf({}, MakerByHand::inAWeek(), MakerByHand::aDayAgo().addSecs(600)));
        QTRY_VERIFY(!revocation.at(here));
        QCOMPARE(changed.size(), 2);
        QVERIFY(shows(here, revoked));
        // And one that names it, from before that: whoever kept it shuts nobody out by it.
        lists.keep("/a.crl", names);
        QVERIFY(askedTwiceMore());
        QVERIFY(!revocation.at(here));
        QVERIFY(shows(here, revoked));
    }

    void anotherCertificateAtTheAddressIsAnother()
    {
        ListPlace lists;
        lists.keep("/a.crl", m_maker->listOf({5}, MakerByHand::inAWeek()));
        CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> revoked = chainOf(one(5, lists.at("/a.crl")));
        QVERIFY(shows(here, revoked));
        QTRY_VERIFY(revocation.at(here).has_value());
        QVERIFY(shows(here, chainOf(one(6, lists.at("/a.crl")))));
        QTRY_VERIFY(!revocation.at(here));
        QTRY_COMPARE(lists.asked(), 2);
        QTest::qWait(200);
        // Two shown there in turn: what is known of the first holds, there as at any other address, and nothing is
        // asked anew for it.
        QVERIFY(!shows(here, revoked));
        QVERIFY(!shows(QUrl(u"https://other.example"_s), revoked));
        QTRY_VERIFY(revocation.at(here).has_value());
        QTest::qWait(200);
        QCOMPARE(lists.asked(), 2);
    }

    // Whoever has the key of one that was revoked may show it again at any time: it is kept, though no address shows it
    // any more, and asked of for as long as the program runs.
    void oneThatWasRevokedIsNotForgottenWhileTheProgramRuns()
    {
        ListPlace lists;
        lists.keep("/a.crl", m_maker->listOf({5}, MakerByHand::inAWeek()));
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.againMs = 100;
        const CertificateRevocation revocation(pace);
        const QList<QSslCertificate> revoked = chainOf(one(5, lists.at("/a.crl")));
        QVERIFY(shows(here, revoked));
        QTRY_VERIFY(revocation.at(here).has_value());
        QVERIFY(shows(here, chainOf(one(6, lists.at("/a.crl")))));
        const qsizetype before = lists.asked();
        QTRY_VERIFY(lists.asked() >= before + 5);
        QVERIFY(!shows(here, revoked));
    }

    void aRevokedMakerAboveItIsToldToo()
    {
        ListPlace lists;
        const MakerByHand between(u"qKVM test maker between"_s, m_maker.get(), 9, {lists.at("/root.crl"), {}});
        lists.keep("/root.crl", m_maker->listOf({9}, MakerByHand::inAWeek()));
        lists.keep("/a.crl", between.listOf({}, MakerByHand::inAWeek()));
        CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {between.certifies(*m_key, 5, {lists.at("/a.crl"), {}}),
                                              between.certificate(), m_maker->certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(revocation.at(here).has_value());
        QVERIFY(!revocation.at(here).value_or(CertificateRevocation::Revoked{}).itsOwn);
        QTRY_COMPARE(lists.asked(), 2);
        // Said, and let in all the same: its own maker did not revoke it.
        QVERIFY(shows(here, chain));
        // Revoked itself as well, it is refused.
        const QUrl next(u"https://next.example"_s);
        lists.keep("/b.crl", between.listOf({6}, MakerByHand::inAWeek()));
        const QList<QSslCertificate> both = {between.certifies(*m_key, 6, {lists.at("/b.crl"), {}}),
                                             between.certificate(), m_maker->certificate()};
        QVERIFY(shows(next, both));
        QTRY_VERIFY(revocation.at(next).value_or(CertificateRevocation::Revoked{}).itsOwn);
        QVERIFY(!shows(next, both));
    }

    void withNobodyToAskNothingIsAsked()
    {
        ListPlace lists;
        const QList<QSslCertificate> chain = chainOf(one(5, lists.at("/a.crl")));
        QVERIFY(shows(here, chain));
        {
            const CertificateRevocation revocation(askedAtOnce());
        }
        QVERIFY(shows(here, chain));
        QTest::qWait(200);
        QCOMPARE(lists.asked(), 0);
    }

    // Nothing is kept over the program's end: the next start knows of none until it has asked.
    void withItsEndNothingIsRefused()
    {
        ListPlace lists;
        lists.keep("/a.crl", m_maker->listOf({5}, MakerByHand::inAWeek()));
        const QList<QSslCertificate> revoked = chainOf(one(5, lists.at("/a.crl")));
        for (int start = 1; start <= 2; ++start) {
            const CertificateRevocation revocation(askedAtOnce());
            QVERIFY(shows(here, revoked));
            QTRY_VERIFY(!shows(here, revoked));
            QCOMPARE(lists.asked(), start);
        }
        QVERIFY(shows(here, revoked));
    }

    // The program's end does not wait for a list that does not come.
    void itsEndWaitsForNoList()
    {
        ListPlace lists;
        Answered never;
        never.never = true;
        lists.answers.insert("/a.crl", never);
        auto revocation = std::make_unique<CertificateRevocation>(askedAtOnce());
        shows(here, chainOf(one(5, lists.at("/a.crl"))));
        QTRY_COMPARE(lists.asked(), 1);
        QElapsedTimer clock;
        clock.start();
        revocation.reset();
        QVERIFY2(clock.elapsed() < 4000, qPrintable(u"%1 ms"_s.arg(clock.elapsed())));
    }

    // The name of a list's place is looked up by a thread of its own that nobody waits for: not the next list, nor the
    // one who has this. It is given up after its time, asked anew later, and its list is fetched once it is found.
    void aNameThatIsLongInBeingFoundHoldsNothing()
    {
        ListPlace lists;
        lists.keep("/a.crl", m_maker->listOf({5}, MakerByHand::inAWeek()));
        lists.keep("/next.crl", m_maker->listOf({6}, MakerByHand::inAWeek()));
        QUrl byName(lists.at("/a.crl"));
        byName.setHost(u"localhost"_s);
        struct Name {
            std::atomic<int> asked{0};
            QSemaphore answer;
        };
        const auto name = std::make_shared<Name>(); // (the thread that asks may outlast this case)
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.silentMs = 3000;
        pace.notLearntAgainMs = 300;
        pace.placeIsThere = [name](const QString& one) {
            ++name->asked;
            return name->answer.tryAcquire(1, 30'000) && one == "localhost"_L1;
        };
        auto revocation = std::make_unique<CertificateRevocation>(pace);
        const QUrl next(u"https://next.example"_s);
        shows(here, chainOf(one(5, byName.toString())));
        QTRY_COMPARE(name->asked.load(), 1);
        shows(next, chainOf(one(6, lists.at("/next.crl"))));
        QTRY_VERIFY(revocation->at(next).has_value());
        QVERIFY(!revocation->at(here));
        QCOMPARE(lists.asked(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(name->asked.load() > 1, 20'000);
        name->answer.release(100); // (the one that was given up answers as well, and is not heard)
        QTRY_VERIFY(revocation->at(here).has_value());
        QCOMPARE(lists.asked(), 2);
        // The end, while another is being looked up.
        name->answer.tryAcquire(name->answer.available());
        const int before = name->asked.load();
        byName.setPath(u"/other.crl"_s);
        shows(here, chainOf(one(8, byName.toString())));
        QTRY_COMPARE(name->asked.load(), before + 1);
        QElapsedTimer clock;
        clock.start();
        revocation.reset();
        QVERIFY2(clock.elapsed() < 2000, qPrintable(u"%1 ms"_s.arg(clock.elapsed())));
        name->answer.release(100);
    }

    // --- The lines ----------------------------------------------------------------------------------------------

    void everyKindOfLineOnWindowsWordTells_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("knownByCertificate");
        QTest::newRow("a device's questions") << 0 << false;
        QTest::newRow("a device's line") << 1 << false;
        QTest::newRow("a qKVM server's") << 2 << false;
        QTest::newRow("a device's questions, known by its certificate") << 0 << true;
        QTest::newRow("a device's line, known by its certificate") << 1 << true;
        QTest::newRow("a qKVM server's, known by its certificate") << 2 << true;
    }
    // Each goes on while its list does not come, and what the list says is known once it does. One known by its
    // certificate tells nothing: nobody is asked about it.
    void everyKindOfLineOnWindowsWordTells()
    {
        QFETCH(const int, kind);
        QFETCH(const bool, knownByCertificate);
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}}, answersAll);
        Answered held(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        held.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", held);
        const CertificateRevocation revocation(askedAtOnce());
        const QUrl address(shown.stand->address());
        const auto talks = [&] {
            return Talking(kind, address, knownByCertificate ? shown.sha256() : QByteArray()).talks();
        };
        QCOMPARE(talks(), std::string("answered"));
        if (knownByCertificate) {
            QTest::qWait(400);
            QCOMPARE(lists.asked(), 0);
            return;
        }
        // The list is asked for, and does not come: another line is let in as the first was.
        QTRY_COMPARE(lists.asked(), 1);
        QCOMPARE(talks(), std::string("answered"));
        QVERIFY(!revocation.at(address));
        held.held->store(false);
        QTRY_VERIFY(revocation.at(address).has_value());
        QCOMPARE(lists.asked(), 1);
    }

    // A network without the internet, whose gateway takes everything and answers nothing: a first line, and five more
    // at once while the list is being asked for, take as long as where nobody asks for lists. What a line does wait for
    // there is Windows' list of roots, a second at most and all of them the same one (rootListWithinMs).
    void noLineWaitsForAList_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("way");
        const std::array kinds = {"questions", "a line", "a server"};
        const std::array ways = {"nobody asks", "the place does not answer", "the name is not found"};
        for (int kind = 0; kind < 3; ++kind) {
            for (int way = 0; way < 3; ++way) {
                QTest::addRow("%s, %s", kinds.at(static_cast<std::size_t>(kind)),
                              ways.at(static_cast<std::size_t>(way)))
                    << kind << way;
            }
        }
    }
    void noLineWaitsForAList()
    {
        QFETCH(const int, kind);
        QFETCH(const int, way);
        ListPlace lists;
        Answered never;
        never.never = true;
        lists.answers.insert("/a.crl", never);
        const ShownByHand shown({way == 2 ? u"http://lists.invalid/a.crl"_s : lists.at("/a.crl"), {}}, answersAll);
        std::optional<CertificateRevocation> revocation;
        if (way != 0) {
            revocation.emplace(askedAtOnce());
        }
        const QUrl address(shown.stand->address());
        QElapsedTimer clock;
        clock.start();
        QCOMPARE(Talking(kind, address).talks(), std::string("answered"));
        const qint64 first = clock.elapsed();
        if (way == 1) {
            QTRY_COMPARE(lists.asked(), 1);
        } else {
            QTest::qWait(300);
        }
        std::vector<std::unique_ptr<Talking>> five;
        clock.start();
        for (int line = 0; line < 5; ++line) {
            five.push_back(std::make_unique<Talking>(kind, address));
            five.back()->asks();
        }
        for (const std::unique_ptr<Talking>& line : five) {
            QCOMPARE(line->hears(), std::string("answered"));
        }
        const qint64 together = clock.elapsed();
        // (The list never comes, and is given up after half a minute: whoever waited for it takes far longer than a PC
        // that stands still for a moment.)
        constexpr qint64 atMost = rootListWithinMs + 4000;
        const QString took = u"the first line %1 ms, five at once %2 ms"_s.arg(first).arg(together);
        qInfo("%s", qPrintable(took));
        QVERIFY2(first < atMost && together < atMost, qPrintable(took));
        QCOMPARE(lists.asked(), way == 1 ? 1 : 0);
    }

    // As it is learnt, what is up is ended, and nothing goes after that: on a line that was kept, or on any other. Each
    // says what was found, and what can be done.
    void aRevokedCertificateIsRefused_data() { everyKind(); }
    void aRevokedCertificateIsRefused()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        bool silent = false;
        const ShownByHand shown({lists.at("/a.crl"), {}}, [&silent](const Asked& asked) {
            Answered answer = answersAll(asked);
            answer.never = silent;
            return answer;
        });
        Answered held(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        held.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", held);
        const CertificateRevocation revocation(askedAtOnce());
        const QUrl address(shown.stand->address());

        // One whose line is kept, with nothing on it; and one that has something out (a line: that is up).
        Talking idle(kind, address);
        QCOMPARE(idle.talks(), std::string("answered"));
        Talking busy(kind, address);
        QCOMPARE(busy.talks(), std::string("answered"));
        QTRY_COMPARE(lists.asked(), 1);
        busy.over = false;
        if (kind != Talking::Line) {
            silent = true;
            const qsizetype before = shown.stand->asked.size();
            busy.asks();
            QTRY_COMPARE(shown.stand->asked.size(), before + 1);
        }
        QTest::qWait(100);
        QVERIFY(!busy.over);
        held.held->store(false);
        QTRY_VERIFY(busy.over);
        QCOMPARE(busy.said, busy.refusal());
        QVERIFY(revocation.at(address).value_or(CertificateRevocation::Revoked{}).itsOwn);

        silent = false;
        const qsizetype heard = shown.stand->asked.size();
        QCOMPARE(idle.talks(), idle.refusal());
        QCOMPARE(busy.talks(), busy.refusal());
        QCOMPARE(Talking(kind, address).talks(), idle.refusal());
        QCOMPARE(shown.stand->asked.size(), heard);
        QCOMPARE(lists.asked(), 1);
    }

    // At an IPv6 address too, where Qt is given nobody's name to object to, and the program looks itself whether a
    // certificate is made out to that address (kvm::nobodysName).
    void aRevokedCertificateIsRefusedAtAnIPv6AddressToo_data() { everyKind(); }
    void aRevokedCertificateIsRefusedAtAnIPv6AddressToo()
    {
        QFETCH(const int, kind);
        SlowWay way{QHostAddress(QHostAddress::LocalHostIPv6)};
        if (!way.isThere()) {
            QSKIP("this PC has no IPv6 address of its own (::1): nothing was tried at one here");
        }
        ListPlace lists;
        ShownByHand shown({lists.at("/a.crl"), {}}, answersAll);
        const MadeOutTo whom{{}, MadeOutTo::address(QByteArray(15, '\0') + '\1')};
        const QSslCertificate its = shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}}, whom);
        shown.showsInstead(its);
        QVERIFY(shown.stand->isListening());
        way.to = shown.stand->serverPort();
        Answered names(200, shown.maker.listOf({8}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        const CertificateRevocation revocation(askedAtOnce());
        const QUrl address(way.address());
        Talking talking(kind, address);
        QCOMPARE(talking.talks(), std::string("answered"));
        QTRY_COMPARE(lists.asked(), 1);
        names.held->store(false);
        QTRY_VERIFY(RevokedCertificates::all().has(its.digest(QCryptographicHash::Sha256)));
        QVERIFY(RevokedCertificates::all().mayBeShownAt(address));
        const qsizetype heard = shown.stand->asked.size();
        QCOMPARE(talking.talks(), talking.refusal());
        QCOMPARE(Talking(kind, address).talks(), talking.refusal());
        QCOMPARE(shown.stand->asked.size(), heard);
    }

    // What is known by its own certificate is held to that one, revoked or not (SECURITY.md): a revocation that was
    // learnt where Windows' word let the same certificate in refuses it nowhere else, and ends none of its lines; nor
    // does it name anybody to ask.
    void whatIsKnownByItsCertificateIsNeverRefused_data() { everyKind(); }
    void whatIsKnownByItsCertificateIsNeverRefused()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}}, answersAll);
        lists.keep("/a.crl", shown.maker.listOf({7}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QUrl address(shown.stand->address());
        Talking before(kind, address, shown.sha256());
        QCOMPARE(before.talks(), std::string("answered"));
        const QList<QSslCertificate> chain = {shown.certificate, shown.maker.certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));
        before.over = false;
        QTest::qWait(200);
        QVERIFY2(!before.over, before.said.c_str());
        QCOMPARE(before.talks(), std::string("answered"));
        QCOMPARE(Talking(kind, address, shown.sha256()).talks(), std::string("answered"));
        QVERIFY(!revocation.at(address));
        QCOMPARE(lists.asked(), 1);
        // (On Windows' word it is refused there, as anywhere.)
        Talking onWindowsWord(kind, address);
        QCOMPARE(onWindowsWord.talks(), onWindowsWord.refusal());
    }

    // It ends by itself: with another certificate at the same place, a new one of its maker's or one the device made
    // itself and is known here by (the two ways on that are said); and with a newer list that no longer names it.
    void aRefusalEndsByItself_data() { everyKind(); }
    void aRefusalEndsByItself()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        ShownByHand shown({lists.at("/a.crl"), {}}, answersAll);
        Answered names(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.againMs = 200;
        const CertificateRevocation revocation(pace);
        const QUrl address(shown.stand->address());
        Talking talking(kind, address);
        QCOMPARE(talking.talks(), std::string("answered"));
        names.held->store(false);
        QTRY_VERIFY(revocation.at(address).has_value());
        QCOMPARE(talking.talks(), talking.refusal());

        shown.showsInstead(shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}}));
        QVERIFY(shown.stand->isListening());
        QCOMPARE(talking.talks(), std::string("answered"));
        QTRY_VERIFY(!revocation.at(address));

        // One of its own making: on Windows' word it is not let in, and known by it, it is.
        shown.showsInstead(ofItsOwnMaking());
        QVERIFY(shown.stand->isListening());
        const std::string untrusted = talking.talks();
        QVERIFY2(untrusted != "answered" && untrusted != talking.refusal(), untrusted.c_str());
        QVERIFY(shown.stand->asked.isEmpty());
        const QByteArray its =
            StandIn::certificateIn(ofItsOwnMaking().certificateFile).digest(QCryptographicHash::Sha256);
        QCOMPARE(Talking(kind, address, its).talks(), std::string("answered"));

        // The first again: refused at once, by what is known of it still; until its maker takes that back.
        shown.showsInstead(shown.certificate);
        QVERIFY(shown.stand->isListening());
        QCOMPARE(talking.talks(), talking.refusal());
        QVERIFY(shown.stand->asked.isEmpty());
        QTRY_VERIFY(revocation.at(address).has_value());
        lists.keep("/a.crl", shown.maker.listOf({}, MakerByHand::inAWeek(), MakerByHand::aDayAgo().addSecs(600)));
        QTRY_VERIFY(!revocation.at(address));
        QCOMPARE(talking.talks(), std::string("answered"));
    }

    // Nothing but the good list of its own maker, naming it, shuts anybody out: no other maker's list, none that was
    // changed or cut short on the way, none that has run out, and no silence.
    void nothingElseShutsAnybodyOut_data()
    {
        QTest::addColumn<int>("which");
        const char* const names[] = {
            "another maker's", "of another of its maker's name", "changed on the way", "cut short", "run out",
            "not good yet",    "does not say until when",        "names others",       "a page",    "not there",
            "never answers"};
        for (int which = 0; which < static_cast<int>(std::size(names)); ++which) {
            QTest::newRow(names[which]) << which;
        }
    }
    void nothingElseShutsAnybodyOut()
    {
        QFETCH(const int, which);
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}}, answersAll);
        const QDateTime now = QDateTime::currentDateTimeUtc();
        const QDateTime good = MakerByHand::inAWeek();
        QByteArray list = shown.maker.listOf({7}, good);
        Answered answer(200, {}, "application/pkix-crl");
        switch (which) {
        case 0:
            list = MakerByHand(u"qKVM test maker, another"_s).listOf({7}, good);
            break;
        case 1:
            list = MakerByHand(u"qKVM test maker of a line"_s).listOf({7}, good);
            break;
        case 2:
            list[list.size() - 1] = static_cast<char>(list.back() ^ 1);
            break;
        case 3:
            list.chop(40);
            break;
        case 4:
            list = shown.maker.listOf({7}, now.addSecs(-3600));
            break;
        case 5:
            list = shown.maker.listOf({7}, good, now.addDays(1));
            break;
        case 6:
            list = shown.maker.listOf({7}, {});
            break;
        case 7:
            list = shown.maker.listOf({6, 8}, good);
            break;
        case 8:
            list = "<html>Sign in to this network</html>";
            break;
        case 9:
            answer.status = 404;
            break;
        default:
            answer.never = true;
            break;
        }
        answer.body = list;
        lists.answers.insert("/a.crl", answer);
        lists.keep("/next.crl", m_maker->listOf({6}, good));
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.silentMs = answer.never ? 3000 : pace.silentMs;
        const CertificateRevocation revocation(pace);
        const QUrl address(shown.stand->address());
        Talking talking(Talking::Questions, address);
        QCOMPARE(talking.talks(), std::string("answered"));
        QTRY_COMPARE(lists.asked(), 1);
        // (One after it: that it is learnt says that the first is over.)
        const QUrl next(u"https://next.example"_s);
        shows(next, chainOf(one(6, lists.at("/next.crl"))));
        QTRY_VERIFY_WITH_TIMEOUT(revocation.at(next).has_value(), 20'000);
        QVERIFY(!revocation.at(address));
        QCOMPARE(talking.talks(), std::string("answered"));
        QCOMPARE(Talking(Talking::Line, address).talks(), std::string("answered"));
    }

    // A line whose question was given up on before it came up: Qt goes on making it, and would send the next question
    // on it with no word of what it showed. Where the program knows of any that was revoked, no question goes there.
    void aLineThatCameUpUnseenCarriesNothing_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
    }
    void aLineThatCameUpUnseenCarriesNothing()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}}, answersAll);
        lists.keep("/a.crl", shown.maker.listOf({7}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {shown.certificate, shown.maker.certificate()};
        // (Known, since it was shown somewhere else.)
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));

        SlowWay way;
        way.to = shown.stand->serverPort();
        way.holds = true;
        Talking talking(kind, QUrl(way.address()));
        const std::string givenUp = talking.talks();
        QVERIFY2(givenUp != "answered" && givenUp != talking.refusal() && givenUp != "nothing in time",
                 givenUp.c_str());
        // (Qt has kept the line coming up though its question is gone. Should it stop doing that, nothing is tried
        // here any more, and this says so.)
        QCOMPARE(way.letThrough(), 1);
        QTest::qWait(1000); // (the line is up by now, where it comes up at all)
        QCOMPARE(talking.talks(), talking.refusal());
        QTest::qWait(200);
        QVERIFY(shown.stand->asked.isEmpty());
    }

    // The same where the question was not given up on, but went on another line that was free first (Qt opens a line
    // for a question that waits, and ties neither to the other): the line made for it comes up with nobody looking, and
    // is kept. Somebody on the way lets the first line through to the device, which shows its new certificate, and
    // answers the second himself, with the key of the one that was revoked: of two questions that are out together
    // later, none goes to him. (review b1)
    void aLineWhoseQuestionWentOnAnotherCarriesNothing_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("knownByCertificate");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions) << false;
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server) << false;
        // (There Windows objects to every certificate, and a line nobody passes it over for falls by itself.)
        QTest::newRow("a device's questions, known by its certificate") << static_cast<int>(Talking::Questions) << true;
        QTest::newRow("a qKVM server's, known by its certificate") << static_cast<int>(Talking::Server) << true;
    }
    void aLineWhoseQuestionWentOnAnotherCarriesNothing()
    {
        QFETCH(const int, kind);
        QFETCH(const bool, knownByCertificate);
        ListPlace lists;
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        // (Serial 7: the one that was revoked, and whoever shows it still. Serial 8: the device, with its new one.)
        const ShownByHand revoked({lists.at("/a.crl"), {}}, answersHeldBy(hold));
        const QSslCertificate its = revoked.maker.certifies(revoked.key, 8, {lists.at("/a.crl"), {}});
        StandIn device(answersHeldBy(hold), filesOf(revoked, its));
        QVERIFY(device.isListening());
        device.keepsLines = true;
        revoked.stand->keepsLines = true;
        lists.keep("/a.crl", revoked.maker.listOf({7}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {revoked.certificate, revoked.maker.certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));

        SlowWay way;
        way.to = device.serverPort();
        std::array<std::optional<std::string>, 4> said; // (there for longer than who writes it)
        Talking talking(kind, QUrl(way.address()),
                        knownByCertificate ? its.digest(QCryptographicHash::Sha256) : QByteArray());
        if (talking.client != nullptr) {
            talking.client->setSession("kept");
        }
        // The first is out on the first line; the second waits, and a line is made for it that gets no further.
        hold->store(true);
        asksWithTheSession(talking, said.at(0));
        QTRY_COMPARE(device.asked.size(), 1);
        way.holds = true;
        asksWithTheSession(talking, said.at(1));
        QTRY_COMPARE(way.waiting(), 1);
        // The first is answered, and the second goes on its line.
        hold->store(false);
        QTRY_VERIFY(said.at(0).has_value() && said.at(1).has_value());
        QCOMPARE(*said.at(0), std::string("answered"));
        QCOMPARE(*said.at(1), std::string("answered"));
        QCOMPARE(device.asked.size(), 2);
        QCOMPARE(device.asked.at(1).line, device.asked.at(0).line);
        // The other line goes on, and it is the revoked one that is shown there. (Should Qt stop keeping it, nothing is
        // tried here any more, and this says so.)
        way.to = revoked.stand->serverPort();
        QCOMPARE(way.letThrough(), 1);
        way.to = device.serverPort();
        if (knownByCertificate) {
            QTRY_COMPARE(way.callers(), 1);
        } else {
            QTRY_COMPARE(revoked.stand->lines, 1);
        }

        // Two at once.
        hold->store(true);
        asksWithTheSession(talking, said.at(2));
        asksWithTheSession(talking, said.at(3));
        QTRY_VERIFY(device.asked.size() == 4 || !revoked.stand->asked.isEmpty() || said.at(2).has_value() ||
                    said.at(3).has_value());
        hold->store(false);
        QTRY_VERIFY(said.at(2).has_value() && said.at(3).has_value());
        const QByteArray handed = revoked.stand->asked.value(0).headers.value("cookie");
        QVERIFY2(revoked.stand->asked.isEmpty(), handed.constData());
        QCOMPARE(*said.at(2), std::string("answered"));
        QCOMPARE(*said.at(3), std::string("answered"));
        QCOMPARE(device.asked.size(), 4);
    }

    // As that, and one of the two questions is asked once more by Qt itself meanwhile, its line having fallen under it:
    // on a line that is looked at, and whose beginning Qt says to nobody. It is not taken for the one that came up with
    // nobody looking.
    void aQuestionAskedOnceMoreHidesNoLineNobodyLookedAt_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
    }
    void aQuestionAskedOnceMoreHidesNoLineNobodyLookedAt()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        const ShownByHand revoked({lists.at("/a.crl"), {}}, answersHeldBy(hold));
        int heard = 0;
        StandIn device(
            [&heard, answers = answersHeldBy(hold)](const Asked& asked) {
                Answered answer = answers(asked);
                answer.hangUp = ++heard == 2;
                return answer;
            },
            filesOf(revoked, revoked.maker.certifies(revoked.key, 8, {lists.at("/a.crl"), {}})));
        QVERIFY(device.isListening());
        device.keepsLines = true;
        revoked.stand->keepsLines = true;
        lists.keep("/a.crl", revoked.maker.listOf({7}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {revoked.certificate, revoked.maker.certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));

        SlowWay way;
        way.to = device.serverPort();
        std::array<std::optional<std::string>, 4> said; // (there for longer than who writes it)
        Talking talking(kind, QUrl(way.address()));
        hold->store(true);
        asksWithTheSession(talking, said.at(0));
        QTRY_COMPARE(device.asked.size(), 1);
        way.holds = true;
        asksWithTheSession(talking, said.at(1));
        QTRY_COMPARE(way.waiting(), 1);
        way.holds = false; // (the one that waits goes on waiting)
        hold->store(false);
        QTRY_VERIFY(said.at(0).has_value() && said.at(1).has_value());
        QCOMPARE(*said.at(1), std::string("answered"));
        // (Should Qt ask it no second time, nothing is tried here, and this says so.)
        QCOMPARE(device.asked.size(), 3);
        QCOMPARE(device.asked.at(1).line, device.asked.at(0).line);
        QCOMPARE(device.asked.at(2).path, device.asked.at(1).path);
        way.to = revoked.stand->serverPort();
        QCOMPARE(way.letThrough(), 1);
        way.to = device.serverPort();
        QTRY_COMPARE(revoked.stand->lines, 1);

        asksWithTheSession(talking, said.at(2));
        asksWithTheSession(talking, said.at(3));
        QTRY_VERIFY(said.at(2).has_value() && said.at(3).has_value());
        QVERIFY2(revoked.stand->asked.isEmpty(), "a question went on a line nobody looked at");
        QCOMPARE(*said.at(2), std::string("answered"));
        QCOMPARE(*said.at(3), std::string("answered"));
    }

    // As a line whose question went on another, and what stands there shows one that was revoked, but is made out to
    // another name: Qt objects to it, nobody passes that over, and the line falls though nobody looks. So for such a
    // one no question of this device's or server's goes on another line than it would.
    void aRevokedOneForAnotherNameFallsAndNothingIsMadeAnew_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
    }
    void aRevokedOneForAnotherNameFallsAndNothingIsMadeAnew()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        const ShownByHand shown({lists.at("/a.crl"), {}}, answersHeldBy(hold));
        const QSslCertificate another =
            shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}}, {{}, MadeOutTo::dns("other.example")});
        StandIn revoked(answersHeldBy(hold), filesOf(shown, another));
        QVERIFY(revoked.isListening());
        shown.stand->keepsLines = true;
        revoked.keepsLines = true;
        lists.keep("/a.crl", shown.maker.listOf({8}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {another, shown.maker.certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));

        SlowWay way;
        way.to = shown.stand->serverPort();
        std::array<std::optional<std::string>, 3> said; // (there for longer than who writes it)
        Talking talking(kind, QUrl(way.address()));
        hold->store(true);
        asksWithTheSession(talking, said.at(0));
        QTRY_COMPARE(shown.stand->asked.size(), 1);
        way.holds = true;
        asksWithTheSession(talking, said.at(1));
        QTRY_COMPARE(way.waiting(), 1);
        hold->store(false);
        QTRY_VERIFY(said.at(0).has_value() && said.at(1).has_value());
        QCOMPARE(shown.stand->asked.size(), 2);
        // (Should Qt stop keeping the line, nothing is tried here any more, and this says so.)
        way.to = revoked.serverPort();
        QCOMPARE(way.letThrough(), 1);
        way.to = shown.stand->serverPort();
        QTRY_COMPARE(way.callers(), 1);
        asksWithTheSession(talking, said.at(2));
        QTRY_VERIFY(said.at(2).has_value());
        QCOMPARE(*said.at(2), std::string("answered"));
        QVERIFY(revoked.asked.isEmpty());
        QCOMPARE(shown.stand->lines, 1);
    }

    // The same among the few managers of one connection that questions go on where one that was revoked may be shown: a
    // line that was begun for a question which was given up on comes up with nobody looking, and carries nothing.
    void aLineGivenUpOnAmongTheFewCarriesNothing_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
    }
    void aLineGivenUpOnAmongTheFewCarriesNothing()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        const ShownByHand revoked({lists.at("/a.crl"), {}}, answersHeldBy(nullptr));
        StandIn device(answersHeldBy(nullptr),
                       filesOf(revoked, revoked.maker.certifies(revoked.key, 8, {lists.at("/a.crl"), {}})));
        QVERIFY(device.isListening());
        device.keepsLines = true;
        revoked.stand->keepsLines = true;
        lists.keep("/a.crl", revoked.maker.listOf({7}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {revoked.certificate, revoked.maker.certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));

        SlowWay way;
        way.to = device.serverPort();
        way.holds = true;
        std::array<std::optional<std::string>, 3> said; // (there for longer than who writes it)
        Talking talking(kind, QUrl(way.address()));
        // (The first on the usual manager. After it, the second goes on one of the few, and so does all after that.)
        for (int givenUp = 0; givenUp < 2; ++givenUp) {
            const std::string told = talking.talks();
            QVERIFY2(told != "answered" && told != talking.refusal() && told != "nothing in time", told.c_str());
        }
        way.to = revoked.stand->serverPort();
        QCOMPARE(way.letThrough(), 1);
        way.to = device.serverPort();
        QTRY_COMPARE(revoked.stand->lines, 1);

        for (std::optional<std::string>& one : said) {
            asksWithTheSession(talking, one);
        }
        QTRY_VERIFY(std::ranges::all_of(said, [](const auto& one) { return one.has_value(); }));
        QVERIFY2(revoked.stand->asked.isEmpty(), "a question went on a line nobody looked at");
        for (const std::optional<std::string>& one : said) {
            QCOMPARE(*one, std::string("answered"));
        }
        // (And one is out there as its asker goes.)
        said.at(0).reset();
        asksWithTheSession(talking, said.at(0));
    }

    // Nor does a question wait there behind one that takes its line for long (a KVM's stream of pictures), however many
    // are out, and however many such streams there are: the picture is not the end of the buttons. (Six held each of
    // the six, and the question ended as one nobody answers, though a stream had closed by then. The last look at b,
    // n4.) What was made for that is let go of again.
    void aStreamHoldsUpNoOtherAmongTheFew_data()
    {
        QTest::addColumn<int>("streams");
        for (const int streams : {1, 5, 6, 7, 10}) {
            QTest::addRow("%d at once", streams) << streams;
        }
    }
    void aStreamHoldsUpNoOtherAmongTheFew()
    {
        QFETCH(const int, streams);
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}}, [](const Asked& asked) {
            Answered answer = answersAll(asked);
            answer.streams = asked.path == "/stream";
            return answer;
        });
        shown.stand->keepsLines = true;
        const QSslCertificate revoked = shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}});
        lists.keep("/a.crl", shown.maker.listOf({8}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {revoked, shown.maker.certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));

        SlowWay way;
        way.to = shown.stand->serverPort();
        way.holds = true;
        std::array<std::optional<std::string>, 20> said; // (there for longer than who writes it)
        Talking talking(Talking::Questions, QUrl(way.address()));
        // (After one that was given up on, all goes on the few.)
        QVERIFY(talking.talks() != "answered");
        way.holds = false;
        DeviceAsker::Ask pictures;
        pictures.path = u"/stream"_s;
        pictures.largest = 1000;
        pictures.quietMs = 60'000;
        pictures.endless = true;
        std::vector<std::unique_ptr<QNetworkReply>> held;
        for (int at = 0; at < streams; ++at) {
            const auto stream = talking.asker->sendOut(pictures, "kept");
            QVERIFY(stream.ok());
            held.emplace_back(stream.value());
            QTRY_COMPARE(held.back()->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);
        }
        for (std::optional<std::string>& one : said) {
            asksWithTheSession(talking, one);
        }
        QTRY_VERIFY(std::ranges::all_of(said, [](const auto& one) { return one.has_value(); }));
        for (const std::optional<std::string>& one : said) {
            QCOMPARE(*one, std::string("answered"));
        }
        QVERIFY(std::ranges::all_of(held, [](const auto& one) { return one->isRunning(); }));
        // (The one that was given up on, and then one for each stream and one more, or six.)
        QVERIFY2(way.came() <= std::max(8, streams + 2), qPrintable(QString::number(way.came())));

        held.clear();
        QTRY_VERIFY(way.callers() <= 6);
        for (std::optional<std::string>& one : said) {
            one.reset();
            asksWithTheSession(talking, one);
        }
        QTRY_VERIFY(std::ranges::all_of(said, [](const auto& one) { return one == "answered"; }));
        QVERIFY2(way.callers() <= 6, qPrintable(QString::number(way.callers())));
    }

    // Who has a good certificate goes on over a few lines, whatever else was revoked: a wall of 40 tiles, asked for
    // once a second, four at a time, and one question more every 330 ms as an open window asks it, over a way that
    // takes 10 ms each way. (A question that was asked while a line was only coming up went on another manager, whose
    // first line was only coming up as the next was asked: 262 lines in 12 s. The recheck of b, n1.)
    void whoHasAGoodOneGoesOnOverAFewLines_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("itsOwnOldOne");
        QTest::newRow("a device's, another's was revoked") << static_cast<int>(Talking::Questions) << false;
        QTest::newRow("a device's, its own old one was") << static_cast<int>(Talking::Questions) << true;
        QTest::newRow("a qKVM server's, another's was revoked") << static_cast<int>(Talking::Server) << false;
        QTest::newRow("a qKVM server's, its own old one was") << static_cast<int>(Talking::Server) << true;
    }
    void whoHasAGoodOneGoesOnOverAFewLines()
    {
        QFETCH(const int, kind);
        QFETCH(const bool, itsOwnOldOne);
        constexpr int tiles = 40;
        constexpr int rounds = 4;
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}}, answersHeldBy(nullptr));
        shown.stand->keepsLines = true;
        const MadeOutTo whom{{}, itsOwnOldOne ? QByteArray() : MadeOutTo::dns("other.example")};
        const QSslCertificate revoked = shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}}, whom);
        lists.keep("/a.crl", shown.maker.listOf({8}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QList<QSslCertificate> chain = {revoked, shown.maker.certificate()};
        QVERIFY(shows(here, chain));
        QTRY_VERIFY(!shows(here, chain));

        SlowWay way;
        way.to = shown.stand->serverPort();
        way.delayMs = 10;
        std::vector<std::unique_ptr<std::optional<std::string>>> said; // (there for longer than who writes it)
        Talking talking(kind, QUrl(way.address()));
        const auto ask = [&] {
            asksWithTheSession(talking, *said.emplace_back(std::make_unique<std::optional<std::string>>()));
        };
        const auto over = [](const auto& one) { return one->has_value(); };
        QList<qsizetype> pictures; // those that are out, by their place in `said`
        int begun = 0;
        QElapsedTimer whole;
        QElapsedTimer sinceARound;
        QElapsedTimer sinceTheWindow;
        whole.start();
        sinceARound.start();
        sinceTheWindow.start();
        int left = tiles;
        const auto asked = [&] {
            if (sinceARound.elapsed() >= 1000 && begun + 1 < rounds && left == 0) {
                sinceARound.restart();
                ++begun;
                left = tiles;
            }
            if (sinceTheWindow.elapsed() >= 330) {
                sinceTheWindow.restart();
                ask();
            }
            pictures.removeIf([&](qsizetype at) { return over(said.at(static_cast<std::size_t>(at))); });
            while (left > 0 && pictures.size() < 4) {
                --left;
                pictures.append(static_cast<qsizetype>(said.size()));
                ask();
            }
            return left == 0 && begun + 1 == rounds;
        };
        QVERIFY(turnUntil(asked, 60'000));
        QVERIFY(turnUntil([&] { return std::ranges::all_of(said, over); }, 25'000));
        for (const auto& one : said) {
            QCOMPARE(**one, std::string("answered"));
        }
        // (Six of the usual manager's and six of the few, and one now and then for one of those that nobody asked for
        // two seconds: a server's lines are let go of then. More of these the longer it takes.)
        QVERIFY2(way.came() <= 20 + whole.elapsed() / 2000,
                 qPrintable(u"%1 lines for %2 questions"_s.arg(way.came()).arg(said.size())));
    }

    // Between the moment one is learnt to be revoked, on a thread of its own, and the word of it to the interface
    // thread, nothing goes on a line that showed it.
    void nothingGoesThereBeforeItIsToldEither_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
    }
    void nothingGoesThereBeforeItIsToldEither()
    {
        QFETCH(const int, kind);
        // (The lists are kept on another thread: this one takes no turn while they are fetched.)
        QThread elsewhere;
        QObject there;
        there.moveToThread(&elsewhere);
        elsewhere.start();
        std::unique_ptr<ListPlace> lists;
        const auto over = qScopeGuard([&] {
            QMetaObject::invokeMethod(&there, [&lists] { lists.reset(); }, Qt::BlockingQueuedConnection);
            elsewhere.quit();
            elsewhere.wait();
        });
        QString at;
        QMetaObject::invokeMethod(
            &there,
            [&] {
                lists = std::make_unique<ListPlace>();
                at = lists->at("/a.crl");
            },
            Qt::BlockingQueuedConnection);
        const ShownByHand shown({at, {}}, answersAll);
        shown.stand->keepsLines = true;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        Answered names(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = held;
        QMetaObject::invokeMethod(
            &there, [&] { lists->answers.insert("/a.crl", names); }, Qt::BlockingQueuedConnection);
        const CertificateRevocation revocation(askedAtOnce());
        Talking talking(kind, QUrl(shown.stand->address()));
        QCOMPARE(talking.talks(), std::string("answered"));
        const qsizetype heard = shown.stand->asked.size();
        // No turn from here on.
        held->store(false);
        for (int tries = 0; tries < 10'000 && !RevokedCertificates::all().has(shown.sha256()); ++tries) {
            QThread::msleep(1);
        }
        QVERIFY(RevokedCertificates::all().has(shown.sha256()));
        talking.asks();
        QCOMPARE(talking.hears(), talking.refusal());
        QCOMPARE(shown.stand->asked.size(), heard);
    }

    // A question for which a line was begun, and that went on the one that was up, or waits for it: ended as the
    // certificate that one showed is learnt to be revoked, though nobody was told what the question's own line showed.
    // (The recheck of b, n2.) Nor is it said to be of a revoked one: a device's ends as on a line that broke off, and a
    // server's is asked anew. Who shows the revoked one still is refused on the next line. (The last look at b, n5.)
    void aQuestionOnAnotherLineIsEndedAsItIsLearnt_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("waits");
        QTest::newRow("a device's, on it") << static_cast<int>(Talking::Questions) << false;
        QTest::newRow("a qKVM server's, on it") << static_cast<int>(Talking::Server) << false;
        QTest::newRow("a device's, that waits for it") << static_cast<int>(Talking::Questions) << true;
    }
    void aQuestionOnAnotherLineIsEndedAsItIsLearnt()
    {
        QFETCH(const int, kind);
        QFETCH(const bool, waits);
        ListPlace lists;
        const auto first = std::make_shared<std::atomic<bool>>(true);
        const auto second = std::make_shared<std::atomic<bool>>(true);
        int heard = 0;
        const ShownByHand shown({lists.at("/a.crl"), {}}, [&heard, first, second](const Asked& asked) {
            Answered answer = answersHeldBy(first)(asked);
            answer.held = ++heard == 1 ? first : second;
            return answer;
        });
        shown.stand->keepsLines = true;
        Answered names(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        const CertificateRevocation revocation(askedAtOnce());
        SlowWay way;
        way.to = shown.stand->serverPort();
        std::array<std::optional<std::string>, 2> said; // (there for longer than who writes it)
        Talking talking(kind, QUrl(way.address()));
        if (waits) {
            // (A power press: its answer is waited for, whatever is learnt.)
            DeviceAsker::Ask power;
            power.method = "POST";
            power.path = u"/power"_s;
            power.body = "{}";
            power.bodyIs = "application/json";
            power.largest = 1000;
            power.doesSomething = true;
            power.quietMs = 20'000;
            talking.asker->send(power, "kept", [&said](const auto& answer) {
                said.at(0) = answer ? std::string("answered") : answer.error().message;
            });
        } else {
            asksWithTheSession(talking, said.at(0));
        }
        QTRY_COMPARE(shown.stand->asked.size(), 1);
        way.holds = true;
        asksWithTheSession(talking, said.at(1));
        QTRY_COMPARE(way.waiting(), 1);
        if (!waits) {
            first->store(false);
            QTRY_VERIFY(said.at(0).has_value());
            QTRY_COMPARE(shown.stand->asked.size(), 2);
        }
        QVERIFY(!said.at(1).has_value());
        names.held->store(false);
        const qsizetype before = way.came();
        QTRY_VERIFY(RevokedCertificates::all().has(shown.sha256()));
        if (kind == Talking::Server) {
            QTRY_COMPARE(way.came(), before + 1);
            QVERIFY(!said.at(1).has_value());
            way.letThrough();
        }
        QTRY_VERIFY(said.at(1).has_value());
        QCOMPARE(*said.at(1), kind == Talking::Server ? talking.refusal()
                              : waits                 ? std::string("Device is unreachable")
                                                      : std::string("The device closed the connection"));
        way.letThrough();
        QCOMPARE(talking.talks(), talking.refusal());
        first->store(false);
        second->store(false);
        QTRY_VERIFY(said.at(0).has_value());
        QCOMPARE(*said.at(0), std::string("answered"));
        QCOMPARE(shown.stand->asked.size(), waits ? 1 : 2);
    }

    // A device or a server comes back with a new certificate, and as questions wait for the lines to it the one before
    // is learnt to be revoked. Nobody is told that it was, since nobody has seen what is there now: a server's
    // questions, those its wall asks by itself among them, are answered by it, and a device's next one is. (A server's
    // wall was left for that, and asked nothing more by itself. The last look at b, n5.) So many wait that Qt has no
    // line for some of them yet.
    void whoComesBackWithANewOneIsNotToldOfTheOldOne_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("waiting");
        QTest::newRow("a device") << static_cast<int>(Talking::Questions) << 1;
        QTest::newRow("a device, ten questions") << static_cast<int>(Talking::Questions) << 10;
        QTest::newRow("a qKVM server") << static_cast<int>(Talking::Server) << 1;
        QTest::newRow("a qKVM server, ten questions") << static_cast<int>(Talking::Server) << 10;
    }
    void whoComesBackWithANewOneIsNotToldOfTheOldOne()
    {
        QFETCH(const int, kind);
        QFETCH(const int, waiting);
        ListPlace lists;
        ShownByHand shown({lists.at("/a.crl"), {}}, answersHeldBy(nullptr));
        shown.stand->keepsLines = true;
        const QSslCertificate renewed = shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}});
        Answered names(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        const CertificateRevocation revocation(askedAtOnce());
        SlowWay way;
        way.to = shown.stand->serverPort();
        std::vector<std::optional<std::string>> said(static_cast<std::size_t>(waiting)); // (there for longer)
        Talking talking(kind, QUrl(way.address()));
        QCOMPARE(talking.talks(), std::string("answered"));
        QTRY_COMPARE(lists.asked(), 1);

        // It goes, and comes back with the new one; nobody gets through to it yet.
        way.holds = true;
        shown.showsInstead(renewed);
        QVERIFY(shown.stand->isListening());
        shown.stand->keepsLines = true;
        way.to = shown.stand->serverPort();
        QTRY_COMPARE(way.callers(), 0);
        QString left; // (there for longer than who writes it)
        std::unique_ptr<WallFeed> feed;
        if (kind == Talking::Server) {
            feed = std::make_unique<WallFeed>(*talking.client, 300);
            connect(feed.get(), &WallFeed::certificateRevoked, this, [&left](const QString& why) { left = why; });
            feed->start();
        }
        for (std::optional<std::string>& one : said) {
            asksWithTheSession(talking, one);
        }
        QTRY_VERIFY(way.waiting() >= std::min(waiting, LinesOnWindowsWord::asManyAsQt));
        names.held->store(false);
        QTRY_VERIFY(RevokedCertificates::all().has(shown.sha256()));
        if (kind == Talking::Questions) {
            for (const std::optional<std::string>& one : said) {
                QTRY_VERIFY(one.has_value());
                QCOMPARE(*one, std::string("Device is unreachable"));
            }
        }
        way.letThrough();
        QCOMPARE(talking.talks(), std::string("answered"));
        if (feed != nullptr) {
            for (const std::optional<std::string>& one : said) {
                QTRY_VERIFY(one.has_value());
                QCOMPARE(*one, std::string("answered"));
            }
            QVERIFY2(left.isEmpty(), qPrintable(left));
            QVERIFY(feed->isRunning());
            const qsizetype heard = shown.stand->asked.size();
            QTRY_VERIFY(shown.stand->asked.size() >= heard + 3);
        }
    }

    // The same of the question what a server is now, which goes ahead of every sign-in and of whatever waits for
    // contact: it goes once more by itself. A server that is there was told as one that did not answer, and so was one
    // that still has the revoked certificate. (last-changes, 3)
    void whatAServerIsNowIsAskedOnceMoreToo_data()
    {
        QTest::addColumn<bool>("renewed");
        QTest::newRow("it has a new certificate") << true;
        QTest::newRow("it has the revoked one still") << false;
    }
    void whatAServerIsNowIsAskedOnceMoreToo()
    {
        QFETCH(const bool, renewed);
        ListPlace lists;
        ShownByHand shown({lists.at("/a.crl"), {}}, answersHeldBy(nullptr));
        shown.stand->keepsLines = true;
        const QSslCertificate another = shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}});
        Answered names(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.silentMs = 30'000;
        pace.wholeMs = 30'000;
        const CertificateRevocation revocation(pace);
        SlowWay way;
        way.to = shown.stand->serverPort();
        Talking talking(Talking::Server, QUrl(way.address()));
        QCOMPARE(talking.talks(), std::string("answered"));
        QTRY_COMPARE(lists.asked(), 1);

        // It goes, and comes back; nobody gets through to it yet.
        way.holds = true;
        shown.showsInstead(renewed ? another : shown.certificate);
        QVERIFY(shown.stand->isListening());
        shown.stand->keepsLines = true;
        way.to = shown.stand->serverPort();
        QTRY_COMPARE(way.callers(), 0);
        talking.asks(); // (ServerClient::askHealth)
        QTRY_VERIFY(way.waiting() >= 1);
        const qsizetype before = way.came();
        names.held->store(false);
        QTRY_VERIFY(RevokedCertificates::all().has(shown.sha256()));
        QTRY_COMPARE(way.came(), before + 1);
        way.letThrough();
        QCOMPARE(talking.hears(), renewed ? std::string("answered") : talking.refusal());
        // Once more, and no more than that.
        QTest::qWait(200);
        QCOMPARE(way.came(), before + 1);
    }

    // Whom a certificate is made out to, as Qt holds one to a name, and "maybe" where that could be read another way.
    void whomACertificateIsMadeOutTo_data()
    {
        QTest::addColumn<QString>("commonName");
        QTest::addColumn<QByteArray>("others");
        QTest::addColumn<QString>("host");
        QTest::addColumn<bool>("maybe");
        const auto dns = [](const char* called, const char* name, const QString& host, bool maybe) {
            QTest::newRow(called) << QString() << MadeOutTo::dns(name) << host << maybe;
        };
        dns("its name", "kvm.example", u"kvm.example"_s, true);
        dns("in other letters", "KVM.Example", u"kvm.example"_s, true);
        dns("with the root's dot", "kvm.example", u"kvm.example."_s, true);
        dns("another name", "other.example", u"kvm.example"_s, false);
        dns("a name below it", "kvm.example", u"a.kvm.example"_s, false);
        dns("a name above it", "a.kvm.example", u"kvm.example"_s, false);
        dns("a star for its first label", "*.lan.example", u"kvm.lan.example"_s, true);
        dns("a star of another domain", "*.lan.example", u"kvm.home.example"_s, false);
        dns("a star for one label, not two", "*.lan.example", u"a.kvm.lan.example"_s, false);
        dns("a star, and the domain itself", "*.lan.example", u"lan.example"_s, false);
        dns("a star for the end of a label", "kvm*.lan.example", u"kvm7.lan.example"_s, true);
        dns("a star nobody should write", "a.*.example", u"kvm.elsewhere.test"_s, true);
        dns("nothing but a star", "*", u"kvm.example"_s, true);
        dns("a star, and an address", "*.168.1.5", u"192.168.1.5"_s, false);
        dns("an address as a name", "192.168.1.5", u"192.168.1.5"_s, true);
        dns("a name in its ASCII form", "xn--bcher-kva.example",
            QString::fromUtf8("b\xc3\xbc"
                              "cher.example"),
            true);
        const QByteArray four("\xc0\xa8\x01\x05", 4);
        const QByteArray six("\xfe\x80\0\0\0\0\0\0\0\0\0\0\0\0\0\x01", 16);
        QTest::newRow("its address") << QString() << MadeOutTo::address(four) << u"192.168.1.5"_s << true;
        QTest::newRow("another address") << QString() << MadeOutTo::address(four) << u"192.168.1.6"_s << false;
        QTest::newRow("its address, written as a newer one")
            << QString() << MadeOutTo::address(four) << u"::ffff:192.168.1.5"_s << true;
        QTest::newRow("its newer address, of one network")
            << QString() << MadeOutTo::address(six) << u"fe80::1%7"_s << true;
        QTest::newRow("its newer address as its common name")
            << u"fe80::1"_s << MadeOutTo::dns("other.example") << u"fe80::1"_s << false;
        QTest::newRow("its newer address as a name")
            << u"other.example"_s << MadeOutTo::dns("fe80::1") << u"fe80::1"_s << false;
        QTest::newRow("a star alone, at a newer address") << u"*"_s << MadeOutTo::dns("*") << u"fe80::1"_s << false;
        QTest::newRow("a common name in words, at a newer address")
            << u"A KVM in the cellar"_s << MadeOutTo::dns("other.example") << u"fe80::1"_s << false;
        QTest::newRow("another newer address")
            << u"A KVM in the cellar"_s << MadeOutTo::address(six) << u"fe80::2"_s << false;
        QTest::newRow("its second name") << QString() << MadeOutTo::dns("other.example") + MadeOutTo::dns("kvm.example")
                                         << u"kvm.example"_s << true;
        QTest::newRow("its common name") << u"kvm.example"_s << MadeOutTo::dns("other.example") << u"kvm.example"_s
                                         << true;
        QTest::newRow("a common name in words")
            << u"A KVM in the cellar"_s << MadeOutTo::dns("other.example") << u"kvm.example"_s << false;
        QTest::newRow("no host") << QString() << MadeOutTo::dns("other.example") << QString() << true;
    }
    void whomACertificateIsMadeOutTo()
    {
        QFETCH(const QString, commonName);
        QFETCH(const QByteArray, others);
        QFETCH(const QString, host);
        QFETCH(const bool, maybe);
        const QSslCertificate certificate = m_maker->certifies(*m_key, 5, {}, {commonName, others});
        QVERIFY(!certificate.isNull());
        QCOMPARE(mayBeMadeOutTo(certificate, host), maybe);
        QVERIFY(mayBeMadeOutTo(QSslCertificate(), host));
    }

    // A certificate is renewed, and the one before it revoked, as after a key that leaked: what is out on a line that
    // showed the new one has its answer, and is not told that this one was revoked. (review b2)
    void theOneBeforeItWasRevokedAndNothingIsEnded_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
    }
    void theOneBeforeItWasRevokedAndNothingIsEnded()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        ShownByHand shown({lists.at("/a.crl"), {}}, answersHeldBy(hold));
        lists.keep("/a.crl", shown.maker.listOf({}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QSignalSpy learnt(&RevokedCertificates::all(), &RevokedCertificates::another);
        const QUrl address(shown.stand->address());
        Talking talking(kind, address);
        QCOMPARE(talking.talks(), std::string("answered"));
        QTRY_COMPARE(lists.asked(), 1);

        // The new one, of the same maker's: its list is asked for as it is first shown, and names the one before it.
        Answered names(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        shown.showsInstead(shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}}));
        QVERIFY(shown.stand->isListening());
        QCOMPARE(talking.talks(), std::string("answered"));
        QTRY_COMPARE(lists.asked(), 2);
        const qsizetype heard = shown.stand->asked.size();
        hold->store(true);
        talking.asks();
        QTRY_COMPARE(shown.stand->asked.size(), heard + 1);
        QCOMPARE(learnt.size(), 0);
        names.held->store(false);
        QTRY_COMPARE(learnt.size(), 1);
        QVERIFY(RevokedCertificates::all().has(shown.sha256()));
        QVERIFY(!revocation.at(address));
        // (Whoever is ended is told a turn after it was learnt, long before this answer is there.)
        hold->store(false);
        QCOMPARE(talking.hears(), std::string("answered"));
        QCOMPARE(talking.talks(), std::string("answered"));

        // And whoever shows the one before it is refused, on the same lines.
        shown.showsInstead(shown.certificate);
        QVERIFY(shown.stand->isListening());
        QCOMPARE(talking.talks(), talking.refusal());
        QVERIFY(shown.stand->asked.isEmpty());
    }

    // Of two questions that are out, one on a line that nobody looked at as it came up: Qt says what that line showed
    // only as the answer to one on it begins. Its maker is asked from then on, and once it is learnt to have revoked
    // that one, the answer that came from there is refused, and the other one's, of the device itself, is not. (review
    // b2)
    void anAnswerIsRefusedByWhatItsOwnLineShowed_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a device's questions") << static_cast<int>(Talking::Questions);
        QTest::newRow("a qKVM server's") << static_cast<int>(Talking::Server);
    }
    void anAnswerIsRefusedByWhatItsOwnLineShowed()
    {
        QFETCH(const int, kind);
        ListPlace lists;
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        const ShownByHand another({lists.at("/a.crl"), {}}, answersHeldBy(hold));
        StandIn device(answersHeldBy(hold),
                       filesOf(another, another.maker.certifies(another.key, 8, {lists.at("/b.crl"), {}})));
        QVERIFY(device.isListening());
        device.keepsLines = true;
        another.stand->keepsLines = true;
        Answered names(200, another.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        lists.keep("/b.crl", another.maker.listOf({}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QSignalSpy learnt(&RevokedCertificates::all(), &RevokedCertificates::another);

        SlowWay way;
        way.to = device.serverPort();
        std::array<std::optional<std::string>, 6> said; // (there for longer than who writes it)
        Talking talking(kind, QUrl(way.address()));
        hold->store(true);
        asksWithTheSession(talking, said.at(0));
        QTRY_COMPARE(device.asked.size(), 1);
        way.holds = true;
        asksWithTheSession(talking, said.at(1));
        QTRY_COMPARE(way.waiting(), 1);
        hold->store(false);
        QTRY_VERIFY(said.at(0).has_value() && said.at(1).has_value());
        way.to = another.stand->serverPort();
        QCOMPARE(way.letThrough(), 1);
        QTRY_COMPARE(another.stand->lines, 1);
        QTest::qWait(200); // (Qt has it by now)
        QCOMPARE(lists.stand.count("/a.crl"), 0);

        // Nothing is known to be revoked: both lines are used.
        asksWithTheSession(talking, said.at(2));
        asksWithTheSession(talking, said.at(3));
        QTRY_VERIFY(said.at(2).has_value() && said.at(3).has_value());
        QCOMPARE(*said.at(2), std::string("answered"));
        QCOMPARE(*said.at(3), std::string("answered"));
        QCOMPARE(another.stand->asked.size(), 1);
        QTRY_COMPARE(lists.stand.count("/a.crl"), 1);

        // And are still, as it is learnt.
        hold->store(true);
        asksWithTheSession(talking, said.at(4));
        asksWithTheSession(talking, said.at(5));
        QTRY_VERIFY(another.stand->asked.size() == 2 && device.asked.size() == 4);
        QCOMPARE(learnt.size(), 0);
        names.held->store(false);
        QTRY_COMPARE(learnt.size(), 1);
        hold->store(false);
        QTRY_VERIFY(said.at(4).has_value() && said.at(5).has_value());
        QStringList both = {QString::fromStdString(*said.at(4)), QString::fromStdString(*said.at(5))};
        both.sort();
        QStringList told = {u"answered"_s, QString::fromStdString(talking.refusal())};
        told.sort();
        QCOMPARE(both, told);
    }

    // Nor is it this server's certificate that was revoked, where it is that of the one that was talked to before it.
    // (review b2)
    void whatTheServerBeforeItShowedEndsNothingOfThisOnes()
    {
        ListPlace lists;
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        const ShownByHand before({lists.at("/a.crl"), {}}, answersHeldBy(hold));
        StandIn now(answersHeldBy(hold),
                    filesOf(before, before.maker.certifies(before.key, 8, {lists.at("/b.crl"), {}})));
        QVERIFY(now.isListening());
        Answered names(200, before.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        lists.keep("/b.crl", before.maker.listOf({}, MakerByHand::inAWeek()));
        const CertificateRevocation revocation(askedAtOnce());
        const QSignalSpy learnt(&RevokedCertificates::all(), &RevokedCertificates::another);
        Talking talking(Talking::Server, QUrl(before.stand->address()));
        // Left while something is out there.
        hold->store(true);
        talking.asks();
        QTRY_COMPARE(before.stand->asked.size(), 1);
        QVERIFY(talking.client->setAddress(now.address()));
        QTRY_VERIFY(talking.over);
        QVERIFY(talking.said != "answered" && talking.said != talking.refusal());
        talking.asks();
        QTRY_COMPARE(now.asked.size(), 1);
        QTRY_VERIFY(lists.stand.count("/a.crl") == 1);
        QCOMPARE(learnt.size(), 0);
        names.held->store(false);
        QTRY_COMPARE(learnt.size(), 1);
        hold->store(false);
        QCOMPARE(talking.hears(), std::string("answered"));
        QCOMPARE(talking.talks(), std::string("answered"));
    }

    // An image on its way through a qKVM server is ended: it is not there until all of it is.
    void anUploadUnderWayIsEnded()
    {
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}}, [](const Asked& asked) {
            Answered answer = answersAll(asked);
            answer.never = asked.method == "POST";
            return answer;
        });
        Answered held(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        held.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", held);
        const CertificateRevocation revocation(askedAtOnce());
        ServerClient client;
        QVERIFY(client.setAddress(shown.stand->address()));
        client.setSession(QByteArray(43, 's'));
        auto image = std::make_unique<QBuffer>();
        image->setData(QByteArray(200'000, 'x'));
        QVERIFY(image->open(QIODevice::ReadOnly));
        std::optional<std::string> said;
        client.uploadMedia(u"kvm"_s, u"a.iso"_s, u"Build server"_s, u"5d41402abc4b2a76b9719d911017c592"_s,
                           std::move(image),
                           [&said](const auto& done) { said = done ? std::string("done") : done.error().message; });
        QTRY_COMPARE(shown.stand->count("/api/v1/devices/kvm/media/upload"), 1);
        QTest::qWait(100);
        QVERIFY(!said.has_value());
        held.held->store(false);
        QTRY_VERIFY(said.has_value());
        QCOMPARE(*said, std::string(ServerClient::revokedSentence));
        QVERIFY(revocation.at(QUrl(shown.stand->address())).has_value());
    }

    // But not one to a server that has shown another certificate since: it was the one before it that was revoked.
    // (review b2)
    void anUploadGoesOnWhereTheOneBeforeItWasRevoked()
    {
        ListPlace lists;
        const auto hold = std::make_shared<std::atomic<bool>>(true);
        ShownByHand shown({lists.at("/a.crl"), {}}, [&hold](const Asked& asked) {
            Answered answer = answersAll(asked);
            answer.held = asked.method == "POST" ? hold : nullptr; // (what it is, it says at once)
            return answer;
        });
        Answered names(200, shown.maker.listOf({7}, MakerByHand::inAWeek()), "application/pkix-crl");
        names.held = std::make_shared<std::atomic<bool>>(true);
        lists.answers.insert("/a.crl", names);
        const CertificateRevocation revocation(askedAtOnce());
        const QSignalSpy learnt(&RevokedCertificates::all(), &RevokedCertificates::another);
        Talking talking(Talking::Server, QUrl(shown.stand->address()));
        QCOMPARE(talking.talks(), std::string("answered"));
        shown.showsInstead(shown.maker.certifies(shown.key, 8, {lists.at("/a.crl"), {}}));
        QVERIFY(shown.stand->isListening());
        talking.client->setSession(QByteArray(43, 's'));
        auto image = std::make_unique<QBuffer>();
        image->setData(QByteArray(200'000, 'x'));
        QVERIFY(image->open(QIODevice::ReadOnly));
        std::optional<std::string> said;
        talking.client->uploadMedia(
            u"kvm"_s, u"a.iso"_s, u"Build server"_s, u"5d41402abc4b2a76b9719d911017c592"_s, std::move(image),
            [&said](const auto& done) { said = done ? std::string("done") : done.error().message; });
        QTRY_COMPARE(shown.stand->count("/api/v1/devices/kvm/media/upload"), 1);
        QCOMPARE(learnt.size(), 0);
        names.held->store(false);
        QTRY_COMPARE(learnt.size(), 1);
        QTest::qWait(100); // (whoever is ended is told a turn later)
        QVERIFY2(!said.has_value(), said.value_or("").c_str());
        hold->store(false);
        QTRY_VERIFY(said.has_value());
        QVERIFY(*said != ServerClient::revokedSentence);
    }

    // What does something to the computer, and is out as it is learnt, has its answer: that alone says whether it was
    // done. Nothing goes after it.
    void whatIsBeingDoneHasItsAnswer()
    {
        ListPlace lists;
        Answered done(200, "{}");
        done.held = std::make_shared<std::atomic<bool>>(true);
        const ShownByHand shown({lists.at("/a.crl"), {}}, [&done](const Asked&) { return done; });
        lists.keep("/a.crl", shown.maker.listOf({7}, MakerByHand::inAWeek()));
        CertificateRevocation::Pace pace = askedAtOnce();
        pace.firstAfterMs = 500;
        const CertificateRevocation revocation(pace);
        const QUrl address(shown.stand->address());
        Talking talking(Talking::Questions, address);
        DeviceAsker::Ask ask;
        ask.method = "POST";
        ask.path = u"/power"_s;
        ask.body = "{}";
        ask.bodyIs = "application/json";
        ask.largest = 1000;
        ask.doesSomething = true;
        ask.quietMs = 20'000;
        std::optional<bool> good;
        talking.asker->send(ask, {}, [&good](const auto& answer) { good = static_cast<bool>(answer); });
        QTRY_COMPARE(shown.stand->asked.size(), 1);
        QTRY_VERIFY(revocation.at(address).has_value());
        QCOMPARE(talking.talks(), talking.refusal());
        QTest::qWait(200);
        QVERIFY(!good.has_value());
        done.held->store(false);
        QTRY_VERIFY(good.has_value());
        QVERIFY(*good);
        QCOMPARE(shown.stand->asked.size(), 1);
    }

    // It holds the lock that the window's thread and every line wait for as they tell what was shown: so it is not put
    // behind the others, however busy the PC is. (review b5)
    void theThreadThatAsksIsNotPutBehindTheOthers()
    {
        const CertificateRevocation revocation(askedAtOnce());
        QTRY_VERIFY(theThreadThatAsks() != nullptr);
        QCOMPARE(GetThreadPriority(theThreadThatAsks().get()), THREAD_PRIORITY_NORMAL);
    }

    // A look at an address nobody added asks nobody about what it shows.
    void aLookAtAnAddressTellsNothing()
    {
        ListPlace lists;
        const ShownByHand shown({lists.at("/a.crl"), {}});
        const CertificateRevocation revocation(askedAtOnce());
        bool over = false;
        vnc::askCertificate(u"vncs://127.0.0.1:%1"_s.arg(shown.stand->serverPort()), 5000, this,
                            [&over](const auto&) { over = true; });
        QVERIFY(turnUntil([&over] { return over; }, 10'000));
        KvmProbe probe;
        over = false;
        probe.ask(QUrl(shown.stand->address()), [&over](const auto&) { over = true; });
        QVERIFY(turnUntil([&over] { return over; }, 20'000));
        QVERIFY(!shown.stand->asked.isEmpty());
        QTest::qWait(400);
        QCOMPARE(lists.asked(), 0);
    }
};

QTEST_GUILESS_MAIN(TestCertificateRevocation)
#include "test_certificate_revocation.moc"
