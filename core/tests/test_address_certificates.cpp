// Whom a certificate has to be made out to where the address is an IPv6 address, on every kind of line that goes by
// Windows' word (kvm_certificate.h: nobodysName, objectedTo): one of its IP entries has to be that very address. And
// that nothing is otherwise than it was at an address of four and at a name. Asked at this PC's own addresses, ::1 and
// 127.0.0.1, of a server whose maker is trusted for as long as a case runs.
//
// The certificates are signed here by Windows, with a maker's key that is in this program's memory alone; the server's
// own key is tls\comet's (tools/make_testdata.ps1).

#include <algorithm>
#include <atomic>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QCryptographicHash>
#include <QFile>
#include <QHostAddress>
#include <QNetworkRequest>
#include <QPointer>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <qkvm/core/device_asker.h>
#include <qkvm/core/device_line.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/kvmd_console_line.h>
#include <qkvm/core/live_link.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/server_client.h>
#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/vnc_device.h>

#include "stand_in.h"
#include "turns_of_this_thread.h"

#include <qt_windows.h>

#include <ncrypt.h>
#include <wincrypt.h>

using namespace qkvm::core;
using namespace qkvm::core::testing;
using namespace Qt::StringLiterals;

namespace {

// Windows' structures take what they only read as if they wrote to it.
template <typename What>
What* onlyRead(const What* what)
{
    return const_cast<What*>(what); // NOLINT(cppcoreguidelines-pro-type-const-cast)
}

// Whom a certificate is made out to: its common name (none: it has none), its DNS entries and its IP entries.
struct Whom {
    QStringList commonNames;
    QStringList names;
    QStringList addresses;
};

// Something of Windows' as DER. Empty where Windows makes nothing of it.
QByteArray written(const char* kind, const void* what)
{
    DWORD size = 0;
    if (CryptEncodeObjectEx(X509_ASN_ENCODING, kind, what, 0, nullptr, nullptr, &size) == FALSE) {
        return {};
    }
    QByteArray der(static_cast<qsizetype>(size), '\0');
    const BOOL made = CryptEncodeObjectEx(X509_ASN_ENCODING, kind, what, 0, nullptr, der.data(), &size);
    return made == FALSE ? QByteArray() : der.left(static_cast<qsizetype>(size));
}

CRYPT_DATA_BLOB blobOf(QByteArray& bytes)
{
    return {static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(bytes.data())};
}

// A maker of certificates that is in no store of this PC.
class Maker {
public:
    Maker()
    {
        DWORD bits = 2048;
        if (NCryptOpenStorageProvider(&m_provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS ||
            NCryptCreatePersistedKey(m_provider, &m_key, NCRYPT_RSA_ALGORITHM, nullptr, 0, 0) != ERROR_SUCCESS ||
            NCryptSetProperty(m_key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&bits), sizeof(bits), 0) !=
                ERROR_SUCCESS ||
            NCryptFinalizeKey(m_key, 0) != ERROR_SUCCESS) {
            return;
        }
        DWORD size = 0;
        CryptExportPublicKeyInfo(m_key, CERT_NCRYPT_KEY_SPEC, X509_ASN_ENCODING, nullptr, &size);
        QByteArray room(static_cast<qsizetype>(size), '\0');
        auto* const its = reinterpret_cast<CERT_PUBLIC_KEY_INFO*>(room.data());
        if (CryptExportPublicKeyInfo(m_key, CERT_NCRYPT_KEY_SPEC, X509_ASN_ENCODING, its, &size) == FALSE) {
            return;
        }
        CERT_BASIC_CONSTRAINTS2_INFO signs{TRUE, FALSE, 0};
        QByteArray constraints = written(X509_BASIC_CONSTRAINTS2, &signs);
        std::vector<CERT_EXTENSION> extensions{{onlyRead(szOID_BASIC_CONSTRAINTS2), TRUE, blobOf(constraints)}};
        m_certificate = made(called({u"qKVM test maker of addresses"_s}), *its, extensions);
    }
    ~Maker()
    {
        if (m_key != 0) {
            NCryptFreeObject(m_key);
        }
        if (m_provider != 0) {
            NCryptFreeObject(m_provider);
        }
    }
    Maker(const Maker&) = delete;
    Maker& operator=(const Maker&) = delete;
    Maker(Maker&&) = delete;
    Maker& operator=(Maker&&) = delete;

    const QSslCertificate& certificate() const { return m_certificate; }

    // For a server that has tls\comet's key: that certificate is called "localhost" as some of these are, and what is
    // called the same has one key (certificates_by_hand.h). `policiesNobodyReads`: and with something for its policies
    // that is none, which Windows objects to without naming a certificate.
    QSslCertificate certifies(const Whom& whom, bool policiesNobodyReads = false) const
    {
        const QByteArray comet = StandIn::certificateIn(QStringLiteral(QKVM_TESTDATA "/tls/comet.crt")).toDer();
        const CERT_CONTEXT* const its = CertCreateCertificateContext(
            X509_ASN_ENCODING, reinterpret_cast<const BYTE*>(comet.constData()), static_cast<DWORD>(comet.size()));
        if (its == nullptr) {
            return QSslCertificate();
        }
        std::vector<CERT_ALT_NAME_ENTRY> entries;
        for (const QString& name : whom.names) {
            CERT_ALT_NAME_ENTRY entry{};
            entry.dwAltNameChoice = CERT_ALT_NAME_DNS_NAME;
            entry.pwszDNSName = onlyRead(reinterpret_cast<const wchar_t*>(name.utf16()));
            entries.push_back(entry);
        }
        std::vector<QByteArray> bytes;
        for (const QString& address : whom.addresses) {
            const QHostAddress is(address);
            const quint32 four = qToBigEndian(is.toIPv4Address());
            const Q_IPV6ADDR six = is.toIPv6Address();
            bytes.push_back(is.protocol() == QAbstractSocket::IPv4Protocol
                                ? QByteArray(reinterpret_cast<const char*>(&four), sizeof(four))
                                : QByteArray(reinterpret_cast<const char*>(six.c), sizeof(six.c)));
        }
        for (QByteArray& address : bytes) {
            CERT_ALT_NAME_ENTRY entry{};
            entry.dwAltNameChoice = CERT_ALT_NAME_IP_ADDRESS;
            entry.IPAddress = blobOf(address);
            entries.push_back(entry);
        }
        const CERT_ALT_NAME_INFO all{static_cast<DWORD>(entries.size()), entries.data()};
        QByteArray names = written(X509_ALTERNATE_NAME, &all);
        QByteArray aNumber("\x02\x01\x05");
        std::vector<CERT_EXTENSION> extensions{{onlyRead(szOID_SUBJECT_ALT_NAME2), FALSE, blobOf(names)}};
        if (policiesNobodyReads) {
            extensions.push_back({onlyRead(szOID_CERT_POLICIES), FALSE, blobOf(aNumber)});
        }
        QSslCertificate certificate = made(called(whom.commonNames), its->pCertInfo->SubjectPublicKeyInfo, extensions);
        CertFreeCertificateContext(its);
        return certificate;
    }

private:
    // A name that says whose it is, and the common names (Windows takes such a string in 16 bits a letter, and writes
    // it as UTF-8).
    static QByteArray called(const QStringList& commonNames)
    {
        // (Qt tells the last one first.)
        QStringList all = commonNames;
        all.append(u"qKVM tests"_s);
        std::ranges::reverse(all);
        std::vector<CERT_RDN_ATTR> attributes;
        attributes.reserve(static_cast<std::size_t>(all.size()));
        for (const QString& one : all) {
            const char* const what = attributes.empty() ? szOID_ORGANIZATION_NAME : szOID_COMMON_NAME;
            attributes.push_back(
                {onlyRead(what),
                 CERT_RDN_UTF8_STRING,
                 {static_cast<DWORD>(one.size() * 2), reinterpret_cast<BYTE*>(onlyRead(one.utf16()))}});
        }
        std::vector<CERT_RDN> each;
        each.reserve(attributes.size());
        for (CERT_RDN_ATTR& one : attributes) {
            each.push_back({1, &one});
        }
        const CERT_NAME_INFO name{static_cast<DWORD>(each.size()), each.data()};
        return written(X509_NAME, &name);
    }

    QSslCertificate made(QByteArray subject, const CERT_PUBLIC_KEY_INFO& key,
                         std::vector<CERT_EXTENSION>& extensions) const
    {
        if (subject.isEmpty() || extensions.front().Value.cbData == 0) {
            return QSslCertificate();
        }
        static int count = 0;
        int serial = ++count;
        QByteArray issuer = m_certificate.isNull() ? subject : called({u"qKVM test maker of addresses"_s});
        CERT_INFO info{};
        info.dwVersion = CERT_V3;
        info.SerialNumber = {sizeof(serial), reinterpret_cast<BYTE*>(&serial)};
        info.SignatureAlgorithm.pszObjId = onlyRead(szOID_RSA_SHA256RSA);
        info.Issuer = blobOf(issuer);
        info.Subject = blobOf(subject);
        ULARGE_INTEGER now{};
        FILETIME time{};
        GetSystemTimeAsFileTime(&time);
        now.LowPart = time.dwLowDateTime;
        now.HighPart = time.dwHighDateTime;
        constexpr ULONGLONG aDay = 24ULL * 60 * 60 * 10'000'000;
        const auto at = [](ULONGLONG when) {
            return FILETIME{static_cast<DWORD>(when & 0xffffffffU), static_cast<DWORD>(when >> 32U)};
        };
        info.NotBefore = at(now.QuadPart - (3 * aDay));
        info.NotAfter = at(now.QuadPart + (300 * aDay));
        info.SubjectPublicKeyInfo = key;
        info.cExtension = static_cast<DWORD>(extensions.size());
        info.rgExtension = extensions.data();
        CRYPT_ALGORITHM_IDENTIFIER how{onlyRead(szOID_RSA_SHA256RSA), {}};
        DWORD size = 0;
        CryptSignAndEncodeCertificate(m_key, CERT_NCRYPT_KEY_SPEC, X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info,
                                      &how, nullptr, nullptr, &size);
        QByteArray der(static_cast<qsizetype>(size), '\0');
        if (CryptSignAndEncodeCertificate(m_key, CERT_NCRYPT_KEY_SPEC, X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info,
                                          &how, nullptr, reinterpret_cast<BYTE*>(der.data()), &size) == FALSE) {
            return QSslCertificate();
        }
        return QSslCertificate(der.left(static_cast<qsizetype>(size)), QSsl::Der);
    }

    NCRYPT_PROV_HANDLE m_provider = 0;
    NCRYPT_KEY_HANDLE m_key = 0;
    QSslCertificate m_certificate;
};

// While one of these is there, the program's lines trust what this maker signed, as they trust what the makers that
// Windows knows signed.
class VouchedFor {
public:
    explicit VouchedFor(const QSslCertificate& maker) : m_before(QSslConfiguration::defaultConfiguration())
    {
        QSslConfiguration with = m_before;
        with.addCaCertificate(maker);
        QSslConfiguration::setDefaultConfiguration(with);
    }
    ~VouchedFor() { QSslConfiguration::setDefaultConfiguration(m_before); }
    VouchedFor(const VouchedFor&) = delete;
    VouchedFor& operator=(const VouchedFor&) = delete;
    VouchedFor(VouchedFor&&) = delete;
    VouchedFor& operator=(VouchedFor&&) = delete;

private:
    QSslConfiguration m_before;
};

// An address of this PC's own whose lines go on to 127.0.0.1, at the port `to` as it stands when they do: at once, or,
// where they are held, as the test lets them.
class Way : public QObject {
public:
    explicit Way(const QHostAddress& at) : m_there(m_door.listen(at, 0))
    {
        connect(&m_door, &QTcpServer::pendingConnectionAvailable, this, [this] {
            while (QTcpSocket* const caller = m_door.nextPendingConnection()) {
                caller->setParent(this);
                m_waiting.append(caller);
                if (!holds) {
                    letThrough();
                }
            }
        });
    }
    ~Way() override
    {
        // (Each end of a line says goodbye to the other as it goes: not here, where both go.)
        for (QTcpSocket* const one : findChildren<QTcpSocket*>()) {
            one->disconnect();
        }
    }
    Way(const Way&) = delete;
    Way& operator=(const Way&) = delete;
    Way(Way&&) = delete;
    Way& operator=(Way&&) = delete;

    bool isThere() const { return m_there; }
    // (`host`: by another name than the address it listens at.)
    QString address(QString host = {}) const
    {
        if (host.isEmpty()) {
            host = m_door.serverAddress().toString();
        }
        host.replace(u'%', u"%25"_s); // (a zone, as an address has it)
        return u"https://%1:%2"_s.arg(host.contains(u':') ? u'[' + host + u']' : host).arg(m_door.serverPort());
    }
    qsizetype waiting() const { return m_waiting.size(); }
    void letThrough()
    {
        for (const QPointer<QTcpSocket>& caller : std::exchange(m_waiting, {})) {
            if (caller != nullptr) {
                goesOn(caller);
            }
        }
    }

    quint16 to = 0;
    bool holds = false;
    QByteArray said; // all that callers said

private:
    void goesOn(QTcpSocket* caller)
    {
        auto* const onward = new QTcpSocket(this); // NOLINT(cppcoreguidelines-owning-memory): this one's child
        const auto on = [this, caller, onward] {
            const QByteArray part = caller->readAll();
            said += part;
            onward->write(part);
        };
        connect(caller, &QTcpSocket::readyRead, onward, on);
        connect(onward, &QTcpSocket::readyRead, caller, [caller, onward] { caller->write(onward->readAll()); });
        connect(caller, &QTcpSocket::disconnected, onward, [onward] { onward->disconnectFromHost(); });
        connect(onward, &QTcpSocket::disconnected, caller, [caller] { caller->disconnectFromHost(); });
        connect(onward, &QTcpSocket::connected, caller, on);
        onward->connectToHost(QHostAddress::LocalHost, to);
    }

    QTcpServer m_door;
    bool m_there = false;
    QList<QPointer<QTcpSocket>> m_waiting;
};

// What goes by Windows' word somewhere, or by the certificate it is known by.
enum class Kind {
    DeviceQuestions,  // DeviceAsker: kvmd, JetKVM, Redfish, Proxmox and AMT over TLS
    DeviceWebsocket,  // DeviceLine, which is every screen's and every console's line too, and VNC's over TLS
    ServerQuestions,  // ServerClient
    ServerWebsocket,  // LiveLink
    TheLookAtAKvm,    // KvmProbe
    TheLookAsKnown,   // KvmProbe, held to Windows' word: whether a KVM of the wall is still the one it was
    TheLookAtAVncSet, // vnc::askCertificate
};

struct Came {
    bool trusted = false; // of the two looks: whether Windows is said to trust what was shown for the address
    QByteArray shown;     // the certificate that is told of (of the lines that tell it)
    std::string why;      // of the lines: why not, where they were not let in
    std::string said;     // and in which words, of those that tell it so
};

// One of these, to an address, until it is let in or over. (Whether it said anything there is for the server to tell.)
Came goes(Kind kind, const QString& address, const QByteArray& knownBy = {})
{
    Came came;
    bool over = false;
    const auto done = [&over] { return over; };
    if (kind == Kind::DeviceQuestions) {
        DeviceAsker asker(DeviceAsker::Where{QUrl(address), !knownBy.isEmpty(), knownBy},
                          DeviceAsker::Times{10'000, 10'000, 10'000}, "auth_token"_ba);
        DeviceAsker::Ask ask;
        ask.path = u"/what"_s;
        ask.largest = 1000;
        asker.send(ask, "kept", [&](const auto& answer) {
            came.why = answer ? std::string() : answer.error().code;
            came.said = answer ? std::string() : answer.error().message;
            over = true;
        });
        turnUntil(done, 30'000);
        came.shown = asker.shownCertificate();
    } else if (kind == Kind::DeviceWebsocket) {
        DeviceLine::Where where;
        where.address = QUrl(address);
        where.asking = "/ws";
        where.withoutCookie = true;
        where.knownByCertificate = !knownBy.isEmpty();
        where.certificate = knownBy;
        DeviceLine line(where, DeviceLine::Limits());
        QObject::connect(&line, &DeviceLine::letIn, &line, [&over] { over = true; });
        QObject::connect(&line, &DeviceLine::ended, &line, [&](DeviceLine::End why) {
            came.why = why == DeviceLine::End::CertificateUntrusted ? std::string("untrusted")
                                                                    : std::to_string(static_cast<int>(why));
            over = true;
        });
        line.open();
        turnUntil(done, 30'000);
    } else if (kind == Kind::ServerQuestions) {
        ServerClient client;
        if (!client.setAddress(address)) {
            return came;
        }
        client.setKnownCertificate(knownBy);
        client.askHealth([&](const auto& answer) {
            came.why = answer ? std::string() : answer.error().code;
            came.said = answer ? std::string() : answer.error().message;
            over = true;
        });
        turnUntil(done, 30'000);
        came.shown = client.shownCertificate();
    } else if (kind == Kind::ServerWebsocket) {
        QUrl live(address + u"/api/v1/live"_s);
        live.setScheme(u"wss"_s);
        LiveLink link(QNetworkRequest(live), "a-pass"_ba, Live::Need{}, knownBy, LiveLink::Watch{});
        QObject::connect(&link, &Live::closed, &link, [&](const QString& code, const QString& message) {
            came.why = code.toStdString();
            came.said = message.toStdString();
            over = true;
        });
        turnUntil([&] { return over || link.isOpen(); }, 30'000);
        over = over || link.isOpen();
    } else if (kind == Kind::TheLookAtAKvm) {
        KvmProbe probe;
        probe.ask(QUrl(address), [&](const KvmProbe::Found& found) {
            came.trusted = found.trustedByWindows;
            came.shown = found.shown;
            over = true;
        });
        turnUntil(done, 30'000);
    } else if (kind == Kind::TheLookAsKnown) {
        KvmProbe probe;
        probe.askAsKnown(QUrl(address), KvmProbe::Known{}, [&](const KvmProbe::Found& found) {
            came.trusted = !found.refused;
            came.shown = found.shown;
            over = true;
        });
        turnUntil(done, 30'000);
    } else {
        QObject here;
        QString vncs = address;
        vncs.replace(u"https://"_s, u"vncs://"_s);
        vnc::askCertificate(vncs, 20'000, &here, [&](const auto& answer) {
            came.trusted = answer && answer.value().trustedByWindows;
            came.shown = answer ? answer.value().sha256 : QByteArray();
            over = true;
        });
        turnUntil(done, 30'000);
    }
    if (!over) {
        came.why = "never over";
    }
    return came;
}

const QHostAddress ofFour(QHostAddress::LocalHost);
const QHostAddress ofSix(QHostAddress::LocalHostIPv6);
constexpr const char* noneOfSix = "this PC has no IPv6 address of its own (::1): nothing was tried at one here";

// How many were asked anything there: a question, or to be made a websocket.
qsizetype heardBy(const StandIn& stand)
{
    return stand.asked.size() + stand.live.lines;
}

} // namespace

class TestAddressCertificates : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY(useWindowsOwnTls());
        QVERIFY(!m_maker.certificate().isNull());
        QVERIFY(m_files.isValid());
    }

    void onlyWhomItIsMadeOutTo_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("host");
        QTest::addColumn<QStringList>("commonNames");
        QTest::addColumn<QStringList>("names");
        QTest::addColumn<QStringList>("addresses");
        QTest::addColumn<bool>("taken");
        const QStringList jane = {u"Jane Doe"_s};
        const QStringList other = {u"other.example"_s};
        const QString four = u"127.0.0.1"_s;
        const QString six = u"::1"_s;
        const std::initializer_list<std::pair<Kind, const char*>> kinds = {
            {Kind::DeviceQuestions, "a device's questions"},     {Kind::DeviceWebsocket, "a device's websocket"},
            {Kind::ServerQuestions, "a server's questions"},     {Kind::ServerWebsocket, "a server's websocket"},
            {Kind::TheLookAtAKvm, "the look at a KVM"},          {Kind::TheLookAsKnown, "the look at one of the wall"},
            {Kind::TheLookAtAVncSet, "the look at a VNC server"}};
        for (const auto& [kind, called] : kinds) {
            const auto row = [&, kind = kind, called = called](const QString& host, const char* what,
                                                               const QStringList& commonNames, const QStringList& names,
                                                               const QStringList& addresses, bool taken) {
                QTest::addRow("%s, %s, %s", called, qPrintable(host), what)
                    << static_cast<int>(kind) << host << commonNames << names << addresses << taken;
            };
            for (const QString& host : {six, four}) {
                row(host, "another name, in words", jane, other, {}, false);
                // (Beside one that is none of it: the stand-in shows no certificate whose first is empty, or that has
                // none. onlyTheNameIsPassedOver has those.)
                row(host, "another name, and an empty one", {u"other.example"_s, u""_s}, other, {}, false);
                row(host, "another name, as most have it", other, other, {}, false);
                row(host, "another name, any before it", {u"*.other.example"_s}, {u"*.other.example"_s}, {}, false);
                row(host, "words among its names", other, jane, {}, false);
                row(host, "another address", {u"2001:db8::5"_s}, {}, {u"192.168.1.5"_s, u"2001:db8::5"_s}, false);
                row(host, "the other of the two", jane, {}, {host == six ? four : six}, false);
                row(host, "that address", jane, other, {u"192.168.1.5"_s, host}, true);
            }
            // (What reads as an address and is none: a name. At one of four Qt goes by it, before as now; many who make
            // their own certificates write them so.)
            row(six, "that address as its common name", {six}, other, {}, false);
            row(six, "that address among its names", other, {six}, {}, false);
            row(four, "that address as its common name", {four}, other, {}, true);
            row(four, "that address among its names", other, {four}, {}, true);
            // The one of four, written as one of six.
            row(u"::ffff:127.0.0.1"_s, "that address", jane, other, {four}, true);
            row(u"::ffff:127.0.0.1"_s, "that address, written so too", jane, other, {u"::ffff:127.0.0.1"_s}, true);
            row(u"::ffff:127.0.0.1"_s, "another name, in words", jane, other, {}, false);
            row(u"::ffff:127.0.0.1"_s, "the other of the two", jane, other, {six}, false);
            // And at a name.
            row(u"localhost"_s, "that name", jane, {u"other.example"_s, u"localhost"_s}, {}, true);
            row(u"localhost"_s, "that name as its common one", {u"localhost"_s}, {}, {six}, true);
            row(u"localhost"_s, "its addresses alone", jane, other, {four, six}, false);
        }
    }
    void onlyWhomItIsMadeOutTo()
    {
        QFETCH(const int, kind);
        QFETCH(const QString, host);
        QFETCH(const QStringList, commonNames);
        QFETCH(const QStringList, names);
        QFETCH(const QStringList, addresses);
        QFETCH(const bool, taken);
        const QSslCertificate shown = m_maker.certifies({commonNames, names, addresses});
        QCOMPARE(shown.subjectInfo(QSslCertificate::CommonName), commonNames);
        QCOMPARE(shown.subjectAlternativeNames().count(QSsl::DnsEntry), names.size());
        QCOMPARE(shown.subjectAlternativeNames().count(QSsl::IpAddressEntry), addresses.size());
        StandIn stand([](const Asked& /*asked*/) { return Answered(200, "{}"); }, filesOf(shown));
        QVERIFY(stand.isListening());
        const bool six = host == u"::1";
        Way way(six ? ofSix : ofFour);
        if (six && !way.isThere()) {
            QSKIP(noneOfSix);
        }
        QVERIFY(way.isThere());
        way.to = stand.serverPort();
        const VouchedFor trusted(m_maker.certificate());
        const Came came = goes(static_cast<Kind>(kind), way.address(host));
        QVERIFY2(came.why != "never over", came.why.c_str());
        const QByteArray sha256 = shown.digest(QCryptographicHash::Sha256);
        if (kind == static_cast<int>(Kind::TheLookAtAKvm) || kind == static_cast<int>(Kind::TheLookAsKnown) ||
            kind == static_cast<int>(Kind::TheLookAtAVncSet)) {
            // (A look says nothing secret, and tells what it saw: whoever adds the device is asked about it.)
            QCOMPARE(came.trusted, taken);
            QCOMPARE(came.shown, sha256);
            return;
        }
        QVERIFY2((heardBy(stand) > 0) == taken, came.why.c_str());
        if (!taken) {
            // Told as any certificate Windows does not trust is, and which it was (of those that tell it).
            const std::string why = kind == static_cast<int>(Kind::DeviceQuestions) ? "cert_invalid"
                                    : kind == static_cast<int>(Kind::DeviceWebsocket)
                                        ? "untrusted"
                                        : ServerClient::certificateUnknown;
            QCOMPARE(came.why, why);
            if (kind == static_cast<int>(Kind::DeviceQuestions) || kind == static_cast<int>(Kind::ServerQuestions)) {
                QCOMPARE(came.shown, sha256);
            }
        }
    }

    // A name whose lines go to one address of its own is judged by that name, and not by the address.
    void aNameHeldToAnAddressIsJudgedByTheName_data()
    {
        QTest::addColumn<QStringList>("names");
        QTest::addColumn<QStringList>("addresses");
        QTest::addColumn<bool>("taken");
        QTest::newRow("that name") << QStringList{u"localhost"_s} << QStringList() << true;
        QTest::newRow("the address") << QStringList{u"other.example"_s} << QStringList{u"::1"_s} << false;
        QTest::newRow("neither") << QStringList{u"other.example"_s} << QStringList() << false;
    }
    void aNameHeldToAnAddressIsJudgedByTheName()
    {
        QFETCH(const QStringList, names);
        QFETCH(const QStringList, addresses);
        QFETCH(const bool, taken);
        StandIn stand([](const Asked& /*asked*/) { return Answered(200, "{}"); },
                      filesOf(m_maker.certifies({{u"Jane Doe"_s}, names, addresses})));
        Way way(ofSix);
        if (!way.isThere()) {
            QSKIP(noneOfSix);
        }
        way.to = stand.serverPort();
        const VouchedFor trusted(m_maker.certificate());
        const QUrl address(way.address(u"localhost"_s));
        DeviceAsker asker(DeviceAsker::Where{address, false, {}}, DeviceAsker::Times{10'000, 10'000, 10'000},
                          "auth_token"_ba);
        QVERIFY(asker.onlyTo(ofSix).ok());
        DeviceAsker::Ask ask;
        ask.path = u"/what"_s;
        ask.largest = 1000;
        std::optional<bool> answered;
        asker.send(ask, "kept", [&answered](const auto& answer) { answered = answer.ok(); });
        QTRY_VERIFY_WITH_TIMEOUT(answered.has_value(), 30'000);
        QCOMPARE(*answered, taken);
        QCOMPARE(stand.asked.size(), taken ? 1 : 0);
        DeviceLine::Where where;
        where.address = address;
        where.asking = "/ws";
        where.withoutCookie = true;
        where.at = ofSix;
        DeviceLine line(where, DeviceLine::Limits());
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_VERIFY_WITH_TIMEOUT(in.size() + ended.size() > 0, 30'000);
        QCOMPARE(in.size(), taken ? 1 : 0);
        QCOMPARE(stand.live.lines, taken ? 1 : 0);
        std::optional<bool> trustedThere;
        KvmProbe probe;
        probe.askForAJetKvm(
            address, [&trustedThere](const KvmProbe::Found& found) { trustedThere = found.trustedByWindows; }, ofSix);
        QTRY_VERIFY_WITH_TIMEOUT(trustedThere.has_value(), 30'000);
        QCOMPARE(*trustedThere, taken);
    }

    // One that a person looked at and kept is let in by that, whoever it is made out to, and another is not.
    void theOneKeptIsLetIn_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("six");
        for (const bool six : {true, false}) {
            const char* const at = six ? "::1" : "127.0.0.1";
            QTest::addRow("a device's questions, %s", at) << static_cast<int>(Kind::DeviceQuestions) << six;
            QTest::addRow("a device's websocket, %s", at) << static_cast<int>(Kind::DeviceWebsocket) << six;
            QTest::addRow("a server's questions, %s", at) << static_cast<int>(Kind::ServerQuestions) << six;
            QTest::addRow("a server's websocket, %s", at) << static_cast<int>(Kind::ServerWebsocket) << six;
        }
    }
    void theOneKeptIsLetIn()
    {
        QFETCH(const int, kind);
        QFETCH(const bool, six);
        const QSslCertificate shown = m_maker.certifies({{u"Jane Doe"_s}, {u"other.example"_s}, {}});
        StandIn stand([](const Asked& /*asked*/) { return Answered(200, "{}"); }, filesOf(shown));
        Way way(six ? ofSix : ofFour);
        if (six && !way.isThere()) {
            QSKIP(noneOfSix);
        }
        way.to = stand.serverPort();
        goes(static_cast<Kind>(kind), way.address(), QByteArray(32, 'x'));
        QCOMPARE(heardBy(stand), 0);
        goes(static_cast<Kind>(kind), way.address(), shown.digest(QCryptographicHash::Sha256));
        QVERIFY(heardBy(stand) > 0);
    }

    // One that was kept, and that somebody else signed whom Windows objects to, is not let in for being kept
    // (kvm::Objected::BySigner). What is said then is what helps there: to have Windows trust its maker, and at an IPv6
    // address to have it made out to that as well, or to go by the name. The same words wherever it is said.
    // (The tests' own server sends no signer's certificate along. An objection that names no certificate at all is
    // judged as one that names another.)
    void whatHelpsWhereSomebodySignedTheOneKept_data()
    {
        const QString trustIt = u"certificate was signed by a maker of certificates that Windows does not know. Have "
                                "Windows trust that maker, and "_s;
        const QString atSix = u"certificate was signed by a maker of certificates, so it cannot be trusted by itself: "
                              "Windows has to trust that maker, and the certificate has to have this IPv6 address in "
                              "it. If it has not, use the "_s;
        const QString device = u"The device's "_s + trustIt + u"the device is let in by that."_s;
        const QString server = u"This qKVM's "_s + trustIt + u"this qKVM is let in by that."_s;
        QTest::addColumn<QString>("host");
        QTest::addColumn<QString>("ofADevice");
        QTest::addColumn<QString>("ofAServer");
        QTest::newRow("::1") << u"::1"_s
                             << u"The device's "_s + atSix +
                                    u"device's name as the address, or give the device a certificate with the address "
                                    "in it."_s
                             << u"This qKVM's "_s + atSix +
                                    u"server's name as the address, or give the server a certificate with the address "
                                    "in it."_s;
        QTest::newRow("127.0.0.1") << u"127.0.0.1"_s << device << server;
        QTest::newRow("localhost") << u"localhost"_s << device << server;
    }
    void whatHelpsWhereSomebodySignedTheOneKept()
    {
        QFETCH(const QString, host);
        QFETCH(const QString, ofADevice);
        QFETCH(const QString, ofAServer);
        const QSslCertificate shown =
            m_maker.certifies({{u"a KVM"_s}, {u"localhost"_s}, {u"127.0.0.1"_s, u"::1"_s}}, true);
        QVERIFY(!shown.isNull());
        StandIn stand([](const Asked& /*asked*/) { return Answered(200, "{}"); }, filesOf(shown));
        QVERIFY(stand.isListening());
        const bool six = host == u"::1";
        Way way(six ? ofSix : ofFour);
        if (six && !way.isThere()) {
            QSKIP(noneOfSix);
        }
        way.to = stand.serverPort();
        const QString address = way.address(host);
        const QByteArray kept = shown.digest(QCryptographicHash::Sha256);
        const Came questions = goes(Kind::DeviceQuestions, address, kept);
        QCOMPARE(questions.why, "cert_invalid");
        QCOMPARE(QString::fromStdString(questions.said), ofADevice);
        const Came asked = goes(Kind::ServerQuestions, address, kept);
        QCOMPARE(asked.why, ServerClient::certificateSignerUnknown);
        QCOMPARE(QString::fromStdString(asked.said), ofAServer);
        const Came live = goes(Kind::ServerWebsocket, address, kept);
        QCOMPARE(live.why, ServerClient::certificateSignerUnknown);
        QCOMPARE(QString::fromStdString(live.said), ofAServer);
        // A KVM's line for keyboard and mouse.
        KvmdConsoleLine::Where console;
        console.address = QUrl(address);
        console.cookie = "auth_token=" + QByteArray(64, 'a');
        console.knownByCertificate = true;
        console.certificate = kept;
        const KvmdConsoleLine line(console);
        const QSignalSpy closed(&line, &KvmdConsoleLine::closed);
        QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 20'000);
        QCOMPARE(closed.first().first().toString(), u"cert_invalid"_s);
        QCOMPARE(closed.first().at(1).toString(), ofADevice);
        // A VNC server's card.
        const auto pacing = std::make_shared<SignInPacing>();
        VncDevice::Pace pace;
        pace.pacing = pacing;
        VncDevice vnc({QString(address).replace(u"https://"_s, u"vncs://"_s), true, kept}, u"secret"_s, pace);
        // (Looked at until it says so: a PC that stands still for a quarter of a second ends the line of a look,
        // DeviceLine::Limits::lateAfterMs, and the next look has one of its own.)
        QString before;
        QVERIFY2(QTest::qWaitFor(
                     [&vnc, &before] {
                         vnc.look();
                         const QString said = vnc.status().errorCode;
                         if (said != before && said != u"cert_invalid"_s) {
                             qInfo().noquote() << "begun anew: a look said" << said;
                         }
                         before = said;
                         return said == u"cert_invalid"_s;
                     },
                     20'000),
                 qPrintable(vnc.status().errorCode));
        QCOMPARE(vnc.status().errorMessage, ofADevice);
        // And the wall's own words, before a KVM of its has said what it is.
        KvmProbe::Found found;
        found.refused = kvm::Objected::BySigner;
        const qkvm::base::Error wall = LocalWall::notTheKvm(found, u"kvmd"_s, kvm::AskedAt::ItsAddress, host);
        QCOMPARE(wall.code, "cert_invalid");
        QCOMPARE(QString::fromStdString(wall.message), ofADevice);
        QCOMPARE(heardBy(stand), 0);
    }

    // A line that Qt began for a question which then went on another comes up with nobody to look at it, and the next
    // question goes on it: it is held to the address as well.
    void aLineNobodyLookedAtIsHeldToItToo_data()
    {
        QTest::addColumn<bool>("server");
        QTest::addColumn<bool>("six");
        for (const bool six : {true, false}) {
            QTest::addRow("a device's questions, %s", six ? "::1" : "127.0.0.1") << false << six;
            QTest::addRow("a server's questions, %s", six ? "::1" : "127.0.0.1") << true << six;
        }
    }
    void aLineNobodyLookedAtIsHeldToItToo()
    {
        QFETCH(const bool, server);
        QFETCH(const bool, six);
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        const auto answers = [hold](const Asked& /*asked*/) {
            Answered answer(200, R"({"ok": true})");
            answer.held = hold;
            return answer;
        };
        const QString itself = six ? u"::1"_s : u"127.0.0.1"_s;
        const QSslCertificate right = m_maker.certifies({{u"Jane Doe"_s}, {}, {itself}});
        const QSslCertificate wrong = m_maker.certifies({{u"Jane Doe"_s}, {u"other.example"_s}, {}});
        StandIn device(answers, filesOf(right));
        StandIn another(answers, filesOf(wrong));
        device.keepsLines = true;
        another.keepsLines = true;
        Way way(six ? ofSix : ofFour);
        if (six && !way.isThere()) {
            QSKIP(noneOfSix);
        }
        way.to = device.serverPort();
        const VouchedFor trusted(m_maker.certificate());
        DeviceAsker asker(DeviceAsker::Where{QUrl(way.address()), false, {}},
                          DeviceAsker::Times{10'000, 10'000, 10'000}, "auth_token"_ba);
        ServerClient client;
        QVERIFY(client.setAddress(way.address()));
        int asked = 0;
        int over = 0;
        const auto asks = [&] {
            ++asked;
            if (server) {
                client.askHealth([&over](const auto& /*answer*/) { ++over; });
                return;
            }
            DeviceAsker::Ask ask;
            ask.path = u"/what"_s;
            ask.largest = 1000;
            asker.send(ask, "kept", [&over](const auto& /*answer*/) { ++over; });
        };
        // One is out on the first line, and a second line is begun for the next one, which goes on the first after all.
        hold->store(true);
        asks();
        QTRY_VERIFY(heardBy(device) > 0);
        way.holds = true;
        asks();
        QTRY_COMPARE(way.waiting(), 1);
        hold->store(false);
        QTRY_COMPARE(over, asked);
        // It comes up at somebody else's, who shows a certificate for another name.
        way.to = another.serverPort();
        way.letThrough();
        way.holds = false;
        way.to = device.serverPort();
        QTRY_VERIFY(another.lines > 0 || way.waiting() == 0);
        TurnsOfThisThread turns;
        turns.wait(500); // (up, or fallen: the case is about either)
        // Two at once: one on each line, were both there.
        const qsizetype before = heardBy(device);
        const int overBefore = over;
        hold->store(true);
        asks();
        asks();
        // (Each is heard, or over unheard: one that was to go on the line that shows another name, where that was still
        // being made.)
        QTRY_COMPARE(heardBy(device) + heardBy(another) + (over - overBefore), before + 2);
        hold->store(false);
        QTRY_COMPARE(over, asked);
        QCOMPARE(heardBy(another), 0);
    }

    // The name Qt is given in the address's place is said to nobody, and the address is said as ever.
    void nothingOfTheNameIsSaid()
    {
        const QString six = u"::1"_s;
        StandIn stand([](const Asked& /*asked*/) { return Answered(200, "{}"); },
                      filesOf(m_maker.certifies({{u"Jane Doe"_s}, {}, {six}})));
        Way way(ofSix);
        if (!way.isThere()) {
            QSKIP(noneOfSix);
        }
        way.to = stand.serverPort();
        const VouchedFor trusted(m_maker.certificate());
        for (const Kind kind : {Kind::DeviceQuestions, Kind::DeviceWebsocket, Kind::TheLookAtAVncSet}) {
            goes(kind, way.address());
        }
        QCOMPARE(stand.asked.size(), 1);
        QCOMPARE("https://" + stand.asked.constFirst().headers.value("host"), way.address().toLatin1());
        QCOMPARE(stand.live.lines, 1);
        QCOMPARE("https://" + stand.live.headers.value("host"), way.address().toLatin1());
        QVERIFY(way.said.size() > 100);
        const QByteArray nobodys = kvm::nobodysName(six).toLatin1();
        QVERIFY(!nobodys.isEmpty());
        QVERIFY(!way.said.contains(nobodys));
        // (And that this would have found it: a name in the address is said, in the clear, before anything is agreed.)
        way.said.clear();
        goes(Kind::DeviceWebsocket, way.address(u"localhost"_s));
        QVERIFY(way.said.contains("localhost"));
    }

    void anAddressIsAnAddressHoweverItIsWritten_data()
    {
        QTest::addColumn<QString>("entry");
        QTest::addColumn<QString>("address");
        QTest::addColumn<bool>("same");
        const auto row = [](const char* entry, const char* address, bool same) {
            QTest::addRow("%s for %s", entry, address)
                << QString::fromLatin1(entry) << QString::fromLatin1(address) << same;
        };
        row("192.168.1.5", "192.168.1.5", true);
        row("192.168.1.5", "192.168.1.6", false);
        row("192.168.1.5", "::ffff:192.168.1.5", true);
        row("192.168.1.5", "::ffff:c0a8:105", true);
        row("::ffff:192.168.1.5", "192.168.1.5", true);
        row("::ffff:192.168.1.5", "::ffff:192.168.1.5", true);
        row("192.168.1.5", "::192.168.1.5", false);
        row("192.168.1.5", "::ffff:192.168.1.6", false);
        row("2001:db8::5", "2001:0DB8:0000:0:0:0:0:0005", true);
        row("2001:db8::5", "2001:db8::6", false);
        row("fe80::1", "fe80::1%12", true);
        row("fe80::1", "fe80::2%12", false);
        row("::1", "::1", true);
        row("::1", "0.0.0.1", false);
        row("0.0.0.1", "::1", false);
        row("127.0.0.1", "::1", false);
        row("::1", "127.0.0.1", false);
        row("::1", "", false);
    }
    void anAddressIsAnAddressHoweverItIsWritten()
    {
        QFETCH(const QString, entry);
        QFETCH(const QString, address);
        QFETCH(const bool, same);
        // (Beside a name, and behind another address, as a device has them.)
        const QSslCertificate shown = m_maker.certifies({{u"a KVM"_s}, {u"kvm.example"_s}, {u"10.0.0.9"_s, entry}});
        QVERIFY(!shown.isNull());
        QCOMPARE(kvm::madeOutTo(shown, QHostAddress(address)), same);
        // The address as a name is none, whichever way it is said to be one.
        QVERIFY(
            !kvm::madeOutTo(m_maker.certifies({{address}, {address, u"kvm.example"_s}, {}}), QHostAddress(address)));
        QVERIFY(!kvm::madeOutTo(QSslCertificate(), QHostAddress(address)));
    }

    // And what is passed over: nobody's name alone, of that certificate, at an address it is made out to.
    void onlyTheNameIsPassedOver()
    {
        using kvm::Objected;
        using kvm::objectedTo;
        const QStringList addresses = {u"192.168.1.5"_s, u"2001:db8::5"_s};
        const QSslCertificate shown = m_maker.certifies({{u"Jane Doe"_s}, {u"kvm.example"_s}, addresses});
        const QSslCertificate wrong = m_maker.certifies({{u"Jane Doe"_s}, {u"kvm.example"_s}, {}});
        const QSslError itsName(QSslError::HostNameMismatch, shown);
        const QSslError wrongName(QSslError::HostNameMismatch, wrong);
        const QString at = u"2001:db8::5"_s;
        QVERIFY(objectedTo(shown, {itsName}, false, {}, at) == Objected::PassedOver);
        QVERIFY(objectedTo(shown, {itsName}, false, {}, u"::ffff:192.168.1.5"_s) == Objected::PassedOver);
        QVERIFY(objectedTo(shown, {itsName}, false, {}, u"2001:db8::6"_s) == Objected::Untrusted);
        QVERIFY(objectedTo(wrong, {wrongName}, false, {}, at) == Objected::Untrusted);
        QVERIFY(objectedTo(shown, {wrongName}, false, {}, at) == Objected::Untrusted);
        QVERIFY(objectedTo(shown, {itsName, QSslError(QSslError::CertificateExpired, shown)}, false, {}, at) ==
                Objected::Untrusted);
        QVERIFY(objectedTo(shown, {QSslError(QSslError::CertificateUntrusted, m_maker.certificate()), itsName}, false,
                           {}, at) == Objected::Untrusted);
        QVERIFY(objectedTo(shown, {QSslError(QSslError::UnableToGetIssuerCertificate, shown), itsName}, false, {},
                           at) == Objected::ChainNotSent);
        // Nor for one that has an empty common name, or none.
        for (const QStringList& names : {QStringList{u""_s}, QStringList()}) {
            const QSslCertificate one = m_maker.certifies({names, {u"kvm.example"_s}, {}});
            QCOMPARE(one.subjectInfo(QSslCertificate::CommonName), names);
            QVERIFY(objectedTo(one, {QSslError(QSslError::HostNameMismatch, one)}, false, {}, at) ==
                    Objected::Untrusted);
        }
        // Where Qt was given the host itself, what it says of the name stands.
        for (const QString& host : {u"192.168.1.5"_s, u"192.168.1.6"_s, u"kvm.example"_s, QString()}) {
            QVERIFY(objectedTo(shown, {itsName}, false, {}, host) == Objected::Untrusted);
        }
        QVERIFY(objectedTo(shown, {itsName}, false, {}) == Objected::Untrusted);
        // Known by its certificate, an address changes nothing.
        QVERIFY(objectedTo(shown, {itsName}, true, wrong.digest(QCryptographicHash::Sha256), at) == Objected::Changed);
        QVERIFY(objectedTo(wrong, {wrongName}, true, wrong.digest(QCryptographicHash::Sha256), at) ==
                Objected::PassedOver);
    }

    void aNameNobodyHasWhereQtHasNoForm()
    {
        for (const QString& host : {u"kvm.example"_s, u"localhost"_s, u"kvm1"_s, u"192-168-1-5"_s, u"kvm_1.example"_s,
                                    QString::fromUtf8("b\xc3\xbc" // (a u with two dots)
                                                      "cher.example"),
                                    u"192.168.1.5"_s, u"127.0.0.1"_s, u""_s}) {
            QCOMPARE(kvm::nobodysName(host), QString());
        }
        QStringList all;
        // (As a URL has them, a zone among them.)
        for (const QUrl& address : {QUrl(u"https://[::1]"_s), QUrl(u"https://[fe80::1%2512]:8443"_s),
                                    QUrl(u"https://[2001:db8::5]"_s), QUrl(u"https://[::ffff:192.168.1.5]"_s)}) {
            const QString host = address.host();
            const QString one = kvm::nobodysName(host);
            QVERIFY2(QHostAddress(one).isInSubnet(QHostAddress(u"240.0.0.0"_s), 4), qPrintable(host + u' ' + one));
            QCOMPARE(kvm::nobodysName(host), one);
            QVERIFY(!all.contains(one));
            all.append(one);
        }
    }

private:
    // The certificate as a file, its maker's behind it, with tls\comet's key.
    Tls filesOf(const QSslCertificate& certificate)
    {
        const QString file = m_files.filePath(u"%1.crt"_s.arg(++m_count));
        QFile kept(file);
        if (kept.open(QIODevice::WriteOnly)) {
            kept.write(certificate.toPem() + m_maker.certificate().toPem());
        }
        return {file, QStringLiteral(QKVM_TESTDATA "/tls/comet.key")};
    }

    Maker m_maker;
    QTemporaryDir m_files;
    int m_count = 0;
};

QTEST_GUILESS_MAIN(TestAddressCertificates)
#include "test_address_certificates.moc"
