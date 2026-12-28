#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkCookie>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/amt_identity.h>
#include <qkvm/core/device_asker.h>
#include <qkvm/core/jetkvm_device.h>
#include <qkvm/core/kvm_adding.h>
#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/kvmd_codes.h>
#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/left_down.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/pacing_file.h>
#include <qkvm/core/redfish_device.h>
#include <qkvm/core/rfb_screen.h>
#include <qkvm/core/server_client.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/vnc_auth.h>
#include <qkvm/core/wiped.h>
#include <qkvm/rfb/rfb.h>

#include "jetkvm_by_hand.h"
#include "made_up_kvm.h"
#include "memory_secrets.h"
#include "proxmox_by_hand.h"
#include "proxmox_console_by_hand.h"
#include "proxmox_device_tests.h"
#include "redfish_device_tests.h"
#include "rfb_console_by_hand.h"

#ifdef _DEBUG
// Microsoft's C runtime in its debug form, whose heap the test program and Qt's debug libraries share:
// it shows a hook of the program's every block of memory before the block is given back.
#include <crtdbg.h>
// And Windows' own word on which library a return address is in (WhatIsGivenBack, what Qt's network made).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::MemorySecrets;

namespace {

#ifdef _DEBUG
// What is looked for in every block of memory that is given back while one of these is there: a secret, in either
// form the program holds it in, its UTF-16 (a QString's) and its UTF-8. A block that still holds it as it goes was
// given back without being written over, and leaves the secret in memory that nobody holds. (As in the wall's own test
// of what its store is handed, ui/tests/test_own_wall.cpp: the runtime's hook is one for the whole program, and what
// other threads give back meanwhile is looked through too, and holds nothing of a secret this test made for itself.)
//
// And what was made while it looks is followed until it is given back: every block made by what is looked at is known
// by its number, looked at whichever thread gives it back, and the heap as it stands is looked through for those that
// are held still (heldStill). So a road is over when nothing it made of the secret is held any more, and not after a
// wait: a copy kept past any such wait, or never given back, is found (the outside review of the wave 2 desktop, 6.6:
// a count of what was given back within 300 ms passed both).
class WhatIsGivenBack {
public:
    // `thisThreadOnly`: only what this thread makes and gives back is looked at (OnItsOwnThread's stand-ins make and
    // give back their own); else every thread's but those passed over (passOver). `passOverQtsNetwork`: and not what
    // Qt's network library made itself (its own copies of what a line of this program's sends, the one it hands its
    // thread to send among them, made on this thread, and its TLS's on a line's own: out of reach, SPEC section 8),
    // wherever that is given back. What the program made, or Qt's core on the program's behalf, is looked at whoever
    // gives it back.
    explicit WhatIsGivenBack(const QString& secret, bool utf8Too = true, bool thisThreadOnly = false,
                             bool passOverQtsNetwork = false)
    {
        Looking& now = looking();
        begin(now);
        now.only.store(thisThreadOnly ? std::this_thread::get_id() : std::thread::id());
        for (std::atomic<std::thread::id>& one : now.notThese) {
            one.store(std::thread::id());
        }
        now.qtsNetwork = passOverQtsNetwork ? GetModuleHandleW(L"Qt6Networkd.dll") : nullptr;
        {
            // (Its forms, made and written over before anything is watched: they are this test's, and go before.)
            QByteArray utf16(reinterpret_cast<const char*>(secret.utf16()), secret.size() * 2);
            QByteArray utf8 = utf8Too ? secret.toUtf8() : QByteArray();
            put(now.utf16, now.utf16Size, utf16);
            put(now.utf8, now.utf8Size, utf8);
            core::wipeInPlace(utf16);
            core::wipeInPlace(utf8);
        }
        now.before = _CrtSetAllocHook(&WhatIsGivenBack::look);
    }
    // Bytes as they are (a key's), on every thread. Nothing is made of them first.
    explicit WhatIsGivenBack(QByteArrayView bytes)
    {
        Looking& now = looking();
        begin(now);
        now.only.store(std::thread::id());
        for (std::atomic<std::thread::id>& one : now.notThese) {
            one.store(std::thread::id());
        }
        now.qtsNetwork = nullptr;
        now.utf16Size.store(0);
        const qsizetype length = std::min<qsizetype>(bytes.size(), static_cast<qsizetype>(now.utf8.size()));
        std::copy_n(bytes.data(), length, now.utf8.begin());
        now.utf8Size.store(length);
        now.before = _CrtSetAllocHook(&WhatIsGivenBack::look);
    }
    ~WhatIsGivenBack()
    {
        Looking& now = looking();
        _CrtSetAllocHook(now.before);
        now.utf16Size.store(0);
        now.utf8Size.store(0);
        now.only.store(std::thread::id());
        for (std::atomic<std::thread::id>& one : now.notThese) {
            one.store(std::thread::id());
        }
    }
    WhatIsGivenBack(const WhatIsGivenBack&) = delete;
    WhatIsGivenBack& operator=(const WhatIsGivenBack&) = delete;
    WhatIsGivenBack(WhatIsGivenBack&&) = delete;
    WhatIsGivenBack& operator=(WhatIsGivenBack&&) = delete;

    // How many blocks that were given back (or moved, as one that grows is) held it.
    static int holdingIt() { return looking().found.load(); }
    // What a thread gives back is not looked at (a stand-in's on a thread of its own: what it is sent is its own),
    // where every thread's is: four at the most.
    static void passOver(std::thread::id thread)
    {
        for (std::atomic<std::thread::id>& one : looking().notThese) {
            std::thread::id none;
            if (one.compare_exchange_strong(none, thread)) {
                return;
            }
        }
    }

    // How many blocks made while this looks, by what it looks at (and not by Qt's network itself where that is passed
    // over), hold it still: the heap as it stands, looked through. -1 where that cannot be told: the heap is not laid
    // out as this reads it, or more was made than this follows.
    static int heldStill()
    {
        Looking& now = looking();
        if (!now.laidOut || now.overflowed) {
            return -1;
        }
        // (Looked through from inside the hook, as a block is made on this thread: the runtime holds its heap's lock
        // there, and no thread changes the list of blocks while it is read.)
        now.scanned = -1;
        now.scanBy.store(std::this_thread::get_id());
        // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): a block of the runtime's own
        void* asking = std::malloc(1);
        std::free(asking); // NOLINT(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): given back at once
        now.scanBy.store(std::thread::id());
        return now.scanned;
    }

    // Lets the loop turn until no more than `atMost` of that is held (nothing, unless said), `ms` at the most: how many
    // are held still then.
    static int heldStillAfter(int ms, int atMost = 0)
    {
        QElapsedTimer waited;
        waited.start();
        int held = heldStill();
        while (held > atMost && waited.elapsed() < ms) {
            QTest::qWait(20);
            held = heldStill();
        }
        return held;
    }

private:
    // What the debug runtime puts before every block it hands out (debug_heap.cpp's _CrtMemBlockHeader), as it is
    // read here: the blocks in a list, the newest first. Looked at once before each look (begin), and nothing is read
    // by it where it is not so.
    struct BlockHeader {
        const BlockHeader* older;
        const BlockHeader* newer;
        const char* file;
        int line;
        int use;
        size_t size;
        long request;
        unsigned char gap[4];
    };
    // The blocks made while one of these looks that can be followed, by their numbers from the first one of the test
    // program: some 134 million.
    static constexpr long followed = long{1} << 27;
    struct Looking {
        std::array<char, 256> utf16{};
        std::atomic<qsizetype> utf16Size{0};
        std::array<char, 256> utf8{};
        std::atomic<qsizetype> utf8Size{0};
        std::atomic<int> found{0};
        std::atomic<std::thread::id> only{};                    // none: every thread
        std::array<std::atomic<std::thread::id>, 4> notThese{}; // (passOver)
        // Qt's network library, where what it makes itself is passed over (none: nothing is), and the libraries a
        // block is made through on the way (the runtime's, C's and C++'s, Qt's core): the first other one on the stack
        // made it.
        HMODULE qtsNetwork = nullptr;
        std::array<HMODULE, 4> passedBy{};
        // (What follows is read and written in the hook alone, under the runtime's lock, and before and after it.)
        bool laidOut = false;
        bool overflowed = false;
        long origin = -1;  // the number of the first block made while any of these looked
        long first = -1;   // the number of the first block made while this one looks
        long highest = -1; // the highest of this one's that was marked as what it looks at, from the origin
        // By their numbers from the origin: the blocks made by what this one looks at; and those Qt's network made
        // itself, while any of these looked (it may give one back while the next looks: a road ends once nothing of
        // the program's holds the secret, and Qt's line of it may go a moment after). Made outside the runtime's heap,
        // so that nothing of this is a block of it.
        std::uint64_t* mine = nullptr;
        std::uint64_t* qts = nullptr;
        std::atomic<std::thread::id> scanBy{};
        int scanned = -1;
        _CRT_ALLOC_HOOK before = nullptr;
    };
    static Looking& looking()
    {
        static Looking one;
        return one;
    }
    static void begin(Looking& now)
    {
        if (now.mine == nullptr) {
            const size_t bytes = static_cast<size_t>(followed / 8);
            now.mine =
                static_cast<std::uint64_t*>(VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            now.qts =
                static_cast<std::uint64_t*>(VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        }
        if (now.highest >= 0 && now.mine != nullptr) {
            const size_t words = static_cast<size_t>(now.highest) / 64 + 1;
            std::fill_n(now.mine, words, std::uint64_t{0});
        }
        now.first = -1;
        now.highest = -1;
        now.overflowed = now.mine == nullptr || now.qts == nullptr;
        now.passedBy = {GetModuleHandleW(L"ucrtbased.dll"), GetModuleHandleW(L"vcruntime140d.dll"),
                        GetModuleHandleW(L"msvcp140d.dll"), GetModuleHandleW(L"Qt6Cored.dll")};
        now.found.store(0);
        // The runtime's heap as this reads it: a block of a size and a number of its own, said so before it.
        // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): a block of the runtime's own
        void* probe = std::malloc(24);
        long number = 0;
        const bool known = _CrtIsMemoryBlock(probe, 24, &number, nullptr, nullptr) != 0;
        const BlockHeader* header = static_cast<const BlockHeader*>(probe) - 1;
        now.laidOut =
            known && header->size == 24 && header->request == number && _BLOCK_TYPE(header->use) == _NORMAL_BLOCK;
        std::free(probe); // NOLINT(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): the block above
    }
    static void put(std::array<char, 256>& to, std::atomic<qsizetype>& size, const QByteArray& bytes)
    {
        const qsizetype length = std::min<qsizetype>(bytes.size(), static_cast<qsizetype>(to.size()));
        std::copy_n(bytes.constData(), length, to.begin());
        size.store(length);
    }
    static bool holds(const char* first, const char* last, const std::array<char, 256>& bytes, qsizetype length)
    {
        return length > 0 && std::search(first, last, bytes.data(), bytes.data() + length) != last;
    }
    static bool holdsIt(const Looking& now, const char* first, const char* last)
    {
        return holds(first, last, now.utf16, now.utf16Size.load()) || holds(first, last, now.utf8, now.utf8Size.load());
    }
    // Whether a block is one of what this one looks at (made since it began), or one Qt's network made itself.
    static bool marked(const std::uint64_t* bits, const Looking& now, long request)
    {
        const long at = now.origin < 0 ? -1 : request - now.origin;
        return at >= 0 && at < followed && bits != nullptr && (bits != now.mine || request >= now.first) &&
               (bits[at / 64] & (std::uint64_t{1} << (at % 64))) != 0;
    }
    // Whether the block being made now is made by Qt's network library itself: the first library on the stack past the
    // runtime's and Qt's core (which make it for whoever calls them) is that one. (Nothing in here makes a block.)
    static bool madeByQtsNetwork(const Looking& now)
    {
        // (Past this and the hook that asks, look(), which are this test's own: with them first, nothing was ever taken
        // for Qt's network, until a test whose stand-in was let in on this thread's own line needed it.)
        std::array<void*, 32> frames{};
        const USHORT count = CaptureStackBackTrace(2, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
        for (USHORT at = 0; at < count; ++at) {
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    static_cast<LPCWSTR>(frames.at(at)), &module)) {
                return false;
            }
            if (std::ranges::find(now.passedBy, module) != now.passedBy.end()) {
                continue;
            }
            return module == now.qtsNetwork;
        }
        return false;
    }
    // A block that is about to be made: marked as one of what is looked at, or of Qt's network's own (`qts`, asked by
    // the hook itself: madeByQtsNetwork passes over the hook alone on the stack).
    static void made(Looking& now, long request, bool watched, bool qts)
    {
        if (now.origin < 0) {
            now.origin = request;
        }
        if (now.first < 0) {
            now.first = request;
        }
        const long at = request - now.origin;
        if (at < 0 || request < now.first) {
            return;
        }
        if (at >= followed) {
            now.overflowed = true;
            return;
        }
        if (qts) {
            now.qts[at / 64] |= std::uint64_t{1} << (at % 64);
        } else if (watched) {
            // (Cleared up to the highest at the next begin.)
            now.highest = std::max(now.highest, at);
            now.mine[at / 64] |= std::uint64_t{1} << (at % 64);
        }
    }
    // The blocks of the heap as it stands that are of what is looked at, and hold it.
    static int scan(const Looking& now)
    {
        _CrtMemState state{};
        _CrtMemCheckpoint(&state);
        int count = 0;
        for (const auto* at = reinterpret_cast<const BlockHeader*>(state.pBlockHeader); at != nullptr; at = at->older) {
            const int type = _BLOCK_TYPE(at->use);
            if ((type != _NORMAL_BLOCK && type != _CLIENT_BLOCK) || !marked(now.mine, now, at->request)) {
                continue;
            }
            const auto* first = reinterpret_cast<const char*>(at + 1);
            if (holdsIt(now, first, first + at->size)) {
                ++count;
            }
        }
        return count;
    }
    static int __cdecl look(int what, void* block, size_t size, int use, long request, const unsigned char* file,
                            int line)
    {
        Looking& now = looking();
        const std::thread::id only = now.only.load();
        const std::thread::id self = std::this_thread::get_id();
        const bool watched = (only == std::thread::id() || only == self) &&
                             std::ranges::none_of(now.notThese, [self](const std::atomic<std::thread::id>& one) {
                                 return one.load() == self;
                             });
        if (what == _HOOK_ALLOC && now.scanBy.load() == self && now.scanned < 0) {
            now.scanned = scan(now);
        }
        // (Made on any thread: Qt's network thread hands what it made to this one too. And made anew where it grows: a
        // block moved by realloc is another block, of another number.)
        if (what == _HOOK_ALLOC || what == _HOOK_REALLOC) {
            made(now, request, watched, now.qtsNetwork != nullptr && madeByQtsNetwork(now));
        }
        if (block != nullptr && (what == _HOOK_FREE || what == _HOOK_REALLOC) &&
            (_BLOCK_TYPE(use) == _NORMAL_BLOCK || _BLOCK_TYPE(use) == _CLIENT_BLOCK)) {
            // Given back by what is looked at, or made by it and given back by anybody; and not Qt's network's own.
            const long number = now.laidOut ? (static_cast<const BlockHeader*>(block) - 1)->request : -1;
            if ((watched || marked(now.mine, now, number)) && !marked(now.qts, now, number)) {
                const size_t held = _msize_dbg(block, _BLOCK_TYPE(use));
                const auto* first = static_cast<const char*>(block);
                const auto* last = first + (held == static_cast<size_t>(-1) ? 0 : held);
                if (holdsIt(now, first, last)) {
                    now.found.fetch_add(1);
                }
            }
        }
        // (And it is given back, or moved, as it was to be.)
        return now.before != nullptr ? now.before(what, block, size, use, request, file, line) : 1;
    }
};
#endif

// A password nothing else has made: on the heap, as one that is read or typed is, and held by nobody but whoever it
// is handed to.
QString aPassword(const char* text)
{
    return QString::fromUtf8(text);
}

const QUrl nowhere(u"http://127.0.0.1:9"_s);

// A stand-in on a thread of its own, made and let go of there (`set`: on that thread, before anything is asked of it).
// What it is sent, and what it makes of that and gives back, is its own, and is not looked at where only this thread's
// is (WhatIsGivenBack). Nothing of it is touched from here but its address.
template <typename Made>
class OnItsOwnThread {
public:
    explicit OnItsOwnThread(const std::function<void(Made&)>& set = {})
    {
        m_there->moveToThread(&m_thread);
        m_thread.start();
        QMetaObject::invokeMethod(
            m_there.get(),
            [this, &set] {
                m_made = std::make_unique<Made>();
                if (set) {
                    set(*m_made);
                }
                m_address = m_made->address();
                m_id = std::this_thread::get_id();
            },
            Qt::BlockingQueuedConnection);
    }
    ~OnItsOwnThread()
    {
        QMetaObject::invokeMethod(m_there.get(), [this] { m_made.reset(); }, Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait();
    }
    OnItsOwnThread(const OnItsOwnThread&) = delete;
    OnItsOwnThread& operator=(const OnItsOwnThread&) = delete;
    OnItsOwnThread(OnItsOwnThread&&) = delete;
    OnItsOwnThread& operator=(OnItsOwnThread&&) = delete;

    QUrl address() const { return m_address; }
    std::thread::id id() const { return m_id; }

private:
    QThread m_thread;
    std::unique_ptr<QObject> m_there = std::make_unique<QObject>();
    std::unique_ptr<Made> m_made;
    QUrl m_address;
    std::thread::id m_id;
};

// What a call hands back, waited for (20 s at the most).
template <typename Answer>
base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
{
    QList<base::Result<Answer>> answers;
    ask([&answers](base::Result<Answer> answer) { answers.append(std::move(answer)); });
    if (!QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20000)) {
        return base::Error{"never", "The call was never answered."};
    }
    return answers.takeFirst();
}

#ifdef _DEBUG
// `use` is handed a password made of `text`, and says whether what it did came to what it was to; what this thread
// makes of that password is followed until none of it is held any more (10 s at the most: the sign-in's line, its
// replies, and what Qt was handed with them go a turn of the loop later), and each block of it looked at as it is given
// back, by whichever thread; and what this thread gives back meanwhile is looked through too. Where anything held it as
// it was given back, or holds it still, or `use` says no, that is noted in `wrong` under `road`. (What Qt's network
// made itself is passed over, wherever it is given back: the copy of a body it hands its own thread to send is made on
// this one, and given back on either, as the threads' times fall. Out of reach, SPEC section 8: at 77b47156 the gate
// failed twice on that copy, given back on this thread.)
// Its limits, as SPEC section 8 says them (review cx6-1, L3): a block the program makes of the password on another of
// its threads on these roads (a pool's, a line's own) is not followed, for this look cannot tell it from what a
// stand-in on a thread of its own makes of what it is sent, both being this test program's; these roads make none so
// today, and the drivers' roads look at every thread. And where Qt's network is passed over, so is a block a Qt
// Network call makes and hands back (a reply's header, a cookie's raw form): the look's own test shows both edges.
void lookAtWhatIsGivenBack(QStringList& wrong, const QString& road, const char* text,
                           const std::function<bool(QString)>& use)
{
    // (A copy of its own, which nothing gives back while it is looked at.)
    const QString looked = aPassword(text);
    int found = 0;
    int held = 0;
    bool came = false;
    {
        const WhatIsGivenBack watching(looked, true, true, true);
        // (Made while it is looked at: the password itself is followed from its making on.)
        came = use(aPassword(text));
        held = WhatIsGivenBack::heldStillAfter(10000);
        found = WhatIsGivenBack::holdingIt();
    }
    if (!came) {
        wrong.append(u"%1: it did not come to what it was to"_s.arg(road));
    }
    if (found > 0) {
        wrong.append(u"%1: %2 blocks held the password as they were given back"_s.arg(road).arg(found));
    }
    if (held != 0) {
        wrong.append(
            u"%1: %2 blocks made of the password are held still (-1: the heap could not be looked through)"_s.arg(road)
                .arg(held));
    }
}

// A store as Windows' is: what it is handed it copies (into a credential of Windows'), and it keeps nothing of what it
// was handed. The first secret it is handed is looked for from then on (WhatIsGivenBack) in what anybody gives back.
class StoreThatWatchesWhatItKeeps final : public core::SecretStore {
public:
    base::Result<void> keep(const QString& name, const QByteArray& secret) override
    {
        if (!watching) {
            watching.emplace(QByteArrayView(secret));
        }
        return held.keep(name, QByteArray(secret.constData(), secret.size()));
    }
    QByteArray kept(const QString& name) override { return held.kept(name); }
    base::Result<std::optional<QByteArray>> read(const QString& name) override { return held.read(name); }
    void forget(const QString& name) override { held.forget(name); }
    base::Result<QStringList> names() override { return held.names(); }
    base::Result<void> erase(const QString& name) override { return held.erase(name); }

    MemorySecrets held;
    std::optional<WhatIsGivenBack> watching;
};

// A store as Windows' is as well in what it hands out: every secret it is asked for comes in bytes of its own, which
// nobody shares (a store in memory hands out the one it keeps, which no caller may write over: wipeInPlace), so that
// what the caller does with them is what the caller does.
//
// And in what it holds: its entries are bytes of its own, written over where an entry is replaced or taken out, as
// Windows' store keeps nothing in this program's memory at all (the third re-check of the outside review of 0.2.1,
// t1.5 and t2.6: an entry given up was freed here without being written over, and counted as a copy the program
// left behind). What is looked at is what the program gives back of the password it was handed. A store that does
// not take an entry out (`held.forgetsNothing`: Windows did not) keeps it as it is.
class StoreThatHandsOutCopiesOfItsOwn final : public core::SecretStore {
public:
    base::Result<void> keep(const QString& name, const QByteArray& secret) override
    {
        QByteArray before = held.all.value(name);
        QByteArray copy = copyOf(secret);
        const base::Result<void> kept = held.keep(name, copy);
        if (kept) {
            core::wipeInPlace(before); // (replaced: what it held goes, and nobody else holds it)
        } else {
            // (Refused: the copy that was made for it is nobody's, and written over, not freed as it is. The fourth
            // re-check of the outside review of 0.2.1, u1.7: it was a temporary, freed unwiped.)
            core::wipeInPlace(copy);
        }
        return kept;
    }
    QByteArray kept(const QString& name) override { return copyOf(held.kept(name)); }
    base::Result<std::optional<QByteArray>> read(const QString& name) override
    {
        base::Result<std::optional<QByteArray>> said = held.read(name);
        if (said && said.value()) {
            return std::optional<QByteArray>(copyOf(*said.value()));
        }
        return said;
    }
    void forget(const QString& name) override
    {
        QByteArray before = held.all.value(name);
        held.forget(name);
        if (!held.all.contains(name)) {
            core::wipeInPlace(before); // (taken out: what it held goes, and nobody else holds it)
        }
    }
    base::Result<QStringList> names() override { return held.names(); }
    base::Result<void> erase(const QString& name) override
    {
        QByteArray before = held.all.value(name);
        base::Result<void> erased = held.erase(name);
        if (erased && !held.all.contains(name)) {
            core::wipeInPlace(before);
        }
        return erased;
    }

    MemorySecrets held;

private:
    static QByteArray copyOf(const QByteArray& bytes) { return QByteArray(bytes.constData(), bytes.size()); }
};

// A Proxmox guest's console by hand, on a thread of its own (OnItsOwnThread): its WebSocket answers with the
// subprotocol "binary", and lets in an upgrade only where its Authorization header is `consoleToken`.
const QByteArray consoleToken = "PVEAPIToken=qkvm@pve!wall=6c1d0e2f-8a3b-4c5d-9e7f-0a1b2c3d4e5f"_ba;

struct AGuestsConsole {
    AGuestsConsole()
    {
        console.speaks({u"binary"_s});
        console.door = [](const QByteArray& request) {
            const bool signedIn = request.contains("\r\nAuthorization: " + consoleToken + "\r\n");
            return core::testing::RfbConsoleByHand::Door{
                true, signedIn ? std::nullopt
                               : std::optional<QByteArray>("HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n")};
        };
    }
    QUrl address() const { return console.address(); }

    core::testing::RfbConsoleByHand console;
};

// A Proxmox by hand over TLS, as a Proxmox is spoken to, on a thread of its own, whose guest 100's console lets in an
// upgrade only where its Authorization header is `consoleToken` (and asks for no ticket: the way in is the test's).
struct AProxmoxsConsole {
    AProxmoxsConsole()
    {
        core::testing::RfbConsoleByHand& console = consoles.of(100);
        console.security = {1}; // (no VNC authentication: the token is what this road is about)
        console.door = [](const QByteArray& request) {
            const bool signedIn = request.contains("\r\nAuthorization: " + consoleToken + "\r\n");
            return core::testing::RfbConsoleByHand::Door{
                true, signedIn ? std::nullopt
                               : std::optional<QByteArray>("HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n")};
        };
    }
    QUrl address() const { return pve.address(); }

    core::testing::ProxmoxByHand pve{core::testing::proxmoxTls()};
    core::testing::ProxmoxConsoles consoles{pve};
};

// The way into such a console, with a copy of the token of its own, as a guest's driver hands one in.
core::RfbScreen::WayIn wayInto(const QUrl& address)
{
    core::RfbScreen::WayIn way;
    way.address = address;
    way.path = "/api2/json/nodes/pve1/qemu/100/vncwebsocket?port=5900&vncticket=PVEVNC%3A1"_ba;
    way.authorization = core::SecretBytes::copyOf(consoleToken);
    way.protocol = "binary"_ba;
    return way;
}

// A qKVM server by hand, on a thread of its own (OnItsOwnThread): a sign-in's yes with its session, a file of the wall
// for an export, what a file holds for its reading, and what was taken of it for its taking in.
struct AQkvm {
    // (A qKVM 0.4.0, which says so: what acts on a machine goes to no server before it, the outside security review of
    // 0.3.0, 8-F2.)
    AQkvm() { server.saysItIs = core::testing::aQkvm040; }
    QUrl address() const { return QUrl(server.address()); }

    core::testing::StandIn server{[](const core::testing::Asked& asked) {
        if (asked.path == "/api/v1/login") {
            return core::testing::Answered{
                200,
                R"({"ok": true, "user": {"id": "u1", "name": "anna", "role": "admin", "token": false}})",
                "application/json",
                {"Set-Cookie: qkvm_session=abc123; Path=/; HttpOnly"}};
        }
        if (asked.path == "/api/v1/display") {
            return core::testing::Answered{
                200,
                R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", "token": true}})",
                "application/json",
                {"Set-Cookie: qkvm_session=shown1; Path=/; HttpOnly"}};
        }
        if (asked.path == "/api/v1/handoff/poll") {
            return core::testing::Answered{200, R"({"state": "waiting", "left": 280})"};
        }
        if (asked.path == "/api/v1/export") {
            return core::testing::Answered{200, R"({"format": "qkvm-export", "sealed": {}})"};
        }
        if (asked.path == "/api/v1/devices/m1/actions" || asked.path == "/api/v1/devices/m1/code") {
            return core::testing::Answered{200, R"({"ok": true})"};
        }
        if (asked.path == "/api/v1/import/read") {
            return core::testing::Answered{
                200,
                R"({"encrypted": true, "devices": null, "actions": null, "alerts": null, "wall": null, "left_out": []})"};
        }
        return core::testing::Answered{200, R"({"devices": 0, "actions": 0, "alerts": false, "wall": false})"};
    }};
};

// An action named for the machine at its tile (`target`), as a wall 0.4.0 names it.
core::Action named(core::Action action)
{
    action.target = QString::fromLatin1(core::testing::aTarget);
    return action;
}

core::RfbScreen::Limits consoleQuick()
{
    core::RfbScreen::Limits limits;
    limits.openingMs = 3000;
    limits.handshakeMs = 3000;
    limits.lookPaceMs = 100;
    limits.goodbyeWithinMs = 500;
    return limits;
}

#endif

} // namespace

// From the outside review of the desktop (F5): a device's password, and what is made of it for a sign-in, is written
// over before what held it is given back, at every boundary where it changes hands in the program's own code: what a
// driver holds for as long as it is, the mark the pacing knows a sign-in by, the body a sign-in sends, and what the
// wall hands its drivers. (What Qt's network keeps of a question it was handed to send is Qt's, and is not looked at
// here.)
class TestSecretsWiped : public QObject {
    Q_OBJECT

private slots:
    // (The drivers choose Windows' own TLS, which is refused once TLS is in use: chosen before anything else uses it.)
    void initTestCase() { QVERIFY(core::useWindowsOwnTls()); }

    void aSecretTextIsItsOwnAndIsWrittenOverWhenItGoes()
    {
        QString handed = aPassword("text one 2Ab 9z");
        const QString seen = handed;
        core::SecretText held = core::SecretText::takenFrom(handed);
        // (A copy of its own: the one it was handed is another's, and is left as it was where another holds it too.)
        QVERIFY(handed.isEmpty());
        QCOMPARE(held.view(), QStringView(seen));
        core::SecretText moved = std::move(held);
        // NOLINTNEXTLINE(bugprone-use-after-move): what is moved from is looked at, to hold nothing
        QVERIFY(held.isEmpty());
        QCOMPARE(moved.view(), QStringView(seen));
        QVERIFY(!core::SecretText().view().data());
    }

    void theLookFindsWhatIsGivenBackUnwrittenAndWhatIsHeldStill()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The outside review of the wave 2 desktop, 6.6: no test showed the look finding anything. Each way a secret is
        // left behind is made here on purpose, and found; and the same written over first is not. As the roads look
        // (this thread's own, Qt's network passed over).
        const QString secret = aPassword("look 4Wz 8h");
        const auto lookedAt = [&secret](const std::function<void()>& made) {
            const WhatIsGivenBack watching(secret, true, true, true);
            made();
            return std::pair<int, int>(WhatIsGivenBack::holdingIt(), WhatIsGivenBack::heldStill());
        };
        // Its UTF-8 given back as it is; and written over first.
        QCOMPARE(lookedAt([&secret] {
                     QByteArray copy = secret.toUtf8();
                     copy = QByteArray();
                 }),
                 std::pair(1, 0));
        QCOMPARE(lookedAt([&secret] {
                     QByteArray copy = secret.toUtf8();
                     core::wipeInPlace(copy);
                 }),
                 std::pair(0, 0));
        // Its UTF-16, moved where it grows: the room it stood in is given back as it was.
        QCOMPARE(lookedAt([&secret] {
                     QString copy(secret.constData(), secret.size());
                     copy.reserve(4096);
                     core::wipeInPlace(copy);
                 }),
                 std::pair(1, 0));
        // Held still when the look ends, past any wait: found where it is, and nothing of it found once it went written
        // over.
        std::optional<QByteArray> kept;
        QCOMPARE(lookedAt([&secret, &kept] { kept = secret.toUtf8(); }), std::pair(0, 1));
        core::wipeInPlace(*kept);
        kept.reset();
        {
            const WhatIsGivenBack watching(secret, true, true, true);
            QString held(secret.constData(), secret.size());
            QCOMPARE(WhatIsGivenBack::heldStillAfter(200), 1);
            QTimer::singleShot(300, [&held] { core::wipeInPlace(held); });
            QCOMPARE(WhatIsGivenBack::heldStillAfter(10000), 0);
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
        }
        // Made here and given back as it was by another thread: found all the same. Made by another thread and given
        // back there, it is that thread's own (a stand-in's), and passed over.
        QCOMPARE(lookedAt([&secret] {
                     QByteArray copy = secret.toUtf8();
                     std::thread([&copy] { copy = QByteArray(); }).join();
                 }),
                 std::pair(1, 0));
        QCOMPARE(lookedAt([&secret] {
                     std::thread([&secret] {
                         QByteArray copy = secret.toUtf8();
                         copy = QByteArray();
                     }).join();
                 }),
                 std::pair(0, 0));
        // Where every thread's is looked at (the drivers' roads), that is found too.
        {
            const WhatIsGivenBack watching(secret, true, false, false);
            std::thread([&secret] {
                QByteArray copy = secret.toUtf8();
                copy = QByteArray();
            }).join();
            QCOMPARE(WhatIsGivenBack::holdingIt(), 1);
        }
        // Where Qt's network is passed over, so is a block a Qt Network call makes and hands back (a cookie's raw form,
        // here): out of the look's reach, as Qt's own copies are (SPEC section 8; review cx6-1, L3). What the program
        // makes of it is its own, and found.
        {
            QByteArray utf8 = secret.toUtf8();
            {
                const QNetworkCookie cookie("a", utf8);
                QCOMPARE(lookedAt([&cookie] {
                             QByteArray raw = cookie.toRawForm();
                             raw = QByteArray();
                         }),
                         std::pair(0, 0));
                QCOMPARE(lookedAt([&cookie] {
                             QByteArray raw = cookie.toRawForm();
                             QByteArray mine(raw.constData(), raw.size());
                             core::wipeInPlace(raw);
                             mine = QByteArray();
                         }),
                         std::pair(1, 0));
            }
            core::wipeInPlace(utf8);
        }
#endif
    }

    void theAnswerToAVncChallengeLeavesNothingOfItsPasswordOrKeyBehind()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // VNC authentication (vnc_auth.h): the password's UTF-8, and the DES key made of its first eight bytes, stand
        // in room that is written over before it is given back, on the way to Windows and after.
        const QString password = aPassword("vnc 7Qx 2m and the rest of it");
        std::array<std::uint8_t, core::vnc::challengeBytes> challenge{};
        for (std::size_t at = 0; at < challenge.size(); ++at) {
            challenge.at(at) = static_cast<std::uint8_t>(17 * at + 3);
        }
        {
            const WhatIsGivenBack watching(password);
            QVERIFY(core::vnc::answer(QStringView(password), challenge).ok());
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
            QCOMPARE(WhatIsGivenBack::heldStill(), 0);
        }
        const QByteArray utf8 = password.toUtf8();
        std::array<std::uint8_t, 8> key{};
        rfb::vncKey(std::span(reinterpret_cast<const std::uint8_t*>(utf8.constData()), static_cast<std::size_t>(8)),
                    key);
        {
            const WhatIsGivenBack watching(QByteArrayView(reinterpret_cast<const char*>(key.data()), 8));
            QVERIFY(core::vnc::answer(QStringView(password), challenge).ok());
            QVERIFY(core::vnc::answer(QByteArrayView(utf8), challenge).ok());
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
            QCOMPARE(WhatIsGivenBack::heldStill(), 0);
        }
#endif
    }

    void eachDriverWritesItsPasswordOverWhenItGoes()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        QStringList wrong;
        const auto lookAt = [&wrong](const QString& road, const char* text, const std::function<void(QString)>& use) {
            // (A copy of its own, which nothing gives back while it is looked at.)
            const QString looked = aPassword(text);
            int found = 0;
            int held = 0;
            {
                const WhatIsGivenBack watching(looked);
                // (Made while it is looked at, and followed from its making on.)
                use(aPassword(text));
                found = WhatIsGivenBack::holdingIt();
                held = WhatIsGivenBack::heldStill();
            }
            if (found > 0) {
                wrong.append(u"%1: %2 blocks held the password as they were given back"_s.arg(road).arg(found));
            }
            if (held != 0) {
                wrong.append(u"%1: %2 blocks made of the password are held still"_s.arg(road).arg(held));
            }
        };
        lookAt(u"a kvmd's driver"_s, "kvmd one 7Qx 4b", [](QString password) {
            core::KvmdDevice::Where where;
            where.address = nowhere;
            const core::KvmdDevice device(where, std::move(password));
        });
        lookAt(u"a JetKVM's driver"_s, "jetkvm one 8Ry 5c", [](QString password) {
            core::JetKvmDevice::Where where;
            where.address = nowhere;
            const core::JetKvmDevice device(where, std::move(password), core::JetKvmDevice::Pace{});
        });
        lookAt(u"a controller's driver"_s, "redfish one 9Sz 6d", [](QString password) {
            core::RedfishDevice::Where where;
            where.address = nowhere;
            const core::RedfishDevice device(where, std::move(password), core::RedfishDevice::Pace{});
        });
        // (T18: a PC with Intel AMT, its driver with its screen's copy, and what reads what a PC is for its card.)
        lookAt(u"an Intel AMT PC's driver"_s, "amt one 4Tq 7e", [](QString password) {
            core::AmtDevice::Where where;
            where.address = nowhere;
            where.user = u"admin"_s;
            const core::AmtDevice device(where, std::move(password), core::AmtAsker::Pace{}, core::AmtDevice::Times{});
        });
        lookAt(u"what reads an Intel AMT PC"_s, "amt two 5Uw 8f", [](QString password) {
            const core::AmtIdentity identity(core::AmtAsker::Where{nowhere, u"admin"_s, false, {}, QHostAddress()},
                                             QString(), std::move(password), core::AmtAsker::Pace{});
        });
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
#endif
    }

    // T18: an Intel AMT engine's Digest answer: the password's UTF-8 and what stands for it, H(user:realm:password) and
    // of a "-sess" one H(that:nonce:cnonce), stand in room that is written over before it is given back. (The response
    // and the header made of them cross the wire, and are not.)
    void theAnswerToADigestChallengeLeavesNothingOfItsPasswordBehind()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        const QString password = aPassword("digest 6Vx 3n and the rest of it");
        for (const QByteArray& algorithm : {"MD5"_ba, "MD5-SESS"_ba, "SHA-256"_ba, "SHA-256-SESS"_ba}) {
            const core::amt::Challenge challenge{"Digest:A3F7C2E1A3F7C2E1A3F7C2E1A3F7C2E1",
                                                 "0123456789abcdef0123456789abcdef", std::nullopt, algorithm, false};
            const bool sha256 = algorithm.startsWith("SHA-256");
            const auto hashOf = [sha256](const QByteArray& bytes) {
                return QCryptographicHash::hash(bytes, sha256 ? QCryptographicHash::Sha256 : QCryptographicHash::Md5)
                    .toHex();
            };
            const QByteArray first = hashOf("admin:" + challenge.realm + ":" + password.toUtf8());
            const QByteArray session = hashOf(first + ":" + challenge.nonce + ":0a4f113b");
            {
                const WhatIsGivenBack watching(password);
                QVERIFY(!core::amt::answerTo(challenge, 1, u"admin", password, "POST", "/wsman", "0a4f113b").isEmpty());
                QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
                QCOMPARE(WhatIsGivenBack::heldStill(), 0);
            }
            for (const QByteArray& standsForIt : {first, session}) {
                const WhatIsGivenBack watching{QByteArrayView(standsForIt)};
                QVERIFY(!core::amt::answerTo(challenge, 1, u"admin", password, "POST", "/wsman", "0a4f113b").isEmpty());
                QVERIFY2(WhatIsGivenBack::holdingIt() == 0, algorithm.constData());
                QVERIFY2(WhatIsGivenBack::heldStill() == 0, algorithm.constData());
            }
        }
#endif
    }

    void everySignInsBodyIsWrittenOverOnceItsAnswerCame()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The merged review's MEDIUM 3 (2026-11-06): what a sign-in sends is made once (secretForm, secretJson), and
        // nobody wrote it over: copied into a driver's lambdas and into the asker's, and handed to Qt, its last holder
        // gave it back as it was ("user=admin&passwd=..." in memory nobody holds, after any kvmd's sign-in). Each road
        // really signed in to, its stand-in on a thread of its own; all that this thread gives back is looked at, from
        // the driver's making to its going and to the letting go of its lines and their replies that follows. (What
        // Qt's network makes of a body on a thread of its own is Qt's, and is not looked at: SPEC section 8.)
        QStringList wrong;
        lookAtWhatIsGivenBack(wrong, u"a kvmd's sign-in"_s, "kvmdTwo7Qx4b", [](QString password) {
            const OnItsOwnThread<core::testing::MadeUpKvm> kvm(
                [](core::testing::MadeUpKvm& made) { made.password = u"kvmdTwo7Qx4b"_s; });
            core::KvmdDevice::Where where;
            where.address = kvm.address();
            core::KvmdDevice::Pace pace;
            pace.pacing = std::make_shared<core::SignInPacing>();
            core::KvmdDevice device(where, std::move(password), pace);
            return answerTo<core::KvmdDevice::Identity>([&device](auto done) { device.identify(std::move(done)); })
                .ok();
        });
        // (And of one that asks for a two-factor code: the code as somebody typed it, and the password it went behind.)
        for (const bool theCode : {true, false}) {
            lookAtWhatIsGivenBack(
                wrong, theCode ? u"a kvmd's two-factor code"_s : u"the password a code went behind"_s,
                theCode ? "739164" : "kvmdThree6Tz9w", [theCode](QString secret) {
                    const OnItsOwnThread<core::testing::MadeUpKvm> kvm([theCode](core::testing::MadeUpKvm& made) {
                        made.password = theCode ? u"another"_s : u"kvmdThree6Tz9w"_s;
                        made.asksForACode = true;
                        made.codes = {u"739164"_s};
                    });
                    core::KvmdDevice::Where where;
                    where.address = kvm.address();
                    where.twoFactor = true;
                    core::KvmdDevice::Pace pace;
                    pace.pacing = std::make_shared<core::SignInPacing>();
                    pace.codes = std::make_shared<core::KvmdCodes>();
                    QString password = theCode ? u"another"_s : std::exchange(secret, u"739 164"_s);
                    core::KvmdDevice device(where, std::move(password), pace);
                    return answerTo<void>([&](auto done) { device.signInWithCode(std::move(secret), std::move(done)); })
                        .ok();
                });
        }
        lookAtWhatIsGivenBack(wrong, u"a JetKVM's sign-in"_s, "jetkvmTwo8Ry5c", [](QString password) {
            const OnItsOwnThread<core::testing::JetKvmByHand> jet(
                [](core::testing::JetKvmByHand& made) { made.password = u"jetkvmTwo8Ry5c"_s; });
            core::JetKvmDevice::Where where;
            where.address = jet.address();
            core::JetKvmDevice::Pace pace;
            pace.pacing = std::make_shared<core::SignInPacing>();
            core::JetKvmDevice device(where, std::move(password), pace);
            return answerTo<core::JetKvmDevice::Identity>([&device](auto done) { device.identify(std::move(done)); })
                .ok();
        });
        lookAtWhatIsGivenBack(
            wrong, u"a controller's session and its web page's"_s, "redfishTwo9Sz6d", [](QString password) {
                using core::testing::aRoot;
                using core::testing::aSystem;
                const OnItsOwnThread<core::testing::RedfishByHand> bmc([](core::testing::RedfishByHand& made) {
                    made.password = u"redfishTwo9Sz6d"_s;
                    made.beServer(aSystem, aRoot);
                });
                core::RedfishDevice::Where where;
                where.address = bmc.address();
                where.machine = core::testing::markOf(aSystem) + core::testing::digestOf(aRoot);
                core::RedfishDevice::Pace pace = core::testing::quick();
                pace.questionAgainMs = 100;
                core::RedfishDevice device(where, std::move(password), pace);
                // (The way into its console: a session of its own, and its web page signed in to.)
                return answerTo<core::RedfishDevice::ConsoleWay>(
                           [&device](auto done) { device.consoleWay(std::move(done)); })
                    .ok();
            });
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
#endif
    }

    void aSignInsBodyRefusedBeforeItWentIsWrittenOverAsOneThatWentIs()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The second re-check of the outside review of 0.2.1, r1.4: a question refused before anything went (asked in
        // a way nothing here asks, or larger than a line of this program's own takes) had the copy of it that its asker
        // made written over, and not what its caller handed it: the sign-in's own body went back to the heap as it was,
        // where one that went was written over once its caller had let go of theirs (SentBody). Each way of being
        // refused, its body made of a password, looked at from its making to the going of the asker.
        QStringList wrong;
        for (const bool large : {false, true}) {
            const QString road = large ? u"a sign-in larger than a line takes"_s : u"a sign-in asked in no way"_s;
            const char* const secret = large ? "refusedTwo4Kq7m" : "refusedOne5Lr8n";
            lookAtWhatIsGivenBack(wrong, road, secret, [large](QString password) {
                core::DeviceAsker::Where where;
                where.address = nowhere;
                const core::DeviceAsker::Times times{1500, 1500, 1500};
                const core::DeviceAsker::Carried carried{core::DeviceAsker::Carried::In::Header, "X-Auth-Token"_ba};
                core::DeviceAsker asker(where, times, carried);
                asker.keepToOneConnection();
                std::optional<std::string> code;
                {
                    core::DeviceAsker::Ask question;
                    question.method = large ? "POST"_ba : "TRACE"_ba;
                    question.path = u"/login"_s;
                    question.largest = 4096;
                    question.doesSomething = true;
                    question.bodyIs = "application/json"_ba;
                    // (One block of its whole size from the first, and what it was made of written over.)
                    QByteArray utf8 = password.toUtf8();
                    QByteArray body;
                    body.reserve(qsizetype{90} * 1024);
                    body.append(large ? QByteArray(qsizetype{80} * 1024, 'x') : QByteArray());
                    body.append("{\"password\":\"");
                    body.append(utf8);
                    body.append("\"}");
                    core::wipeInPlace(utf8);
                    question.body = std::move(body);
                    asker.send(question, {}, [&code](const base::Result<core::DeviceAsker::Reply>& reply) {
                        code = reply ? std::string("ok") : reply.error().code;
                    });
                }
                core::wipeInPlace(password);
                return QTest::qWaitFor([&code] { return code.has_value(); }, 10000) && code == "invalid";
            });
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
#endif
    }

    void aSignInsBodyHeldByItsCallbackThatEndsTheAskerIsWrittenOverByWhoeverLetsGoLast()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The third re-check of the outside review of 0.2.1, t1.4: a callback that holds the question it asked (a
        // copy of its body, shared with what was sent) and ends its asker where it is told the answer was the last to
        // let go of a password's body, and nobody wrote it over: not where the asker ended before the turn that tells
        // a refusal, nor where it answered. Each way, its body made of a password, looked at from its making to the
        // going of the asker.
        struct Way {
            QString road;
            const char* secret;
            bool refused; // refused before it went, and the asker ended before the turn that would have told it
            bool own;     // asked on a line of this program's own; else on Qt's
        };
        const QList<Way> ways{
            {u"a sign-in refused, its asker ended before the turn"_s, "heldOne7Nu2q", true, false},
            {u"a sign-in answered on Qt's, its callback ending its asker"_s, "heldTwo8Pv3r", false, false},
            {u"a sign-in answered on a line of its own, its callback ending its asker"_s, "heldTre9Qw4s", false, true},
        };
        QStringList wrong;
        for (const Way& way : ways) {
            lookAtWhatIsGivenBack(wrong, way.road, way.secret, [&way](QString password) {
                const OnItsOwnThread<core::testing::MadeUpKvm> kvm;
                const bool refused = way.refused;
                core::DeviceAsker::Where where;
                where.address = refused ? nowhere : kvm.address();
                const core::DeviceAsker::Times times{5000, 5000, 5000};
                const core::DeviceAsker::Carried carried{core::DeviceAsker::Carried::In::Header, "X-Auth-Token"_ba};
                auto* const asker = new core::DeviceAsker(where, times, carried);
                if (way.own) {
                    asker->keepToOneConnection();
                }
                bool told = false;
                // (An answer the KVM gave to the sign-in, whatever it said: not a refusal before it went, nor a line
                // that failed. The fourth re-check of the outside review of 0.2.1, u1.2.)
                int answeredWith = 0;
                {
                    core::DeviceAsker::Ask question;
                    question.method = refused ? "TRACE"_ba : "POST"_ba;
                    question.path = u"/api/auth/login"_s;
                    question.largest = 4096;
                    question.doesSomething = true;
                    question.bodyIs = "application/x-www-form-urlencoded"_ba;
                    // (One block of its whole size from the first, and what it was made of written over.)
                    QByteArray utf8 = password.toUtf8();
                    QByteArray body;
                    body.reserve(qsizetype{4} * 1024);
                    body.append("user=admin&passwd=");
                    body.append(utf8);
                    core::wipeInPlace(utf8);
                    question.body = std::move(body);
                    // (The callback holds the question by value, and ends the asker where it is told.)
                    using Answer = base::Result<core::DeviceAsker::Reply>;
                    asker->send(question, {}, [question, asker, &told, &answeredWith](const Answer& reply) {
                        answeredWith = reply.ok() ? reply.value().status : -1;
                        told = true;
                        delete asker; // NOLINT(cppcoreguidelines-owning-memory): the case's own to end
                    });
                }
                core::wipeInPlace(password);
                if (refused) {
                    delete asker; // NOLINT(cppcoreguidelines-owning-memory): before the turn that would have told it
                    return true;
                }
                return QTest::qWaitFor([&told] { return told; }, 20000) && answeredWith > 0;
            });
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
#endif
    }

    void aQkvmServersPasswordAndAFilesPassphraseAreWrittenOverOnceTheirAnswerCame()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The second security review of 0.3.0, 1-C4: a qKVM server's password (its sign-in's, an export's) and the
        // passphrase of a file of the wall went in JSON that Qt's documents made of them, held by the call and handed
        // to Qt, and nobody wrote it over. Each road really sent to a stand-in on a thread of its own; all that this
        // thread gives back is looked at, from the client's making to its going and to the letting go of its lines
        // and their replies that follows. (The caller's own copy, the test's, is written over by the test.)
        QStringList wrong;
        // `call` asks the client with the secret, and says whether its answer came as it was to.
        const auto road = [&wrong](const QString& name, const char* secret,
                                   const std::function<bool(core::ServerClient&, const QString&)>& call) {
            lookAtWhatIsGivenBack(wrong, name, secret, [&call](QString typed) {
                const OnItsOwnThread<AQkvm> qkvm;
                bool came = false;
                {
                    core::ServerClient client;
                    came = client.setAddress(qkvm.address().toString()).ok() && call(client, typed);
                }
                core::wipeInPlace(typed);
                return came;
            });
        };
        road(u"a sign-in to a qKVM server"_s, "qkvmOne3Hw7k", [](core::ServerClient& client, const QString& password) {
            return answerTo<core::Account>(
                       [&](auto done) { client.signIn(u"anna"_s, password, u"123456"_s, true, std::move(done)); })
                .ok();
        });
        road(u"an export's password"_s, "qkvmTwo4Jx8m", [](core::ServerClient& client, const QString& password) {
            return answerTo<core::WallFile>([&](auto done) {
                       client.exportWall(password, u"not this one"_s, {u"devices"_s}, std::move(done));
                   })
                .ok();
        });
        road(u"an export's passphrase"_s, "qkvmThree5Ky9n", [](core::ServerClient& client, const QString& passphrase) {
            return answerTo<core::WallFile>([&](auto done) {
                       client.exportWall(u"not this one"_s, passphrase, {u"devices"_s}, std::move(done));
                   })
                .ok();
        });
        road(u"a file read with its passphrase"_s, "qkvmFour6Lz2p",
             [](core::ServerClient& client, const QString& passphrase) {
                 return answerTo<core::FileContents>([&](auto done) {
                            client.readFile(R"({"format": "qkvm-export", "sealed": {}})", passphrase, std::move(done));
                        })
                     .ok();
             });
        road(u"a file taken in with its passphrase"_s, "qkvmFive7Ma3q",
             [](core::ServerClient& client, const QString& passphrase) {
                 return answerTo<core::Taken>([&](auto done) {
                            client.takeFile(R"({"format": "qkvm-export", "sealed": {}})", passphrase, {u"devices"_s},
                                            std::move(done));
                        })
                     .ok();
             });
        // (And a display link's key, which lets whoever holds it in as the screen: what 1-C4's fix left.)
        road(u"a display link's key"_s, "qkvm_Seven9Pc5sDisplayKey",
             [](core::ServerClient& client, const QString& typed) {
                 QByteArray key = typed.toLatin1();
                 const bool came =
                     answerTo<core::Account>([&](auto done) { client.openDisplay(key, std::move(done)); }).ok();
                 core::wipeInPlace(key);
                 return came;
             });
        // (And the verifier of a sign-in in the browser, which lets in whoever holds it once somebody said yes.)
        road(u"the verifier of a sign-in in the browser"_s, "qkvmEight1Qd6tVerifierOfABrowsersSignIn_-01",
             [](core::ServerClient& client, const QString& typed) {
                 QString letters(typed.constData(), typed.size());
                 const core::HandoffVerifier verifier = core::HandoffVerifier::takenFrom(letters);
                 core::Handoff begun;
                 begun.id = u"IdOfASignInBegunInTheBrowser_0123456789-abc"_s;
                 return answerTo<core::HandoffWord>(
                            [&](auto done) { client.pollHandoff(begun, verifier, std::move(done)); })
                     .ok();
             });
        // (And a two-factor code typed for a KVM of the server's.)
        road(u"a two-factor code"_s, "846205", [](core::ServerClient& client, const QString& code) {
            return answerTo<void>([&](auto done) {
                       client.typeCode(u"m1"_s, QString(code.constData(), code.size()),
                                       QString::fromLatin1(core::testing::aTarget), QString(), std::move(done));
                   })
                .ok();
        });
        // (And a text typed on a machine through the server, which may be a password: the second security review of
        // 0.3.0, as 1-C4 was checked.)
        road(u"a text typed on a machine"_s, "qkvmSix8Nb4r", [](core::ServerClient& client, const QString& text) {
            // (Named for the machine at its tile, as a wall 0.4.0 names it.)
            return answerTo<core::Done>(
                       [&](auto done) { client.act(u"m1"_s, named(core::Action::type(text, true)), std::move(done)); })
                .ok();
        });
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
#endif
    }

    void thePasswordTypedIntoABoxIsWrittenOverWhenItEnds()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The merged review's MEDIUM 3: the Add box and the Change box held what was typed as a QString, cleared and
        // never written over. Each signs in with it, really, and is refused (nothing of it goes onto the wall, whose
        // store is the store's); the box is over, and goes: nothing this thread gave back meanwhile held it.
        QStringList wrong;
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::LocalWall wall(settings, secrets, core::KvmdDevice::Pace{});
        const OnItsOwnThread<core::testing::MadeUpKvm> kvm;
        core::OwnKvm kept;
        kept.address = kvm.address().toString();
        kept.name = u"Rack"_s;
        kept.kind = u"kvmd"_s;
        const base::Result<QString> id = wall.add(kept, u"secret"_s);
        QVERIFY(id.ok());
        const OnItsOwnThread<core::testing::MadeUpKvm> another;
        lookAtWhatIsGivenBack(wrong, u"the Add box"_s, "addedTwo3Kp7e", [&wall, &another](QString password) {
            core::KvmAdding adding(wall, core::KvmAdding::Pace{});
            core::KvmAdding::Typed typed;
            typed.address = another.address().toString();
            typed.password = std::move(password);
            const auto added = answerTo<core::KvmAdding::Added>(
                [&adding, &typed](auto done) { adding.add(std::move(typed), std::move(done)); });
            return !added.ok() && added.error().code == "auth_failed";
        });
        lookAtWhatIsGivenBack(wrong, u"the Change box"_s, "changedTwo4Lq8f", [&wall, &id](QString password) {
            core::KvmEditing editing(wall, core::KvmEditing::Pace{});
            core::KvmEditing::Typed typed;
            typed.address = wall.kvms().constFirst().address;
            typed.password = std::move(password);
            QList<core::KvmEditing::Outcome> told;
            editing.change(id.value(), std::move(typed),
                           [&told](const core::KvmEditing::Outcome& outcome) { told.append(outcome); });
            if (!QTest::qWaitFor([&told] { return !told.isEmpty(); }, 20000)) {
                return false;
            }
            const auto& result = told.constFirst().result;
            return !result.ok() && result.error().code == "auth_failed";
        });
        // (And the two-factor code typed in either, refused here.)
        const OnItsOwnThread<core::testing::MadeUpKvm> asksForACode(
            [](core::testing::MadeUpKvm& made) { made.asksForACode = true; });
        lookAtWhatIsGivenBack(wrong, u"a code in the Add box"_s, "517283", [&wall, &asksForACode](QString code) {
            core::KvmAdding adding(wall, core::KvmAdding::Pace{});
            core::KvmAdding::Typed typed;
            typed.address = asksForACode.address().toString();
            typed.password = u"secret"_s;
            typed.twoFactor = true;
            typed.code = std::move(code);
            const auto added = answerTo<core::KvmAdding::Added>(
                [&adding, &typed](auto done) { adding.add(std::move(typed), std::move(done)); });
            return !added.ok() && added.error().code == "code_refused";
        });
        lookAtWhatIsGivenBack(wrong, u"a code in the Change box"_s, "628394", [&wall, &id](QString code) {
            core::KvmEditing editing(wall, core::KvmEditing::Pace{});
            core::KvmEditing::Typed typed;
            typed.address = wall.kvms().constFirst().address;
            typed.twoFactor = true;
            typed.code = std::move(code);
            QList<core::KvmEditing::Outcome> told;
            editing.change(id.value(), std::move(typed),
                           [&told](const core::KvmEditing::Outcome& outcome) { told.append(outcome); });
            if (!QTest::qWaitFor([&told] { return !told.isEmpty(); }, 20000)) {
                return false;
            }
            const auto& result = told.constFirst().result;
            return !result.ok() && result.error().code == "code_refused";
        });
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
#endif
    }

    void theKeyOfTheSignInCountsIsWrittenOverWhereItWasCopied()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The merged review's LOW 7 (2026-11-06): the key the wrong-password counts are sealed under on disk is made at
        // a first start and handed to the store (PacingFile::read), and the copy made for that was given back as it
        // was. Nothing that held it is given back unwritten, through a writing of the file and the file's going, while
        // the store keeps its own.
        const QTemporaryDir folder;
        StoreThatWatchesWhatItKeeps secrets;
        core::SignInPacing pacing;
        {
            core::PacingFile kept(pacing, folder.filePath(u"settings.json.sign-ins"_s), secrets);
            kept.read();
            QVERIFY(kept.keeps());
            QVERIFY(secrets.watching.has_value());
            pacing.saidNo(core::SignInPacing::what(u"login", nowhere, u"admin"_s, u"wrong"_s), {});
            QVERIFY(kept.waitForWritten(5000));
        }
        // (Held still: the store's own copy, and nothing else, once the pool's thread has let go of what it was handed
        // to write with, a moment after the writing ended: on a busy machine it held it still as it was looked at, on
        // 2026-12-18. What it let go of is looked at as it goes.)
        const int held = WhatIsGivenBack::heldStillAfter(10000, 1);
        const int found = WhatIsGivenBack::holdingIt();
        secrets.watching.reset();
        QCOMPARE(found, 0);
        QCOMPARE(held, 1);
        QCOMPARE(secrets.held.all.value(QString::fromLatin1(core::PacingFile::keyName)).size(), 32);
#endif
    }

    void theKeysOfATypingLeftDownAreWrittenOverAsTheyGo()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // A text whose line falls in the middle of it leaves the keys it had said, by their keysyms and in their order,
        // for the next session to let go of (LeftDown): a saved password's among them. Nothing that held them is given
        // back unwritten, as they are noted, asked for, taken and forgotten.
        const std::vector<std::uint32_t> typed{'l', 'e', 'f', 't', '4', 'K', 'd', '!'};
        const WhatIsGivenBack watching(QByteArrayView(reinterpret_cast<const char*>(typed.data()),
                                                      static_cast<qsizetype>(typed.size() * sizeof(std::uint32_t))));
        {
            core::LeftDown left;
            left.add("one", typed, std::nullopt);
            QVERIFY(WhatIsGivenBack::heldStill() >= 1); // (the look finds them where they are)
            QCOMPARE(left.of("one").keys.size(), typed.size());
            QCOMPARE(left.take("one").keys.size(), typed.size());
            QCOMPARE(WhatIsGivenBack::heldStill(), 0);
            left.add("one", typed, std::nullopt);
            left.forget();
            QCOMPARE(WhatIsGivenBack::heldStill(), 0);
            left.add("one", typed, std::nullopt); // (and as it goes itself)
        }
        QCOMPARE(WhatIsGivenBack::heldStill(), 0);
        QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
#endif
    }

    void theMarkOfASignInLeavesNothingOfItsPasswordBehind()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        const QString password = aPassword("mark one 3Kp 7e");
        core::SignInPacing::Mark mark;
        {
            const WhatIsGivenBack watching(password);
            mark = core::SignInPacing::what(u"login", nowhere, u"admin"_s, password);
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
            QCOMPARE(WhatIsGivenBack::heldStill(), 0);
        }
        // What it is, as ever: a SHA-256 of the four, as UTF-8, a nought between each two.
        const QByteArray said = "login"_ba + '\0' + nowhere.toString(QUrl::FullyEncoded).toUtf8() + '\0' + "admin" +
                                '\0' + password.toUtf8();
        QCOMPARE(mark, QCryptographicHash::hash(said, QCryptographicHash::Sha256));
#endif
    }

    void aSignInsBodyIsMadeOnceWithNothingOfItsPasswordBesideIt()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // (Of signs a form and JSON take as they are: what is looked for is what the body holds.)
        const QString password = aPassword("bodyOne4Lq8f");
        // (What each holds, looked at where nothing is watched: a search may make room of its own for what it seeks.)
        QVERIFY(core::secretForm({{"passwd", password}}).contains(password.toUtf8()));
        QVERIFY(core::secretJson({{"Password", password}}).contains(password.toUtf8()));
        // (Much after it: a body that grew on the way would have left the whole of it behind where it stood before.)
        const QString after(300, u'u');
        int form = 0;
        int json = 0;
        int held = 0;
        {
            const WhatIsGivenBack watching(password);
            QByteArray made = core::secretForm({{"passwd", password}, {"user", after}});
            core::wipeInPlace(made);
            made = QByteArray();
            form = WhatIsGivenBack::holdingIt();
            made = core::secretJson({{"Password", password}, {"UserName", after}});
            core::wipeInPlace(made);
            made = QByteArray();
            json = WhatIsGivenBack::holdingIt() - form;
            held = WhatIsGivenBack::heldStill();
        }
        QCOMPARE(form, 0);
        QCOMPARE(json, 0);
        QCOMPARE(held, 0);
#endif
    }

    void aSignInsBodyIsWhatQtWouldHaveMadeOfIt_data()
    {
        QTest::addColumn<QString>("text");
        QTest::newRow("plain") << u"secret"_s;
        QTest::newRow("blanks and signs") << u" another one & = + % / ? # ~ . - _ "_s;
        QTest::newRow("quotes and backslashes") << uR"(say "hi" \ back\slash)"_s;
        QTest::newRow("control characters")
            << u"tab\there\nnew\rret\bback\fform"_s + QChar(0x01) + u"one"_s + QChar(0x1F) + u"end"_s;
        QTest::newRow("letters of other scripts")
            << QString::fromUtf8("gr\xc3\xbc\xc3\x9f \xd0\xbf\xd1\x80\xd0\xb8 \xe4\xbd\xa0\xe5\xa5\xbd");
        QTest::newRow("a sign of two places") << QString::fromUtf8("smile \xf0\x9f\x98\x80 end");
        QTest::newRow("nothing") << QString();
    }

    void aSignInsBodyIsWhatQtWouldHaveMadeOfIt()
    {
        QFETCH(QString, text);
        QCOMPARE(core::secretForm({{"user", u"ad min"}, {"passwd", text}}),
                 "user="_ba + QUrl::toPercentEncoding(u"ad min"_s) + "&passwd="_ba + QUrl::toPercentEncoding(text));
        QCOMPARE(core::secretJson({{"Password", text}, {"UserName", u"ad\"min"}}),
                 QJsonDocument(QJsonObject{{u"UserName"_s, u"ad\"min"_s}, {u"Password"_s, text}})
                     .toJson(QJsonDocument::Compact));
        QCOMPARE(core::secretJson({{"password", text}}),
                 QJsonDocument(QJsonObject{{u"password"_s, text}}).toJson(QJsonDocument::Compact));
        // (And with members that are no secret after them, as a qKVM server's sign-in, export and import send them: the
        // second security review of 0.3.0, 1-C4. The keys in Qt's order, so that the two are the same bytes.)
        QCOMPARE(
            core::secretJson({{"code", u"123456"}, {"name", text}, {"password", text}},
                             QJsonObject{{u"remember"_s, true}}),
            QJsonDocument(
                QJsonObject{{u"code"_s, u"123456"_s}, {u"name"_s, text}, {u"password"_s, text}, {u"remember"_s, true}})
                .toJson(QJsonDocument::Compact));
        QCOMPARE(core::secretJson({{"passphrase", text}}, QJsonObject{{u"take"_s, QJsonArray{u"wall"_s}}}),
                 QJsonDocument(QJsonObject{{u"passphrase"_s, text}, {u"take"_s, QJsonArray{u"wall"_s}}})
                     .toJson(QJsonDocument::Compact));
        QCOMPARE(core::secretJson({}, QJsonObject{{u"file"_s, text}}),
                 QJsonDocument(QJsonObject{{u"file"_s, text}}).toJson(QJsonDocument::Compact));
        QCOMPARE(core::secretUtf8({u"a", text}).view().toByteArray(), "a"_ba + '\0' + text.toUtf8());
    }

    void aSurrogateByItselfIsLeftOutAsQtLeavesItOut()
    {
        // (As the program sent such a password before its bodies were made so: Qt's UTF-8 of it.)
        const QString alone = u"a"_s + QChar(0xD800) + u"b"_s + QChar(0xDC00);
        QCOMPARE(core::secretUtf8({alone}).view().toByteArray(), alone.toUtf8());
        QCOMPARE(core::secretForm({{"p", alone}}), "p="_ba + QUrl::toPercentEncoding(alone));
        QCOMPARE(core::secretJson({{"p", alone}}),
                 QJsonDocument(QJsonObject{{u"p"_s, alone}}).toJson(QJsonDocument::Compact));
    }

    void whatTheWallHandsItsDriversIsWrittenOverWhenTheyGo()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // A KVM of the wall, asked what it is in a run before, whose kept password the wall reads at its start and
        // hands its driver; one taken from a file and not asked yet, whose record the start reads and hands nothing
        // of; and one whose record is a record of two that a change cut off left (Windows did not take its last
        // keeping), which the start reads and makes one (review cx6-2, L5 a). The wall let go of. Of a password the
        // wall made a text of its own, and of the record of two a record of its own (the store's bytes are the
        // store's): nothing of that is left behind in what is given back, by the wall or by a driver. (Looked for as
        // the program's text, and as its UTF-8 in what is given back: the store keeps the record it was handed.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const QString password = aPassword("wall one 5Mr 9g");
        QString cut;
        {
            core::Settings settings(file);
            core::LocalWall wall(settings, secrets, core::KvmdDevice::Pace{});
            core::OwnKvm kvm;
            kvm.address = u"https://127.0.0.1:9"_s;
            kvm.name = u"Rack"_s;
            kvm.knownByCertificate = true;
            kvm.certificate = QByteArray(32, 'c');
            QVERIFY(wall.add(kvm, password).ok());
            core::LocalWall::FromAFile fromAFile;
            fromAFile.kvm.address = u"https://127.0.0.1:8"_s;
            fromAFile.kvm.name = u"From a file"_s;
            fromAFile.kvm.knownByCertificate = true;
            fromAFile.kvm.certificate = QByteArray(32, 'd');
            fromAFile.password = password;
            QVERIFY(wall.takeFromAFile({fromAFile}).constFirst().ok());
            core::OwnKvm third = kvm;
            third.address = u"https://127.0.0.1:7"_s;
            third.name = u"Cut"_s;
            third.certificate = QByteArray(32, 'e');
            const base::Result<QString> added = wall.add(third, password);
            QVERIFY(added.ok());
            cut = added.value();
            core::OwnKvm moved = wall.kvms().constLast();
            moved.address = u"https://127.0.0.1:6"_s;
            secrets.refusesTheKeep = secrets.keeps + 2;
            static_cast<void>(wall.change(cut, moved, password));
            secrets.refusesTheKeep = 0;
        }
        QVERIFY(secrets.all.value(core::LocalWall::secretOf(cut)).startsWith("QKVM-KVM-2+\n"));
        const QHash<QString, QByteArray> asItWas = secrets.all;
        for (const bool utf8Too : {false, true}) {
            secrets.all = asItWas;
            {
                const WhatIsGivenBack watching(password, utf8Too);
                {
                    core::Settings settings(file);
                    core::LocalWall wall(settings, secrets, core::KvmdDevice::Pace{});
                    QCOMPARE(wall.kvms().size(), 3);
                    QVERIFY(wall.wasAskedWhatItIs(wall.kvms().constFirst().id));
                    QVERIFY(!wall.wasAskedWhatItIs(wall.kvms().at(1).id));
                    QVERIFY(wall.wasAskedWhatItIs(cut));
                }
                QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
                // (Its UTF-8 is held still by the store, in the one record it was handed for the KVM that was cut.)
                if (!utf8Too) {
                    QCOMPARE(WhatIsGivenBack::heldStill(), 0);
                }
            }
            // The start made the two one.
            QVERIFY(!secrets.all.value(core::LocalWall::secretOf(cut)).startsWith("QKVM-KVM-2+"));
        }
#endif
    }

    // The second re-check of the outside review of 0.2.1, r2.1 (and r2.8 before it): a change of the user a KVM signs
    // in as takes the old password's record out of the store first, reads it back to see that it is out, and keeps the
    // new one after the list: every copy made of either password on the way is written over, where the change is made
    // and where it is refused (the list cannot be written), with the store handing out copies of its own. (Red before:
    // the copy read back to see that the old record was out was given back as it was, where Windows did not take it
    // out.)
    void thePasswordsOfAChangeOfUserAreWrittenOverWhereverTheChangeEnds()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        const QTemporaryDir folder;
        StoreThatHandsOutCopiesOfItsOwn secrets;
        const QString oldPassword = aPassword("old one 7Rq 4k");
        const QString newPassword = aPassword("new one 3Zw 8p");
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        core::LocalWall wall(settings, secrets, core::KvmdDevice::Pace{});
        core::OwnKvm kvm;
        kvm.address = u"https://127.0.0.1:9"_s;
        kvm.name = u"Rack"_s;
        kvm.knownByCertificate = true;
        kvm.certificate = QByteArray(32, 'c');
        const base::Result<QString> added = wall.add(kvm, oldPassword);
        QVERIFY(added.ok());
        const QString entry = core::LocalWall::secretOf(added.value());
        core::OwnKvm another = wall.kvms().constFirst();
        another.user = u"operator"_s;
        // The list cannot be written: the old password is put back, and the user is the one before.
        {
            QFile held(file);
            QVERIFY(held.open(QIODevice::ReadOnly));
            {
                const WhatIsGivenBack watching(newPassword, true);
                const base::Result<void> refused = wall.change(added.value(), another, newPassword);
                QVERIFY(!refused.ok());
                QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
            }
            {
                const WhatIsGivenBack watching(oldPassword, true);
                const base::Result<void> refused = wall.change(added.value(), another, newPassword);
                QVERIFY(!refused.ok());
                QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
            }
        }
        QCOMPARE(wall.kvms().constFirst().user, kvm.user);
        QVERIFY(secrets.held.all.value(entry).contains(oldPassword.toUtf8()));
        // (One entry for the KVM, whichever way a change went: a second one, kept for the user it changed to, is none
        // the program makes any more, and is looked for here all the same. The fifth re-check of the outside review
        // of 0.2.1, v1.4.)
        QCOMPARE(secrets.held.all.size(), 1);
        // The change is made.
        {
            const WhatIsGivenBack watching(newPassword, true);
            const base::Result<void> changed = wall.change(added.value(), another, newPassword);
            QVERIFY(changed.ok());
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
        }
        QCOMPARE(wall.kvms().constFirst().user, another.user);
        QVERIFY(secrets.held.all.value(entry).contains(newPassword.toUtf8()));
        QCOMPARE(secrets.held.all.size(), 1);
        core::OwnKvm back = wall.kvms().constFirst();
        back.user = kvm.user;
        {
            const WhatIsGivenBack watching(oldPassword, true);
            const base::Result<void> changed = wall.change(added.value(), back, oldPassword);
            QVERIFY(changed.ok());
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
        }
        // The third re-check of the outside review of 0.2.1, t2.6: what goes out of use in a change that is made is
        // looked at as well as what comes in (the changes above watch the password that came in; a copy of the record
        // that was given up, read for the change and left behind, was not looked for). Forward again, giving up the
        // old password's record, and back again, giving up the new one's.
        core::OwnKvm forward = wall.kvms().constFirst();
        forward.user = another.user;
        {
            const WhatIsGivenBack watching(oldPassword, true);
            const base::Result<void> changed = wall.change(added.value(), forward, newPassword);
            QVERIFY(changed.ok());
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
        }
        QCOMPARE(wall.kvms().constFirst().user, another.user);
        QVERIFY(secrets.held.all.value(entry).contains(newPassword.toUtf8()));
        QCOMPARE(secrets.held.all.size(), 1);
        core::OwnKvm backAgain = wall.kvms().constFirst();
        backAgain.user = kvm.user;
        {
            const WhatIsGivenBack watching(newPassword, true);
            const base::Result<void> changed = wall.change(added.value(), backAgain, oldPassword);
            QVERIFY(changed.ok());
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
        }
        QCOMPARE(wall.kvms().constFirst().user, kvm.user);
        QVERIFY(secrets.held.all.value(entry).contains(oldPassword.toUtf8()));
        QCOMPARE(secrets.held.all.size(), 1);
        // The fourth re-check of the outside review of 0.2.1, u1.7: the store refuses the keeping (Windows did not take
        // the new password): the copy it made of what it was handed is written over as well, and not freed as it is.
        {
            const WhatIsGivenBack watching(newPassword, true);
            const quint64 writtenBefore = wall.secretWrites(added.value());
            secrets.held.refuses = true;
            const base::Result<void> refused = wall.change(added.value(), forward, newPassword);
            secrets.held.refuses = false;
            QVERIFY(!refused.ok());
            // (A store that refuses every keeping takes the password kept until now back no more than the new one:
            // gone, and said so; found at the merge of the fourth re-check.)
            QCOMPARE(refused.error().code, std::string("password_not_kept"));
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
            // And the store holds something else than it did, which is counted as a writing of the password (the dialog
            // that was open on the card is told of it): the fifth re-check of the outside review of 0.2.1, c2.
            QCOMPARE(wall.secretWrites(added.value()), writtenBefore + 1);
        }
        QCOMPARE(wall.kvms().constFirst().user, kvm.user);
        QVERIFY(!secrets.held.all.contains(entry));
        QVERIFY(secrets.held.all.isEmpty()); // (and none under another name)
#endif
    }

    void theRetiringPasswordOfAChangeOfUserIsWrittenOverWhetherItsEntryGoesOrStays_data()
    {
        // Windows does not take the retiring entry out (the change is refused, and the entry stays as it was); and a
        // change from the second user to the first (the retiring password is the one the first change brought in).
        QTest::addColumn<bool>("entryStays");
        QTest::addColumn<bool>("back");
        QTest::newRow("its entry goes") << false << false;
        QTest::newRow("its entry stays: Windows did not take it out") << true << false;
        QTest::newRow("back to the first user") << false << true;
    }

    // The third re-check of the outside review of 0.2.1, t1.5: of a change of the user a KVM signs in as, the password
    // that is retired is looked at as well as the one that comes in, on a change that is made and on one where the
    // store does not take the retiring entry out: every copy this program made of it (the record read to be kept
    // again, the one read back to see that it is out) is written over, and where the entry stays, the change is
    // refused and it stays as it was.
    void theRetiringPasswordOfAChangeOfUserIsWrittenOverWhetherItsEntryGoesOrStays()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        QFETCH(bool, entryStays);
        QFETCH(bool, back);
        const QTemporaryDir folder;
        StoreThatHandsOutCopiesOfItsOwn secrets;
        const QString oldPassword = aPassword("old two 6Tx 2n");
        const QString newPassword = aPassword("new two 9Vy 5q");
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::LocalWall wall(settings, secrets, core::KvmdDevice::Pace{});
        core::OwnKvm kvm;
        kvm.address = u"https://127.0.0.1:9"_s;
        kvm.name = u"Rack"_s;
        kvm.knownByCertificate = true;
        kvm.certificate = QByteArray(32, 'c');
        const base::Result<QString> added = wall.add(kvm, oldPassword);
        QVERIFY(added.ok());
        const QString& id = added.value();
        core::OwnKvm another = wall.kvms().constFirst();
        another.user = u"operator"_s;
        core::OwnKvm to = another;
        QString retiring = oldPassword;
        QString incoming = newPassword;
        if (back) {
            // (The first change, not looked at: the password the second change retires is the one it brought in.)
            QVERIFY(wall.change(id, another, newPassword).ok());
            to = wall.kvms().constFirst();
            to.user = kvm.user;
            retiring = newPassword;
            incoming = oldPassword;
        }
        const QString entry = core::LocalWall::secretOf(id);
        const QString userBefore = wall.kvms().constFirst().user;
        QVERIFY(secrets.held.all.value(entry).contains(retiring.toUtf8()));
        secrets.held.forgetsNothing = entryStays;
        {
            const WhatIsGivenBack watching(retiring, true);
            const base::Result<void> said = wall.change(id, to, incoming);
            QCOMPARE(said.ok(), !entryStays);
            QCOMPARE(WhatIsGivenBack::holdingIt(), 0);
        }
        secrets.held.forgetsNothing = false;
        if (entryStays) {
            // (Left in the store as it was, and the user as it was: nothing is changed.)
            QVERIFY(secrets.held.all.value(entry).contains(retiring.toUtf8()));
            QCOMPARE(wall.kvms().constFirst().user, userBefore);
        } else {
            QVERIFY(secrets.held.all.value(entry).contains(incoming.toUtf8()));
            QVERIFY(!secrets.held.all.value(entry).contains(retiring.toUtf8()));
            QCOMPARE(wall.kvms().constFirst().user, to.user);
        }
#endif
    }

    void theConsoleLinesTokenIsWrittenOverOnceItsUpgradeWent()
    {
#ifndef _DEBUG
        QSKIP("Only a program built for debugging can look at what it gives back (the debug heap's hook).");
#else
        // The open item of review c9b-1, L1, after the rebase onto the VNC servers: a Proxmox guest's API token goes
        // in the Authorization header of its console's upgrade, from the way in (RfbScreen::WayIn::authorization) into
        // the line's Where (DeviceLine::Where::authorization). Each copy of it is written over once the upgrade went,
        // and on every road where it never goes: the way that comes when nobody waits for it any more, and the line
        // that is never let in. What every thread gives back is looked at, the line's socket's own thread among them
        // (outside review 2.2: the copy of the asking that thread is handed), but the consoles' by hand, each on a
        // thread of its own. (What Qt's network makes of the asking to send it is Qt's: SPEC section 8.)
        const QString looked = QString::fromLatin1(consoleToken);
        QStringList wrong;
        std::vector<std::thread::id> standIns;
        const auto lookedAt = [&wrong, &looked, &standIns](const QString& road, const std::function<bool()>& use) {
            int found = 0;
            int held = 0;
            bool came = false;
            {
                const WhatIsGivenBack watching(looked, true, false, true);
                for (const std::thread::id one : standIns) {
                    WhatIsGivenBack::passOver(one);
                }
                came = use();
                // (Until nothing made of it is held any more: the line, and the session's reader, go a turn of the
                // loop later.)
                held = WhatIsGivenBack::heldStillAfter(10000);
                found = WhatIsGivenBack::holdingIt();
            }
            if (!came) {
                wrong.append(u"%1: it did not come to what it was to"_s.arg(road));
            }
            if (found > 0) {
                wrong.append(u"%1: %2 blocks held the token as they were given back"_s.arg(road).arg(found));
            }
            if (held != 0) {
                wrong.append(u"%1: %2 blocks made of the token are held still"_s.arg(road).arg(held));
            }
        };
        const auto nothingShown = [](const qkvm::bmc::aspeed::Picture&, std::span<const qkvm::bmc::aspeed::Rect>) {};
        // Let in with the token, its screen shown, and let go of.
        const OnItsOwnThread<AGuestsConsole> there;
        standIns.push_back(there.id());
        lookedAt(u"a console let in and let go of"_s, [&there] {
            int pictures = 0;
            core::RfbScreen screen(
                [address = there.address()](const core::RfbScreen::Answer& answer, const core::RfbScreen::Wanted&) {
                    answer(wayInto(address));
                },
                [&pictures](const qkvm::bmc::aspeed::Picture&, std::span<const qkvm::bmc::aspeed::Rect>) {
                    ++pictures;
                },
                consoleQuick());
            return QTest::qWaitFor(
                [&screen, &pictures] {
                    static_cast<void>(screen.look());
                    return pictures > 0;
                },
                15000);
        });
        // The same over TLS, at a Proxmox's own address, known by its certificate, as a guest's console is: where Qt
        // keeps a QByteArray it is handed (QSslSocket's buffer), and not a copy of its own.
        const OnItsOwnThread<AProxmoxsConsole> proxmox;
        standIns.push_back(proxmox.id());
        lookedAt(u"a console over TLS let in and let go of"_s, [&proxmox] {
            int pictures = 0;
            core::RfbScreen screen(
                [address = proxmox.address()](const core::RfbScreen::Answer& answer, const core::RfbScreen::Wanted&) {
                    core::RfbScreen::WayIn way = wayInto(address);
                    way.knownByCertificate = true;
                    way.certificate = core::testing::certificateOf();
                    // (An asking longer than Qt's ring buffer's chunk, 4 KiB, as a long ticket makes it: one that Qt
                    // would keep itself, shared, were it handed the QByteArray.)
                    way.path += "&padding=" + QByteArray(5000, 'p');
                    answer(std::move(way));
                },
                [&pictures](const qkvm::bmc::aspeed::Picture&, std::span<const qkvm::bmc::aspeed::Rect>) {
                    ++pictures;
                },
                consoleQuick());
            return QTest::qWaitFor(
                [&screen, &pictures] {
                    static_cast<void>(screen.look());
                    return pictures > 0;
                },
                15000);
        });
        // A way that comes once nobody waits for it any more.
        lookedAt(u"a way nobody waits for"_s, [&there, &nothingShown] {
            core::RfbScreen::Answer kept;
            {
                core::RfbScreen screen(
                    [&kept](const core::RfbScreen::Answer& answer, const core::RfbScreen::Wanted&) { kept = answer; },
                    nothingShown, consoleQuick());
                static_cast<void>(screen.look());
                if (!QTest::qWaitFor([&kept] { return static_cast<bool>(kept); }, 5000)) {
                    return false;
                }
            }
            kept(wayInto(there.address()));
            kept = nullptr;
            return true;
        });
        // A line that is never let in: nobody at its port.
        lookedAt(u"a line nobody answers"_s, [&nothingShown] {
            core::RfbScreen screen(
                [](const core::RfbScreen::Answer& answer, const core::RfbScreen::Wanted&) { answer(wayInto(nowhere)); },
                nothingShown, consoleQuick());
            QSignalSpy ended(&screen, &core::ServerConsole::ended);
            static_cast<void>(screen.look());
            return ended.wait(10000);
        });
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
#endif
    }
};

QTEST_GUILESS_MAIN(TestSecretsWiped)
#include "test_secrets_wiped.moc"
