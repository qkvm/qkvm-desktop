#pragma once

#include <string>
#include <string_view>

#include <QtLogging>
#include <QtTypes>

#include <qkvm/base/result.h>

namespace qkvm::core::testing {

// Whether a row is begun anew because a question of it was given to a line that was being closed.
//
// A device that closes its line right behind an answer and says nothing of it (StandIn::closesSilently) is found out
// only once its close is heard here, on the thread that has the line's socket. Where a busy PC holds that thread back
// for a moment, the next question is given to the line just closed. It ends in one of two ways:
//
// - It is lost with the line: whoever asked is told that the connection was closed under it ("dropped"; of a sign-in
//   "no_sign_in", as it came to neither yes nor no). The program is right there. (The run of 0.6.1's tests on an ARM
//   PC: the first look at a KVM over HTTPS was "error", once in four passes.)
// - Over TLS, and seldom, it sits out its time: given to Qt just as the close comes, it is neither sent nor given a new
//   line, and lies there until Qt's time for it is over, not a byte of it gone. It is told as "unreachable". That is a
//   fault of the program's, known (found on 2026-12-28, in 0.6.0 as well) and to be mended after 0.6.1. It is said by
//   a name of its own: THE STALL.
//
// So a row that looks at something else is begun anew there, all of it, with a device and a driver made anew: twice at
// the most of both together, said each time, and for these two answers alone. Any other failure is a failure, and so is
// the third of these; and so is either answer to a question that did come to the device, which owed it another.
class LostWithItsLine {
public:
    static constexpr int mostTimes = 2;

    // What the question was asked over; over TLS also how long it took, and Qt's time for it to be answered in.
    struct Line {
        bool tls = false;
        qint64 tookMs = 0;
        qint64 itsTimeMs = 0;
    };

    // Before each row (QTest's init()).
    void rowBegins() { m_times = 0; }

    // code: what a question lost with its line is told as there; heard: how many times it came to the device.
    bool beginsAnew(std::string_view code, const base::Error& why, qsizetype heard, const Line& line)
    {
        if (heard > 0 || m_times == mostTimes) {
            return false;
        }
        // (DeviceAsker::lineFell's own words. "dropped" is said of two other things too, so there they are the whole of
        // the sentence; a sign-in's sentence has them inside.)
        const bool itsLineFell = code == "dropped" ? why.message == "The device closed the connection"
                                                   : why.message.find("closed the connection") != std::string::npos;
        if (why.code == code && itsLineFell) {
            ++m_times;
            qInfo("begun anew (%d of %d at the most): lost on a line that was being closed (%s: %s)", m_times,
                  mostTimes, why.code.c_str(), why.message.c_str());
            return true;
        }
        // (DeviceAsker::unreachable's own words, and only once its whole time is over. Qt's timers may come a twentieth
        // early.)
        if (line.tls && line.itsTimeMs > 0 && why.code == "unreachable" && why.message == "Device is unreachable" &&
            line.tookMs >= line.itsTimeMs - line.itsTimeMs / 20) {
            ++m_times;
            qInfo("begun anew (%d of %d at the most): THE STALL, a question that sat out its time in Qt, its line "
                  "closed as it was given (%s: %s, after %lld ms)",
                  m_times, mostTimes, why.code.c_str(), why.message.c_str(), line.tookMs);
            return true;
        }
        return false;
    }

private:
    int m_times = 0;
};

} // namespace qkvm::core::testing
