#pragma once

#include <QString>
#include <QStringView>

#include <qkvm/base/result.h>
#include <qkvm/core/wiped.h>

// The secret of one sign-in in the browser (ServerClient::beginHandoff), which shows that whoever asks the server for
// the session is who began it: RFC 7636's code verifier, whose SHA-256 alone (S256) the server is told at the start.
namespace qkvm::core {

// 32 bytes of Windows' own random, as 43 letters of base64url. Held in memory by whoever began the sign-in, handed to
// pollHandoff and to nothing else, and written over when it goes. A new one for each sign-in.
class HandoffVerifier {
public:
    // Not made where Windows gives no random bytes (sealing::windowsRefused): nothing is begun then.
    static base::Result<HandoffVerifier> made();
    // One of these letters, which are written over where they stood (SecretText::takenFrom): made() hands over what it
    // drew, a test the contract's own.
    static HandoffVerifier takenFrom(QString& text);

    QStringView text() const noexcept { return m_text.view(); }
    // What the server is told of it as the sign-in is begun: its SHA-256, as 43 letters of base64url. No secret.
    QString challenge() const;
    // The code the person types on the server's page for the sign-in of this id, begun by a program that is connected
    // to `wall` (Handoff): four letters, a dash, four letters. Worked out here and by the server, each for itself, and
    // sent by neither: a machine in between that hands on another server's id gets no code that server takes, as `wall`
    // is in it (the contract's change 1 of 2026-12-22; SECURITY.md, "Signing in in the browser"). No secret once it is
    // shown. Not made where Windows refuses (sealing::windowsRefused).
    base::Result<QString> code(const QString& id, const QString& wall) const;

private:
    HandoffVerifier() = default;

    SecretText m_text;
};

} // namespace qkvm::core
