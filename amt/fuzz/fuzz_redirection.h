#pragma once

#include <qkvm/amt/redirection.h>
#include <qkvm/base/fuzz_promise.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// The harness of Intel AMT's redirection handshake (fuzz_redirection.cpp, libFuzzer's way in;
// test_amt_redirection_fuzz, by chance; test_core_fuzz_found, what it once found). The input: the size of the parts the
// engine's bytes are fed in (its first byte), how many of them come before the challenge is answered (the next two,
// little-endian), and the engine's bytes. The challenge is answered the moment it is there, as AmtScreen answers it.
// Each step is held to the handshake's promises: nothing of the answer goes before the engine asked for it in the realm
// expected; no yes before the answer; nothing kept beyond the longest answer while the engine is waited for; nothing
// given to send after a failure.
//
// Its canary (fuzz_promise.h): the KVM begun after a mark that the session is recorded, with RFB's first bytes left
// over, fed in parts of under three bytes (every seed's parts are larger).
namespace qkvm::fuzz {

struct RedirectionRead {
    bool over = false;
    bool failed = false;
    bool passwordWent = false;
};

inline constexpr std::string_view redirectionUser = "admin";
inline constexpr std::string_view redirectionRealm = "Digest:A1B2C3D4E5F60718293A4B5C6D7E8F90";
inline constexpr std::string_view redirectionResponse = "0123456789abcdef0123456789abcdef";

inline RedirectionRead readRedirection(std::span<const std::uint8_t> input)
{
    if (input.size() < 3) {
        return {};
    }
    const std::size_t part = std::max<std::size_t>(1, input[0]);
    const std::size_t before = std::size_t{input[1]} | (std::size_t{input[2]} << 8);
    const std::span<const std::uint8_t> said = input.subspan(3);
    const std::span<const std::uint8_t> first = said.subspan(0, std::min(before, said.size()));
    const std::span<const std::uint8_t> then = said.subspan(first.size());

    amt::Redirection handshake{std::string(redirectionUser), std::string(redirectionRealm)};
    bool answered = false;
    int answers = 0;
    const amt::Bytes response(redirectionResponse.begin(), redirectionResponse.end());
    const auto sent = [&]() {
        const amt::Bytes out = handshake.takeOutgoing();
        if (!answered) {
            const auto found = std::ranges::search(out, response);
            promise(found.empty(), "the answer made with the password went before the engine asked for it");
        }
        promise(out.empty() || !handshake.failed(), "something given to send after the handshake failed");
    };
    const auto look = [&]() {
        promise(handshake.answersRead() >= answers, "fewer answers read than before");
        answers = handshake.answersRead();
        promise(!handshake.awaitsEngine() || handshake.held() <= 9 + amt::mostSignInData,
                "more kept than the longest answer while the engine is waited for");
        promise(!handshake.taken() || handshake.passwordWent(), "a yes to a password that did not go");
        promise(!handshake.over() || handshake.taken(), "the KVM begun without the sign-in taken");
        promise(!handshake.passwordWent() || answered, "the password went without its answer made");
        promise(!(handshake.over() && handshake.failed()), "both over and failed");
        if (const amt::Challenge* challenge = handshake.challenge(); challenge != nullptr) {
            promise(challenge->realm == redirectionRealm, "a challenge of another realm than the one expected");
            promise(!handshake.passwordWent(), "a challenge waiting after the password went");
            answered = true;
            handshake.answer("c0ffee", redirectionResponse);
            promise(handshake.passwordWent() || handshake.failed(), "the answer made and not given to send");
        }
        sent();
    };
    sent();
    for (const std::span<const std::uint8_t> stretch : {first, then}) {
        for (std::size_t at = 0; at < stretch.size(); at += part) {
            const bool wasFailed = handshake.failed().has_value();
            handshake.feed(stretch.subspan(at, std::min(part, stretch.size() - at)));
            promise(!wasFailed || handshake.answersRead() == answers, "read on after the handshake failed");
            look();
        }
    }
    if (handshake.over()) {
        const amt::Bytes left = handshake.takeLeftover();
        if (handshake.recorded() && !left.empty() && part < 3) {
            reached(
                "the KVM begun after a recorded mark, with RFB's first bytes left over, fed in parts of under three");
        }
    }
    return {handshake.over(), handshake.failed().has_value(), handshake.passwordWent()};
}

} // namespace qkvm::fuzz
