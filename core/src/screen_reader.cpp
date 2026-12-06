#include "screen_reader.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <new>
#include <span>
// Built with the standard library's own checks in every build, as server_screen.cpp is (core/CMakeLists.txt).
#if !_MSVC_STL_HARDENING_ARRAY || !_MSVC_STL_HARDENING_SPAN || !_MSVC_STL_HARDENING_VECTOR
#error "This holds what a management controller's screen came to, and is built with _MSVC_STL_HARDENING"
#endif

#include <QThreadPool>

#include <qkvm/base/screen_still.h>

namespace qkvm::core {

namespace aspeed = bmc::aspeed;

namespace {

std::int64_t steadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::size_t rowsOf(int height)
{
    return static_cast<std::size_t>((std::max(height, 0) + 7) / 8);
}

// A rectangle that lies on a picture of that size (what a screen says it changed always does: looked at all the same,
// as everything is that copies by it).
bool on(const aspeed::Rect& rect, const aspeed::Picture& picture)
{
    return rect.x >= 0 && rect.y >= 0 && rect.width > 0 && rect.height > 0 && rect.x <= picture.width - rect.width &&
           rect.y <= picture.height - rect.height &&
           picture.rgb.size() ==
               std::size_t{3} * static_cast<std::size_t>(picture.width) * static_cast<std::size_t>(picture.height);
}

// Whether what a frame changed is most of its picture: then it goes over whole, copied outside the lock.
bool mostOf(std::span<const aspeed::Rect> changed, const aspeed::Picture& picture)
{
    std::uint64_t area = 0;
    for (const aspeed::Rect& rect : changed) {
        area +=
            static_cast<std::uint64_t>(std::max(rect.width, 0)) * static_cast<std::uint64_t>(std::max(rect.height, 0));
    }
    const auto all = static_cast<std::uint64_t>(std::max(picture.width, 0)) *
                     static_cast<std::uint64_t>(std::max(picture.height, 0));
    return all > 0 && 2 * area >= all;
}

// A test's word that one of the two locks is let go of (ForTests::beforeALockIsLetGo), as WatchedLock tells: none where
// it has none.
std::function<void()> toldOf(const std::function<void(bool)>& told, bool in)
{
    if (!told) {
        return {};
    }
    return [told, in] { told(in); };
}

// Rows `top` to `top + high` of a picture, from `left` to `left + wide`, copied into another of the same size.
void copy(const aspeed::Picture& from, aspeed::Picture& into, int left, int wide, int top, int high)
{
    const auto across = std::size_t{3} * static_cast<std::size_t>(wide);
    const auto row = std::size_t{3} * static_cast<std::size_t>(from.width);
    const std::span<const std::uint8_t> source(from.rgb);
    const std::span<std::uint8_t> target(into.rgb);
    for (int y = top; y < top + high; ++y) {
        const std::size_t at = static_cast<std::size_t>(y) * row + std::size_t{3} * static_cast<std::size_t>(left);
        std::memcpy(target.subspan(at, across).data(), source.subspan(at, across).data(), across);
    }
}

} // namespace

ScreenReader::ScreenReader(QObject* home, std::function<void()> ready, int mostResizesASecond, ForTests forTests)
    : m_mostResizes(mostResizesASecond), m_whileReading(std::move(forTests.whileReading)),
      m_beforeMakingAScreen(std::move(forTests.beforeMakingAScreen)),
      m_betweenTheLocks(std::move(forTests.betweenTheLocksOfAHandOver)),
      m_roomForTheChanges(std::move(forTests.whereRoomIsMadeForTheChanges)),
      m_in(toldOf(forTests.beforeALockIsLetGo, true)), m_out(toldOf(forTests.beforeALockIsLetGo, false)), m_home(home),
      m_ready(std::move(ready))
{}

ScreenReader::~ScreenReader() = default;

void ScreenReader::read(std::uint64_t session, bmc::ami::WholeFrame frame)
{
    const std::scoped_lock held(m_in);
    if (m_detached || session <= m_endedUpTo) {
        return;
    }
    Item item;
    item.session = session;
    item.frame = std::move(frame);
    m_waiting.push_back(std::move(item));
    wake();
}

void ScreenReader::still(std::uint64_t session, int asked, std::uint64_t number)
{
    const std::scoped_lock held(m_in);
    if (m_detached || session <= m_endedUpTo) {
        return;
    }
    Item item;
    item.session = session;
    item.still = true;
    item.asked = asked;
    item.number = number;
    m_waiting.push_back(std::move(item));
    wake();
}

void ScreenReader::wake()
{
    if (m_running || m_detached || m_waiting.empty()) {
        return;
    }
    m_running = true;
    QThreadPool::globalInstance()->start([self = shared_from_this()] { self->run(); });
}

void ScreenReader::run()
{
    for (;;) {
        Item item;
        std::unique_ptr<aspeed::Screen> old; // (let go of outside the lock: up to 24 MiB given back)
        bool over = false;
        {
            const std::scoped_lock held(m_in);
            if (m_detached || m_waiting.empty()) {
                // A screen of a session that is over is not kept until the next.
                if (m_detached || m_screenOf <= m_endedUpTo) {
                    old = std::move(m_screen);
                    m_screenOf = 0;
                }
                m_running = false;
                over = true;
            } else {
                item = std::move(m_waiting.front());
                m_waiting.pop_front();
                if (!item.still && item.session != m_screenOf) {
                    // A session's frames go into a picture of its own. One that memory refuses is no picture: the frame
                    // is not read, and that is said, below (readOne); the next frame tries again. (Made outside the try
                    // below, its refusal left this thread and the program: outside review of 0.2.1, 5.1.)
                    old = std::move(m_screen);
                    m_resized.clear();
                    m_refused = false;
                    try {
                        if (m_beforeMakingAScreen) {
                            m_beforeMakingAScreen();
                        }
                        m_screen = std::make_unique<aspeed::Screen>();
                        if (m_whileReading) {
                            m_screen->whileReading([told = m_whileReading] { told(ServerScreen::Reading::decoding); });
                        }
                        m_screenOf = item.session;
                    } catch (...) {
                        m_screen.reset();
                        m_screenOf = 0;
                    }
                }
            }
        }
        old.reset();
        if (over) {
            return;
        }
        // Nothing leaves a thread flying (DESIGN.md section 7): what memory refuses is a frame not read.
        try {
            if (item.still) {
                makeStill(item);
            } else {
                readOne(item);
            }
        } catch (...) {
            try {
                if (!item.still) {
                    // A frame that was read into the picture and not handed over (its copy failed) took what it changed
                    // with it: nothing says of it to the next hand-over, which would tell the screen only what it
                    // itself changed. So what the screen holds is not known any more, and the next goes over whole (the
                    // outside re-check of 0.2.1, n5.1).
                    {
                        const std::scoped_lock held(m_out);
                        m_theirs = {};
                    }
                    handOver(item.session, Read{base::Error{"no_memory", "There was no memory to read it into"}},
                             nullptr, false);
                }
            } catch (...) {
                // Not even that: nothing more of this session is read, and its line falls quiet (the screen ends it
                // when nothing came for its quiet time).
                m_refused = true;
            }
        }
    }
}

void ScreenReader::readOne(Item& item)
{
    if (m_refused) {
        return; // (the session was left for its sizes: nothing more of it is read)
    }
    if (m_screen == nullptr) {
        throw std::bad_alloc(); // (no picture to read it into: said as memory's refusal, in run())
    }
    if (m_whileReading) {
        m_whileReading(ServerScreen::Reading::begins);
    }
    aspeed::Screen& screen = *m_screen;
    const bmc::aspeed::FrameHeader& header = item.frame.header;
    // What counts is a picture made anew (a header the screen refuses makes none, and changes nothing it holds).
    const bool resized = screen.resizedBy(header);
    if (resized) {
        const std::int64_t at = steadyMs();
        std::erase_if(m_resized, [at](std::int64_t when) { return at - when >= 1000; });
        m_resized.push_back(at);
        if (static_cast<int>(m_resized.size()) > m_mostResizes) {
            m_refused = true;
            Read refused{base::Error{"garbled", "The screen changes its size more often than a server's does"}, true};
            handOver(item.session, std::move(refused), nullptr, false);
            return;
        }
    }
    const bool first = screen.picture().rgb.empty();
    Read read{screen.read(header, item.frame.data)};
    item.frame.data = {}; // (megabytes, not kept beyond their reading)
    handOver(item.session, std::move(read), &screen, resized || first);
}

void ScreenReader::makeStill(const Item& item)
{
    QByteArray made;
    if (m_screen != nullptr && m_screenOf == item.session && !m_refused) {
        const aspeed::Picture& picture = m_screen->picture();
        made = stillOf(picture, item.asked);
    }
    const std::scoped_lock held(m_out);
    if (m_home == nullptr || item.session <= m_endedOut) {
        return;
    }
    handOverOf(item.session);
    m_stills.push_back({item.number, std::move(made)});
    tell();
}

void ScreenReader::handOver(std::uint64_t session, Read read, const aspeed::Screen* screen, bool anew)
{
    // What the screen has to be told of: all of it where the picture was made anew, is of another size than the
    // screen's, or changed for the most part; else what this frame changed, beside what changed before since the
    // screen last took. The hand-over is brought up to the picture whole where that is all, or where what it held went
    // to the screen whole: copied before the lock is taken, with which the screen takes (a copy of 6 MB under it held
    // the screen up).
    bool all = false;
    bool whole = false;
    std::vector<std::uint8_t> copied;
    if (screen != nullptr) {
        const aspeed::Picture& picture = screen->picture();
        {
            const std::scoped_lock held(m_out);
            if (m_home == nullptr || session <= m_endedOut) {
                return;
            }
            const bool same = m_handedOf == session;
            all = !same || std::pair{picture.width, picture.height} != m_theirs;
            whole = !same || m_handedStale || picture.width != m_handed.width || picture.height != m_handed.height;
        }
        all = all || anew || mostOf(screen->changed(), picture);
        whole = whole || all;
        if (whole) {
            copied = copiedWhole(picture);
        }
    }
    if (m_betweenTheLocks) {
        m_betweenTheLocks();
    }
    std::unique_lock held(m_out);
    if (m_home == nullptr || session <= m_endedOut) {
        return;
    }
    if (screen != nullptr && !whole) {
        const aspeed::Picture& picture = screen->picture();
        if (m_handedOf != session || m_handedStale || picture.width != m_handed.width ||
            picture.height != m_handed.height) {
            // What was here went to the screen between the two locks, and the picture goes over whole after all: copied
            // here outside the lock (only this thread changes the picture), where it was copied under it, 6 MB at 1080p
            // and 25 MB at 4K with the screen's take waiting for it (outside review of 0.2.1, 5.12). Whole from here,
            // so that it is not looked at again.
            held.unlock();
            copied = copiedWhole(picture);
            whole = true;
            held.lock();
            if (m_home == nullptr || session <= m_endedOut) {
                return;
            }
        }
    }
    handOverOf(session);
    if (screen != nullptr) {
        const aspeed::Picture& picture = screen->picture();
        // (Held since it was looked at, above: where the picture does not go over whole, the hand-over is of this
        // session, as sized as the picture, and the screen holds the newest of it: nothing is copied under the lock.)
        if (whole) {
            m_handed.width = picture.width;
            m_handed.height = picture.height;
            m_handed.rgb = std::move(copied);
            m_handedStale = false;
        }
        if (all || std::pair{picture.width, picture.height} != m_theirs) {
            m_spans.assign(rowsOf(picture.height), {0, picture.width});
        } else {
            if (m_spans.size() != rowsOf(picture.height)) {
                m_spans.assign(rowsOf(picture.height), {picture.width, 0});
            }
            for (const aspeed::Rect& rect : screen->changed()) {
                if (!on(rect, picture) || !on(rect, m_handed)) {
                    continue;
                }
                if (!whole) {
                    copy(picture, m_handed, rect.x, rect.width, rect.y, rect.height);
                }
                for (int row = rect.y / 8; row <= (rect.y + rect.height - 1) / 8; ++row) {
                    std::pair<int, int>& span = m_spans.at(static_cast<std::size_t>(row));
                    span.first = std::min(span.first, rect.x);
                    span.second = std::max(span.second, rect.x + rect.width);
                }
            }
        }
    }
    m_reads.push_back(std::move(read));
    tell();
}

std::vector<std::uint8_t> ScreenReader::copiedWhole(const aspeed::Picture& picture) const
{
    if (m_whileReading) {
        m_whileReading(ServerScreen::Reading::copyingWhole);
    }
    return picture.rgb;
}

QByteArray ScreenReader::stillOf(const aspeed::Picture& picture, int asked) const
{
    if (m_whileReading) {
        m_whileReading(ServerScreen::Reading::makingAStill);
    }
    return base::screen::still<QByteArray>(picture.width, picture.height, picture.rgb, asked);
}

void ScreenReader::handOverOf(std::uint64_t session)
{
    if (m_handedOf == session) {
        return;
    }
    m_handedOf = session;
    m_handed = {};
    m_handedStale = false;
    m_theirs = {};
    m_spans.clear();
    m_reads.clear();
    m_stills.clear();
}

void ScreenReader::tell()
{
    if (!m_told && m_home != nullptr) {
        m_told = true;
        QMetaObject::invokeMethod(m_home, m_ready, Qt::QueuedConnection);
    }
}

ScreenReader::Taken ScreenReader::take(std::uint64_t session, aspeed::Picture& into)
{
    Taken taken;
    const std::scoped_lock held(m_out);
    m_told = false;
    if (m_handedOf != session) {
        return taken;
    }
    // Room for what the picture is to tell of its changes, one rectangle for each row of eight at the most, made first:
    // memory that refuses it throws here, with the frames' completions and the stills still where they are, to be taken
    // by the next take, and not after they were moved out of the reader and went with the unwinding (the third re-check
    // of the outside review of 0.2.1, t5.2).
    if (!m_handedStale && !m_handed.rgb.empty()) {
        if (m_roomForTheChanges) {
            m_roomForTheChanges();
        }
        taken.changed.reserve(std::max<std::size_t>(m_spans.size(), 1));
        // ...and for the spans as a hand-over of the picture itself leaves them (a row for each row of eight of it,
        // below): where publishing a taller picture had left them short, growing them there was refused once more
        // after the completions were moved out and the picture swapped, and they went with the unwinding (the fifth
        // re-check of the outside review of 0.2.1, t5.2).
        if (m_roomForTheChanges) {
            m_roomForTheChanges();
        }
        m_spans.reserve(rowsOf(m_handed.height));
    }
    taken.reads = std::exchange(m_reads, {});
    taken.stills = std::exchange(m_stills, {});
    if (m_handedStale || m_handed.rgb.empty()) {
        return taken; // (the screen has the newest picture already, and nothing of it changed since)
    }
    // What the spans would copy: a span of a row of eight is the changes of that row from the leftmost to the
    // rightmost, so that two narrow changes at the two sides of a 4K screen were most of it, copied here row by row
    // (some 24 MB on this thread, under the lock; outside review of 0.2.1, 5.12). From an eighth of the picture on,
    // the screen is handed the picture itself: what is copied here, under the lock, is less than an eighth of it
    // (under 3.2 MB of a 4K screen's 25 MB, under 0.8 MB of 1080p's 6 MB; from half, as before, it was up to 12 MB:
    // the review of the 0.2.1 round, L5). What that costs a frame of which an eighth to a half changed since the
    // screen last took: nothing on the screen's thread, and the reader's next frame copies the picture whole before
    // the lock (6 MB at 1080p, 25 MB at 4K, on the reader's thread, which under the lock then copies nothing), as
    // after a frame that changed most of it. The screen still takes one whole picture each time, never a part of one.
    std::uint64_t spanned = 0;
    for (std::size_t row = 0; row < m_spans.size(); ++row) {
        const auto [from, to] = m_spans[row];
        const int high = std::min(8, m_handed.height - static_cast<int>(row) * 8);
        spanned += to > from && high > 0 ? static_cast<std::uint64_t>(to - from) * static_cast<std::uint64_t>(high) : 0;
    }
    const auto area = static_cast<std::uint64_t>(std::max(m_handed.width, 0)) *
                      static_cast<std::uint64_t>(std::max(m_handed.height, 0));
    const bool sameSize = into.width == m_handed.width && into.height == m_handed.height;
    // Handed the picture itself where an eighth of it or more is told of (as a frame that changed most of it goes over
    // whole, mostOf), or where the screen's own is of another size: the picture is whole then, and so is what is told.
    const bool handed = !sameSize || (area > 0 && 8 * spanned >= area);
    for (std::size_t row = 0; row < m_spans.size(); ++row) {
        const auto [from, to] = m_spans[row];
        if (to <= from) {
            continue;
        }
        const int top = static_cast<int>(row) * 8;
        const int high = std::min(8, m_handed.height - top);
        if (!handed) {
            copy(m_handed, into, from, to - from, top, high);
            taken.copiedBytes +=
                std::uint64_t{3} * static_cast<std::uint64_t>(to - from) * static_cast<std::uint64_t>(high);
        }
        aspeed::Rect* const last = taken.changed.empty() ? nullptr : &taken.changed.back();
        if (last != nullptr && last->x == from && last->width == to - from && last->y + last->height == top) {
            last->height += high;
        } else {
            taken.changed.push_back({from, top, to - from, high});
        }
    }
    if (handed) {
        if (!sameSize) {
            // (Another size, or none yet: nothing the screen holds is of this picture, so all of it is told.)
            taken.changed.assign(1, {0, 0, m_handed.width, m_handed.height});
        }
        // What the screen is told changed is what its spans say, not the picture whole: the screen's picture was this
        // one but for them (the second re-check of the outside review of 0.2.1, n5.2: two narrow changes at the two
        // sides of the picture, over an eighth of its rows, were told as all of it, and a screen shown in the engine
        // uploads what it is told changed: 6 MB at 1080p, 25 MB at 4K, for a few hundred bytes of change). What is left
        // here is what the screen had: brought up to the picture whole by the next frame, before the lock.
        std::swap(into, m_handed);
        m_handedStale = true;
        m_theirs = {into.width, into.height};
        m_spans.assign(rowsOf(into.height), {into.width, 0});
        return taken;
    }
    std::ranges::fill(m_spans, std::pair{m_handed.width, 0});
    return taken;
}

void ScreenReader::end(std::uint64_t session)
{
    std::unique_ptr<aspeed::Screen> old;
    {
        const std::scoped_lock held(m_out);
        m_endedOut = std::max(m_endedOut, session);
        if (m_handedOf <= m_endedOut) {
            handOverOf(0);
        }
    }
    {
        const std::scoped_lock held(m_in);
        m_endedUpTo = std::max(m_endedUpTo, session);
        std::erase_if(m_waiting, [this](const Item& one) { return one.session <= m_endedUpTo; });
        if (m_screen != nullptr && m_screenOf <= m_endedUpTo) {
            if (m_running) {
                m_screen->giveUp(); // (let go of by its thread, which sees that the session is over)
            } else {
                old = std::move(m_screen);
                m_screenOf = 0;
            }
        }
    }
}

void ScreenReader::detach()
{
    std::unique_ptr<aspeed::Screen> old;
    {
        const std::scoped_lock held(m_out);
        m_home = nullptr;
        m_ready = nullptr;
        handOverOf(0);
    }
    {
        const std::scoped_lock held(m_in);
        m_detached = true;
        m_waiting.clear();
        if (m_screen != nullptr) {
            if (m_running) {
                m_screen->giveUp();
            } else {
                old = std::move(m_screen);
                m_screenOf = 0;
            }
        }
    }
}

} // namespace qkvm::core
