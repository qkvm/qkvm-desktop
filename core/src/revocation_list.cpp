#include "revocation_list.h"

#include <QSet>
#include <QString>
#include <QTimeZone>

#include <algorithm>
#include <iterator>

#include <windows.h>
// (After windows.h.)
#include <wincrypt.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

struct FreesCertificate {
    void operator()(const CERT_CONTEXT* one) const { CertFreeCertificateContext(one); }
};
using OwnCertificate = std::unique_ptr<const CERT_CONTEXT, FreesCertificate>;

struct FreesList {
    void operator()(const CRL_CONTEXT* one) const { CertFreeCRLContext(one); }
};
using OwnList = std::unique_ptr<const CRL_CONTEXT, FreesList>;

struct FreesLocal {
    void operator()(void* one) const { LocalFree(one); }
};

OwnCertificate certificateOf(const QByteArray& der)
{
    return OwnCertificate(CertCreateCertificateContext(
        X509_ASN_ENCODING, reinterpret_cast<const BYTE*>(der.constData()), static_cast<DWORD>(der.size())));
}

// What an extension holds, read by Windows; none where it does not read as that.
template <typename Kind>
std::unique_ptr<Kind, FreesLocal> readAs(LPCSTR kind, const CERT_EXTENSION& extension)
{
    void* read = nullptr;
    DWORD size = 0;
    if (CryptDecodeObjectEx(X509_ASN_ENCODING, kind, extension.Value.pbData, extension.Value.cbData,
                            CRYPT_DECODE_ALLOC_FLAG, nullptr, static_cast<void*>(&read), &size) == FALSE) {
        return nullptr;
    }
    return std::unique_ptr<Kind, FreesLocal>(static_cast<Kind*>(read));
}

const CERT_EXTENSION* extensionOf(LPCSTR which, DWORD count, CERT_EXTENSION* all)
{
    return CertFindExtension(which, count, all);
}

// Whether a maker's certificate lets it sign lists: it says so, or says nothing of what it may sign.
bool maySignLists(const CERT_CONTEXT& maker)
{
    BYTE usage[2] = {};
    SetLastError(0);
    if (CertGetIntendedKeyUsage(X509_ASN_ENCODING, maker.pCertInfo, static_cast<BYTE*>(usage), sizeof(usage)) ==
        FALSE) {
        return GetLastError() == 0; // (none there; anything else: it does not read)
    }
    return (usage[0] & CERT_CRL_SIGN_KEY_USAGE) != 0;
}

// Whether all that a list says of itself is read here: which of its maker's certificates it is of (looked at below, and
// by CertIsValidCRLForCertificate). One that says it holds only what changed since another list, or another maker's
// certificates, or those revoked for some reasons alone, or anything else it holds to be critical, is not: a list has
// to be passed over then (RFC 5280, 5.2), and that it does not name a certificate says nothing.
bool saysNothingUnread(const CRL_INFO& list)
{
    // (More than any list has. It came in the clear, and its signature is looked at only after this: somebody on the
    // way may have put a million of them into it, each of which would be read below.)
    static constexpr DWORD most = 32;
    if (list.cExtension > most) {
        return false;
    }
    QSet<QLatin1StringView> had;
    for (DWORD at = 0; at < list.cExtension; ++at) {
        const CERT_EXTENSION& one = list.rgExtension[at];
        const QLatin1StringView which(one.pszObjId);
        // (None has the same one twice: RFC 5280, 4.2.)
        if (had.contains(which)) {
            return false;
        }
        had.insert(which);
        if (which == QLatin1StringView(szOID_DELTA_CRL_INDICATOR)) {
            return false;
        }
        if (which == QLatin1StringView(szOID_ISSUING_DIST_POINT)) {
            const auto of = readAs<CRL_ISSUING_DIST_POINT>(X509_ISSUING_DIST_POINT, one);
            if (of == nullptr || of->fIndirectCRL != FALSE || of->OnlySomeReasonFlags.cbData != 0) {
                return false;
            }
            continue;
        }
        if (one.fCritical != FALSE && which != QLatin1StringView(szOID_AUTHORITY_KEY_IDENTIFIER2) &&
            which != QLatin1StringView(szOID_CRL_NUMBER)) {
            return false;
        }
    }
    return true;
}

QDateTime whenOf(const FILETIME& time)
{
    // (Windows counts tenths of a microsecond from 1601, Qt milliseconds from 1970.)
    static constexpr qint64 tenthsAMillisecond = 10'000;
    static constexpr qint64 from1601To1970Ms = 11'644'473'600'000;
    const qint64 tenths =
        static_cast<qint64>((static_cast<quint64>(time.dwHighDateTime) << 32) | quint64{time.dwLowDateTime});
    return QDateTime::fromMSecsSinceEpoch((tenths / tenthsAMillisecond) - from1601To1970Ms, QTimeZone::UTC);
}

} // namespace

QList<QUrl> revocationListsOf(const QByteArray& certificate)
{
    static constexpr qsizetype most = 4;
    static constexpr qsizetype longest = 2048;
    QList<QUrl> lists;
    const OwnCertificate read = certificateOf(certificate);
    if (read == nullptr) {
        return lists;
    }
    const CERT_EXTENSION* const said =
        extensionOf(szOID_CRL_DIST_POINTS, read->pCertInfo->cExtension, read->pCertInfo->rgExtension);
    if (said == nullptr) {
        return lists;
    }
    const auto points = readAs<CRL_DIST_POINTS_INFO>(X509_CRL_DIST_POINTS, *said);
    if (points == nullptr) {
        return lists;
    }
    for (DWORD at = 0; at < points->cDistPoint; ++at) {
        const CRL_DIST_POINT& point = points->rgDistPoint[at];
        // (A list another than its maker signs, or of some reasons alone, is none that is read here.)
        if (point.DistPointName.dwDistPointNameChoice != CRL_DIST_POINT_FULL_NAME || point.CRLIssuer.cAltEntry != 0 ||
            point.ReasonFlags.cbData != 0) {
            continue;
        }
        const CERT_ALT_NAME_INFO& names = point.DistPointName.FullName;
        for (DWORD name = 0; name < names.cAltEntry && lists.size() < most; ++name) {
            const CERT_ALT_NAME_ENTRY& one = names.rgAltEntry[name];
            if (one.dwAltNameChoice != CERT_ALT_NAME_URL) {
                continue;
            }
            const QString written = QString::fromWCharArray(one.pwszURL);
            const QUrl address(written, QUrl::StrictMode);
            if (written.size() <= longest && address.isValid() && address.scheme() == "http"_L1 &&
                !address.host().isEmpty() && address.userInfo().isEmpty() && !lists.contains(address)) {
                lists.append(address);
            }
        }
    }
    return lists;
}

struct RevocationList::Read {
    OwnList list;
    // Whom its signature was looked at for last, and what came of it: a list has one maker, and many certificates.
    QByteArray maker;
    bool makers = false;
};

RevocationList::RevocationList(const QByteArray& list) : m_read(std::make_unique<Read>())
{
    m_read->list.reset(CertCreateCRLContext(X509_ASN_ENCODING, reinterpret_cast<const BYTE*>(list.constData()),
                                            static_cast<DWORD>(list.size())));
    if (m_read->list != nullptr && !saysNothingUnread(*m_read->list->pCrlInfo)) {
        m_read->list.reset();
    }
}

RevocationList::~RevocationList() = default;

bool RevocationList::isSignedBy(const QByteArray& maker) const
{
    if (m_read->maker != maker) {
        const CRL_CONTEXT& list = *m_read->list;
        const OwnCertificate signer = certificateOf(maker);
        m_read->maker = maker;
        // By the name and by the signature, and one that may sign lists.
        m_read->makers = signer != nullptr &&
                         CertCompareCertificateName(X509_ASN_ENCODING, &list.pCrlInfo->Issuer,
                                                    &signer->pCertInfo->Subject) != FALSE &&
                         maySignLists(*signer) &&
                         CryptVerifyCertificateSignature(0, X509_ASN_ENCODING, list.pbCrlEncoded, list.cbCrlEncoded,
                                                         &signer->pCertInfo->SubjectPublicKeyInfo) != FALSE;
    }
    return m_read->makers;
}

RevocationList::Said RevocationList::of(const QByteArray& certificate, const QByteArray& maker) const
{
    const CRL_CONTEXT* const list = m_read->list.get();
    const OwnCertificate one = certificateOf(certificate);
    // Its maker's, and of this certificate.
    if (list == nullptr || one == nullptr ||
        CertCompareCertificateName(X509_ASN_ENCODING, &list->pCrlInfo->Issuer, &one->pCertInfo->Issuer) == FALSE ||
        !isSignedBy(maker) || CertIsValidCRLForCertificate(one.get(), list, 0, nullptr) == FALSE) {
        return {};
    }
    PCRL_ENTRY entry = nullptr;
    if (CertFindCertificateInCRL(one.get(), list, 0, nullptr, &entry) == FALSE) {
        return {};
    }
    // (One that does not say until when it is good is good for nothing here.)
    const FILETIME& until = list->pCrlInfo->NextUpdate;
    if ((until.dwHighDateTime == 0 && until.dwLowDateTime == 0) ||
        CertVerifyCRLTimeValidity(nullptr, list->pCrlInfo) != 0) {
        return {Says::RunOut, {}, {}};
    }
    const QDateTime from = whenOf(list->pCrlInfo->ThisUpdate);
    if (entry == nullptr) {
        return {Says::NotRevoked, {}, from};
    }
    // (What a row says critically is not read here, that it is of another maker's certificate among it: no word then,
    // RFC 5280, 5.3.)
    for (DWORD at = 0; at < entry->cExtension; ++at) {
        if (entry->rgExtension[at].fCritical != FALSE) {
            return {};
        }
    }
    return {Says::Revoked, whenOf(entry->RevocationDate), from};
}

} // namespace qkvm::core
