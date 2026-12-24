#include "browser_sign_in.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace qkvm::ui {

namespace {

// How long after its code can be typed no more it is still asked of: a code typed in the last second is answered for
// that long after it (the server hands it over within a minute).
constexpr int secondsAfterItsTime = 60;

// Whether what came of an asking says nothing of the sign-in itself: no answer, one on its way broken off, a gateway's
// word in the server's place, a fault or a rush of the server's. It is asked again then, until its time is over. Any
// other is the end of it: the server's own word (it knows it no more, "No" was pressed, the yes was taken back, it is
// locked), a certificate that is not the server's, no QKVM this program speaks to.
bool saysNothingOfIt(const base::Error& error)
{
    using core::ServerClient;
    constexpr std::array<std::string_view, 7> nothing{ServerClient::unreachable,
                                                      ServerClient::notSent,
                                                      ServerClient::superseded,
                                                      "refused",
                                                      "internal",
                                                      "timeout",
                                                      "busy"};
    return std::ranges::find(nothing, std::string_view(error.code)) != nothing.end();
}

} // namespace

BrowserSignIn::BrowserSignIn(core::ServerClient& client, QObject* parent) : QObject(parent), m_client(client)
{
    m_next.setSingleShot(true);
    m_end.setSingleShot(true);
    connect(&m_next, &QTimer::timeout, this, &BrowserSignIn::ask);
    connect(&m_end, &QTimer::timeout, this, [this] { end({ranOut, {}}); });
}

void BrowserSignIn::begin(Told told)
{
    stop();
    m_told = std::move(told);
    base::Result<core::HandoffVerifier> verifier = core::HandoffVerifier::made();
    if (!verifier) {
        end(verifier.error());
        return;
    }
    m_verifier = std::move(verifier).value();
    m_asking = true;
    m_client.beginHandoff(m_verifier->challenge(), [this, turn = m_turn](const base::Result<core::Handoff>& begun) {
        if (turn != m_turn) {
            return;
        }
        m_asking = false;
        if (!begun) {
            end(begun.error());
            return;
        }
        base::Result<QString> code = m_verifier->code(begun.value().id, begun.value().wall);
        if (!code) {
            end(code.error());
            return;
        }
        m_code = std::move(code).value();
        m_begun = begun.value();
        m_end.start((m_begun->expiresInSeconds + secondsAfterItsTime) * m_secondMs);
        // (Copies: whoever hears it may stop this, or begin another, there and then.)
        const auto told = m_told.begun;
        const core::Handoff given = *m_begun;
        ask();
        told(given);
    });
}

void BrowserSignIn::stop()
{
    ++m_turn;
    m_next.stop();
    m_end.stop();
    m_verifier.reset();
    m_begun.reset();
    m_code.clear();
    if (std::exchange(m_asking, false)) {
        // (A yes still on its way gives the client no session either.)
        m_client.endTheVisit();
    }
}

void BrowserSignIn::ask()
{
    // (One question at a time: the next is asked a while after the answer to this one.)
    m_asking = true;
    m_client.pollHandoff(*m_begun, *m_verifier, [this, turn = m_turn](const base::Result<core::HandoffWord>& word) {
        if (turn != m_turn) {
            return;
        }
        m_asking = false;
        if (word && word.value().account) {
            const auto signedIn = m_told.signedIn;
            stop();
            signedIn(*word.value().account);
        } else if (word || saysNothingOfIt(word.error())) {
            m_next.start(std::max(m_begun->everySeconds * m_secondMs, word ? word.value().waitMs : 0));
        } else {
            // (It ran out, was handed over with an answer that never came, or the server was restarted: one word of the
            // server's for all of them, and one of this program's.)
            end(word.error().code == "not_found" ? base::Error{ranOut, {}} : word.error());
        }
    });
}

void BrowserSignIn::end(const base::Error& why)
{
    const auto over = m_told.over;
    stop();
    over(why);
}

} // namespace qkvm::ui
