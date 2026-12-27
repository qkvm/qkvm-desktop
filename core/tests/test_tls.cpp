#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslSocket>
#include <QStringList>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <qkvm/core/certificate_fetches.h>
#include <qkvm/core/discovery.h>
#include <qkvm/core/kvm_times.h>
#include <qkvm/core/kvmd_console_line.h>
#include <qkvm/core/tls.h>

#include <windows.h>
// (After windows.h.)
#include <wincrypt.h>
#pragma comment(lib, "cryptnet.lib")

#include "kvm_by_hand.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::KvmdConsoleLine;
using core::testing::KvmByHand;
using core::testing::StandIn;
using core::testing::Tls;

namespace {

Tls tlsOf(const char* name)
{
    const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
    return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
}

// Whether the fetcher Windows asks first for an address of this kind (certificate_fetches.h) is this program's own.
bool fetcherInFrontIsThisProgramsFor(const char* kind)
{
    const HCRYPTOIDFUNCSET fetchers = CryptInitOIDFunctionSet(SCHEME_OID_RETRIEVE_ENCODED_OBJECTW_FUNC, 0);
    void* first = nullptr;
    HCRYPTOIDFUNCADDR handle = nullptr;
    if (fetchers == nullptr ||
        CryptGetOIDFunctionAddress(fetchers, X509_ASN_ENCODING, kind, 0, &first, &handle) == FALSE) {
        return false;
    }
    HMODULE itsProgram = nullptr;
    const BOOL found =
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(first), &itsProgram);
    CryptFreeOIDFunctionAddress(handle, 0);
    return found != FALSE && itsProgram == GetModuleHandleW(nullptr);
}

// Asks Windows for a file of its list of roots, with fifteen seconds for it, as Windows asks itself. (Only where a
// test's stand-in takes it: insteadOfWindows.)
bool askedForAFileOfWindowsRootList(const QString& file)
{
    const std::wstring address =
        (u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/"_s + file).toStdWString();
    void* found = nullptr;
    const BOOL fetched = CryptRetrieveObjectByUrlW(address.c_str(), CONTEXT_OID_CERTIFICATE, CRYPT_WIRE_ONLY_RETRIEVAL,
                                                   15'000, &found, nullptr, nullptr, nullptr, nullptr);
    if (found != nullptr) {
        CertFreeCertificateContext(static_cast<PCCERT_CONTEXT>(found));
    }
    return fetched != FALSE;
}

// A made-up root of that list, by its number.
QString rootOfTheList(int number)
{
    return QString::number(number).rightJustified(40, u'0') + u".crt"_s;
}

} // namespace

// The choice of TLS (tls.h), in a program in which a line to a KVM is the first thing made that
// could speak TLS: the other tests make a driver first, which chooses for everything after it.
// And what is decided by that choice, as the plain function it is.
class TestTls : public QObject {
    Q_OBJECT

private slots:
    // (No driver is made before the tests here: the first of them makes the first thing.)

    void aLineThatIsTheFirstThingMadeSpeaksWindowsOwnTls()
    {
        // A line's socket is a member of it, and a socket takes Qt's own pick of TLS when it is
        // made: OpenSSL, where one happens to be on this PC. Chosen after that, Windows' own is
        // refused, and Qt says so aloud.
        QTest::failOnWarning(QRegularExpression(u"another backend is already in use"_s));
        KvmdConsoleLine::Where nowhere;
        nowhere.address = QUrl(u"https://127.0.0.1:9"_s);
        nowhere.cookie = "auth_token=pass1";
        {
            // (Made and thrown away: it asks for its line a turn of the loop later, which does
            // not come.)
            const KvmdConsoleLine first(nowhere);
            QCOMPARE(QSslSocket::activeBackend(), u"schannel"_s);
        }
        QVERIFY(core::useWindowsOwnTls());

        // And a line is let in over TLS, by a KVM that is known by its certificate.
        KvmByHand kvm(tlsOf("first"));
        KvmdConsoleLine::Where where;
        where.address = kvm.address();
        where.query = "stream=0";
        where.cookie = "auth_token=pass1";
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tlsOf("first").certificateFile).digest(QCryptographicHash::Sha256);
        KvmdConsoleLine line(where);
        const QSignalSpy opened(&line, &KvmdConsoleLine::opened);
        const QSignalSpy closed(&line, &KvmdConsoleLine::closed);
        QTRY_VERIFY(opened.count() == 1 || closed.count() == 1);
        QVERIFY2(closed.isEmpty(), qPrintable(closed.value(0).value(0).toString()));
        QVERIFY(line.isOpen());
    }

    void whetherAnAddressIsSpokenToIsDecidedByItsKindAndByWhoseTlsItIs_data()
    {
        QTest::addColumn<bool>("windowsOwn");
        QTest::addColumn<QString>("address");
        QTest::addColumn<bool>("refused");
        // Windows' own TLS: nothing is refused for it.
        QTest::newRow("Windows' own, HTTPS") << true << u"https://192.168.1.20"_s << false;
        QTest::newRow("Windows' own, a live line over TLS")
            << true << u"wss://qkvm.example/api/v1/devices/a/live"_s << false;
        QTest::newRow("Windows' own, plain HTTP") << true << u"http://192.168.1.20"_s << false;
        // Another, or none: nothing is spoken to over TLS.
        QTest::newRow("not Windows' own, HTTPS") << false << u"https://192.168.1.20"_s << true;
        QTest::newRow("not Windows' own, HTTPS at a port and a place")
            << false << u"https://kvm.lan:8443/api/ws?stream=0"_s << true;
        QTest::newRow("not Windows' own, HTTPS in capitals") << false << u"HTTPS://KVM.LAN"_s << true;
        QTest::newRow("not Windows' own, HTTPS at an IPv6 address") << false << u"https://[::1]:8443"_s << true;
        QTest::newRow("not Windows' own, a live line over TLS")
            << false << u"wss://qkvm.example/api/v1/devices/a/live"_s << true;
        // Plain HTTP is none of this.
        QTest::newRow("not Windows' own, plain HTTP") << false << u"http://192.168.1.20"_s << false;
        QTest::newRow("not Windows' own, plain HTTP at a port") << false << u"http://kvm.lan:8080/"_s << false;
        QTest::newRow("not Windows' own, a live line in the clear") << false << u"ws://127.0.0.1:8787/x"_s << false;
        // (What is no address of either kind is each speaker's own to refuse.)
        QTest::newRow("not Windows' own, no address") << false << QString() << false;
        QTest::newRow("not Windows' own, a host that is called https") << false << u"http://https"_s << false;
    }

    void whetherAnAddressIsSpokenToIsDecidedByItsKindAndByWhoseTlsItIs()
    {
        QFETCH(bool, windowsOwn);
        QFETCH(QString, address);
        QFETCH(bool, refused);
        QCOMPARE(core::refusedForItsTls(windowsOwn, QUrl(address)), refused);
    }

    void whatACertificateNamesIsFetchedFromNowhere_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<bool>("revocationList");
        QTest::newRow("http") << u"http"_s << false;
        QTest::newRow("https") << u"https"_s << false;
        QTest::newRow("ldap") << u"ldap"_s << false;
        QTest::newRow("file") << u"file"_s << false;
        // (Measured: Windows asks the program's fetcher for a chain's revocation list and OCSP answer too.)
        QTest::newRow("http, a revocation list") << u"http"_s << true;
        // The kind of an address, as a certificate writes it, in other letters than Windows' fetchers are put under.
        QTest::newRow("HTTP") << u"HTTP"_s << false;
        QTest::newRow("hTtP") << u"hTtP"_s << false;
        QTest::newRow("HTTPS") << u"HTTPS"_s << false;
        QTest::newRow("Https") << u"Https"_s << false;
        QTest::newRow("LDAP") << u"LDAP"_s << false;
        QTest::newRow("File") << u"File"_s << false;
        QTest::newRow("FILE") << u"FILE"_s << false;
        QTest::newRow("HTTP, a revocation list") << u"HTTP"_s << true;
    }

    void whatACertificateNamesIsFetchedFromNowhere()
    {
        // (The second security review of 0.3.0, 2-C1.) Windows' TLS chosen (useWindowsOwnTls, by the first case), the
        // program's own fetcher is before Windows' own for every kind of address a certificate names its signer, its
        // revocation list or its OCSP by: Windows' own way of fetching one, as its chain engine fetches, is refused,
        // and nothing reaches the address. certificate_fetches.h. Whatever letters the kind of the address is written
        // in.
        QFETCH(QString, kind);
        QFETCH(bool, revocationList);
        QVERIFY(core::useWindowsOwnTls());
        // (A file's address is refused by Windows' own fetcher too, before it reads the file, here:
        // ERROR_NOT_SUPPORTED, seen. What holds a file to the program's refusal is this: Windows asks the program's
        // fetcher first, and it is the program's fetcher that is asked for the address.)
        const QString small = kind.toLower();
        QVERIFY2(fetcherInFrontIsThisProgramsFor(small.toLatin1().constData()), qPrintable(kind));
        QMutex seen;
        QStringList asked;
        core::fetches::whileRefusing([&seen, &asked](const QString& address) {
            const QMutexLocker locked(&seen);
            asked.append(address);
        });
        const auto noLonger = qScopeGuard([] { core::fetches::whileRefusing({}); });
        QTcpServer place;
        QVERIFY(place.listen(QHostAddress::LocalHost));
        int reached = 0;
        connect(&place, &QTcpServer::newConnection, &place, [&place, &reached] {
            while (QTcpSocket* one = place.nextPendingConnection()) {
                ++reached;
                one->disconnectFromHost();
            }
        });
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const QString file = folder.filePath(u"signer.crt"_s);
        {
            QFile signer(file);
            QVERIFY(signer.open(QIODevice::WriteOnly));
            const QList<QSslCertificate> shown = QSslCertificate::fromPath(tlsOf("first").certificateFile, QSsl::Pem);
            QVERIFY(!shown.isEmpty());
            signer.write(shown.constFirst().toDer());
        }
        // (The kind in the letters of the row, the rest as QUrl writes a file's address.)
        const QString address =
            small == u"file"_s ? kind + QUrl::fromLocalFile(file).toString().sliced(small.size())
            : small == u"ldap"_s
                ? u"%1://127.0.0.1:%2/CN=signer,DC=qkvm,DC=test?cACertificate?base?objectClass=certificationAuthority"_s
                      .arg(kind)
                      .arg(place.serverPort())
                : u"%1://127.0.0.1:%2/signer.crt"_s.arg(kind).arg(place.serverPort());
        const std::wstring wide = address.toStdWString();
        void* found = nullptr;
        // (As the chain engine asks for a signer or a revocation list: over the wire, in its time; with nobody's
        // sign-on.)
        const BOOL fetched =
            CryptRetrieveObjectByUrlW(wide.c_str(), revocationList ? CONTEXT_OID_CRL : CONTEXT_OID_CERTIFICATE,
                                      CRYPT_WIRE_ONLY_RETRIEVAL, 3000, &found, nullptr, nullptr, nullptr, nullptr);
        const DWORD why = GetLastError();
        if (found != nullptr && revocationList) {
            CertFreeCRLContext(static_cast<PCCRL_CONTEXT>(found));
        } else if (found != nullptr) {
            CertFreeCertificateContext(static_cast<PCCERT_CONTEXT>(found));
        }
        QTest::qWait(300);
        QVERIFY2(fetched == FALSE, qPrintable(address));
        QCOMPARE(reached, 0);
        const QMutexLocker locked(&seen);
        QVERIFY2(!asked.isEmpty(), qPrintable(u"The program's fetcher was not asked for %1"_s.arg(address)));
        for (const QString& one : std::as_const(asked)) {
            QVERIFY2(one.compare(address, Qt::CaseInsensitive) == 0,
                     qPrintable(u"%1 asked for %2"_s.arg(one, address)));
        }
        qInfo("%s: refused (0x%08lx), the program's fetcher asked for %s", qPrintable(address),
              static_cast<unsigned long>(why), qPrintable(asked.join(u", "_s)));
    }

    void windowsListOfRootsGoesOnWithSigningOnForbidden()
    {
        // (2-C1.) The one kind of address that goes on to Windows' own fetcher (isWindowsRootList): with signing on
        // forbidden, whatever was asked for, and nobody's sign-on handed along, though one is offered. (Here a stand-in
        // for Windows' own fetcher takes it: nothing leaves this PC.) Any other address never comes there.
        QVERIFY(core::useWindowsOwnTls());
        // (Never on past here where the fetcher in front for http is not this program's: the address asked for below
        // is Microsoft's, and Windows' own would fetch it.)
        QVERIFY2(fetcherInFrontIsThisProgramsFor("http"),
                 "The fetcher in front for http is not this program's: not asked on");
        struct Forwarded {
            QString address;
            unsigned long flags = 0;
            const void* credentials = nullptr;
        };
        struct Kept {
            QMutex mutex;
            QList<Forwarded> all;
        };
        const auto kept = std::make_shared<Kept>(); // (the first is on a thread of its own, which may be late)
        core::fetches::insteadOfWindows([kept](const QString& address, unsigned long flags, const void* credentials) {
            const QMutexLocker locked(&kept->mutex);
            kept->all.append({address, flags, credentials});
            return true;
        });
        const auto forwarded = [kept] {
            const QMutexLocker locked(&kept->mutex);
            return kept->all;
        };
        const auto standIn = qScopeGuard([] { core::fetches::insteadOfWindows({}); });
        CRYPT_PASSWORD_CREDENTIALSW password{};
        password.cbSize = sizeof(password);
        std::wstring user = L"someone";
        std::wstring secret = L"a-pass";
        password.pszUsername = user.data();
        password.pszPassword = secret.data();
        CRYPT_CREDENTIALS someones{};
        someones.cbSize = sizeof(someones);
        someones.pszCredentialsOid = CREDENTIAL_OID_PASSWORD_CREDENTIALS_W;
        someones.pvCredentials = &password;
        const auto ask = [&someones](const QString& address) {
            const std::wstring wide = address.toStdWString();
            void* found = nullptr;
            const BOOL fetched =
                CryptRetrieveObjectByUrlW(wide.c_str(), CONTEXT_OID_CERTIFICATE, CRYPT_WIRE_ONLY_RETRIEVAL, 3000,
                                          &found, nullptr, &someones, nullptr, nullptr);
            if (found != nullptr) {
                CertFreeCertificateContext(static_cast<PCCERT_CONTEXT>(found));
            }
            return fetched;
        };
        const QString roots =
            u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/authrootstl.cab"_s;
        QVERIFY(ask(roots) == FALSE); // (the stand-in fetched nothing)
        // Whether the place answers, and then what Windows asked for.
        const QList<Forwarded> both = forwarded();
        QCOMPARE(both.size(), 2);
        for (const Forwarded& one : both) {
            QCOMPARE(one.address, roots);
            QVERIFY2((one.flags & CRYPT_NO_AUTH_RETRIEVAL) != 0,
                     qPrintable(u"flags 0x%1"_s.arg(one.flags, 8, 16, QChar(u'0'))));
            QVERIFY((one.flags & CRYPT_WIRE_ONLY_RETRIEVAL) != 0); // (and what was asked for, kept)
            QVERIFY(one.credentials == nullptr);
        }
        // The place answers: that is not asked again for each file of it.
        QVERIFY(ask(roots) == FALSE);
        QCOMPARE(forwarded().size(), 3);
        QVERIFY(ask(u"http://www.microsoft.com/pkiops/certs/a.crt"_s) == FALSE);
        QCOMPARE(forwarded().size(), 3);
        // Nor a name of a certificate's own choosing in the list's folder, which is none of the files Windows asks for
        // there.
        QVERIFY(ask(u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/signer.crt"_s) == FALSE);
        QCOMPARE(forwarded().size(), 3);
    }

    void aPlaceOfWindowsListOfRootsThatDoesNotAnswerHoldsNoLinePastItsTime()
    {
        // A network without the internet, where Windows' own fetcher was about the list's name for up to 12 s while a
        // line's TLS waited: a search gives a line 1.5 s in all, and a KVM's has 4.5 s.
        QVERIFY(core::rootListWithinMs < core::Discovery::searchPace().connectWithinMs);
        QVERIFY(core::useWindowsOwnTls());
        QVERIFY2(fetcherInFrontIsThisProgramsFor("http"),
                 "The fetcher in front for http is not this program's: not asked on");
        struct Calls {
            std::atomic<int> all{0};
            std::atomic<int> passedOn{0};
            QSemaphore answer;
        };
        const auto calls = std::make_shared<Calls>(); // (the thread that asks may outlast this case)
        core::fetches::insteadOfWindows([calls](const QString&, unsigned long, const void*) {
            if (++calls->all == 1) { // whether the place answers: not for a long while
                static_cast<void>(calls->answer.tryAcquire(1, 30'000));
            } else {
                ++calls->passedOn;
            }
            return true;
        });
        const auto standIn = qScopeGuard([calls] {
            calls->answer.release();
            core::fetches::insteadOfWindows({});
        });
        QElapsedTimer took;
        took.start();
        QVERIFY(!askedForAFileOfWindowsRootList(u"disallowedcertstl.cab"_s));
        const qint64 first = took.restart();
        QVERIFY2(first >= core::rootListWithinMs - 100 && first < core::kvm::letInWithinMs,
                 qPrintable(u"%1 ms"_s.arg(first)));
        // The next list Windows asks for, and any line after: nobody waits for the same place again.
        QVERIFY(!askedForAFileOfWindowsRootList(u"authrootstl.cab"_s));
        QVERIFY(!askedForAFileOfWindowsRootList(u"pinrulesstl.cab"_s));
        const qint64 others = took.elapsed();
        QVERIFY2(others < core::rootListWithinMs, qPrintable(u"%1 ms"_s.arg(others)));
        QCOMPARE(calls->all.load(), 1);
        // It answers after all, late: from then on Windows is let through. (A root anew each time: Windows itself asks
        // no more for a while for an address that did not answer.)
        calls->answer.release();
        int root = 0;
        QTRY_VERIFY((askedForAFileOfWindowsRootList(rootOfTheList(++root)), calls->passedOn.load() > 0));
        QCOMPARE(calls->all.load(), 1 + calls->passedOn.load());
    }

    void aPlaceOfWindowsListOfRootsThatIsNotThereIsNotAskedForEachLineAnew()
    {
        // Neither where it did not answer, nor where it did and then failed after all.
        QVERIFY(core::useWindowsOwnTls());
        QVERIFY2(fetcherInFrontIsThisProgramsFor("http"),
                 "The fetcher in front for http is not this program's: not asked on");
        for (const int answers : {0, 1}) {
            const auto calls = std::make_shared<std::atomic<int>>(0);
            core::fetches::insteadOfWindows(
                [calls, answers](const QString&, unsigned long, const void*) { return ++*calls <= answers; });
            const auto standIn = qScopeGuard([] { core::fetches::insteadOfWindows({}); });
            // (Another file each time: Windows itself asks no more for a while for an address that did not answer.)
            for (int line = 1; line <= 3; ++line) {
                QVERIFY(!askedForAFileOfWindowsRootList(rootOfTheList(100 * (answers + 1) + line)));
            }
            QCOMPARE(calls->load(), 1 + answers);
        }
    }

    void onlyWindowsListOfRootsAtItsOwnAddressGoesOn_data()
    {
        QTest::addColumn<QString>("address");
        QTest::addColumn<bool>("goesOn");
        QTest::newRow("its list")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/authrootstl.cab"_s << true;
        QTest::newRow("a root of it")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/0563B8630D62D75ABBC8AB1E4BDFB5A899B24D43.crt"_s
            << true;
        QTest::newRow("its list, in capitals")
            << u"HTTP://CTLDL.WINDOWSUPDATE.COM/MSDOWNLOAD/UPDATE/V3/STATIC/TRUSTEDR/EN/AUTHROOTSTL.CAB"_s << true;
        QTest::newRow("its list of what is not trusted")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/disallowedcertstl.cab"_s
            << true;
        QTest::newRow("its rules of pins")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/pinrulesstl.cab"_s << true;
        QTest::newRow("a root of it, in small letters")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/0563b8630d62d75abbc8ab1e4bdfb5a899b24d43.crt"_s
            << true;
        QTest::newRow("its folder alone")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/"_s << false;
        // In its folder, but none of the files Windows asks for there.
        QTest::newRow("a name of a certificate's own choosing")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/signer.crt"_s << false;
        QTest::newRow("another file")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/authrootseq.txt"_s << false;
        QTest::newRow("a root, a digit short")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/0563B8630D62D75ABBC8AB1E4BDFB5A899B24D4.crt"_s
            << false;
        QTest::newRow("a root, a digit more")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/0563B8630D62D75ABBC8AB1E4BDFB5A899B24D431.crt"_s
            << false;
        QTest::newRow("a root, with what is no hex digit")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/0563B8630D62D75ABBC8AB1E4BDFB5A899B24D4G.crt"_s
            << false;
        QTest::newRow("a root, ending otherwise")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/0563B8630D62D75ABBC8AB1E4BDFB5A899B24D43.cer"_s
            << false;
        QTest::newRow("its list, with more after it")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/authrootstl.cab?x=1"_s << false;
        QTest::newRow("its list, with more in front")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/xauthrootstl.cab"_s << false;
        QTest::newRow("its list, in a folder below")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/x/authrootstl.cab"_s << false;
        QTest::newRow("its list, after a climb")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/../en/authrootstl.cab"_s
            << false;
        QTest::newRow("a climb out of it")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/../../../../../pkiops/a.crt"_s
            << false;
        QTest::newRow("over https")
            << u"https://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/a.crt"_s << false;
        QTest::newRow("at a port")
            << u"http://ctldl.windowsupdate.com:80/msdownload/update/v3/static/trustedr/en/a.crt"_s << false;
        QTest::newRow("a name in front")
            << u"http://ctldl.windowsupdate.com.example/msdownload/update/v3/static/trustedr/en/a.crt"_s << false;
        QTest::newRow("somebody at it")
            << u"http://user@ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/a.crt"_s << false;
        QTest::newRow("another folder of it")
            << u"http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/de/a.crt"_s << false;
        QTest::newRow("another host of Microsoft's") << u"http://www.microsoft.com/pkiops/certs/a.crt"_s << false;
        QTest::newRow("a device's") << u"http://192.168.1.20/signer.crt"_s << false;
        QTest::newRow("ldap") << u"ldap://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/a"_s << false;
        QTest::newRow("none") << QString() << false;
    }

    void onlyWindowsListOfRootsAtItsOwnAddressGoesOn()
    {
        QFETCH(QString, address);
        QFETCH(bool, goesOn);
        QCOMPARE(core::isWindowsRootList(address), goesOn);
    }

    void whatIsSaidOfAnAddressThatIsRefusedForItIsOneCodeOfTheProgramsOwnAndOneSentence()
    {
        const base::Error said = core::damagedTls();
        QCOMPARE(said.code, std::string("desktop:tls_damaged"));
        QCOMPARE(said.code, std::string(core::tlsDamaged));
        // (With a colon, which no word of a server's or a KVM's has.)
        QVERIFY(said.code.find(':') != std::string::npos);
        QCOMPARE(said.message,
                 std::string("This copy of qKVM is damaged and speaks to nothing over HTTPS: install qKVM "
                             "anew."));
        QCOMPARE(said.message, std::string(core::tlsDamagedSentence));
    }

    // The tests' own certificates (tools\make_testdata.ps1) that servers in many of these programs show, some beside
    // each other: Qt's servers have Windows keep their key among the user's, under the certificate's common name and in
    // place of any that is there. Two of one name with different keys, and one program would answer with the other's
    // key. (Those made by hand as a test runs have the program's name in theirs: certificates_by_hand.h.)
    void noTwoOfTheTestsCertificatesHaveOneNameAndDifferentKeys()
    {
        QHash<QString, QByteArray> keyOf;
        const QDir folder(QStringLiteral(QKVM_TESTDATA "/tls"));
        const QStringList files = folder.entryList({u"*.crt"_s}, QDir::Files);
        QVERIFY(files.size() > 2);
        for (const QString& file : files) {
            const QSslCertificate certificate = StandIn::certificateIn(folder.filePath(file));
            const QStringList names = certificate.subjectInfo(QSslCertificate::CommonName);
            QVERIFY2(names.size() == 1 && !names.constFirst().isEmpty(), qPrintable(file));
            const QByteArray key = certificate.publicKey().toDer();
            QVERIFY2(!key.isEmpty(), qPrintable(file));
            const QString name = names.constFirst().toLower();
            QVERIFY2(keyOf.value(name, key) == key, qPrintable(file + u": another key under the name "_s + name));
            keyOf.insert(name, key);
        }
    }
};

QTEST_GUILESS_MAIN(TestTls)

#include "test_tls.moc"
