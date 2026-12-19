#include <qkvm/amt/redirection.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <set>
#include <utility>

namespace qkvm::amt {

namespace {

constexpr std::size_t startedBytes =
    13;                               // the engine's answer to a start: four, then nine (the last: the maker's count)
constexpr std::size_t headBytes = 9;  // an answer to a sign-in message, before what it carries
constexpr std::size_t beganBytes = 7; // what follows "the KVM begins"

std::string hexByte(std::uint8_t byte)
{
    char text[8] = {};
    std::snprintf(text, sizeof text, "0x%02x", unsigned{byte});
    return text;
}

// What the engine hands out to be sent back to it (its realm, a nonce): what may stand in a quoted string of a
// header, as the web's HANDED has it.
bool handed(std::string_view text)
{
    if (text.empty() || text.size() > 1024) {
        return false;
    }
    return std::ranges::all_of(text, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return (byte >= 0x20 && byte <= 0x21) || (byte >= 0x23 && byte <= 0x5b) || (byte >= 0x5d && byte <= 0x7e);
    });
}

// Whether a qop the engine offers names "auth" among its parts (blanks around each, and case, aside).
bool offersAuth(std::string_view qop)
{
    std::size_t at = 0;
    while (at <= qop.size()) {
        const std::size_t end = std::min(qop.find(',', at), qop.size());
        std::string part(qop.substr(at, end - at));
        const auto blank = [](unsigned char c) { return std::isspace(c) != 0; };
        while (!part.empty() && blank(static_cast<unsigned char>(part.back()))) {
            part.pop_back();
        }
        std::size_t first = 0;
        while (first < part.size() && blank(static_cast<unsigned char>(part[first]))) {
            ++first;
        }
        part.erase(0, first);
        std::ranges::transform(part, part.begin(),
                               [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
        if (part == quality) {
            return true;
        }
        at = end + 1;
    }
    return false;
}

std::uint32_t littleEndian(const Bytes& bytes, std::size_t at)
{
    return std::uint32_t{bytes[at]} | (std::uint32_t{bytes[at + 1]} << 8) | (std::uint32_t{bytes[at + 2]} << 16) |
           (std::uint32_t{bytes[at + 3]} << 24);
}

} // namespace

Bytes signInMessage(std::uint8_t kind, const std::vector<std::string_view>& texts)
{
    Bytes data;
    for (const std::string_view text : texts) {
        const std::size_t length = std::min<std::size_t>(text.size(), 255);
        data.push_back(static_cast<std::uint8_t>(length));
        data.insert(data.end(), text.begin(), text.begin() + static_cast<std::ptrdiff_t>(length));
    }
    const auto size = static_cast<std::uint32_t>(data.size());
    Bytes message = {authenticate,
                     0,
                     0,
                     0,
                     kind,
                     static_cast<std::uint8_t>(size & 0xFF),
                     static_cast<std::uint8_t>((size >> 8) & 0xFF),
                     static_cast<std::uint8_t>((size >> 16) & 0xFF),
                     static_cast<std::uint8_t>((size >> 24) & 0xFF)};
    message.insert(message.end(), data.begin(), data.end());
    return message;
}

Bytes startKvm()
{
    return {0x10, 0x01, 0x00, 0x00, 'K', 'V', 'M', 'R'};
}

Bytes kvmGo()
{
    return {0x40, 0, 0, 0, 0, 0, 0, 0};
}

Redirection::Redirection(std::string user, std::optional<std::string> realm)
    : m_user(std::move(user)), m_realm(std::move(realm))
{
    if (m_user.empty() || m_user.size() > mostUser) {
        fail(code::unsupported, "the user name is not one the redirection port's sign-in can carry");
        return;
    }
    say(startKvm());
}

Bytes Redirection::takeOutgoing()
{
    return std::exchange(m_out, {});
}

void Redirection::feed(std::span<const std::uint8_t> bytes)
{
    if (m_step == Step::Failed || bytes.empty()) {
        return;
    }
    if (m_step == Step::Answering) {
        // (The engine has asked for the password and has it not yet: whatever it says now, a yes least of all, is not
        // an answer to it.)
        fail(code::protocol, "the engine's handshake went wrong: it said more before its challenge was answered");
        return;
    }
    m_in.insert(m_in.end(), bytes.begin(), bytes.end());
    if (m_step != Step::Over) {
        read();
    }
}

const Challenge* Redirection::challenge() const
{
    return m_step == Step::Answering && m_challenge ? &*m_challenge : nullptr;
}

void Redirection::answer(std::string_view cnonce, std::string_view response)
{
    if (m_step != Step::Answering || !m_challenge) {
        return;
    }
    if (cnonce.empty() || cnonce.size() > 255 || response.empty() || response.size() > 255) {
        fail(code::unsupported, "the answer to the engine's challenge is not one its sign-in can carry");
        return;
    }
    const Challenge asked = *std::exchange(m_challenge, std::nullopt);
    say(signInMessage(digest, {m_user, asked.realm, asked.nonce, uri, cnonce, nonceCount, response, quality}));
    m_passwordWent = true;
    m_step = Step::Verdict;
}

Bytes Redirection::takeLeftover()
{
    if (m_step != Step::Over) {
        return {};
    }
    return std::exchange(m_in, {});
}

bool Redirection::awaitsEngine() const
{
    return m_step != Step::Answering && m_step != Step::Over && m_step != Step::Failed;
}

void Redirection::read()
{
    while (step()) {
    }
}

void Redirection::fail(std::string_view code, std::string message)
{
    m_step = Step::Failed;
    m_failed = base::Error{std::string(code), std::move(message)};
    m_out.clear();
    m_in.clear();
    m_challenge.reset();
}

void Redirection::say(const Bytes& bytes)
{
    m_out.insert(m_out.end(), bytes.begin(), bytes.end());
}

std::optional<Redirection::SignInAnswer> Redirection::signInAnswer()
{
    if (m_in.empty()) {
        return std::nullopt;
    }
    if (m_in[0] != authenticated) {
        fail(code::protocol, "the engine's handshake went wrong: it said " + hexByte(m_in[0]) +
                                 " where its answer to the sign-in belongs");
        return std::nullopt;
    }
    if (m_in.size() < headBytes) {
        return std::nullopt;
    }
    const std::uint32_t length = littleEndian(m_in, 5);
    if (length > mostSignInData) {
        fail(code::limit, "the engine's answer to the sign-in says it is " + std::to_string(length) +
                              " bytes long, which no such answer is");
        return std::nullopt;
    }
    if (m_in.size() < headBytes + length) {
        return std::nullopt;
    }
    SignInAnswer answer{m_in[1], m_in[4], Bytes(m_in.begin() + headBytes, m_in.begin() + headBytes + length)};
    m_in.erase(m_in.begin(), m_in.begin() + static_cast<std::ptrdiff_t>(headBytes + length));
    ++m_answers;
    return answer;
}

// One step of the handshake, where what it reads is all here: true where it took one (and another may follow).
bool Redirection::step()
{
    switch (m_step) {
    case Step::Started: {
        if (m_in.empty()) {
            return false;
        }
        if (m_in[0] != started) {
            fail(code::protocol, "what answers on the redirection port is not Intel AMT's redirection service");
            return false;
        }
        if (m_in.size() < 2) {
            return false;
        }
        if (m_in[1] == inUseStatus) {
            fail(code::inUse, "another viewer has its KVM: the engine gives one session at a time");
            return false;
        }
        if (m_in[1] != 0) {
            fail(code::refused, "the engine does not start a KVM session (it answers " + std::to_string(m_in[1]) + ")");
            return false;
        }
        if (m_in.size() < startedBytes) {
            return false;
        }
        m_makerBytes = m_in[startedBytes - 1];
        m_in.erase(m_in.begin(), m_in.begin() + startedBytes);
        m_step = Step::Maker;
        return true;
    }
    case Step::Maker:
        // (What the maker of the PC adds to the answer: nothing this program reads. The answer is read whole with it,
        // one answer: 030d-1-F5.)
        if (m_in.size() < m_makerBytes) {
            return false;
        }
        m_in.erase(m_in.begin(), m_in.begin() + static_cast<std::ptrdiff_t>(m_makerBytes));
        ++m_answers;
        say(signInMessage(query, {}));
        m_step = Step::Offered;
        return true;
    case Step::Offered: {
        const std::optional<SignInAnswer> offered = signInAnswer();
        if (!offered) {
            return false;
        }
        if (offered->kind != query) {
            fail(code::protocol, "the engine answered which sign-ins it takes with another kind of answer");
            return false;
        }
        if (std::ranges::find(offered->data, digest) == offered->data.end()) {
            const std::set<std::uint8_t> kinds(offered->data.begin(), offered->data.end());
            std::string named;
            for (const std::uint8_t kind : kinds) {
                named += (named.empty() ? "" : ", ") + std::to_string(kind);
            }
            fail(code::unsupported, "the engine does not take a Digest sign-in on its redirection port (it offers " +
                                        (named.empty() ? std::string("none") : named) + ")");
            return false;
        }
        // The name and where, and nothing else: the engine answers with its realm and a nonce, as a 401 does.
        say(signInMessage(digest, {m_user, "", "", uri, "", "", "", ""}));
        m_step = Step::Challenged;
        return true;
    }
    case Step::Challenged: {
        const std::optional<SignInAnswer> asked = signInAnswer();
        if (!asked) {
            return false;
        }
        if (asked->kind != digest || asked->said != asking) {
            fail(code::protocol, "the engine did not ask for the password the way Digest does (it answered " +
                                     std::to_string(asked->said) + " of kind " + std::to_string(asked->kind) + ")");
            return false;
        }
        std::vector<std::string> texts;
        std::size_t at = 0;
        for (int text = 0; text < 3; ++text) {
            if (at >= asked->data.size() || at + 1 + asked->data[at] > asked->data.size()) {
                fail(code::protocol, "the engine's answer to the sign-in is cut short");
                return false;
            }
            const auto begin = asked->data.begin() + static_cast<std::ptrdiff_t>(at + 1);
            texts.emplace_back(begin, begin + asked->data[at]);
            at += 1 + std::size_t{asked->data[at]};
        }
        if (!handed(texts[0]) || !handed(texts[1])) {
            fail(code::protocol, "the engine's challenge holds what no challenge does");
            return false;
        }
        if (!offersAuth(texts[2])) {
            fail(code::unsupported, "the engine wants a kind of Digest this program does not answer");
            return false;
        }
        if (m_realm && texts[0] != *m_realm) {
            // (On this very connection, which the password and then the keys take: an engine that signs in in another
            // realm than the one that said which PC it is, is another engine.)
            fail(code::otherEngine, "the engine on its redirection port signs in in another realm than the engine that "
                                    "said which PC it is");
            return false;
        }
        if (!m_in.empty()) {
            fail(code::protocol, "the engine's handshake went wrong: it said more before its challenge was answered");
            return false;
        }
        m_challenge = Challenge{texts[0], texts[1]};
        m_step = Step::Answering;
        return false;
    }
    case Step::Verdict: {
        const std::optional<SignInAnswer> verdict = signInAnswer();
        if (!verdict) {
            return false;
        }
        if (verdict->said == asking && verdict->kind == digest) {
            fail(code::auth, "the engine rejected the password");
            return false;
        }
        if (verdict->said != accepted) {
            fail(code::refused, "the engine answered the sign-in with " + std::to_string(verdict->said) +
                                    ", which is neither yes nor no");
            return false;
        }
        m_taken = true;
        say(kvmGo());
        m_step = Step::Going;
        return true;
    }
    case Step::Going:
        if (m_in.empty()) {
            return false;
        }
        if (m_in[0] == recordedMark && m_marks < mostRecorded) {
            ++m_marks;
            m_recorded = true;
            m_in.erase(m_in.begin());
            ++m_answers;
            return true;
        }
        if (m_in[0] != kvmGoing) {
            fail(code::protocol,
                 "the engine's handshake went wrong: it said " + hexByte(m_in[0]) + " where the KVM begins");
            return false;
        }
        m_in.erase(m_in.begin());
        m_step = Step::Begun;
        return true;
    case Step::Begun:
        // (Its byte and these seven are one answer, read whole here: 030d-1-F5.)
        if (m_in.size() < beganBytes) {
            return false;
        }
        m_in.erase(m_in.begin(), m_in.begin() + beganBytes);
        ++m_answers;
        m_step = Step::Over;
        return false;
    case Step::Answering:
    case Step::Over:
    case Step::Failed:
        return false;
    }
    return false;
}

} // namespace qkvm::amt
