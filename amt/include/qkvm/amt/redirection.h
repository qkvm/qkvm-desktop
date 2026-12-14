#pragma once

#include <qkvm/base/result.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Intel AMT's redirection port, up to where the remote screen's RFB begins (docs/amt-design.md section 2, Screen): the
// handshake of Intel's own, which the engine asks for on its redirection port (16995 beside 16993, 16994 beside 16992)
// before it sends any of the PC's screen. As the web's app/qkvm/amt.py has it (`redirect`, `signed_in`), without the
// network, the password or the time (all of which are elsewhere: core's AmtScreen).
//
// How it goes. The viewer asks for a KVM session (START_KVM); the engine says it started one (or that another viewer
// has its KVM, or that it starts none), with what the PC's maker adds. The viewer asks which sign-ins it takes, and
// the engine answers; Digest must be one. The viewer says its name, and the engine answers with its realm and a
// nonce, as a 401 does: the challenge. That realm must be the one of the engine that said which PC it is (on
// WS-Management's port, a moment before): another engine on this port is told nothing more, the password least of
// all. The viewer answers the challenge (the Digest response is the caller's sum: the password never comes here), and
// the engine says yes or no. After a yes the viewer says the KVM may begin; the engine says it does (after a mark or
// two that the session is being recorded), and from the next byte on, what arrives is RFB.
//
// Nothing here trusts what arrives: every answer is read by its kind, and an answer that says it carries more than
// any does is refused before it is kept. Plain C++ on the standard library alone; one thread at a time uses one.
namespace qkvm::amt {

using Bytes = std::vector<std::uint8_t>;

inline constexpr std::string_view uri = "/RedirectionService"; // what the redirection port's Digest is made over
inline constexpr std::string_view method = "POST";             // ...and the method it is made with
inline constexpr std::string_view nonceCount = "00000002";     // its nonce count, as MeshCommander sends it
inline constexpr std::string_view quality = "auth";            // its qop
inline constexpr std::size_t mostSignInData = 1024; // bytes an answer to a sign-in message may carry: three short texts
inline constexpr int mostRecorded = 4;              // "this session is being recorded" marks taken before the KVM
inline constexpr std::size_t mostUser = 255;        // bytes of a user name the sign-in can carry

// What a failure says, as the web's rfb errors (the codes are the program's; the words are the web's).
namespace code {
inline constexpr std::string_view protocol = "protocol";        // what answers is not an engine's redirection port
inline constexpr std::string_view refused = "refused";          // the engine starts no session just now
inline constexpr std::string_view inUse = "in_use";             // another viewer has its KVM
inline constexpr std::string_view otherEngine = "other_engine"; // another realm than the engine that said its PC
inline constexpr std::string_view auth = "auth";                // it said no to the password: only that
inline constexpr std::string_view unsupported = "unsupported";  // no Digest sign-in, or a name it cannot carry
inline constexpr std::string_view limit = "limit";              // an answer longer than any
} // namespace code

// What the engine asks the password to be answered over.
struct Challenge {
    std::string realm;
    std::string nonce;
};

// One handshake. What is fed is what the engine sent, in any pieces; what is taken is what is to be sent to it. A
// failure ends it: nothing more is read, and nothing more is given to send.
class Redirection {
public:
    // `user`: the name the sign-in goes under. `realm`: the realm of the engine that said which PC it is (none: not
    // compared, which only a test asks for). A name that is empty or longer than mostUser bytes fails it at once, with
    // nothing to send.
    Redirection(std::string user, std::optional<std::string> realm);

    // What is to be sent now, taken: the next call gives only what has come to be sent since.
    Bytes takeOutgoing();
    // What came from the engine. After the handshake is over, what is fed is kept with what is left over.
    void feed(std::span<const std::uint8_t> bytes);

    // The engine asked for the password, and its realm is the one expected: the challenge, to be answered with
    // `answer`. Nothing of the answer is sent before; null while none is waiting.
    const Challenge* challenge() const;
    // The answer to the challenge: a cnonce of the caller's chance and the Digest response over it (the caller's sum,
    // response = MD5(MD5(user:realm:password):nonce:nonceCount:cnonce:auth:MD5(POST:uri)), hexadecimal). Each a text
    // of at most 255 bytes; nothing is done where no challenge waits.
    void answer(std::string_view cnonce, std::string_view response);

    // The answer made with the password was given to send.
    bool passwordWent() const { return m_passwordWent; }
    // The engine said yes to it (whatever follows: the password was taken).
    bool taken() const { return m_taken; }
    // The engine said its session is being recorded (before the KVM began).
    bool recorded() const { return m_recorded; }
    // The KVM began: what arrives from here on is RFB.
    bool over() const { return m_step == Step::Over; }
    // What came after the handshake, taken (RFB's first bytes).
    Bytes takeLeftover();
    // Why it failed, where it did.
    const std::optional<base::Error>& failed() const { return m_failed; }
    // How many of the engine's answers have been read whole so far (the caller gives each its time).
    int answersRead() const { return m_answers; }
    // Whether the engine is waited for (not while the challenge waits for its answer, after the handshake, or after
    // a failure).
    bool awaitsEngine() const;
    // Bytes kept that no step has read yet (never more than the longest answer, while the engine is waited for).
    std::size_t held() const { return m_in.size(); }

private:
    enum class Step { Started, Maker, Offered, Challenged, Answering, Verdict, Going, Begun, Over, Failed };

    void read();
    bool step();
    void fail(std::string_view code, std::string message);
    void say(const Bytes& bytes);
    // A sign-in answer whole in what is kept: (said, kind, data), and taken from it; none while it is not whole yet
    // (or it failed, said by `failed`).
    struct SignInAnswer {
        std::uint8_t said;
        std::uint8_t kind;
        Bytes data;
    };
    std::optional<SignInAnswer> signInAnswer();

    std::string m_user;
    std::optional<std::string> m_realm;
    Step m_step = Step::Started;
    Bytes m_in;
    Bytes m_out;
    std::size_t m_makerBytes = 0;
    int m_marks = 0;
    int m_answers = 0;
    std::optional<Challenge> m_challenge;
    bool m_passwordWent = false;
    bool m_taken = false;
    bool m_recorded = false;
    std::optional<base::Error> m_failed;
};

// A sign-in message of the redirection port (as the engine reads them): its kind, then the texts, each with its length
// in the byte before it. Each text at most 255 bytes.
Bytes signInMessage(std::uint8_t kind, const std::vector<std::string_view>& texts);

// The bytes the protocol names.
inline constexpr std::uint8_t started = 0x11;       // the engine's answer to a session's start
inline constexpr std::uint8_t authenticate = 0x13;  // a sign-in message
inline constexpr std::uint8_t authenticated = 0x14; // the engine's answer to one
inline constexpr std::uint8_t kvmGoing = 0x41;      // "the KVM begins"
inline constexpr std::uint8_t recordedMark = 0xF0;  // "this session is being recorded"
inline constexpr std::uint8_t inUseStatus = 2;      // what an engine answers a start with while another has its KVM
inline constexpr std::uint8_t query = 0;            // a sign-in message: "which do you take"
inline constexpr std::uint8_t digest = 4;           // ...and Digest, with qop and a cnonce
inline constexpr std::uint8_t accepted = 0;         // what the engine says to one: yes
inline constexpr std::uint8_t asking = 1;           // ...or "not so" (with the challenge to answer, or a no)

// What the viewer sends to start a KVM session, and to let it begin once signed in.
Bytes startKvm();
Bytes kvmGo();

} // namespace qkvm::amt
