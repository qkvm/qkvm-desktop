#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QChar>
#include <QLatin1StringView>
#include <QList>
#include <QString>
#include <qkvm/base/fuzz_promise.h>
#include <qkvm/core/amt_answers.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "fuzz_status.h"

// The harness of what an Intel AMT engine answers over WS-Management (fuzz_amt.cpp, libFuzzer's way in;
// test_core_amt_fuzz, inputs made by chance; test_core_fuzz_found, what it once found): amt_answers.cpp is compiled
// into the fuzz target. An input is one byte that says the answer's HTTP status (fuzz_status.h: 0 is 200), one that
// says the kind it is said to be (amts::kinds), and then what was said: read as what a 401 says of how it is to be
// signed in to (amt::challengeFrom, then answered as a sign-in answers it), and as the answer's body (amt::soapOf, then
// the instances of a listing's page read for a PC's number, as the driver and the adding read them). Held to the
// readers' promises: each read ends within a time of its own whatever it is given (amts::slowest: a reader that weighs
// each part against every other, as the challenge reader once did, takes seconds: L7); a challenge is taken from
// nothing longer than 16 KiB and hands out only what can go back in a header; an answer has no more depth, elements,
// text or namespace than is read, every text plain, a fault said as one, and said within its line in whole signs, whole
// where it fits (F1); and a PC's number is its own, none, or nothing.
//
// Its canary (fuzz_promise.h): a page of a listing (a PullResponse) taken as SOAP with status 200, in whose Items an
// instance says a PlatformGUID read as a PC's own number (the seeds' say none, or one of too few different digits).
namespace qkvm::fuzz {

namespace amts {

// The kinds an answer is said to be: SOAP's, XML's twice, and two that are neither.
inline constexpr std::array<const char*, 5> kinds{"application/soap+xml; charset=utf-8", "application/xml",
                                                  "text/xml; charset=UTF-8", "text/html", ""};
// The bounds soapOf reads with (amt_answers.cpp): so deep, so many elements, each text and namespace so long.
inline constexpr int deepest = 32;
inline constexpr int mostElements = 16'384;
inline constexpr qsizetype longestText = 512;
inline constexpr qsizetype longestNamespace = 256;
// What a 401 says that is weighed at all, and the most a field of it may hand out (challengeFrom).
inline constexpr qsizetype longestChallenges = qsizetype{16} * 1024;
inline constexpr qsizetype mostHanded = 1024;
// The longest either read may take of one input, whatever it is (L7). The readers' bounds make each a few
// milliseconds at the most; this is far from the fuzz step's -timeout, and far from a busy PC's hiccup.
inline constexpr std::chrono::milliseconds slowest{2000};

template <typename Read>
auto timed(const char* promised, Read&& read)
{
    const auto began = std::chrono::steady_clock::now();
    auto made = read();
    promise(std::chrono::steady_clock::now() - began <= slowest, promised);
    return made;
}

// Printable ASCII but the quote and the backslash: what stands in a quoted field of a header as it is.
inline bool handable(const QByteArray& text)
{
    return std::ranges::all_of(text,
                               [](char sign) { return sign >= 0x20 && sign <= 0x7e && sign != '"' && sign != '\\'; });
}

// A text as the reader shows one: no sign that prints nothing, no blank but the plain one, none at either end and never
// two in a row. A sign past the first 65,536 is read as one, from its two halves; a half alone prints nothing
// (030c-1-F12).
inline bool plain(const QString& text)
{
    if (text.startsWith(u' ') || text.endsWith(u' ') || text.contains(QLatin1StringView("  "))) {
        return false;
    }
    for (qsizetype at = 0; at < text.size(); ++at) {
        char32_t sign = text.at(at).unicode();
        if (text.at(at).isHighSurrogate() && at + 1 < text.size() && text.at(at + 1).isLowSurrogate()) {
            sign = QChar::surrogateToUcs4(text.at(at), text.at(at + 1));
            ++at;
        }
        if (sign != u' ' && (QChar::isSpace(sign) || !QChar::isPrint(sign))) {
            return false;
        }
    }
    return true;
}

inline void walk(const core::amt::Node& node, int depth, int& elements)
{
    promise(depth <= deepest, "an element deeper than is read");
    promise(++elements <= mostElements, "more elements than are read");
    promise(node.text.size() <= longestText, "a text longer than is read");
    promise(plain(node.text), "a text that is not plain");
    promise(node.space.size() <= longestNamespace, "a namespace longer than is read");
    for (const core::amt::Node& one : node.children) {
        walk(one, depth + 1, elements);
    }
}

// What an instance says of its PC's number, read as the driver reads it: every PlatformGUID it says, and whether one
// is a record or a text not as written.
inline std::optional<QString> numberOf(const core::amt::Node& instance)
{
    QList<QString> said;
    bool unclear = false;
    for (const core::amt::Node& one : instance.children) {
        if (one.name == u"PlatformGUID") {
            said.append(one.text);
            unclear = unclear || !one.children.isEmpty() || !one.exact;
        }
    }
    const std::optional<QString> number = core::amt::numberSaid(said, unclear);
    promise(!number || number->isEmpty() ||
                (number->size() == 36 && number->startsWith(QLatin1StringView("amt:")) &&
                 std::ranges::all_of(
                     number->sliced(4),
                     [](QChar sign) { return (sign >= u'0' && sign <= u'9') || (sign >= u'a' && sign <= u'f'); })),
            "a PC's number that is no mark");
    promise(!number || number->isEmpty() || (said.size() == 1 && !unclear),
            "a number read from a text said twice, as a record, or not as written");
    return number;
}

inline bool challenge(QByteArrayView said)
{
    namespace amt = core::amt;
    const std::optional<amt::Challenge> taken =
        timed("a challenge read slower than its time", [said] { return amt::challengeFrom(said); });
    if (!taken) {
        return false;
    }
    promise(said.size() <= longestChallenges, "a challenge taken from what is longer than any engine's");
    promise(handable(taken->realm) && handable(taken->nonce) && taken->realm.size() <= mostHanded &&
                taken->nonce.size() <= mostHanded &&
                (!taken->opaque || (handable(*taken->opaque) && taken->opaque->size() <= mostHanded)),
            "a challenge hands out what cannot go back in a header");
    promise(taken->algorithm == "MD5" || taken->algorithm == "MD5-SESS" || taken->algorithm == "SHA-256" ||
                taken->algorithm == "SHA-256-SESS",
            "a challenge of a hash that is not answered");
    static_cast<void>(amt::looksLikeAnEngine(said.first(std::min<qsizetype>(said.size(), 80)), taken));
    const QByteArray answer =
        amt::answerTo(*taken, 1, u"admin", u"P@ssw0rd", "POST", amt::wsman, QByteArrayView("0a4f113b"));
    promise(!answer.isEmpty() && !answer.contains('\r') && !answer.contains('\n') &&
                answer.contains("nonce=\"" + taken->nonce + "\""),
            "a sign-in that cannot go back in a header");
    return true;
}

// What an answer came to: taken as SOAP, and a PC's own number read from a listing's page of it.
struct Answered {
    bool taken = false;
    bool numbered = false;
};

inline Answered answer(int status, const char* kind, QByteArrayView said)
{
    namespace amt = core::amt;
    const base::Result<amt::Soap> soap = timed("an answer read slower than its time", [status, kind, said] {
        return amt::soapOf(status, QByteArrayView(kind), said);
    });
    if (!soap) {
        promise(soap.error().code == "bad_response" && soap.error().message.size() <= 200,
                "an answer that is no SOAP said otherwise");
        return {};
    }
    const amt::Soap& read = soap.value();
    promise(said.size() <= amt::mostAnswerBytes, "an answer taken that is longer than any engine's");
    promise(read.status == status, "an answer of another status");
    promise(read.isFault == (status != 200 || read.faultElement), "a fault not said as one, or a yes said as a fault");
    promise(!read.notAllowed() || read.isFault, "a refusal that is no fault");
    promise(read.subcode.size() <= 64 && read.reason.size() <= 200 && plain(read.subcode) && plain(read.reason),
            "a fault's words longer than their line, or not plain");
    if (read.isFault) {
        const std::string message = amt::faultSaid(read).message;
        promise(message.size() <= 300, "a fault said in more words than its line");
        // (In whole signs and plain, and whole where it fits: F1.)
        const QString words = QString::fromStdString(message);
        const QString told = !read.reason.isEmpty()    ? read.reason
                             : !read.subcode.isEmpty() ? read.subcode
                                                       : QStringLiteral("HTTP %1").arg(status);
        const QString whole = QStringLiteral("The machine answered: ") + told;
        promise(words.toStdString() == message && plain(words) && whole.startsWith(words) &&
                    (words == whole || whole.toUtf8().size() > 300),
                "a fault said in half a sign, not plain, or cut short where it fits");
    }
    int elements = 0;
    walk(read.body, 2, elements);
    const QLatin1StringView enumeration(amt::enumeration);
    const amt::Node* const page = read.body.child(u"PullResponse", enumeration);
    const amt::Node* const items = page != nullptr ? page->child(u"Items", enumeration) : nullptr;
    if (items == nullptr) {
        return {true, false};
    }
    bool numbered = false;
    for (const amt::Node& instance : items->children) {
        const std::optional<QString> number = numberOf(instance);
        numbered = numbered || (number && !number->isEmpty());
    }
    if (numbered && !read.isFault) {
        reached("a listing's page taken, a PlatformGUID in its Items read as a PC's own number");
    }
    return {true, numbered};
}

} // namespace amts

// What one input came to (for test_core_amt_fuzz, which sees that inputs made by chance reach each end).
struct AmtRead {
    bool challenge = false; // taken as a challenge
    bool soap = false;      // taken as SOAP
    bool numbered = false;  // a PC's own number read from a listing's page of it
};

inline AmtRead readAmt(std::span<const std::uint8_t> input)
{
    if (input.size() < 2) {
        return {};
    }
    const int status = statusOf(input[0]);
    const char* const kind = amts::kinds[input[1] % amts::kinds.size()];
    const QByteArrayView said(reinterpret_cast<const char*>(input.data()) + 2,
                              static_cast<qsizetype>(input.size() - 2));
    AmtRead read;
    read.challenge = amts::challenge(said);
    const amts::Answered answered = amts::answer(status, kind, said);
    read.soap = answered.taken;
    read.numbered = answered.numbered;
    return read;
}

} // namespace qkvm::fuzz
