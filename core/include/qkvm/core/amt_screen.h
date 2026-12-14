#pragma once

#include <functional>
#include <memory>
#include <optional>

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/rfb_screen.h>
#include <qkvm/core/wiped.h>

namespace qkvm::amt {
class Redirection;
} // namespace qkvm::amt

namespace qkvm::core {

// The screen of a PC with Intel AMT on this PC's own wall (docs/amt-design.md section 2, "Screen", and section 5, step
// 5), as the web's AmtScreen: its engine's redirection port (16995 beside 16993, 16994 beside 16992), Intel's handshake
// on it (amt::Redirection, the library beside rfb/), then RFB read as a VNC server's is (RfbScreen over a raw
// DeviceLine: sixteen bits a pixel, Raw and DesktopSize, the 4.0 greeting taken for 3.8, None only), keys and the
// pointer half a second after its handshake. Its times, the web's; a test makes them short, and says where its
// stand-in's redirection port is (a seam of the tests only: the program knows 16995 and 16994 alone).
struct AmtScreenTimes {
    static RfbScreen::Limits limitsOfItsOwn();

    RfbScreen::Limits limits = limitsOfItsOwn();
    // The redirection port beside each port the engine is reached at; at any other, none is known (the card says so).
    QHash<int, int> redirectionPorts{{16993, 16995}, {16992, 16994}};
    int stillEveryMs = 300'000; // a card that is only shown: a still this often (STILL_EVERY)
    int stillRetryMs = 15'000;  // after a still that came to nothing, doubling up to stillEveryMs (STILL_RETRY)
    int stillWaitMs = 38'000;   // a still waits for its session's first frame (STILL_WAIT)
    int badHoldMs = 15'000;     // a refusal of the screen's left alone this long, each time (BAD_HOLD)
    int inUseMostMs = 60'000;   // another viewer has its KVM: asked again after this at the most (IN_USE_MOST)
    int bridgeMs = 20'000;      // after the engine ended a session at its time, the last still stands in (BRIDGE)
    int timeoutSlackMs = 5000;  // ...where it ended this long before its SessionTimeout or later (TIMEOUT_SLACK)
    int startingMs = 90'000;    // after the PC came on, its port's silence is its start's (STARTING)
    int kvmEveryMs = 300'000;   // how its KVM is set up is read again this often (KVM_TTL)
    int offerWaitMs = 5000;     // a power cut or cycle offered again after this program's session (OFFER_WAIT)
    int offerEveryMs = 500;     // ...asked this often meanwhile (OFFER_EVERY)
    // Where the card's name is found (a test's own, for a name found at two addresses); none: Windows'.
    std::function<void(const QString& name, QObject* context, std::function<void(QList<QHostAddress>)> found)> lookUp;
};

// What the engine says of its KVM, as a look reads it (the web's _read_kvm), each part known or not. Unknown is not
// "no": a session opens only where every part is known to allow it (M3).
struct AmtKvm {
    enum class State { Unknown, Enabled, Disabled, Mebx, Absent };
    State state = State::Unknown;
    QString control; // "none", "client", "admin"; empty: not known
    std::optional<bool> consent;
    std::optional<bool> listener;
    std::optional<int> sessionTimeoutMinutes;
    bool read = false; // read at all
};

// Intel's handshake on the redirection port, before RFB, for one session (RfbScreen::Before), with the password: the
// Digest answer is made here, once the engine asked and its realm is the one of the engine that said which PC it is
// (or nothing of the password goes), and what the sign-in came to is told to the pacing of both of the engine's ports
// (AmtAsker::markOf, the road "login") as it comes. On the thread of its screen.
class AmtHandshake final : public RfbScreen::Before {
public:
    // What a session's sign-in came to, for whoever ends the session (and its pacing, once: settle()).
    struct Marks {
        AmtAsker::Where where;
        SecretText password;
        AmtAsker::Pace pace;
        std::optional<SignInPacing::Sent> sent; // the password went, under this
        bool verdict = false;                   // the engine said yes or no to it
        bool taken = false;
        bool refusing = false;           // its no was the engine refusing this PC
        bool cutEarly = false;           // the line ended before the password went
        bool settled = false;            // what came of it was told to the pacing
        std::optional<base::Error> said; // what it failed with, in the program's words
        // A sign-in that went and was answered neither yes nor no is told to the pacing as that.
        void settle();
        ~Marks();
        Marks() = default;
        Marks(const Marks&) = delete;
        Marks& operator=(const Marks&) = delete;
        Marks(Marks&&) = delete;
        Marks& operator=(Marks&&) = delete;
    };

    AmtHandshake(std::shared_ptr<Marks> marks, const QByteArray& realm);
    ~AmtHandshake() override;
    AmtHandshake(const AmtHandshake&) = delete;
    AmtHandshake& operator=(const AmtHandshake&) = delete;
    AmtHandshake(AmtHandshake&&) = delete;
    AmtHandshake& operator=(AmtHandshake&&) = delete;

    QByteArray takeOutgoing() override;
    void feed(const QByteArray& bytes) override;
    bool over() const override;
    QByteArray takeLeftover() override;
    std::optional<base::Error> failed() const override;
    int answersRead() const override;
    bool awaitsServer() const override;
    base::Error tooLate() const override;
    std::optional<base::Error> cut(DeviceLine::End why) override;

    // Its words (the web's).
    static QString inUseWords();
    static QString otherEngineWords();

private:
    void answerTheChallenge();
    void failWith(base::Error why);

    std::shared_ptr<Marks> m_marks;
    std::unique_ptr<qkvm::amt::Redirection> m_redirection;
    bool m_answered = false;
    std::optional<base::Error> m_failed;
};

} // namespace qkvm::core
