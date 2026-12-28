#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/kvmd_media.h>

#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include <QDeadlineTimer>
#include <QJsonValue>
#include <QTimer>

using namespace Qt::StringLiterals;

// A kvmd KVM's power board (as a real Comet's showed it, in the web app's guide for clients; kvm.py `act`,
// `_board_not_now`, `_board_may_be_pressing`, `_let_go`): the presses of KvmdDevice, apart from its other questions.
namespace qkvm::core {

namespace {

// The web's words, which a card and a notice show as they are.
base::Error stillHeld(qint64 leftMs, bool unclear, BoardHolds::By by)
{
    const qint64 seconds = leftMs / 1000 + 1;
    if (by == BoardHolds::By::fingerbot) {
        // (Two power buttons of one machine: pressed together, the one undoes the other.)
        return {"busy", unclear ? u"Its Fingerbot may still be pressing the power button: its last press got no clear "
                                  "answer. Try again in %1 seconds."_s.arg(seconds)
                                      .toStdString()
                                : u"Its Fingerbot is still holding the power button it was told to press. Try again in "
                                  "%1 seconds."_s.arg(seconds)
                                      .toStdString()};
    }
    return {"busy", unclear ? u"Its power board may still be pressing a button: its last press got no clear answer. "
                              "Look at the machine; try again in %1 seconds."_s.arg(seconds)
                                  .toStdString()
                            : u"Its power board is still holding a button it was told to press. Try again in %1 "
                              "seconds."_s.arg(seconds)
                                  .toStdString()};
}

// A press whose button was chosen by what its board said of the computer, of which its board says otherwise right
// before the click (F1 of the outside code review of 0.4.0). (Said of a KVM that has shown several inputs alone: on
// one of one input the restart after a mount presses its reset button then, KvmdDevice::pressForMedia.)
base::Error powerChanged()
{
    return {"action_failed", "Nothing was pressed: what its board says of the computer's power changed between the "
                             "choice of its button and the press. Look at the machine before pressing anything."};
}

base::Error beingPressed(BoardHolds::By by = BoardHolds::By::board)
{
    if (by == BoardHolds::By::fingerbot) {
        return {"busy", "Its Fingerbot is pressing the power button at this moment. Wait for it to finish."};
    }
    return {"busy", "A power button of this machine is being pressed at this moment. Wait for it to finish."};
}

// What a press that went out and got no clear answer is said as: it may have pressed.
base::Error mayHavePressed(const base::Error& why)
{
    if (why.code == "timeout") {
        return {"timeout", "The KVM did not say whether its board pressed the button. It may have: look at the machine "
                           "before pressing again."};
    }
    if (why.code == "dropped") {
        return {"dropped", "The KVM's answer to the press broke off. It may have pressed: look at the machine before "
                           "pressing again."};
    }
    return why;
}

base::Error boardBusy()
{
    return {"busy", "The KVM's power board is pressing a button at this moment (from its own page, or another "
                    "program). Wait for it to finish."};
}

} // namespace

bool KvmdDevice::pressesTheBoard(QStringView kind)
{
    return kind == u"atx_power" || kind == u"atx_power_long" || kind == u"atx_reset";
}

BoardHolds& KvmdDevice::boards() const
{
    return m_pace.boards ? *m_pace.boards : BoardHolds::program();
}

BoardHolds::Of KvmdDevice::boardOf() const
{
    return {m_where.address, m_where.knownByCertificate ? m_where.certificate : QByteArray()};
}

void KvmdDevice::pressBoard(const QString& kind, Ask click, std::function<void(base::Result<Done>)> done,
                            ChosenByTheBoard chosen)
{
    // One press of this driver's at a time, for the whole of it: the wall holds the machine as one thing meanwhile,
    // and so does this.
    if (m_pressing) {
        later([done = std::move(done)] { done(beingPressed()); });
        return;
    }
    // A press of this KVM's board that got no clear answer may still be pressing: whoever asks, a driver made anew
    // too. (Nothing is asked of the KVM for this.)
    const BoardHolds::Of board = boardOf();
    if (const qint64 left = boards().heldMs(board); left > 0) {
        later([done = std::move(done),
               refusal = boards().pressing(board)
                             ? beingPressed(boards().heldBy(board))
                             : stillHeld(left, boards().unclear(board), boards().heldBy(board))] { done(refusal); });
        return;
    }
    m_pressing = true;
    // The board is held from here to the click's going out, for any driver of this KVM (the wall's and a box's, one
    // made anew): its board is asked first, and another that found nothing held meanwhile pressed as well (from the
    // merged review, 9), for as long as its road runs, a sign-in included (review 4's LOW 3). Let go of where nothing
    // goes.
    const qint64 held = kind == "atx_power_long"_L1 ? m_pace.longPressHeldMs : m_pace.pressHeldMs;
    m_pressReserved = boards().reserve(board);
    m_pressOutHeldMs = held;
    const auto over = [this, done = std::move(done)](const base::Result<Done>& result) {
        m_pressing = false;
        if (const quint64 reserved = std::exchange(m_pressReserved, 0); reserved != 0) {
            boards().notPressed(boardOf(), reserved);
        }
        done(result);
    };
    // The board is asked first, whatever its line said: refused where it is pressing a button (from its own page, or
    // another program's); and whether the computer is on is what it says now. On a line made for this press, which the
    // click goes on behind it (Ask::readFirst): with the KVM's other questions the click waited in Qt until one of
    // those was answered, seconds on a KVM slow to answer, and a machine that had been switched on meanwhile had its
    // power button pressed (the last reading of 0.6.1, M1).
    const Ask::Line line = lineOfItsOwn();
    click.on = line;
    auto boardSaid = [this, kind = QString(kind), click = std::move(click), over,
                      chosen = std::move(chosen)](std::optional<bool> on, bool busy) mutable {
        if (busy) {
            over(boardBusy());
            return;
        }
        // Its button chosen by what the board says now, this read, where it is to be (a restart after a mount: power
        // where it is off, else reset), and not by an earlier read: the computer may have come on meanwhile (4-F2).
        // (A chooser names atx_power or atx_reset, a plain press of the board either way: only its button differs.)
        if (chosen) {
            kind = chosen(on);
            click.query = kvmd::callFor(Action::plain(kind), 0).value().query;
        }
        // (A reset's screen is read before its click, which may take a second and more: F1 of the outside code review
        // of 0.4.0.)
        const bool screenRead = kind == "atx_reset"_L1 && screenReadable();
        const auto press = [this, kind, click = std::move(click), over, on, chosen,
                            screenRead](const std::optional<ScreenThen>& screen) {
            // (Its hold taken over meanwhile, by a press of another's that came to no clear answer: held as that one.)
            const BoardHolds::Of board = boardOf();
            if (!boards().stillOut(board, m_pressReserved)) {
                m_pressReserved = 0;
                over(stillHeld(std::max<qint64>(1, boards().heldMs(board)), boards().unclear(board),
                               boards().heldBy(board)));
                return;
            }
            // A board that says "off" just now beside a picture is no witness of the power, its light unwired; nor, on
            // a KVM of several inputs, beside a picture or none, its board perhaps another computer's
            // (noWitnessOfThePower; the second security review of 0.3.0); and its short press is refused, with nothing
            // pressed (the owner's rule of 2026-11-19; act refuses it at once where the last look found it so; a
            // restart after a mount, its button chosen just above, is offered only where a look found its board,
            // mediaOffer, and comes here with its power button beside a picture on a KVM of several inputs alone:
            // offIsNotKnown).
            if (kind == "atx_power"_L1 && noWitnessOfThePower(on)) {
                over(powerUnknown());
                return;
            }
            // A light that says "off" beside a picture is not wired up: it is no witness of what a press does. (Not
            // for a restart after a mount: what chose its button has judged that "off" already, by the picture asked
            // anew after the last look. Without its light waited for, it was said to have come on, seen by nobody. The
            // recheck of the one reading of 0.6.1, D1.)
            std::optional<bool> before = on;
            if (!chosen && before == std::optional<bool>(false) &&
                (!m_status || m_status->signal != std::optional<bool>(false))) {
                before.reset();
            }
            sendTheClick(kind, click, before, over, screen, chosen, screenRead);
        };
        // A reset is judged by the screen, read just before the press (kvmd_reset.cpp; C9l): a restart after a mount
        // that chose it too.
        if (kind == "atx_reset"_L1) {
            screenBefore(press);
            return;
        }
        press(std::nullopt);
    };
    askTheBoard(std::move(boardSaid), line);
}

void KvmdDevice::sendTheClick(const QString& kind, Ask click, std::optional<bool> before,
                              const std::function<void(base::Result<Done>)>& over,
                              const std::optional<ScreenThen>& screen, const ChosenByTheBoard& chosen, bool screenRead)
{
    // The board read once more as the last read before the click, where anything was read or done after its own read:
    // after the read of its switch (a restart after a mount, Ask::readFirst), after a reset's screen was read, and
    // before the click goes again signed in anew. Busy, another button than the one chosen by what it says now, or a
    // short press of a power button it is no witness of: nothing goes, said so. Within the time the read of its switch
    // gives, where it has one (Pace::keysAfterReadMs), else within that of a press after the last read of its board
    // (Pace::pressAfterReadMs), or not at all. (F1 and F2 of the outside code review of 0.4.0, F3 of its security
    // review: a machine that came on during the read of its switch, or during a sign-in anew, was pressed off by the
    // power button chosen while it was off. F1 of the outside code review of 0.4.0: a reset went into a press begun at
    // the KVM's own page while its screen was read.)
    const auto sentOnce = std::make_shared<bool>(false);
    click.readFirst = [this, kind, chosen, sentOnce, screenRead,
                       inputRead = std::move(click.readFirst)](const Ask::Line& line, const Ask::ReadThen& then) {
        if (!inputRead && !screenRead && !std::exchange(*sentOnce, true)) {
            // (Its first sending, with nothing read between the board's own read and it: in the turn of that answer.)
            then(std::nullopt, QDeadlineTimer(m_pace.pressAfterReadMs, Qt::PreciseTimer));
            return;
        }
        const Ask::ReadThen boardNow = [this, kind, chosen, line, then](std::optional<base::Error> no,
                                                                        QDeadlineTimer by) {
            if (no) {
                then(std::move(no), by);
                return;
            }
            const auto said = [this, kind, chosen, then, by](std::optional<bool> on, bool busy) {
                std::optional<base::Error> why;
                if (busy) {
                    why = boardBusy();
                } else if (chosen && chosen(on) != kind) {
                    why = powerChanged();
                } else if (kind == "atx_power"_L1 && noWitnessOfThePower(on)) {
                    why = powerUnknown();
                }
                if (why) {
                    then(std::move(why), QDeadlineTimer());
                    return;
                }
                then(std::nullopt, by.isForever() ? QDeadlineTimer(m_pace.pressAfterReadMs, Qt::PreciseTimer) : by);
            };
            askTheBoard(said, line);
        };
        if (inputRead) {
            inputRead(line, boardNow);
        } else {
            boardNow(std::nullopt, QDeadlineTimer(QDeadlineTimer::Forever));
        }
    };
    const BoardHolds::Of board = boardOf();
    const qint64 held = kind == "atx_power_long"_L1 ? m_pace.longPressHeldMs : m_pace.pressHeldMs;
    // Its answer is waited for as long as the web waits (BOARD_ANSWER); and from when it goes, the board is held for
    // as long as that and the button's hold: a press that comes to no clear answer may be taken as late as that.
    click.quietMs = m_pace.boardAnswerMs;
    const qint64 mayTake = qint64{m_pace.boardAnswerMs} + held;
    click.goingOut = [this, board, mayTake, held] {
        // (Out now: the hold reserved for it is the click's from here.)
        m_pressOut = boards().out(board, mayTake);
        m_pressReserved = 0;
        m_pressOutHeldMs = held;
    };
    request(click, [this, kind, board, held, mayTake, before, over, screen](const base::Result<Reply>& reply) {
        const quint64 press = std::exchange(m_pressOut, 0);
        if (!reply) {
            if (press != 0 && mayHaveBeenDone(reply.error())) {
                // No answer in time, or one that broke off: the click may have gone out, and the board may take it
                // as late as now. Left alone from now, whoever asks.
                boards().mayBePressing(board, mayTake);
                over(mayHavePressed(reply.error()));
                return;
            }
            boards().notPressed(board, press);
            if (press == 0 && mayHaveBeenDone(reply.error())) {
                // (Signing in first, or a connection that never came about: the click never went out.)
                over(base::Error{"action_failed", "Nothing was pressed: the press did not reach the KVM (" +
                                                      reply.error().message + ")"});
                return;
            }
            if (reply.error().code == DeviceAsker::tooLateCode) {
                // (In the words of a restart after a mount, which says them itself: neverWentAfterTheRead.)
                over(base::Error{DeviceAsker::tooLateCode,
                                 "Nothing was pressed: the press could not go to the KVM in time. Try again."});
                return;
            }
            over(reply.error());
            return;
        }
        const int status = reply.value().status;
        if (status != 200 && (status < 400 || status >= 500)) {
            // Neither its yes nor a no: its web server's 502, 503 or 504 while kvmd restarts behind it, or kvmd's own
            // 500, after the board may have been told. Whether it pressed is not known.
            boards().mayBePressing(board, mayTake);
            over(base::Error{"action_unknown", "The KVM's answer to the press says neither that it pressed nor that it "
                                               "did not (HTTP " +
                                                   std::to_string(status) +
                                                   "). It may have: look at the machine before pressing again."});
            return;
        }
        if (status != 200) {
            // Only a 4xx is a no: nothing was pressed.
            boards().notPressed(board, press);
            over(kvmd::refusalOf(status, reply.value().body));
            return;
        }
        // The board answers at once and holds the button on: until it has let go, the machine is being done something
        // to, and a second press meanwhile is taken by the board as well.
        boards().pressed(board, press, held);
        // (What the board said on its line before this answer is no witness of what the press did.)
        afterTheButtonsHold(board, [this, kind, before, words = m_boardWords, over, screen] {
            afterTheHold(kind, before, words, over, screen);
        });
    });
}

void KvmdDevice::askTheBoard(const std::function<void(std::optional<bool> on, bool busy)>& then, const Ask::Line& line)
{
    askTheBoardAgain(2, then, line);
}

void KvmdDevice::askTheBoardAgain(int left, const std::function<void(std::optional<bool> on, bool busy)>& then,
                                  const Ask::Line& line)
{
    Ask board;
    board.path = u"/api/atx"_s;
    board.urgent = true;
    board.vital = false;
    board.on = line;
    const quint64 words = m_boardWords;
    ask(board, [this, left, words, then, line](const base::Result<QJsonObject>& said) {
        // What its line says as this read is over, and not what it said as the read began: the computer may have come
        // on meanwhile, and its line said so (F2 of the outside code review of 0.4.0).
        std::optional<QJsonObject> heard = boardOnTheLine();
        if (heard && !kvmd::boardIsThere(*heard)) {
            heard.reset(); // (a "no board" on the line says nothing of it)
        }
        const bool heardBusy = heard && heard->value("busy"_L1) == QJsonValue(true);
        if (said && kvmd::boardIsThere(said.value())) {
            std::optional<bool> on = kvmd::powerSaid(said.value());
            // A word of its line's that came while this was read and says otherwise: which of the two is the later is
            // not known, and the power is taken as not said.
            if (heard && m_boardWords != words && kvmd::powerSaid(*heard) != on) {
                on.reset();
            }
            then(on, heardBusy || said.value().value("busy"_L1) == QJsonValue(true));
            return;
        }
        if (said && left > 1) {
            // A Comet's board says "no board" to whoever asks while it answers somebody else: once more.
            askTheBoardAgain(left - 1, then, line);
            return;
        }
        // (One that does not answer is not asked again: it says nothing.)
        if (heard) {
            then(kvmd::powerSaid(*heard), heardBusy);
            return;
        }
        then(std::nullopt, false);
    });
}

std::optional<QJsonObject> KvmdDevice::boardOnTheLine() const
{
    if (!m_lineBoard || !m_awake || !m_awake->isIn() || m_eventsHeardAt < 0 ||
        now() - m_eventsHeardAt > m_pace.eventsQuietMs) {
        return std::nullopt;
    }
    return m_lineBoard;
}

void KvmdDevice::heardOnTheLine(const QByteArray& message)
{
    // The state of its drive, whole as the line opens and what changed of it after (kvmd_media.cpp).
    if (const std::optional<QJsonObject> drive = kvmd::msdHeard(message)) {
        if (std::optional<QJsonObject> merged = kvmd::msdMerged(m_msd, *drive)) {
            driveSaid(std::move(*merged), true);
        }
        return;
    }
    // A Fingerbot paired with the KVM, or none: said on every line to its events (kvmd_fingerbot.cpp).
    if (const std::optional<bool> paired = kvmd::fingerbotHeard(message)) {
        fingerbotHeard(*paired);
        return;
    }
    // A word that says what the last one said is no news: a KVM that repeated its state would have its card looked at
    // again at every repetition.
    const std::optional<QJsonObject> board = kvmd::boardHeard(message);
    if (!board || board == m_lineBoard) {
        return;
    }
    m_lineBoard = board;
    ++m_boardWords;
    // What the card says may be out of date now: looked at again when it is next asked.
    m_statusAt = now() - m_pace.freshMs - 1;
    emit boardSaid();
}

void KvmdDevice::afterTheButtonsHold(const BoardHolds::Of& board, const std::function<void()>& then)
{
    // By the hold as it is kept, and not by a timer of its own: a timer that fired a moment early answered the press
    // while the hold still stood, and the next press was refused for it. (Where somebody else's press holds the board
    // longer, that is waited for too.)
    const qint64 left = boards().heldMs(board);
    if (left <= 0) {
        then();
        return;
    }
    QTimer::singleShot(std::chrono::milliseconds(left), Qt::PreciseTimer, this,
                       [this, board, then] { afterTheButtonsHold(board, then); });
}

void KvmdDevice::afterTheHold(const QString& kind, std::optional<bool> before, quint64 words,
                              const std::function<void(base::Result<Done>)>& over,
                              const std::optional<ScreenThen>& screen)
{
    // What the card says may be out of date now: looked at again when it is next asked.
    m_statusAt = now() - m_pace.freshMs - 1;
    // A reset leaves the power as it was: answered once its screen is seen to change from what it was just before the
    // press (kvmd_reset.cpp; C9l), and where that could not be read, now, saying that nobody saw what became of it.
    if (kind == "atx_reset"_L1) {
        if (screen && !screen->unjudged.isEmpty()) {
            // (Which computer is on its screen could not be read before the press: F4 of the outside code review of
            // 0.4.0.)
            over(Done{screen->unjudged});
        } else if (screen) {
            watchTheRestart(*screen, over);
        } else {
            over(Done{kvmd::notLookedAt()});
        }
        return;
    }
    // A press that must change the computer's power (a short one on a computer that is off, the long one on one that
    // is on) is answered once the board shows the change. A running system asked to shut down takes the time it
    // takes.
    std::optional<bool> wanted;
    if (kind == "atx_power"_L1 && before == std::optional<bool>(false)) {
        wanted = true;
    } else if (kind == "atx_power_long"_L1 && before == std::optional<bool>(true)) {
        wanted = false;
    }
    if (!wanted) {
        over(Done{});
        return;
    }
    // Where it does not come in time, the press was made all the same, and says what was seen instead: never a
    // failure, whose retry presses the button a second time on a computer that may be on its way.
    auto watch = std::make_shared<Watch>();
    watch->wanted = *wanted;
    watch->words = words;
    watch->over = over;
    QTimer::singleShot(m_pace.seenWithinMs, this, [watch] {
        const QString pressed = watch->wanted ? u"pressed"_s : u"held"_s;
        if (!watch->said) {
            watch->settle(Done{pressed + u"; its board has not said since"_s});
        } else {
            // (Its light, and not the computer: one that is not wired stays out while the computer starts, and whoever
            // read "still off" pressed again, which shut it down in its start. In the web's words: the one reading of
            // 0.6.1, L4. A light that is on is a computer that is on.)
            watch->settle(Done{watch->wanted ? u"pressed, but its power light stays out"_s
                                             : u"held, but the computer is still on"_s});
        }
    });
    lookForTheChange(watch);
}

void KvmdDevice::lookForTheChange(const std::shared_ptr<Watch>& watch)
{
    // From the board's line where it has said something there since the click, and says the board is there; asked
    // otherwise.
    if (const std::optional<QJsonObject> heard = boardOnTheLine();
        heard && m_boardWords != watch->words && kvmd::boardIsThere(*heard)) {
        sawTheBoard(watch, kvmd::powerSaid(*heard));
        return;
    }
    Ask board;
    board.path = u"/api/atx"_s;
    board.urgent = true;
    board.vital = false;
    ask(board, [this, watch](const base::Result<QJsonObject>& said) {
        if (watch->settled) {
            return;
        }
        // (Only an answer in which the board says it is there says anything of the computer.)
        sawTheBoard(watch, said && kvmd::boardIsThere(said.value()) ? kvmd::powerSaid(said.value()) : std::nullopt);
    });
}

void KvmdDevice::sawTheBoard(const std::shared_ptr<Watch>& watch, std::optional<bool> on)
{
    if (on == std::optional<bool>(watch->wanted)) {
        watch->settle(Done{});
        return;
    }
    watch->said = watch->said || on.has_value();
    // Looked at again in a moment; or, where its line is held, at the board's next word there, if that comes first:
    // the press is answered as soon as the change is said (and the line's end is told the same way: then it is asked).
    // A turn of the loop later, never from inside what the line says.
    auto fired = std::make_shared<bool>(false);
    auto next = std::make_shared<QMetaObject::Connection>();
    const auto again = [this, watch, fired, next] {
        if (std::exchange(*fired, true)) {
            return;
        }
        disconnect(*next);
        later([this, watch] {
            if (!watch->settled) {
                lookForTheChange(watch);
            }
        });
    };
    if (boardOnTheLine()) {
        *next = connect(this, &KvmdDevice::boardSaid, this, again);
    }
    QTimer::singleShot(m_pace.seenEveryMs, this, again);
}

void KvmdDevice::Watch::settle(const base::Result<Done>& result)
{
    if (!std::exchange(settled, true)) {
        over(result);
    }
}

} // namespace qkvm::core
