#pragma once

// A maker of certificates for the tests of whether one was revoked (certificate_revocation.h): made in memory as a test
// runs, its key as well, and put into no store of this PC. It signs a certificate for this PC's own address that names
// where its maker keeps the list of those it revoked, and it writes that list: naming it or not, still good or run out.
//
// Everything here is written by hand after RFC 5280, and read by Windows.

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QList>
#include <QSsl>
#include <QSslCertificate>
#include <QSslKey>
#include <QString>
#include <QtEndian>

#include <cstring>
#include <initializer_list>
#include <utility>

#include <qt_windows.h>

#include <bcrypt.h>

namespace qkvm::core::testing {

// DER: a kind, a length, and what is in it.
namespace der {

inline QByteArray of(int kind, const QByteArray& inside)
{
    QByteArray out(1, static_cast<char>(kind));
    const auto size = static_cast<quint32>(inside.size());
    if (size < 0x80) {
        out.append(static_cast<char>(size));
    } else {
        QByteArray length;
        for (quint32 left = size; left != 0; left >>= 8) {
            length.prepend(static_cast<char>(left & 0xffU));
        }
        out.append(static_cast<char>(0x80U | static_cast<quint32>(length.size())));
        out.append(length);
    }
    return out + inside;
}

inline QByteArray joined(std::initializer_list<QByteArray> parts)
{
    QByteArray all;
    for (const QByteArray& part : parts) {
        all += part;
    }
    return all;
}

inline QByteArray sequence(std::initializer_list<QByteArray> parts)
{
    return of(0x30, joined(parts));
}

inline QByteArray set(std::initializer_list<QByteArray> parts)
{
    return of(0x31, joined(parts));
}

// (Its first bit is its sign's: a number that begins with one has a nought put before it.)
inline QByteArray number(QByteArray bigEndian)
{
    while (bigEndian.size() > 1 && bigEndian.front() == '\0' && (bigEndian.at(1) & 0x80) == 0) {
        bigEndian.remove(0, 1);
    }
    if ((bigEndian.front() & 0x80) != 0) {
        bigEndian.prepend('\0');
    }
    return of(0x02, bigEndian);
}

inline QByteArray number(int small)
{
    return number(QByteArray(1, static_cast<char>(small)));
}

inline QByteArray octets(const QByteArray& inside)
{
    return of(0x04, inside);
}

inline QByteArray bits(const QByteArray& inside)
{
    return of(0x03, QByteArray(1, '\0') + inside);
}

inline QByteArray yes()
{
    return of(0x01, QByteArray(1, '\xff'));
}

// An object's name, from its numbers.
inline QByteArray object(std::initializer_list<quint32> numbers)
{
    const QList<quint32> all(numbers);
    QByteArray inside(1, static_cast<char>((all.at(0) * 40) + all.at(1)));
    for (qsizetype at = 2; at < all.size(); ++at) {
        QByteArray one(1, static_cast<char>(all.at(at) & 0x7fU));
        for (quint32 left = all.at(at) >> 7; left != 0; left >>= 7) {
            one.prepend(static_cast<char>(0x80U | (left & 0x7fU)));
        }
        inside += one;
    }
    return of(0x06, inside);
}

// (Before 2050 a certificate's and a list's times are written with two digits for the year: RFC 5280, 4.1.2.5.)
inline QByteArray shortTime(const QDateTime& when)
{
    return of(0x17, when.toUTC().toString(QStringLiteral("yyMMddHHmmss")).toLatin1() + 'Z');
}

inline QByteArray name(const QString& commonName)
{
    return sequence({set({sequence({object({2, 5, 4, 3}), of(0x0c, commonName.toUtf8())})})});
}

inline QByteArray extension(std::initializer_list<quint32> which, bool critical, const QByteArray& inside)
{
    return sequence({object(which), critical ? yes() : QByteArray(), octets(inside)});
}

inline QByteArray sha256WithRsa()
{
    return sequence({object({1, 2, 840, 113549, 1, 1, 11}), of(0x05, {})});
}

} // namespace der

// An RSA key made for a test, in this program's memory alone.
class KeyByHand {
public:
    KeyByHand()
    {
        if (BCryptOpenAlgorithmProvider(&m_algorithm, BCRYPT_RSA_ALGORITHM, nullptr, 0) < 0 ||
            BCryptGenerateKeyPair(m_algorithm, &m_key, 2048, 0) < 0 || BCryptFinalizeKeyPair(m_key, 0) < 0) {
            return;
        }
        ULONG size = 0;
        BCryptExportKey(m_key, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, 0, &size, 0);
        QByteArray blob(static_cast<qsizetype>(size), '\0');
        if (BCryptExportKey(m_key, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, reinterpret_cast<PUCHAR>(blob.data()), size,
                            &size, 0) < 0) {
            return;
        }
        BCRYPT_RSAKEY_BLOB of{};
        std::memcpy(&of, blob.constData(), sizeof(of));
        qsizetype at = sizeof(of);
        const auto next = [&blob, &at](ULONG bytes) {
            const QByteArray part = blob.mid(at, static_cast<qsizetype>(bytes));
            at += static_cast<qsizetype>(bytes);
            return part;
        };
        const QByteArray exponent = next(of.cbPublicExp);
        const QByteArray modulus = next(of.cbModulus);
        const QByteArray prime1 = next(of.cbPrime1);
        const QByteArray prime2 = next(of.cbPrime2);
        const QByteArray exponent1 = next(of.cbPrime1);
        const QByteArray exponent2 = next(of.cbPrime2);
        const QByteArray coefficient = next(of.cbPrime1);
        const QByteArray privateExponent = next(of.cbModulus);
        m_public = der::sequence({der::number(modulus), der::number(exponent)});
        m_private = der::sequence({der::number(0), der::number(modulus), der::number(exponent),
                                   der::number(privateExponent), der::number(prime1), der::number(prime2),
                                   der::number(exponent1), der::number(exponent2), der::number(coefficient)});
    }
    ~KeyByHand()
    {
        if (m_key != nullptr) {
            BCryptDestroyKey(m_key);
        }
        if (m_algorithm != nullptr) {
            BCryptCloseAlgorithmProvider(m_algorithm, 0);
        }
    }
    KeyByHand(const KeyByHand&) = delete;
    KeyByHand& operator=(const KeyByHand&) = delete;
    KeyByHand(KeyByHand&&) = delete;
    KeyByHand& operator=(KeyByHand&&) = delete;

    // The key itself as a certificate holds it (a SubjectPublicKeyInfo), and its bytes alone.
    QByteArray publicKey() const
    {
        return der::sequence(
            {der::sequence({der::object({1, 2, 840, 113549, 1, 1, 1}), der::of(0x05, {})}), der::bits(m_public)});
    }
    QByteArray digestOfItsPublicBytes() const { return QCryptographicHash::hash(m_public, QCryptographicHash::Sha1); }
    QSslKey forAServer() const { return QSslKey(m_private, QSsl::Rsa, QSsl::Der, QSsl::PrivateKey); }

    // What is to be signed, and the signature after it, as certificates, lists and answers are all written.
    QByteArray signedByIt(const QByteArray& what) const
    {
        QByteArray digest = QCryptographicHash::hash(what, QCryptographicHash::Sha256);
        BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
        QByteArray signature(256, '\0');
        ULONG size = 0;
        if (BCryptSignHash(m_key, &padding, reinterpret_cast<PUCHAR>(digest.data()), static_cast<ULONG>(digest.size()),
                           reinterpret_cast<PUCHAR>(signature.data()), static_cast<ULONG>(signature.size()), &size,
                           BCRYPT_PAD_PKCS1) < 0) {
            return {};
        }
        return der::joined({what, der::sha256WithRsa(), der::bits(signature.left(static_cast<qsizetype>(size)))});
    }

private:
    BCRYPT_ALG_HANDLE m_algorithm = nullptr;
    BCRYPT_KEY_HANDLE m_key = nullptr;
    QByteArray m_public;
    QByteArray m_private;
};

// Where a certificate says that its maker tells of those it revoked: each empty where it says none.
struct ToldOfAt {
    QString list; // the address of the list of them (its CRL distribution point)
    QString ask;  // the address that answers about one of them (OCSP, its authority's information access)
};

// Whom a certificate is made out to: its common name, and its other names, one behind the other (dns, address). None:
// this PC's own address and "localhost", and a common name that is no host's.
// The common name matters on this PC, too: Qt's servers have Windows keep their key among the user's, by the common
// name of their certificate and in place of any that is there. Of two programs that run beside each other and show the
// same name with another key each, one then answers with the other's, and its callers say that the handshake failed. So
// a name that is given here goes with one key in all programs, and where none is given it is this program's own.
struct MadeOutTo {
    QString commonName;
    QByteArray others;

    static QByteArray dns(const char* name) { return der::of(0x82, name); }
    static QByteArray address(const QByteArray& bytes) { return der::of(0x87, bytes); }
};

class MakerByHand {
public:
    // `signedBy`: none for one that signed itself (a root), or the maker above it. `signsLists`: whether its own
    // certificate says that its key signs lists, too.
    explicit MakerByHand(QString called, const MakerByHand* signedBy = nullptr, int serial = 1,
                         const ToldOfAt& toldOfAt = {}, bool signsLists = true)
        : m_called(std::move(called)),
          m_certificate(made(der::name(m_called), m_key, serial, toldOfAt, signedBy, signsLists ? 0x06 : 0x04))
    {}

    const QSslCertificate& certificate() const { return m_certificate; }

    // A certificate of its making for a server at this PC's own address, or at another, with a key a test gives it.
    QSslCertificate certifies(const KeyByHand& key, int serial, const ToldOfAt& toldOfAt,
                              const MadeOutTo& whom = {}) const
    {
        const QString its = QStringLiteral("qKVM test device %1 (%2)")
                                .arg(QString::number(serial), QCoreApplication::applicationName());
        return made(der::name(whom.commonName.isEmpty() ? its : whom.commonName), key, serial, toldOfAt, this, 0,
                    whom.others);
    }

    // Its list, as of now, of the certificates it revoked (their serials), good until then (none: it does not say).
    // `others`: so many more rows, of serials no test's certificate has (nine bytes long). `more`: further extensions
    // of the list; `ofEach`: of each of its rows.
    QByteArray listOf(const QList<int>& revoked, const QDateTime& until, const QDateTime& from = aDayAgo(),
                      int others = 0, const QByteArray& more = {}, const QByteArray& ofEach = {}) const
    {
        QByteArray rows;
        const QByteArray when = der::shortTime(from);
        for (int at = 0; at < others; ++at) {
            const quint32 one = qToBigEndian(static_cast<quint32>(at));
            rows += der::sequence(
                {der::number("\x11qKVM" + QByteArray(reinterpret_cast<const char*>(&one), sizeof(one))), when});
        }
        for (const int serial : revoked) {
            rows += der::sequence({der::number(serial), when, ofEach.isEmpty() ? QByteArray() : der::of(0x30, ofEach)});
        }
        static int count = 0;
        const QByteArray extensions =
            der::of(0xa0, der::sequence({der::extension({2, 5, 29, 35}, false, der::sequence({der::of(0x80, keyId())})),
                                         der::extension({2, 5, 29, 20}, false, der::number(++count % 100)), more}));
        const QByteArray toBeSigned =
            der::sequence({der::number(1), der::sha256WithRsa(), der::name(m_called), der::shortTime(from),
                           until.isValid() ? der::shortTime(until) : QByteArray(),
                           rows.isEmpty() ? QByteArray() : der::of(0x30, rows), extensions});
        return der::of(0x30, m_key.signedByIt(toBeSigned));
    }

    // For a list's `more`, critical both, as they are to be: that it is one part of its maker's, the one kept at that
    // address, and of servers' certificates or of makers' alone (what the great public makers' lists say); and that it
    // says only what changed since another.
    static QByteArray partAt(const QString& address, bool ofMakers = false)
    {
        const QByteArray at = der::of(0xa0, der::of(0xa0, der::of(0x86, address.toLatin1())));
        return der::extension({2, 5, 29, 28}, true, der::sequence({at, der::of(ofMakers ? 0x82 : 0x81, "\xff")}));
    }
    static QByteArray changesAlone() { return der::extension({2, 5, 29, 27}, true, der::number(1)); }
    // (One that nobody knows.)
    static QByteArray somethingCritical() { return der::extension({1, 3, 6, 1, 4, 1, 99999, 1}, true, der::number(1)); }

    static QDateTime aDayAgo() { return QDateTime::currentDateTimeUtc().addDays(-1); }
    static QDateTime inAWeek() { return QDateTime::currentDateTimeUtc().addDays(7); }

private:
    QByteArray keyId() const { return m_key.digestOfItsPublicBytes(); }

    QSslCertificate made(const QByteArray& subject, const KeyByHand& key, int serial, const ToldOfAt& toldOfAt,
                         const MakerByHand* signer, int makerSigns, const QByteArray& others = {}) const
    {
        const MakerByHand* const by = signer == nullptr ? this : signer;
        QByteArray extensions;
        extensions += der::extension({2, 5, 29, 14}, false, der::octets(key.digestOfItsPublicBytes()));
        extensions += der::extension({2, 5, 29, 35}, false, der::sequence({der::of(0x80, by->keyId())}));
        if (makerSigns != 0) {
            extensions += der::extension({2, 5, 29, 19}, true, der::sequence({der::yes()}));
            // (Signs certificates, bit 5, and lists, bit 6: the last bits of the byte that count.)
            const QByteArray unused(1, makerSigns == 0x04 ? '\2' : '\1');
            extensions += der::extension({2, 5, 29, 15}, true,
                                         der::of(0x03, unused + QByteArray(1, static_cast<char>(makerSigns))));
        } else {
            const QByteArray here = MadeOutTo::address(QByteArray("\x7f\x00\x00\x01", 4));
            extensions += der::extension(
                {2, 5, 29, 17}, false, der::sequence({others.isEmpty() ? here + MadeOutTo::dns("localhost") : others}));
            extensions +=
                der::extension({2, 5, 29, 37}, false, der::sequence({der::object({1, 3, 6, 1, 5, 5, 7, 3, 1})}));
        }
        if (!toldOfAt.list.isEmpty()) {
            const QByteArray at = der::of(0x86, toldOfAt.list.toLatin1());
            extensions += der::extension({2, 5, 29, 31}, false,
                                         der::sequence({der::sequence({der::of(0xa0, der::of(0xa0, at))})}));
        }
        if (!toldOfAt.ask.isEmpty()) {
            const QByteArray at = der::of(0x86, toldOfAt.ask.toLatin1());
            extensions +=
                der::extension({1, 3, 6, 1, 5, 5, 7, 1, 1}, false,
                               der::sequence({der::sequence({der::object({1, 3, 6, 1, 5, 5, 7, 48, 1}), at})}));
        }
        const QByteArray toBeSigned = der::sequence(
            {der::of(0xa0, der::number(2)), der::number(serial), der::sha256WithRsa(), der::name(by->m_called),
             der::sequence({der::shortTime(QDateTime::currentDateTimeUtc().addDays(-3)),
                            der::shortTime(QDateTime::currentDateTimeUtc().addDays(300))}),
             subject, key.publicKey(), der::of(0xa3, der::of(0x30, extensions))});
        return QSslCertificate(der::of(0x30, by->m_key.signedByIt(toBeSigned)), QSsl::Der);
    }

    QString m_called;
    KeyByHand m_key; // (before the certificate, which is made of it)
    QSslCertificate m_certificate;
};

} // namespace qkvm::core::testing
