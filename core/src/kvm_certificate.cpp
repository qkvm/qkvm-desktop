#include <qkvm/core/kvm_certificate.h>

#include <algorithm>

#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QUrl>

namespace qkvm::core::kvm {

QSslConfiguration knownByItsCertificateAlone(QSslConfiguration line)
{
    line.setCaCertificates({});
    return line;
}

bool madeOutTo(const QSslCertificate& shown, const QHostAddress& address)
{
    const auto plain = [](QHostAddress one) {
        one.setScopeId({});
        bool ofFour = false;
        const quint32 four = one.toIPv4Address(&ofFour);
        return ofFour ? QHostAddress(four) : one;
    };
    const QHostAddress at = plain(address);
    const QStringList entries = shown.subjectAlternativeNames().values(QSsl::IpAddressEntry);
    return !at.isNull() && std::ranges::any_of(entries, [&plain, &at](const QString& entry) {
        return plain(QHostAddress(entry)) == at;
    });
}

QString nobodysName(const QString& host)
{
    if (host.isEmpty() || !QUrl::toAce(host).isEmpty()) {
        return {};
    }
    static const size_t ofThisRun = QRandomGenerator::system()->generate64();
    return QHostAddress(0xf0000000U | (static_cast<quint32>(qHash(host, ofThisRun)) & 0x0fffffffU)).toString();
}

const char* bySignerSentence(const QString& host)
{
    return nobodysName(host).isEmpty()
               ? "The device's certificate was signed by a maker of certificates that Windows does not know. Have "
                 "Windows trust that maker, and the device is let in by that."
               : "The device's certificate was signed by a maker of certificates, so it cannot be trusted by itself: "
                 "Windows has to trust that maker, and the certificate has to have this IPv6 address in it. If it has "
                 "not, use the device's name as the address, or give the device a certificate with the address in it.";
}

Objected objectedTo(const QSslCertificate& shown, const QList<QSslError>& objections, bool knownByCertificate,
                    const QByteArray& certificate, const QString& host)
{
    if (!knownByCertificate) {
        const bool nameAlone = std::ranges::all_of(objections, [&shown](const QSslError& objection) {
            return objection.error() == QSslError::HostNameMismatch && objection.certificate() == shown;
        });
        if (nameAlone && !nobodysName(host).isEmpty() && madeOutTo(shown, QHostAddress(host))) {
            return Objected::PassedOver;
        }
        const bool stopsShort = std::ranges::any_of(objections, [](const QSslError& objection) {
            return objection.error() == QSslError::UnableToGetIssuerCertificate ||
                   objection.error() == QSslError::UnableToGetLocalIssuerCertificate;
        });
        return stopsShort ? Objected::ChainNotSent : Objected::Untrusted;
    }
    // (No certificate at all is never the one, whatever is saved as the one.)
    if (shown.isNull() || shown.digest(QCryptographicHash::Sha256) != certificate) {
        return Objected::Changed;
    }
    const bool allNameIt = std::ranges::all_of(
        objections, [&shown](const QSslError& objection) { return objection.certificate() == shown; });
    return allNameIt ? Objected::PassedOver : Objected::BySigner;
}

} // namespace qkvm::core::kvm
