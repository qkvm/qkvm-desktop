#pragma once

#include <qkvm/amt/redirection.h>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

// What an engine says on its redirection port, made by hand as Intel's handshake has it (and as the stand-in engine of
// core's tests, amt_by_hand.h, says it): for the handshake's tests, its chance test and the fuzz target's seeds.
namespace qkvm::amt::tests {

inline Bytes join(std::initializer_list<Bytes> parts)
{
    Bytes all;
    for (const Bytes& part : parts) {
        all.insert(all.end(), part.begin(), part.end());
    }
    return all;
}

inline Bytes bytesOf(std::string_view text)
{
    return {text.begin(), text.end()};
}

// The answer to a session's start: its status, and what the PC's maker adds.
inline Bytes startedWith(std::uint8_t status, const Bytes& maker = {})
{
    Bytes answer = {started, status, 0, 0, 1, 0, 12, 0, 0, 0, 0, 0, static_cast<std::uint8_t>(maker.size())};
    answer.insert(answer.end(), maker.begin(), maker.end());
    return answer;
}

// An answer to a sign-in message: what it says, of which kind, carrying `data` (`length`: what its head says, where
// that is not the data's own).
inline Bytes signInAnswer(std::uint8_t said, std::uint8_t kind, const Bytes& data, std::int64_t length = -1)
{
    const auto size = static_cast<std::uint32_t>(length < 0 ? static_cast<std::int64_t>(data.size()) : length);
    Bytes answer = {authenticated,
                    said,
                    0,
                    0,
                    kind,
                    static_cast<std::uint8_t>(size & 0xFF),
                    static_cast<std::uint8_t>((size >> 8) & 0xFF),
                    static_cast<std::uint8_t>((size >> 16) & 0xFF),
                    static_cast<std::uint8_t>((size >> 24) & 0xFF)};
    answer.insert(answer.end(), data.begin(), data.end());
    return answer;
}

// Texts as an answer carries them: each with its length in the byte before it.
inline Bytes texts(std::initializer_list<std::string_view> each)
{
    Bytes data;
    for (const std::string_view text : each) {
        data.push_back(static_cast<std::uint8_t>(text.size()));
        data.insert(data.end(), text.begin(), text.end());
    }
    return data;
}

inline Bytes offering(const Bytes& kinds)
{
    return signInAnswer(accepted, query, kinds);
}

inline Bytes challenging(std::string_view realm, std::string_view nonce, std::string_view qop = "auth")
{
    return signInAnswer(asking, digest, texts({realm, nonce, qop}));
}

inline Bytes going(int marks = 0)
{
    Bytes said(static_cast<std::size_t>(marks), recordedMark);
    said.insert(said.end(), {kvmGoing, 0, 0, 0, 0, 0, 0, 0});
    return said;
}

inline constexpr std::string_view realmOfIt = "Digest:A1B2C3D4E5F60718293A4B5C6D7E8F90";
inline constexpr std::string_view nonceOfIt = "q2Xc4FhK9pLm0zR7";
inline constexpr std::string_view rfbGreeting = "RFB 004.000\n";

// A whole handshake as an engine says it: up to its challenge, and from its verdict on (with the RFB that follows).
struct Said {
    Bytes beforeAnswer;
    Bytes afterAnswer;
};

struct Engine {
    std::uint8_t status = 0;
    Bytes maker;
    Bytes kinds = {1, 3, 4};
    std::string realm = std::string(realmOfIt);
    std::string nonce = std::string(nonceOfIt);
    std::string qop = "auth";
    std::uint8_t verdict = accepted;
    int marks = 0;
    Bytes rfb = bytesOf(rfbGreeting);
};

inline Said says(const Engine& engine)
{
    return {join({startedWith(engine.status, engine.maker), offering(engine.kinds),
                  challenging(engine.realm, engine.nonce, engine.qop)}),
            join({signInAnswer(engine.verdict, digest, {}), going(engine.marks), engine.rfb})};
}

// The input of the fuzz target's harness (fuzz/fuzz_redirection.h): the size of the parts it is fed in, how much of it
// comes before the answer to the challenge, and the engine's bytes.
inline Bytes harnessInput(std::uint8_t part, const Said& said)
{
    const auto before = static_cast<std::uint16_t>(said.beforeAnswer.size());
    Bytes input = {part, static_cast<std::uint8_t>(before & 0xFF), static_cast<std::uint8_t>(before >> 8)};
    input.insert(input.end(), said.beforeAnswer.begin(), said.beforeAnswer.end());
    input.insert(input.end(), said.afterAnswer.begin(), said.afterAnswer.end());
    return input;
}

} // namespace qkvm::amt::tests
