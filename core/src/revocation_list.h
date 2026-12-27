#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QUrl>

#include <memory>

namespace qkvm::core {

// Where a certificate says that its maker keeps the list of those it revoked (its CRL distribution points), in its
// order: http addresses alone, with a host and nobody's name in them, four at the most, and none of a list another than
// its maker signs. (The makers this PC trusts are held to http for these. An ldap one would be asked for with
// somebody's sign-on, and an https one shows a certificate that would have to be asked of first.) `certificate`: DER.
QList<QUrl> revocationListsOf(const QByteArray& certificate);

// A maker's list of the certificates it revoked (a CRL), as it came over the network in the clear: read by Windows'
// own reader, and taken only for what its maker's signature covers.
class RevocationList {
public:
    explicit RevocationList(const QByteArray& list);
    ~RevocationList();
    RevocationList(const RevocationList&) = delete;
    RevocationList& operator=(const RevocationList&) = delete;
    RevocationList(RevocationList&&) = delete;
    RevocationList& operator=(RevocationList&&) = delete;

    enum class Says {
        // It says nothing of that certificate: it is no list, or another maker's, or its signature is not the
        // maker's, or it is of other certificates than this one (another part of the maker's lists, or only what
        // changed since another list), or it says of itself, or of this certificate, what this program does not read.
        Nothing,
        // It is no longer good, or not yet, or does not say until when: whether it names it or not. (Somebody on the
        // way may hand out any list its maker ever signed: an old one shuts nobody out of a KVM.)
        RunOut,
        NotRevoked, // it is good, and does not name it
        Revoked,    // it is good, and names it
    };
    struct Said {
        Says says = Says::Nothing;
        QDateTime since; // Revoked: when it was, as the list says it
        QDateTime from;  // Revoked, NotRevoked: when the list was made, as it says itself
    };
    // What it says of a certificate now, and `maker`'s, which signed it (both DER).
    Said of(const QByteArray& certificate, const QByteArray& maker) const;

private:
    bool isSignedBy(const QByteArray& maker) const;

    struct Read; // (Windows' headers stay in revocation_list.cpp.)
    std::unique_ptr<Read> m_read;
};

} // namespace qkvm::core
