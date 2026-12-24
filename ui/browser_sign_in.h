#pragma once

#include <functional>
#include <optional>

#include <QObject>
#include <QTimer>

#include <qkvm/base/result.h>
#include <qkvm/core/handoff.h>
#include <qkvm/core/server_client.h>
#include <qkvm/core/server_types.h>

namespace qkvm::ui {

// One sign-in in the browser at a time (0.5.0): begun at the server the client speaks to, and asked of at once (the
// server learns from the first question whose it is, and takes no code before it) and then every few seconds until the
// server says who signed in, or that it is over, or until its time has gone by. It holds the verifier, in memory and
// nowhere else, from the beginning to whichever of those comes, or to stop(): then it is written over, and nothing is
// asked of the server any more.
//
// It decides nothing of what is shown, and opens nothing: what came of it is told to whoever began it (ServerSource),
// each once, and only of the one that is under way.
//
// On the interface thread. The client outlives it.
class BrowserSignIn final : public QObject {
public:
    struct Told {
        // Begun: its code is to be shown, and its page opened.
        std::function<void(const core::Handoff&)> begun;
        // Somebody said yes, and the client holds the session of this account.
        std::function<void(const core::Account&)> signedIn;
        // Over, and nobody is signed in by it: the server's word, a certificate that is not the server's, no QKVM of
        // this program's any more; `ranOut` where nobody typed the code in its time, or the server knows it no more.
        std::function<void(const base::Error&)> over;
    };

    // Of `over`: written as what the program finds itself (ServerClient).
    static constexpr const char* ranOut = "desktop:ran_out";

    explicit BrowserSignIn(core::ServerClient& client, QObject* parent = nullptr);

    // Begins one, whatever was under way.
    void begin(Told told);
    // Cancel, and wherever the server is left: nothing is asked any more, no answer still on its way gives anybody
    // anything, and the verifier is forgotten. (The server forgets by itself: the code runs out.)
    void stop();
    bool isUnderWay() const { return m_verifier.has_value(); }
    // What the server gave as it was begun; nothing before that, and once it is over.
    const std::optional<core::Handoff>& begun() const { return m_begun; }
    // The code to type on its page, worked out here (HandoffVerifier::code); empty where begun() is nothing.
    const QString& code() const { return m_code; }

    // For a test: how long a second of the server's times is.
    void setSecondMs(int ms) { m_secondMs = ms; }

private:
    void ask();
    // Over: told so, once nothing is held any more.
    void end(const base::Error& why);

    core::ServerClient& m_client;
    Told m_told;
    std::optional<core::HandoffVerifier> m_verifier;
    std::optional<core::Handoff> m_begun;
    QString m_code;
    // Raised with each that is begun and each that is over: an answer to an older one is nobody's.
    quint64 m_turn = 0;
    bool m_asking = false; // a question of it is out
    QTimer m_next;
    QTimer m_end;
    int m_secondMs = 1000;
};

} // namespace qkvm::ui
