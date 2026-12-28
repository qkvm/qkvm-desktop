#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/screen_watch.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>

using namespace Qt::StringLiterals;

// A reset of a kvmd KVM's power board, judged by the computer's screen (the web's kvm.py, 0.4.0: RESET_SHARE,
// _screen_now, _screen_before, _restart_seen and restarted; C9l). A reset leaves the computer's power on, so the board
// says nothing of it; and a real Comet's computer kept its video signal up through its restart, so the signal alone
// says nothing either. Its picture does: just before the press the screen is read, and after the button is let go it
// is looked at every Pace::resetLookEveryMs, Pace::seenWithinMs at the most; the reset is done once the screen is seen
// to change from what it was: its signal went or came, its size changed, or a tenth of its squares (ScreenWatch's)
// moved further than ScreenWatch::levels, which a pointer that moves or a clock that ticks does not do. Not seen: said
// pressed and not seen to change, never "not carried out". Where the screen cannot be read just before the press in a
// way a change can be told by, within Pace::resetBeforeWithinMs, or no picture can be read here at all (no
// Pace::shrinkBy), nothing is looked for, and the reset is done when the button is let go, and says that qKVM did not
// see what became of it (kvmd::notLookedAt; until 0.6.1 it said no more than where it was seen). Power presses
// keep their own watch (kvmd_board.cpp). (After the outside code review of 0.4.0: a signal or a size its streamer
// says changed is the change, no picture waited for, F7; where nothing could be read after the press, that is said,
// F7; it is looked at every Pace::resetLookEveryMs from when each look began, F8; what its streamer says of the signal
// is the KVM's last word on it, as a look's, F9; and where another computer comes onto its screen meanwhile, nothing of
// that one's is taken for the restart, F6.) (After the outside code review of 0.4.0: the board is read once more
// after the screen, F1, kvmd_board.cpp; on a KVM of several inputs the one on screen is read with the screen before the
// press and again before a change is taken for the restart, and where it cannot be read the restart is not judged,
// said so, F4; a read of its streamer that answers after it is wanted, or after a newer reading of the signal was
// written, says nothing and nothing starts from it, F6; and its streamer is read on a timer of its own, a picture still
// being read not waited for, F7.)
namespace qkvm::core {

namespace {

// The width of the picture a reset is judged by: a card's (the web's RESET_TIER).
constexpr int resetWidth = 480;
// The share of its squares that must move for a screen to have changed as a restart changes it: a tenth (RESET_SHARE).
constexpr int resetShareOf = 10;

QString anotherComputer()
{
    return u"pressed; another computer came onto its screen while its restart was looked for, so it could no longer be "
           u"seen: look at it before pressing again"_s;
}

QString changedNotJudged()
{
    return u"pressed; its screen changed, and which computer is on it could not be read, so the change was not taken "
           u"for its restart: look at it before pressing again"_s;
}

} // namespace

void KvmdDevice::streamerNow(const std::function<bool()>& wanted,
                             const std::function<void(std::optional<ScreenThen>)>& then)
{
    Ask streamer;
    streamer.path = u"/api/streamer"_s;
    streamer.urgent = true;
    streamer.vital = false;
    const quint64 screen = m_screen;
    // (One reading of the signal among a look's and a picture's, in the order they began: writeSignal.)
    const quint64 order = ++m_signalReads;
    ask(streamer, [this, wanted, then, screen, order](const base::Result<QJsonObject>& said) {
        // Not wanted any more (its time over, or the watch it was read for), or a reading of the signal begun after it
        // was written first: it says nothing, of the signal nor of the restart, and nothing starts from it (F6 of the
        // outside code review of 0.4.0, F2 of its security review: one that answered after its time wrote over a
        // newer look's word).
        if (!wanted() || order < m_signalWritten) {
            then(std::nullopt);
            return;
        }
        // Its signal and size as its streamer says them, as a look reads them (kvmd::statusFrom).
        ScreenThen now;
        now.screen = screen;
        if (said) {
            kvmd::Looked looked;
            looked.streamer = said.value();
            const Status status = kvmd::statusFrom(looked);
            now.signal = status.signal;
            if (status.width > 0 && status.height > 0) {
                now.size = QSize(status.width, status.height);
            }
        }
        // What it says of the signal is the KVM's last word on it, as a look's is (m_signalSaid, D5), where it is of
        // the computer whose video is known to be on screen and no other came onto it since it was asked.
        if (now.signal && screen == m_screen && !m_videoUnknownFrom) {
            writeSignal(order, now.signal);
        }
        then(now);
    });
}

void KvmdDevice::pictureNow(const ScreenThen& now, const std::function<bool()>& wanted,
                            const std::function<void(const ScreenThen&)>& then)
{
    const std::function<std::optional<QByteArray>(const QByteArray&)> shrink =
        m_pace.shrinkBy ? m_pace.shrinkBy() : std::function<std::optional<QByteArray>(const QByteArray&)>();
    if (!shrink) {
        then(now);
        return;
    }
    askNewSnapshot(resetWidth, [this, now, wanted, then, shrink](const base::Result<Snapshot>& picture) {
        if (!wanted()) {
            return;
        }
        if (!picture) {
            then(now);
            return;
        }
        if (!picture.value().signal) {
            // (The KVM's own picture of no signal.)
            ScreenThen dark = now;
            dark.signal = false;
            then(dark);
            return;
        }
        // Shrunk beside the interface, as the screen watch's pictures are; told back on it, to this driver while it is
        // there, and while it is wanted.
        const QPointer<KvmdDevice> self(this);
        const QByteArray jpeg = picture.value().picture;
        QThreadPool::globalInstance()->start([self, now, wanted, then, shrink, jpeg]() mutable {
            std::optional<QByteArray> squares = shrink(jpeg);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, now, wanted, then, squares] {
                    if (self == nullptr || !wanted()) {
                        return;
                    }
                    ScreenThen seen = now;
                    seen.squares = squares.value_or(QByteArray());
                    then(seen);
                },
                Qt::QueuedConnection);
        });
    });
}

void KvmdDevice::inputNow(const std::function<void(const std::optional<std::pair<int, QString>>&)>& then)
{
    // (As a read of its switch before keys reads it: mediaInputStill.)
    Ask read;
    read.path = u"/api/switch"_s;
    read.urgent = true;
    read.vital = false;
    const quint64 readNumber = ++m_switchAsked;
    request(read, [this, readNumber, then](const base::Result<Reply>& reply) {
        const std::optional<kvmd::SwitchSaid> said =
            reply ? kvmd::switchSaid(reply.value().status, reply.value().body) : std::nullopt;
        const std::optional<kvmd::Ports> ports = said && !said->none ? kvmd::portsFrom(said->state) : std::nullopt;
        heardTheSwitch(said);
        // (What it says is what the status says from then on: another computer than the one known on screen is as a
        // look finds one, forgetWhatWasSeen.)
        switchReadBeforeKeys(readNumber, ports);
        // (A read asked after this one, and shown already, is the newer word of what is on screen.)
        const std::optional<kvmd::Ports> shown = readNumber < m_switchShownBy ? m_switchShown : ports;
        if (!shown || shown->shown < 0 || shown->shown >= shown->list.size()) {
            then(std::nullopt);
            return;
        }
        then(std::pair<int, QString>(shown->shown, shown->list.at(shown->shown).name));
    });
}

bool KvmdDevice::screenReadable() const
{
    return m_pace.shrinkBy && m_pace.shrinkBy();
}

void KvmdDevice::screenBefore(const std::function<void(const std::optional<ScreenThen>&)>& then)
{
    // (Nothing is read where no picture can be: a driver the wall did not make, nor told how.)
    if (!screenReadable()) {
        then(std::nullopt);
        return;
    }
    auto over = std::make_shared<bool>(false);
    QTimer::singleShot(m_pace.resetBeforeWithinMs, this, [over, then] {
        if (!std::exchange(*over, true)) {
            then(std::nullopt);
        }
    });
    const std::function<bool()> wanted = [over] { return !*over; };
    const auto screen = [this, over, wanted, then](const std::optional<std::pair<int, QString>>& input) {
        streamerNow(wanted, [this, over, wanted, then, input](const std::optional<ScreenThen>& said) {
            // Not where it cannot be told whether it changes: its read dropped (streamerNow), its signal not said, or
            // a signal and no picture of it that could be read. (Another computer that came onto its screen while it
            // was read is found after the press: judgeTheRestart.)
            if (!said || !said->signal) {
                if (!std::exchange(*over, true)) {
                    then(std::nullopt);
                }
                return;
            }
            ScreenThen before = *said;
            before.input = input;
            if (!*before.signal) {
                if (!std::exchange(*over, true)) {
                    then(before);
                }
                return;
            }
            pictureNow(before, wanted, [over, then](const ScreenThen& seen) {
                if (std::exchange(*over, true)) {
                    return;
                }
                then(seen.signal && *seen.signal && seen.squares.isEmpty() ? std::nullopt
                                                                           : std::optional<ScreenThen>(seen));
            });
        });
    };
    // On a KVM of several inputs, which one is on screen is read first, and the screen with it: a change is taken for
    // the restart only where that one is on screen still (F4 of the outside code review of 0.4.0). Where that
    // cannot be read, its restart is not looked for, and that is said.
    if (!severalShown()) {
        screen(std::nullopt);
        return;
    }
    inputNow([over, then, screen](const std::optional<std::pair<int, QString>>& input) {
        if (*over) {
            return;
        }
        if (!input) {
            *over = true;
            ScreenThen unread;
            unread.unjudged = u"pressed; which computer is on its screen could not be read, so its restart was not "
                              u"looked for: look at it before pressing again"_s;
            then(unread);
            return;
        }
        screen(input);
    });
}

bool KvmdDevice::restarted(const ScreenThen& before, const ScreenThen& now)
{
    if (before.signal && now.signal && *before.signal != *now.signal) {
        return true;
    }
    if (before.size.isValid() && now.size.isValid() && before.size != now.size) {
        return true;
    }
    if (before.squares.isEmpty() || now.squares.isEmpty()) {
        return false;
    }
    if (before.squares.size() != now.squares.size()) {
        return true;
    }
    qsizetype moved = 0;
    for (qsizetype at = 0; at < before.squares.size(); ++at) {
        const int was = static_cast<uchar>(before.squares.at(at));
        const int is = static_cast<uchar>(now.squares.at(at));
        if (std::abs(was - is) > ScreenWatch::levels) {
            ++moved;
        }
    }
    return moved * resetShareOf >= before.squares.size();
}

void KvmdDevice::RestartWatch::settle(const QString& note)
{
    if (!std::exchange(settled, true)) {
        over(Done{note});
    }
}

void KvmdDevice::watchTheRestart(const ScreenThen& before, const std::function<void(base::Result<Done>)>& over)
{
    auto watch = std::make_shared<RestartWatch>();
    watch->before = before;
    watch->over = over;
    watch->began = now();
    // Done all the same where it is not seen, with what was seen: never a failure, whose retry presses the button a
    // second time on a computer that may be on its way.
    const QString notSeen =
        before.signal == std::optional<bool>(false)
            ? u"pressed; its screen stayed dark, so a restart was not seen: look at it before pressing again"_s
            : u"pressed; its screen was not seen to change within %1 seconds, and some machines keep their picture a "
              "while through a restart: look at it before pressing again"_s.arg(
                  QString::number(m_pace.seenWithinMs / 1000.0, 'g', 3));
    // (Its time kept whatever is under way then. Where another computer was found on its screen since the read before
    // the press, by a look after the last reading of it, what was read of its screen was of that one: said so. F4 of
    // the outside code review of 0.4.0. Where a change was seen and its switch is still being read again for it,
    // the change is said, and that it was not judged: C6 of the release review of 0.4.0.)
    QTimer::singleShot(m_pace.seenWithinMs, this, [this, watch, notSeen] {
        if (m_screen != watch->before.screen) {
            watch->settle(anotherComputer());
        } else if (watch->judging) {
            watch->settle(changedNotJudged());
        } else if (watch->read) {
            watch->settle(notSeen);
        } else {
            watch->settle(u"pressed; its screen could not be read after the press, so a restart was not seen: look at "
                          u"it before pressing again"_s);
        }
    });
    tickTheRestart(watch, 0);
}

void KvmdDevice::tickTheRestart(const std::shared_ptr<RestartWatch>& watch, qint64 count)
{
    if (watch->settled) {
        return;
    }
    // (The next from when the watch began, whatever a read takes: F8 of the outside code review of 0.4.0, F7 of
    // that of 0.4.0.)
    const qint64 next = std::max<qint64>(0, watch->began + (count + 1) * m_pace.resetLookEveryMs - now());
    QTimer::singleShot(std::chrono::milliseconds(next), this,
                       [this, watch, count] { tickTheRestart(watch, count + 1); });
    // One read of its streamer out at a time, and none while a change is judged.
    if (watch->streamerOut || watch->judging) {
        return;
    }
    readTheRestart(watch);
}

void KvmdDevice::readTheRestart(const std::shared_ptr<RestartWatch>& watch)
{
    watch->streamerOut = true;
    const std::function<bool()> wanted = [watch] { return !watch->settled; };
    streamerNow(wanted, [this, watch, wanted](const std::optional<ScreenThen>& said) {
        watch->streamerOut = false;
        if (watch->settled) {
            return;
        }
        // (Another computer came onto its screen since the read before the press, this one's read included.)
        if (m_screen != watch->before.screen) {
            watch->settle(anotherComputer());
            return;
        }
        if (!said || watch->judging) {
            return;
        }
        watch->read = watch->read || said->signal == std::optional<bool>(false);
        // Its streamer's word is enough where it says the change; else a picture, where it has a signal (a Comet
        // answers a picture of no signal after five or six seconds), one at a time: one still being read is not waited
        // for, and the next reading of its streamer goes at its time all the same (F7 of the outside code review of
        // 0.4.0).
        if (restarted(watch->before, *said)) {
            judgeTheRestart(watch);
            return;
        }
        if (said->signal != std::optional<bool>(true) || watch->pictureOut || !screenReadable()) {
            return;
        }
        watch->pictureOut = true;
        pictureNow(*said, wanted, [this, watch](const ScreenThen& seen) {
            watch->pictureOut = false;
            if (watch->settled) {
                return;
            }
            if (m_screen != watch->before.screen) {
                watch->settle(anotherComputer());
                return;
            }
            watch->read = watch->read || (seen.signal && (!*seen.signal || !seen.squares.isEmpty()));
            if (!watch->judging && restarted(watch->before, seen)) {
                judgeTheRestart(watch);
            }
        });
    });
}

void KvmdDevice::judgeTheRestart(const std::shared_ptr<RestartWatch>& watch)
{
    const auto done = [this, watch] {
        // What the card says may be out of date now: looked at again when it is next asked.
        m_statusAt = now() - m_pace.freshMs - 1;
        watch->settle(QString());
    };
    // On a KVM of one input, the change is the restart. On one of several, only where its switch, read again now,
    // says the input on screen before the press is on screen still, by its number and name; where it cannot say, the
    // change is not judged, and that is said (F4 of the outside code review of 0.4.0).
    if (!watch->before.input && !severalShown()) {
        done();
        return;
    }
    watch->judging = true;
    inputNow([this, watch, done](const std::optional<std::pair<int, QString>>& input) {
        watch->judging = false;
        if (watch->settled) {
            return;
        }
        if (m_screen != watch->before.screen || (input && watch->before.input && *input != *watch->before.input)) {
            watch->settle(anotherComputer());
        } else if (!input || !watch->before.input) {
            watch->settle(changedNotJudged());
        } else {
            done();
        }
    });
}

} // namespace qkvm::core
