#pragma once

#include "clips.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <rtc/rtc.h>
#include <thread>
#include <utility>
#include <vector>
#include <windows.h>

namespace qkvm::core::testing {
// A film's pictures sent on a track of a far end's peer from a thread of their own, each at its time,
// with an RTP time that steps by one picture's length on a 90 kHz clock: so that the Qt loop of the
// test, stalled on purpose, does not stall the sending too, as it does where a far end sends from that
// loop (JanusByHand by itself). What is sent, and when, is counted. Nothing of this program's is
// called from here: it is the far end.
//
// Paced by a timer that keeps to tenths of a millisecond, as the measuring rig's feeder is
// (bench/feeder.cpp): Windows' ordinary waits run long by up to its timer's 15.6 ms, and a sender
// late by that much sends two pictures at once. A picture is sent only while the track is open and
// `sending` is set; one more than a picture's length late is not made up for (the next goes at its
// own time, not in a burst).
class FilmSender {
public:
    FilmSender() = default;
    ~FilmSender() { stop(); }
    FilmSender(const FilmSender&) = delete;
    FilmSender& operator=(const FilmSender&) = delete;
    FilmSender(FilmSender&&) = delete;
    FilmSender& operator=(FilmSender&&) = delete;

    // The film, read and cut by the caller (bench::readFile, bench::cutIntoPictures). Kept as given.
    void film(std::vector<std::byte> bytes, std::vector<bench::Cut> cuts)
    {
        stop();
        m_bytes = std::move(bytes);
        m_cuts = std::move(cuts);
    }
    // Begins sending on `track`, a picture every `every`; whatever was sending stops first.
    void start(int track, std::chrono::microseconds every)
    {
        stop();
        if (m_cuts.empty() || track < 0 || every.count() <= 0) {
            return;
        }
        m_stopping = false;
        m_thread = std::thread([this, track, every] { run(track, every); });
    }
    // Stops sending and waits for the thread: the track may be deleted after this.
    void stop()
    {
        m_stopping = true;
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }
    bool running() const { return m_thread.joinable(); }
    // When each picture was handed to the library, on this PC's steady clock, in microseconds.
    std::vector<std::int64_t> sentAt() const
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_sentAt;
    }

    // Which of the pictures sent were key frames, by the number each was sent as (its place in sentAt).
    std::vector<bool> keyFramesSent() const
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_keys;
    }
    // Which were sent in answer to a request for a key frame (keyFrameNext), by number.
    std::vector<bool> answersSent() const
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_answers;
    }

    std::atomic<bool> sending{true};
    std::atomic<int> sent{0};
    std::atomic<bool> failed{false};
    // The next picture sent is the film's next key frame (a far end that answers a request for one).
    std::atomic<bool> keyFrameNext{false};
    // What a test lets the far end send, where it takes it in hand; as it begins, all (-1). Set to a number, only the
    // pictures numbered below it are sent (numbered from 0 as sent counts them): the next one waits, each at its own
    // time again, until it is raised. A test that only ever raises it knows which pictures were sent, whatever the
    // pace of the PC: so it is never more than it let go.
    std::atomic<std::int64_t> sendBelow{-1};
    // Where a test sets it, at the next picture's time the film's next key frame is sent, and nothing after it
    // (sendBelow is set to one past its number as it goes): for a test that takes the far end in hand after it sent
    // freely, where what was sent before may have been let go of. Asked again where the sending failed.
    std::atomic<bool> keyFrameThenHold{false};
    // Where a test sets it before the sending starts, each picture carries the number it is sent as in an SEI of user
    // data in front of it, which a decoder passes over: a picture handed on the far side says which one it is
    // (numberIn), so that a loss is counted by its number. Off, the pictures are the film's own, byte for byte.
    std::atomic<bool> numbered{false};
    // The number a picture carries (numbered), or -1.
    static std::int64_t numberIn(const char* data, std::size_t size)
    {
        const char* end = data + size;
        const char* at = std::search(data, end, numberHead.begin(), numberHead.end(),
                                     [](char a, unsigned char b) { return static_cast<unsigned char>(a) == b; });
        if (end - at < static_cast<std::ptrdiff_t>(numberLength)) {
            return -1;
        }
        std::int64_t number = 0;
        for (std::size_t digit = 0; digit < numberDigits; ++digit) {
            number = (number << 7) | (static_cast<unsigned char>(at[numberHead.size() + digit]) & 0x7F);
        }
        return number;
    }

private:
    // The SEI's start: a start code, an NAL of type 6 with one message of user data with no registered owner (type 5)
    // of 21 bytes: its 16 bytes of name, then the number in five bytes of seven bits each with the top bit set (so that
    // no two bytes of it are 0, which would need escaping in H.264), and the bit that ends the NAL.
    static constexpr std::array<unsigned char, 23> numberHead = [] {
        std::array<unsigned char, 23> head{0, 0, 0, 1, 6, 5, 21};
        const char* name = "qKVM-film-number";
        for (std::size_t at = 0; at < 16; ++at) {
            head[7 + at] = static_cast<unsigned char>(name[at]);
        }
        return head;
    }();
    static constexpr std::size_t numberDigits = 5;
    static constexpr std::size_t numberLength = numberHead.size() + numberDigits + 1;
    static void numberInto(char* into, std::int64_t number)
    {
        std::memcpy(into, numberHead.data(), numberHead.size());
        for (std::size_t digit = 0; digit < numberDigits; ++digit) {
            const auto shift = static_cast<int>(7 * (numberDigits - 1 - digit));
            into[numberHead.size() + digit] = static_cast<char>(0x80 | ((number >> shift) & 0x7F));
        }
        into[numberLength - 1] = static_cast<char>(0x80);
    }
    static std::int64_t nowUs()
    {
        using namespace std::chrono;
        return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
    }
    // Until `dueUs`, in waits of 20 ms at most, so that a stop is seen soon. False once stopping.
    bool waitUntil(HANDLE timer, std::int64_t dueUs) const
    {
        for (;;) {
            if (m_stopping) {
                return false;
            }
            const std::int64_t left = dueUs - nowUs();
            if (left <= 0) {
                return true;
            }
            const std::int64_t slice = left < 20'000 ? left : 20'000;
            if (timer == nullptr) {
                std::this_thread::sleep_for(std::chrono::microseconds(slice));
                continue;
            }
            LARGE_INTEGER due{};
            due.QuadPart = -slice * 10; // negative: from now, in tenths of a microsecond
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 1000);
        }
    }
    void run(int track, std::chrono::microseconds every)
    {
        HANDLE timer =
            CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        const std::int64_t everyUs = every.count();
        const auto step = static_cast<std::uint32_t>(90'000LL * everyUs / 1'000'000);
        std::size_t index = 0;
        std::int64_t dueUs = nowUs();
        for (;;) {
            dueUs += everyUs;
            if (!waitUntil(timer, dueUs)) {
                break;
            }
            if (nowUs() - dueUs > everyUs) {
                dueUs = nowUs();
            }
            if (!sending || !rtcIsOpen(track)) {
                continue;
            }
            // (Before a key frame asked for is taken: one asked while the far end waits goes with the next it sends.)
            if (const std::int64_t below = sendBelow; below >= 0 && sent >= below) {
                continue;
            }
            const bool thenHold = keyFrameThenHold.exchange(false);
            const bool answer = keyFrameNext.exchange(false);
            if (answer || thenHold) {
                for (std::size_t looked = 0; looked < m_cuts.size() && !m_cuts[index % m_cuts.size()].keyFrame;
                     ++looked) {
                    ++index;
                }
            }
            const bench::Cut cut = m_cuts[index % m_cuts.size()];
            ++index;
            rtcSetTrackRtpTimestamp(track, static_cast<std::uint32_t>(index) * step);
            const std::size_t head = numbered ? numberLength : 0;
            std::vector<char> picture(head + cut.size);
            if (head != 0) {
                numberInto(picture.data(), sent);
            }
            std::memcpy(picture.data() + head, m_bytes.data() + cut.from, cut.size);
            const std::int64_t at = nowUs();
            if (rtcSendMessage(track, picture.data(), static_cast<int>(picture.size())) < 0) {
                failed = true;
                keyFrameThenHold = keyFrameThenHold || thenHold;
                continue;
            }
            {
                const std::lock_guard<std::mutex> lock(m_mutex);
                m_sentAt.push_back(at);
                m_keys.push_back(cut.keyFrame);
                m_answers.push_back(answer);
            }
            ++sent;
            if (thenHold) {
                sendBelow = sent;
            }
        }
        if (timer != nullptr) {
            CloseHandle(timer);
        }
    }

    std::vector<std::byte> m_bytes;
    std::vector<bench::Cut> m_cuts;
    std::thread m_thread;
    mutable std::mutex m_mutex;
    std::atomic<bool> m_stopping{false};
    std::vector<std::int64_t> m_sentAt;
    std::vector<bool> m_keys;
    std::vector<bool> m_answers;
};
} // namespace qkvm::core::testing
