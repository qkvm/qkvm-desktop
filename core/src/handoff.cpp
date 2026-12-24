#include <qkvm/core/handoff.h>

#include <array>
#include <span>

#include "cng.h"

#include <QCryptographicHash>
#include <QLatin1StringView>

#include <qkvm/core/sealing.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

constexpr QByteArray::Base64Options asInAddresses = QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals;

} // namespace

base::Result<HandoffVerifier> HandoffVerifier::made()
{
    SecretKey bytes;
    if (const base::Result<void> drawn = sealing::random(std::span<quint8>(bytes.data(), SecretKey::bytes)); !drawn) {
        return drawn.error();
    }
    // (Each step on the way is a copy of the secret: written over as it goes.)
    QByteArray letters =
        QByteArray::fromRawData(reinterpret_cast<const char*>(bytes.data()), SecretKey::bytes).toBase64(asInAddresses);
    const WipedOnLeaving lettersGo(letters);
    QString text = QString::fromLatin1(letters);
    return takenFrom(text);
}

HandoffVerifier HandoffVerifier::takenFrom(QString& text)
{
    HandoffVerifier verifier;
    verifier.m_text = SecretText::takenFrom(text);
    return verifier;
}

QString HandoffVerifier::challenge() const
{
    QByteArray letters = m_text.view().toLatin1();
    const WipedOnLeaving lettersGo(letters);
    return QString::fromLatin1(QCryptographicHash::hash(letters, QCryptographicHash::Sha256).toBase64(asInAddresses));
}

base::Result<QString> HandoffVerifier::code(const QString& id, const QString& wall) const
{
    // (All of it ASCII: the id is held to its shape by handoffFrom, `wall` is browserOrigin's.)
    QByteArray message = "qkvm-handoff-1\n"_ba + id.toLatin1() + '\n' + wall.toLatin1();
    QByteArray key = m_text.view().toLatin1();
    const WipedOnLeaving keyGoes(key);
    std::array<quint8, 32> said{};
    const cng::Algorithm hmac(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (!hmac ||
        !cng::worked(BCryptHash(hmac.get(), reinterpret_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()),
                                reinterpret_cast<PUCHAR>(message.data()), static_cast<ULONG>(message.size()),
                                said.data(), static_cast<ULONG>(said.size())))) {
        return base::Error{sealing::windowsRefused, "Windows did not make the code of this sign-in. Begin again."};
    }
    // The whole of it as one number, its first byte the highest, by what is left of it over 20^8; and that in the
    // twenty letters as digits, the highest first.
    static constexpr QLatin1StringView letters("BCDFGHJKLMNPQRSTVWXZ");
    constexpr qsizetype each = 4;
    quint64 left = 0;
    for (const quint8 byte : said) {
        left = (left * 256 + byte) % 25'600'000'000ULL;
    }
    QString code(2 * each, QChar(u' '));
    for (qsizetype at = 2 * each - 1; at >= 0; --at) {
        code[at] = letters[static_cast<qsizetype>(left % 20)];
        left /= 20;
    }
    code.insert(each, u'-');
    return code;
}

} // namespace qkvm::core
