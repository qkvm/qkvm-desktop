#include "../../bmc/tests/chance.h"
#include "../fuzz/fuzz_redirection.h"
#include "engine_says.h"

#include <QTest>
#include <qkvm/amt/redirection.h>

#include <string>

// What could answer on an engine's redirection port, made by chance and the same at every run: handshakes as an engine
// says them, with what the maker adds, marks that the session is recorded, any sign-ins offered, any realm, nonce and
// qop; then cut anywhere and damaged (a byte changed, bytes left out or added, a stream cut short). Every one is read
// by the fuzz target's own harness (fuzz/fuzz_redirection.h), which holds each step to the handshake's promises; and an
// undamaged one of the realm expected reaches the KVM, one of another realm sends nothing of the password.
using namespace qkvm::amt;
using namespace qkvm::amt::tests;
using qkvm::bmc::tests::Chance;
namespace fuzz = qkvm::fuzz;

namespace {

Bytes someBytes(Chance& chance, int many)
{
    Bytes found(static_cast<std::size_t>(many));
    for (std::uint8_t& byte : found) {
        byte = static_cast<std::uint8_t>(chance.below(256));
    }
    return found;
}

std::string someText(Chance& chance, int many)
{
    std::string text;
    for (int at = 0; at < many; ++at) {
        text.push_back(static_cast<char>(chance.between(0x20, 0x7e)));
    }
    return text;
}

Engine someEngine(Chance& chance)
{
    Engine engine;
    engine.maker = someBytes(chance, chance.oneIn(3) ? chance.below(40) : 0);
    engine.kinds = chance.oneIn(8) ? someBytes(chance, chance.below(6)) : Bytes{1, 3, 4};
    engine.realm = chance.oneIn(6) ? someText(chance, chance.between(1, 60)) : std::string(fuzz::redirectionRealm);
    engine.nonce = chance.oneIn(10) ? someText(chance, chance.below(80)) : someText(chance, 16);
    engine.qop = chance.oneIn(8) ? someText(chance, chance.below(12)) : std::string("auth");
    engine.verdict = static_cast<std::uint8_t>(chance.oneIn(6) ? chance.below(4) : 0);
    engine.marks = chance.oneIn(3) ? chance.below(7) : 0;
    engine.rfb = chance.oneIn(4) ? Bytes{} : bytesOf(rfbGreeting);
    return engine;
}

void damage(Chance& chance, Bytes& bytes)
{
    if (bytes.empty()) {
        return;
    }
    const auto at = static_cast<std::size_t>(chance.below(static_cast<int>(bytes.size())));
    switch (chance.below(4)) {
    case 0:
        bytes[at] = static_cast<std::uint8_t>(chance.below(256));
        break;
    case 1:
        bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(at));
        break;
    case 2: {
        const Bytes more = someBytes(chance, chance.between(1, 20));
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at), more.begin(), more.end());
        break;
    }
    default:
        bytes.resize(at);
        break;
    }
}

} // namespace

class TestRedirectionFuzz : public QObject {
    Q_OBJECT

private slots:
    void handshakesByChance()
    {
        Chance chance(0x5EED'A111'0005);
        int over = 0;
        int failed = 0;
        for (int round = 0; round < 20000; ++round) {
            const Engine engine = someEngine(chance);
            Said said = says(engine);
            const bool damaged = chance.oneIn(2);
            if (damaged) {
                damage(chance, chance.oneIn(2) ? said.beforeAnswer : said.afterAnswer);
            }
            const auto part =
                static_cast<std::uint8_t>(chance.oneIn(4) ? chance.between(1, 3) : chance.between(1, 255));
            const fuzz::RedirectionRead read = fuzz::readRedirection(harnessInput(part, said));
            over += read.over ? 1 : 0;
            failed += read.failed ? 1 : 0;
            if (!damaged && engine.realm != fuzz::redirectionRealm) {
                QVERIFY2(!read.passwordWent, "the password went to an engine of another realm");
            }
        }
        // (Both ends are reached often: the chance is not all refusals, nor all handshakes taken.)
        QVERIFY2(over > 2000, qPrintable(QString::number(over)));
        QVERIFY2(failed > 2000, qPrintable(QString::number(failed)));
    }

    // An engine as one is, fed in every size of part: the KVM begins, and RFB's first bytes are what is left over.
    void anEngineAsOneIsInEveryPart()
    {
        for (int part = 1; part <= 255; ++part) {
            const fuzz::RedirectionRead read = fuzz::readRedirection(
                harnessInput(static_cast<std::uint8_t>(part), says(Engine{.maker = {1, 2, 3}, .marks = 2})));
            QVERIFY2(read.over, qPrintable(QString::number(part)));
            QVERIFY(read.passwordWent);
        }
    }
};

QTEST_GUILESS_MAIN(TestRedirectionFuzz)
#include "test_redirection_fuzz.moc"
