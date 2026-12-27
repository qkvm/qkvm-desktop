#pragma once

// What the tests of revoked certificates share (certificate_revocation.h): the place a maker's lists are kept at, a
// server that shows a certificate which this program trusts while the test runs, and short times.

#include <QByteArray>
#include <QFile>
#include <QHash>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QString>
#include <QTemporaryDir>

#include <functional>
#include <memory>
#include <optional>

#include <qkvm/core/certificate_revocation.h>

#include "certificates_by_hand.h"
#include "stand_in.h"

namespace qkvm::core::testing {

// A list is asked for at once, and nothing twice unless a case says so. Who says nothing is given up late: a PC that
// stands still for a moment is no such place.
inline CertificateRevocation::Pace askedAtOnce()
{
    CertificateRevocation::Pace pace;
    pace.firstAfterMs = 20;
    pace.silentMs = 30'000;
    pace.wholeMs = 30'000;
    pace.largest = 64LL * 1024;
    pace.againMs = 600'000;
    pace.notLearntAgainMs = 600'000;
    return pace;
}

// Where a maker keeps its lists: each path answers what a case puts there, and nothing else is there.
class ListPlace {
public:
    explicit ListPlace(quint16 port = 0)
        : stand([this](const Asked& asked) { return answers.value(asked.path, Answered(404)); }, port)
    {}
    void keep(const QByteArray& path, const QByteArray& list)
    {
        answers.insert(path, {200, list, "application/pkix-crl"});
    }
    QString at(const char* path) const { return stand.address() + QLatin1StringView(path); }
    qsizetype asked() const { return stand.asked.size(); }

    QHash<QByteArray, Answered> answers;
    StandIn stand;
};

// This program trusts a maker while one of these is there, and no store of Windows' has it.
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

// A server over TLS that shows a certificate of a maker's (its serial: 7), whose list is kept at a ListPlace. The maker
// is one this program trusts, or, `makersMaker`, one that such a one made (its serial: 9), which has a list as well.
// (The program is given that maker, too: Windows' TLS sends none along that no store of the machine has.)
struct ShownByHand {
    explicit ShownByHand(const ToldOfAt& toldOfAt, const std::function<Answered(const Asked&)>& answers = {},
                         const MakerByHand* makersMaker = nullptr, const ToldOfAt& makerToldOfAt = {})
        : maker(QStringLiteral("qKVM test maker of a line"), makersMaker, makersMaker == nullptr ? 1 : 9,
                makerToldOfAt),
          certificate(maker.certifies(key, 7, toldOfAt)), trusted(maker.certificate()),
          m_answers(answers ? answers : [](const Asked&) { return Answered(200, "{}"); })
    {
        if (makersMaker != nullptr) {
            aboveIt.emplace(makersMaker->certificate());
        }
        write(certificate);
        stand = std::make_unique<StandIn>(m_answers, tls());
    }
    // At the same place, from now on: another certificate of its maker's; or one that is somebody else's (whose files
    // those are), as a device shows that made one for itself.
    void showsInstead(const QSslCertificate& another)
    {
        write(another);
        showsInstead(tls());
    }
    void showsInstead(const Tls& another)
    {
        const quint16 port = stand->serverPort();
        stand.reset();
        stand = std::make_unique<StandIn>(m_answers, another, port);
    }
    // The files another stand-in shows the same certificate by.
    Tls tls() const
    {
        return {files.filePath(QStringLiteral("shown.crt")), files.filePath(QStringLiteral("shown.key"))};
    }
    QByteArray sha256() const { return certificate.digest(QCryptographicHash::Sha256); }

    QTemporaryDir files;
    MakerByHand maker;
    KeyByHand key;
    QSslCertificate certificate;
    VouchedFor trusted;
    std::optional<VouchedFor> aboveIt; // (after the other: each puts back what it found)
    std::unique_ptr<StandIn> stand;

private:
    void write(const QSslCertificate& shown) const
    {
        QFile chain(tls().certificateFile);
        QFile its(tls().keyFile);
        if (chain.open(QIODevice::WriteOnly) && its.open(QIODevice::WriteOnly)) {
            chain.write(shown.toPem() + maker.certificate().toPem());
            its.write(key.forAServer().toPem());
        }
    }

    std::function<Answered(const Asked&)> m_answers;
};

} // namespace qkvm::core::testing
