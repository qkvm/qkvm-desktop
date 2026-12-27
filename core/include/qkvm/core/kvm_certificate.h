#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QString>

// How a KVM's certificate is looked at where Windows objects to it: one rule, for the driver's
// questions (KvmdDevice) and for the lines the program speaks itself (DeviceLine), so that the two
// cannot come to say different things of one KVM. Over HTTPS a KVM is one of two: one whose
// certificate Windows trusts for its name, or one that shows exactly the certificate it is known
// by (SPEC.md section 8).
namespace qkvm::core::kvm {

// How a line is set up on which a KVM that is known by a certificate is to be known by that
// alone: Windows is given nobody to vouch for anybody, objects to every certificate, the KVM's
// own included, and so the look below is made for every line there is to it.
QSslConfiguration knownByItsCertificateAlone(QSslConfiguration line);

// Whether a certificate is made out to an IP address: one of its IP entries is that very address, however either is
// written. An address of four written as one of six is that one of four, and a zone (%12) is this PC's own word for one
// of its networks, which no certificate knows. A common name counts for nothing here, nor does a name that looks like
// an address.
bool madeOutTo(const QSslCertificate& shown, const QHostAddress& address);

// The name Qt is given in the host's place on a line that goes by Windows' word to a host Qt has no form of to compare
// (QUrl::toAce: nothing for an address of six, with a zone or without, nor for one of four written so); nothing for
// every other host, which Qt holds a certificate to itself. The Qt this is built with (6.12) compares there what
// neither side has, and nothing equals nothing: it lets in certificates made out to somebody else (outside review, n3).
// So it is given a name that no certificate has: it objects to every certificate, on every line, also on one that comes
// up when no question is waiting for it, and objectedTo below looks at the address. (An IP address itself, of those
// that are given to nobody, 240.0.0.0/4: Windows tells a server no name where it is given an address. Another for each
// host, and others each time the program runs.)
QString nobodysName(const QString& host);

// What is said of BySigner, of a device at `host`: with what helps there, since to trust that certificate once more
// does not. At an IPv6 address it has to be made out to that as well (nobodysName).
const char* bySignerSentence(const QString& host);

// What comes of Windows' objections to the certificate a KVM showed.
enum class Objected {
    PassedOver, // it showed the one it is known by, and every objection names that certificate itself
    BySigner,   // it showed the one it is known by, and an objection names another: its signer's, sent along
    Changed,    // it is known by a certificate, and showed another, or none
    Untrusted,  // it is known by none: Windows has to trust what it shows, and does not
    // It is known by none, and what it sent stops short of any root: the signer of the last certificate it sent is
    // neither sent nor on this PC, and Windows fetches it from nowhere (certificate_fetches.h, 2-C1).
    ChainNotSent,
};

// What is said of a KVM refused for ChainNotSent, with the code of every certificate Windows does not trust
// ("cert_invalid"): what it is to do, or what whoever keeps it can.
inline constexpr const char* chainNotSentSentence =
    "Windows cannot complete this device's certificate chain from what it sends, and no part of it is fetched from "
    "elsewhere. Have the device send its whole chain, or know it by its certificate.";

// And of one that Windows trusts, and that its maker is known to have revoked (certificate_revocation.h), with the
// same code: what was found, and the two ways on. (Known by a certificate of its own making: one that somebody else
// signed is none a KVM is known by here, objectedTo.)
inline constexpr const char* revokedSentence =
    "This device's certificate was revoked by the authority that issued it, so qKVM does not connect. Give the device "
    "a new one from that authority, or one it makes itself, and know it here by that.";

// Decides that, from what the KVM showed, what Windows objects to in it, and what the KVM is known
// by (`certificate`: the SHA-256 of the one it is known by). Only `PassedOver` lets a line go on,
// and whoever asks then tells Qt to pass over exactly these objections. Of one known by none: ChainNotSent
// where Windows objects that it found no signer for a certificate of the chain (Qt's
// UnableToGetIssuerCertificate: the chain stops short), Untrusted otherwise; but PassedOver where Qt was given nobody's
// name in the place of `host`, that of the address the line goes to, nothing is objected to but that name, and the
// certificate is made out to the host's very address.
//
// Passed over only where every objection names the shown certificate itself. A certificate that
// somebody else signed is objected to by its signer's name where the signer's is sent along, and
// passing that over would pass it over for every other certificate of that signer's: such a KVM
// is let in where Windows trusts the signer, and by that.
Objected objectedTo(const QSslCertificate& shown, const QList<QSslError>& objections, bool knownByCertificate,
                    const QByteArray& certificate, const QString& host = {});

} // namespace qkvm::core::kvm
