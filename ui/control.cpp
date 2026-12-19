#include "control.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

#include <QCoreApplication>
#include <QScopeGuard>
#include <QStringList>

namespace qkvm::ui {

namespace {

QString words(const char* text)
{
    return QCoreApplication::translate("Control", text);
}

// How far the pointer goes each way over a picture (live.h).
constexpr int farthest = 32767;
// A notch of the wheel, as Qt says a turn; and the most notches one turn is said as: a number
// from nowhere does not become a thousand messages.
constexpr int notch = 120;
constexpr int mostNotches = 16;
constexpr int msInAMinute = 60'000;
// Windows' name for L: its lock goes by the name, wherever a layout has the letter.
constexpr std::uint32_t nameOfL = 0x4C;
// How many things of the mouse wait at the most behind keys that are still to be told: as many
// as keys wait where they are heard.
constexpr std::size_t mostWaiting = 32;

// What is said where the KVM shows another input than the one keyboard and mouse were held on, one this window did not
// ask for (the outside review of 0.2.1, 4.6).
QString anotherInputShown()
{
    return words("This KVM shows another computer now: it was switched at the KVM itself, or from elsewhere. Keyboard "
                 "and mouse were given back, so that nothing goes to a computer you did not see. Take them again to "
                 "work on the one shown now.");
}

// What is said where keyboard and mouse were held on a KVM with several inputs and nothing came to say which it shows
// for a good while (the outside re-check of 0.2.1, n3.9).
QString inputNotKnown()
{
    return words(
        "This KVM did not say which computer it shows for some seconds, and may have been switched at the KVM "
        "itself, or from elsewhere. Keyboard and mouse were given back, so that nothing goes to a computer you "
        "did not see. Take them again once the machine answers.");
}

// What is said where keys, or what the mouse did behind them, would have come too late.
QString notInTime()
{
    return words("Keys could not be passed on in time. Keyboard and mouse were given back, and every key on "
                 "the machine was let go.");
}

bool isWindowsKey(std::uint16_t usage)
{
    return usage == input::usageLeftWindows || usage == input::usageRightWindows;
}

// What a modifier is called where the bar names it. (By the order of USB's numbers for the
// eight: Ctrl, Shift, Alt and the Windows key, left and then right.)
QString nameOf(std::uint16_t modifier)
{
    static constexpr std::array<const char*, 8> names = {
        QT_TRANSLATE_NOOP("Control", "Left Ctrl"),  QT_TRANSLATE_NOOP("Control", "Left Shift"),
        QT_TRANSLATE_NOOP("Control", "Left Alt"),   QT_TRANSLATE_NOOP("Control", "Left Windows key"),
        QT_TRANSLATE_NOOP("Control", "Right Ctrl"), QT_TRANSLATE_NOOP("Control", "Right Shift"),
        QT_TRANSLATE_NOOP("Control", "Right Alt"),  QT_TRANSLATE_NOOP("Control", "Right Windows key"),
    };
    return input::isModifier(modifier) ? words(names.at(static_cast<std::size_t>(modifier - input::usageLeftCtrl)))
                                       : QString();
}

} // namespace

MachineControl::MachineControl(ControlView& view, KeySource& keys, QObject* parent)
    : MachineControl(view, keys, nullptr, Pace{}, parent)
{}

MachineControl::MachineControl(ControlView& view, KeySource& keys, Pace pace, QObject* parent)
    : MachineControl(view, keys, nullptr, pace, parent)
{}

MachineControl::MachineControl(ControlView& view, KeySource& keys, KeysKept& kept, QObject* parent)
    : MachineControl(view, keys, &kept, Pace{}, parent)
{}

MachineControl::MachineControl(ControlView& view, KeySource& keys, KeysKept& kept, Pace pace, QObject* parent)
    : MachineControl(view, keys, &kept, pace, parent)
{}

MachineControl::MachineControl(ControlView& view, KeySource& keys, KeysKept* shared, Pace pace, QObject* parent)
    : QObject(parent), m_view(view), m_keys(keys), m_pace(pace),
      m_own(shared == nullptr ? std::make_unique<KeysKept>(pace.lingerMs) : nullptr),
      m_kept(shared != nullptr ? *shared : *m_own)
{
    m_clock.start();
    m_textDeadline.setSingleShot(true);
    m_textDeadline.setInterval(m_pace.textReleaseWithinMs);
    connect(&m_textDeadline, &QTimer::timeout, this, [this] { cancelText(false); });
    connect(&m_view, &ControlView::takeAsked, this, &MachineControl::take);
    connect(&m_view, &ControlView::takeoverAsked, this, &MachineControl::askTakeover);
    connect(&m_view, &ControlView::takeoverAnswered, this, &MachineControl::answerTakeover);
    connect(&m_view, &ControlView::giveBackAsked, this, &MachineControl::giveBack);
    connect(&m_view, &ControlView::ctrlAltDelAsked, this, &MachineControl::ctrlAltDel);
    connect(&m_view, &ControlView::localInputAsked, this, &MachineControl::setLocalInput);
    connect(&m_view, &ControlView::keysTapped, this, &MachineControl::tapKeys);
    connect(&m_view, &ControlView::wentOnSaid, this, &MachineControl::wentOn);
    connect(&m_view, &ControlView::pointerMoved, this, &MachineControl::pointerAt);
    connect(&m_view, &ControlView::buttonChanged, this, &MachineControl::button);
    connect(&m_view, &ControlView::wheelTurned, this, &MachineControl::wheel);
    connect(&m_view, &ControlView::relativeAsked, this, &MachineControl::setRelative);
    connect(&m_view, &ControlView::pointerShifted, this, &MachineControl::pointerBy);
    connect(&m_view, &ControlView::captureBegan, this, [this] {
        if (m_on && m_relative && !m_localInput) {
            m_captured = true;
            tell();
        }
    });
    connect(&m_view, &ControlView::captureEnded, this, [this] {
        if (m_on && m_relative && !m_localInput) {
            stop(words("Relative mouse was released. Keyboard and mouse were given back."));
        }
    });
    connect(&m_keys, &KeySource::keyChanged, this, &MachineControl::keyCame);
    connect(&m_keys, &KeySource::fellBehind, this, [this] { heardNoMore(notInTime()); });
    connect(&m_keys, &KeySource::lostHearing, this, [this](KeySource::Lost why) {
        // (Where the reason is one that is over with the next taking, that is said with it.)
        heardNoMore(sentenceFor(why), why == KeySource::Lost::BeganToTell ? Remedy::AskAgain : Remedy::None);
    });
    connect(&m_keys, &KeySource::nothingIsDown, this, &MachineControl::nothingIsDown);
    // What another program types reaches no machine: said from the first such key on, for as
    // long as they are held.
    connect(&m_keys, &KeySource::typedByAProgram, this, [this] {
        if (m_on && !m_typed) {
            m_typed = true;
            tell();
        }
    });
    // What is held is one thing for all the windows: a key that another window's keys heard go
    // up is not waited for here any longer, and holds nothing back.
    connect(&m_kept, &KeysKept::changed, this, [this] {
        listenNoLongerThanNeeded();
        tell();
    });
    m_inputLooks.setInterval(m_pace.inputLookEveryMs);
    connect(&m_inputLooks, &QTimer::timeout, this, &MachineControl::timeToLookAtTheInput);
    m_againWait.setSingleShot(true);
    m_againWait.setTimerType(Qt::PreciseTimer);
    m_againWait.setInterval(m_pace.inputWordOldAfterMs);
    connect(&m_againWait, &QTimer::timeout, this, &MachineControl::theWaitToTakeAgainTimedOut);
    m_alive.setInterval(m_pace.aliveEveryMs);
    connect(&m_alive, &QTimer::timeout, this, [this] {
        // (Where its thread no longer looks, it says so in here, and they are given back.)
        m_keys.stillThere();
        // Nothing is swallowed any more, and why was not told here yet: asked for, before
        // anything is made of it. The key source may know (keys fell behind while this thread
        // was held up; Windows showed a screen of its own), and that word may still be on its
        // way: the reason that is known is the one that is said.
        if (m_on && !m_localInput && !m_keys.swallows()) {
            m_keys.tellNow();
        }
        // It had none: the leave-key gave the keyboard back where the keys are heard, and it
        // was not heard of here.
        if (m_on && !m_localInput && !m_keys.swallows()) {
            stop({});
            return;
        }
        // Whether the keyboard is watched may be known only once keys have come; and whether a
        // keyboard that goes would be noticed is another window's by the time that one has
        // taken keyboard and mouse.
        if (m_on && (m_watched != m_keys.isWatched() || m_goingIsTold != m_keys.isToldOfKeyboardsGoing())) {
            m_watched = m_keys.isWatched();
            m_goingIsTold = m_keys.isToldOfKeyboardsGoing();
            tell();
        }
        // What the mouse did and still waits behind a key: sent where it may go by now, and
        // not sent late.
        passTheMouse();
        // Nobody is at the keyboard or the mouse any more: a PC that was left does not keep its
        // keyboard on a machine. (Said in minutes, which is what the time is counted in.)
        if (m_on && m_clock.elapsed() - m_touchedAtMs >= m_pace.idleAfterMs) {
            stop(words("Keyboard and mouse were given back: no key was pressed and the mouse was not used for %1 "
                       "min. Every key on the machine was let go.")
                     .arg((m_pace.idleAfterMs + msInAMinute - 1) / msInAMinute));
        }
    });
    m_moves.setSingleShot(true);
    // (To the millisecond: a timer that may be early would say more than sixty places a second.)
    m_moves.setTimerType(Qt::PreciseTimer);
    m_moves.setInterval(m_pace.moveEveryMs);
    connect(&m_moves, &QTimer::timeout, this, &MachineControl::sayThePlace);
    m_answer.setSingleShot(true);
    m_answer.setTimerType(Qt::PreciseTimer);
    m_answer.setInterval(m_pace.answerWithinMs);
    connect(&m_answer, &QTimer::timeout, this, &MachineControl::answerTimeIsOver);
    m_owing.setSingleShot(true);
    // (To the millisecond: the button is busy for as long as is said, and not a part of it more.)
    m_owing.setTimerType(Qt::PreciseTimer);
    connect(&m_owing, &QTimer::timeout, this, [this] {
        // What has run out is owed no more; what has not is looked at again when it has.
        forgetWhatIsOverdue();
        waitForWhatIsOwed();
        tell();
    });
    m_owedIsSaid.setSingleShot(true);
    // (To the millisecond: one that may be early would find the time not over, and say nothing.)
    m_owedIsSaid.setTimerType(Qt::PreciseTimer);
    m_owedIsSaid.setInterval(m_pace.owedIsSaidAfterMs);
    connect(&m_owedIsSaid, &QTimer::timeout, this, [this] {
        // A word has been owed for longer than a machine that says its words takes: from here
        // the bar says why Control is not offered.
        m_owedForLong = !m_owed.isEmpty();
        tell();
    });
    tell();
}

MachineControl::~MachineControl()
{
    // Nothing is waited for: the key source is ended with this. What is still held stays in a
    // memory that the windows have together: a finger may be on it, and the next window that
    // takes keyboard and mouse is to know.
    m_ending = true;
    try {
        cancelText(false);
    } catch (...) {
        // A completion observer must not interrupt teardown or prevent input release.
        qWarning("A text completion observer failed during control teardown.");
    }
    if (m_keepsOnEnd) {
        // (Ended from inside the giving back of keyboard and mouse that were held, by a refusal that came at once: what
        // the key source kept from Windows is not in the memory yet, and stop() below finds nothing held. The fifth
        // re-check of the outside review of 0.2.1, v4.1.)
        m_keepsOnEnd = false;
        keepWhatWasKept();
    }
    disconnect(&m_kept, nullptr, this, nullptr);
    stop({});
}

QString MachineControl::sentenceFor(KeySource::Lost why)
{
    switch (why) {
    case KeySource::Lost::AnotherDesktop:
        return words("Windows showed a screen of its own (the lock screen, Ctrl+Alt+Del, or a question about "
                     "administrator rights). Keyboard and mouse were given back, and every key on the machine was "
                     "let go.");
    case KeySource::Lost::KeysOfWindows:
        return words("Windows itself acts on the keys that were pressed, whoever they were meant for: the Windows "
                     "key with L locks this PC, and Ctrl+Alt+Del brings Windows' own screen. Keyboard and mouse "
                     "were given back, and every key on the machine was let go.");
    case KeySource::Lost::NotLooking:
        return words("qKVM stopped looking at the keys of this PC. Keyboard and mouse were given back, and "
                     "every key on the machine was let go.");
    // A keyboard went. Said as what Windows said, with what it counts as a keyboard, and with
    // why that ends the control: which keyboard it was, and whether a key was held on it, is
    // not known here, and is not claimed.
    case KeySource::Lost::AKeyboardWent:
        return words("Windows reported that a keyboard was taken away from this PC: unplugged, or switched to "
                     "another computer (it counts some mice, headsets and docks as keyboards). A key that was held "
                     "on it would have stayed down on the machine, so keyboard and mouse were given back, and every "
                     "key on the machine was let go.");
    // Windows' other account of the keyboard began to tell while they were held, and a key of
    // its first moment found no hearing. True of both that it may have been: a key that was
    // handed over before anything was noted, and one that was not handed over. (What can be
    // done about it is said with it: `Remedy::AskAgain`.)
    case KeySource::Lost::BeganToTell:
        return words("Windows began to report this PC's keyboard to qKVM only after keyboard and mouse were "
                     "taken (a keyboard may have been plugged in), and a key from that first moment could not be "
                     "checked. Keyboard and mouse were given back, and every key on the machine was let go.");
    // The two accounts of the keyboard differed. Said as what was seen, and no more: which of
    // the two told of a key that the other did not; what may be why; and what can be done.
    // (Of this one, what is known is that Windows' other account of the keyboard, which had told
    // of keys, did not tell of this key. Not, that Windows did not see it on the keyboard: that
    // account may be told to this program no more, which is not followed here. So both are
    // said, and neither as what happened.)
    case KeySource::Lost::NotToldOfKeys:
        return words("qKVM was handed a key that Windows did not report from the keyboard. Windows may no "
                     "longer be reporting the keyboard to qKVM, or a key remapper, a macro tool or a Windows "
                     "key helper (Sticky, Filter or Mouse Keys) made or changed the key. Keyboard and mouse were "
                     "given back, and every key on the machine was let go. If it happens again, close such a "
                     "program or switch the helper off.");
    case KeySource::Lost::ToldDifferently:
        return words("Windows saw one key on the keyboard, and qKVM was handed another. A remapped key, a "
                     "program that changes keys or a Windows key helper (Sticky, Filter or Mouse Keys) may be why. "
                     "Keyboard and mouse were given back, and every key on the machine was let go. If it happens "
                     "again, close that program or switch the helper off.");
    case KeySource::Lost::NotHandedKeys:
        break;
    }
    // (Also what it looks like when Windows has taken the listening away: not told apart here.)
    return words("Windows saw a key on the keyboard that qKVM was not handed. Windows may have stopped "
                 "handing it keys, or a key remapper, a launcher or a Windows key helper (Sticky, Filter or Mouse "
                 "Keys) held the key back. Keyboard and mouse were given back, and every key on the machine was let "
                 "go. If it happens again, close that program or switch the helper off.");
}

bool MachineControl::isPossible() const
{
    return m_allowed && m_live != nullptr && m_live->isOpen();
}

void MachineControl::have(core::Live* live, const QString& machine, const QString& mark)
{
    const bool changed = live != m_live || machine != m_machine;
    m_mark = mark;
    if (changed) {
        m_liveMark = mark;
    }
    if (changed) {
        ++m_targetTurn;
        cancelTakeover();
    }
    if (live != m_live) {
        if (!callOffText()) {
            return;
        }
        // What is held through the one before is let go there, while it stands. (What looks at that may end this
        // control: nothing of it is touched after that. N3, as R6.)
        const QPointer<MachineControl> guard(this);
        stop({});
        if (guard == nullptr) {
            return;
        }
        if (m_live != nullptr) {
            disconnect(m_live.data(), nullptr, this, nullptr);
        }
        m_live = live;
        m_picture = {};
        // (A yes of the one before is no answer of this one's, and nothing that was asked of
        // the one before is owed here.)
        m_gaveUp = GaveUp::No;
        m_owed.clear();
        waitForWhatIsOwed();
        m_answer.stop();
        if (live != nullptr) {
            connect(live, &core::Live::controlOwnerChanged, this, [this] {
                if (m_takeover && (m_live == nullptr || *m_takeover != m_live->controlOwner()))
                    cancelTakeover();
                tell();
            });
            connect(live, &core::Live::controlChanged, this,
                    [this](bool on, const QString& code, const QString& message) {
                        // (What the first says may end this control, by a text, keys or a saved action called off
                        // inside it: not the second then. The sixth re-check of the outside review of 0.2.1, t4.1.)
                        const QPointer<MachineControl> guard(this);
                        answered(on, code, message);
                        if (guard != nullptr) {
                            textReleaseAnswered(on, code, message);
                        }
                    });
            connect(live, &core::Live::videoChanged, this, [this](const core::Live::Video& video) {
                m_picture = {video.width, video.height};
                tell();
            });
            connect(live, &core::Live::opened, this, &MachineControl::tell);
            connect(live, &core::Live::pointerModeChanged, this, &MachineControl::followPointerMode);
            // Something this program pressed may still be down on the machine: it could not
            // be let go from here, or the word for it may not have arrived. Whoever sits here
            // is the one who can do something about it, and is told.
            connect(live, &core::Live::leftDown, this, [this] {
                m_kept.setMayBeDown(m_machine, m_liveMark, true);
                tell();
            });
            // (For a live that was handed in by somebody who does not say so themselves. In the
            // program LivePicture hears of the end first and says it through lineEnded().)
            connect(live, &core::Live::closed, this,
                    [this](const QString&, const QString& message) { lineEnded(message); });
            connect(live, &QObject::destroyed, this, [this] { stop({}); });
        }
    }
    if (machine != m_machine) {
        if (!callOffText()) {
            return;
        }
        // (Why another machine's were not given is nothing to this one. What may be down on it is the program's to
        // know, whichever window heard of it, and stays known as another is had here: KeysKept.)
        m_machine = machine;
        m_relative = false;
        m_problem.clear();
        m_remedy = Remedy::None;
        m_shownInput = -1;
        m_inputTaken = -1;
        m_severalInputs = false;
        m_inputAsked.reset();
        // (Nor is the word of the one before this one's: the second re-check of the outside review of 0.2.1, r4.2. It
        // is old until a look of this one brings one.)
        m_inputWordDue = QDeadlineTimer();
    }
    if (changed)
        followPointerMode();
    tell();
}

void MachineControl::lineEnded(const QString& message)
{
    cancelTakeover();
    if (!callOffText()) {
        return;
    }
    // (Where it held them, it has said so itself, with this sentence, and that is kept. Where
    // they were only asked for, this is the answer. And where neither, it is nothing to say.)
    if (m_on || m_asking) {
        stop(message);
    }
}

void MachineControl::setAllowed(bool allowed)
{
    if (allowed == m_allowed) {
        return;
    }
    m_allowed = allowed;
    if (!allowed) {
        cancelTakeover();
        if (!callOffText()) {
            return;
        }
        // (What looks at the giving back may end this control: nothing of it is touched after that. N3, as R6.)
        const QPointer<MachineControl> guard(this);
        stop({});
        if (guard == nullptr) {
            return;
        }
    }
    tell();
}

void MachineControl::setShownInput(int port)
{
    // (Held on a word that is old by now, as the look's turn would find them before this word: R22, below.)
    const bool heldOnAnOldOne = m_on && heldOnAnOldWord();
    m_shownInput = port;
    watchInput();
    if (m_againOn && port >= 0) {
        // (The word keyboard and mouse waited for to be had again: takeAgain decides by it. Not one told while no look
        // has answered for longer than allowed, which may be what was known before: the answer of a look, which the
        // wall says after it (inputWordCame), decides then.)
        if (!inputWordIsOld() && !endTheWaitToTakeAgainIfOver()) {
            takeAgainOnTheWord();
        }
        return;
    }
    if (!m_on || port < 0 || port == m_inputTaken) {
        return;
    }
    if (m_inputTaken < 0 || askedHere(port)) {
        if (heldOnAnOldOne) {
            // (A word that comes after the time for one was over, ahead of the look that gives them back for that:
            // given back as that look does, and not taken for the input they are on. R22.)
            stop(inputNotKnown());
            return;
        }
        // (Not known as they were taken: the first word of it is the input they are on. Or the one asked for here,
        // which whoever sits here saw coming.)
        // (From one input they were taken on to another that was asked for here: where the keys go is another now,
        // which is said, so that what was asked about them is not put there. Not the first word of the input they are
        // on, which moves nothing. The seventh re-check of the outside review of 0.2.1, x4.2.)
        const bool moved = m_inputTaken >= 0;
        m_inputTaken = port;
        m_inputAsked.reset();
        if (moved) {
            ++m_inputMoves;
            tell();
        }
        return;
    }
    stop(anotherInputShown());
}

void MachineControl::setSeveralInputs(bool several)
{
    m_severalInputs = several;
    watchInput();
}

bool MachineControl::askedHere(int port) const
{
    return m_inputAsked == port && !m_inputAskedDue.hasExpired();
}

void MachineControl::useInputLook(std::function<void(const QString& machine)> look)
{
    m_lookAtInput = std::move(look);
    watchInput();
}

void MachineControl::timeToLookAtTheInput()
{
    // (The KVM's word may come inside the look and take them again, and what looks at that, or at their giving back
    // here, end this control: nothing of it is read after that. The review of the eighth re-check's fixes, t4.1.)
    const QPointer<MachineControl> guard(this);
    if (m_lookAtInput && m_on && looksAtInput()) {
        if (heldOnAnOldWord()) {
            // (A look that takes longer than this has the next wait behind it: given back, not held on what was
            // known before it. Taken by whoever sits here, they have that long from their own taking for the
            // first word; taken again, none: the review of the 0.2.1 re-check's fixes, M1 of its third round.)
            stop(inputNotKnown());
        } else {
            m_lookAtInput(m_machine);
        }
    } else if (m_lookAtInput && m_againOn.has_value()) {
        // (Keyboard and mouse wait to be had again once it says which input it shows: asked as while held.)
        m_lookAtInput(m_machine);
    }
    if (guard != nullptr) {
        watchInput();
    }
}

bool MachineControl::looksAtInput() const
{
    // Of a KVM that says which input it shows, or said so as they were taken: a report that does not say (-1) for a
    // while does not end the looking, so that the one that says again is heard within a second, not at the wall's own
    // pace (the outside review of 0.2.1, 4.6). And of one that has several inputs and says none now: taken on an input
    // not known, they are held only until the time for a first word is over (heldOnAnOldWord; the outside review of
    // 0.3.0, z4.1).
    return m_shownInput >= 0 || m_inputTaken >= 0 || m_severalInputs;
}

void MachineControl::watchInput()
{
    // (Only while they are held, of a KVM of several inputs, or wait to be had again once it says which (takeAgain),
    // and never while nobody holds them: once a second, as a status poll of the page is, and of that KVM alone where
    // its place can look at one alone (this PC's own wall: the review of the 0.2.1 round, L2); a server's wall is asked
    // its one status.)
    const bool wanted = m_lookAtInput && ((m_on && looksAtInput()) || m_againOn.has_value()) && !m_machine.isEmpty();
    if (!wanted) {
        m_inputLooks.stop();
    } else if (!m_inputLooks.isActive()) {
        // (Their beginning is no word: inputWordIsOld.)
        m_inputLooks.start();
    }
}

void MachineControl::inputWordCame()
{
    m_inputWordDue.setRemainingTime(m_pace.inputWordOldAfterMs);
    // (A look answered that names the input: it decides what waits to be had again, also where its telling came first
    // and was too old to (setShownInput).)
    if (m_againOn && m_shownInput >= 0 && !endTheWaitToTakeAgainIfOver()) {
        takeAgainOnTheWord();
    }
}

bool MachineControl::inputWordIsOld() const
{
    return m_lookAtInput && m_inputWordDue.hasExpired();
}

bool MachineControl::heldOnAnOldWord() const
{
    return m_lookAtInput && looksAtInput() && inputWordIsOld() && m_ownTakingDue.hasExpired();
}

bool MachineControl::endTheWaitToTakeAgainIfOver()
{
    if (!m_againOn.has_value() || !m_againDue.hasExpired()) {
        return false;
    }
    endTheWaitToTakeAgain();
    return true;
}

void MachineControl::theWaitToTakeAgainTimedOut()
{
    if (!m_againOn.has_value() || endTheWaitToTakeAgainIfOver()) {
        return;
    }
    // (Came before the time was over, as a timer may, by a little: the rest of it is waited. The seventh re-check of
    // the outside review of 0.2.1, x4.9.)
    m_againWait.start(static_cast<int>(std::clamp<qint64>(m_againDue.remainingTime(), 1, m_pace.inputWordOldAfterMs)));
}

void MachineControl::endTheWaitToTakeAgain()
{
    const Again how = m_againHow;
    forgetTakingAgain();
    notAgain(how, inputNotKnown());
}

void MachineControl::takeAgainOnTheWord()
{
    if (m_againHow == Again::Begin) {
        cancelText(true);
    } else {
        takeAgain(*m_againOn, Again::Ask);
    }
}

quint64 MachineControl::expectInput(const QString& machine, int port)
{
    if (machine.isEmpty() || machine != m_machine) {
        return 0;
    }
    m_inputAsked = port;
    m_inputAskedNumber = ++m_askingsMade;
    m_inputAskedDue.setRemainingTime(m_pace.switchExpectedForMs);
    return m_inputAskedNumber;
}

void MachineControl::switchAnswered(const QString& machine, int port, quint64 asking, bool accepted)
{
    // (Only the asking that is expected: the answer of an earlier one, which came after another sign-in's asking of the
    // same input was made, is nothing to that one. The second re-check of the outside review of 0.2.1, r4.7.)
    if (machine.isEmpty() || machine != m_machine || m_inputAsked != port || asking == 0 ||
        asking != m_inputAskedNumber) {
        return;
    }
    // Taken: its word may come up to half a minute after the answer. Refused, or not answered as done: no switch of
    // this window's is on its way, and the next word of that input is one made elsewhere (the outside re-check of
    // 0.2.1, n4.1: it stayed expected for half a minute, and a switch to it made elsewhere in that time kept them).
    if (accepted) {
        m_inputAskedDue.setRemainingTime(m_pace.switchExpectedForMs);
    } else {
        m_inputAsked.reset();
    }
}

void MachineControl::setInFront(bool inFront)
{
    if (inFront == m_inFront) {
        return;
    }
    m_inFront = inFront;
    if (!inFront) {
        cancelTakeover();
        if (!callOffText()) {
            return;
        }
        // Whoever asked for them is somewhere else by now: said as what it was, and a yes that
        // still comes is given back. (Where they were held, giving back says it all.) (Where the giving back ends this
        // control, as in answerTimeIsOver, nothing of it is written after that. R6.)
        const QPointer<MachineControl> guard(this);
        if (m_asking) {
            stop(words("This window was no longer in front before the machine answered, so keyboard and mouse "
                       "were not taken."),
                 Remedy::AskAgain);
            if (guard == nullptr) {
                return;
            }
            m_gaveUp = GaveUp::Otherwise;
        } else {
            stop({});
            if (guard == nullptr) {
                return;
            }
        }
    }
    tell();
}

void MachineControl::take()
{
    // (Asked for by whoever sits here: nothing waits any more to be asked for again.)
    dropWhatWaitsToBeHadAgain();
    cancelTakeover();
    requestControl({});
}

void MachineControl::dropWhatWaitsToBeHadAgain()
{
    // (What Type text's pause holds at the machine waits as it does, and nothing is asked while it does.) A taking
    // again that waits for the KVM's word, or for the turn of the loop it was posted for, is no longer made, and what
    // is taken instead is taken on the input the KVM shows, with the switch asked for from this window that was kept
    // for the other gone: it is not to follow that switch when somebody else makes it (the fourth re-check of the
    // outside review of 0.2.1, u4.1, and the fifth). Not one that was asked for since the taking again was decided (by
    // what a refusal began): that one is its own (the sixth re-check of the outside review of 0.2.1, w4.6). That holds
    // for one that waits for the KVM's word, after the callback has run, as it was kept for the wait (takeAgain), and
    // for one that is still in the making, inside the refusal whose observer takes them: its grant and a report of the
    // input may both come inside that call, and the report would find the old expectation and adopt the other input
    // (the seventh, w4.6 and u4.1).
    const bool waitsForTheWord = m_againOn.has_value() && m_againHow == Again::Ask;
    const bool posted = m_retakeTurn != 0 && m_retakeTurn == m_textTurn;
    if (waitsForTheWord) {
        forgetTakingAgain();
    }
    if (posted) {
        m_retakeTurn = 0;
    }
    if ((waitsForTheWord || posted || m_retakeDeciding) && m_inputAskedNumber == m_retakeKeptNumber) {
        m_inputAsked.reset();
    }
}

void MachineControl::dropUnderWayLook(const void* owner)
{
    if (m_underWayOwner != owner) {
        return;
    }
    m_underWayLook = {};
    m_underWayOwner = nullptr;
    ++m_underWayLooksGivenUp;
    // (What is to be had again by itself is held to what is under way where it is asked for and where the yes comes;
    // with no lookup it would not be, and goes: the sixth re-check of the outside review of 0.2.1, w4.4. One after the
    // text that goes now as well, whose end would take them again.)
    dropWhatWaitsToBeHadAgain();
    if (m_textRunning && m_textResume) {
        m_textResume = false;
        // (The switch kept as the text gave them back, and not one asked for while it runs: as in wentOn, R21.)
        if (m_inputAskedNumber == m_retakeKeptNumber) {
            m_inputAsked.reset();
        }
    }
    if (m_retaking && m_asking) {
        // (One that is asked for already, and whose yes is still to come, would be taken with nothing to hold it to
        // what is under way as it comes: called off. The seventh re-check of the outside review of 0.2.1, w4.4.)
        stop(words("Keyboard and mouse were not taken again, as what is under way on this machine is no longer looked "
                   "at. Take them when you want them."));
    }
}

void MachineControl::cancelTakeover()
{
    if (m_takeover) {
        m_takeover.reset();
        tell();
    }
}

void MachineControl::setTakeoverAllowed(bool allowed)
{
    if (m_takeoverAllowed == allowed)
        return;
    m_takeoverAllowed = allowed;
    cancelTakeover();
    if (!allowed && m_asking && m_takingOver) {
        // (What looks at the giving back may end this control: nothing of it is touched after that. N3, as R6.)
        const QPointer<MachineControl> guard(this);
        stop(words("Your account may no longer take over control."));
        if (guard == nullptr) {
            return;
        }
    }
    tell();
}

bool MachineControl::mayTakeOver() const
{
    if (!m_takeoverAllowed || !isPossible() || !m_inFront || m_on || m_asking || !m_owed.isEmpty() || m_textHeld ||
        m_textRunning)
        return false;
    const auto owner = m_live->controlOwner();
    return !owner.anotherWindow && !owner.name.isEmpty() && !owner.reference.isEmpty();
}

void MachineControl::askTakeover()
{
    if (!mayTakeOver() || m_takeover)
        return;
    m_takeover = m_live->controlOwner();
    tell();
}

void MachineControl::answerTakeover(bool yes)
{
    const auto expected = std::exchange(m_takeover, std::nullopt);
    const auto live = m_live;
    const auto target = m_targetTurn;
    const bool valid = yes && expected && mayTakeOver() && *expected == m_live->controlOwner();
    // (What looks at it may end this control as well: nothing of it is read after that. The seventh re-check of the
    // outside review of 0.2.1, t4.1, in the same way as in begin.)
    const QPointer<MachineControl> guard(this);
    tell();
    if (guard == nullptr) {
        return;
    }
    // Closing the confirmation emits view signals. A slot may switch sources, replace the
    // holder or refresh the account before it returns. Consent belongs to the original target.
    if (valid && live == m_live && target == m_targetTurn && mayTakeOver() && *expected == m_live->controlOwner()) {
        // (As where whoever sits here takes them by the button: nothing waits any more to be had again, and no switch
        // asked for from this window is kept for it. The sixth re-check of the outside review of 0.2.1, u4.1.)
        dropWhatWaitsToBeHadAgain();
        requestControl(expected->reference);
    }
}

void MachineControl::requestControl(const QString& takeover)
{
    // Not while the machine owes a word: the answer to an asking made now could not be told
    // from it. (So an asking finds nothing owed, and the first word that comes is its answer.)
    forgetWhatIsOverdue();
    if (!isPossible() || !m_inFront || m_on || m_asking || !m_owed.isEmpty() || m_textHeld || m_textRunning) {
        return;
    }
    if (!takeover.isEmpty() && (!mayTakeOver() || takeover != m_live->controlOwner().reference))
        return;
    const auto live = m_live;
    const auto target = m_targetTurn;
    const auto owner = m_live->controlOwner();
    m_problem.clear();
    m_remedy = Remedy::None;
    m_gaveUp = GaveUp::No;
    m_asking = true;
    // (Not sent yet: what looks at the asking as it is told may end it, and then it was never made. The eighth re-check
    // of the outside review of 0.2.1, y4.2: a retake called off in that telling let go of the line and waited for the
    // answer to an asking that never went out.)
    m_askUnsent = true;
    m_takingOver = !takeover.isEmpty();
    // (The time it is over first, and the timer after it, as for the wait for the KVM's word: answered, z4.5.)
    m_answerDue.setRemainingTime(m_pace.answerWithinMs);
    m_answer.start();
    // (What looks at this may end this control: nothing of it is read after that. The seventh re-check of the outside
    // review of 0.2.1, t4.1.)
    const QPointer<MachineControl> guard(this);
    tell();
    if (guard == nullptr) {
        return;
    }
    // (A taking again whose telling outlived the KVM's word of its input, where its yes would be given back at once for
    // that (begin): not sent, and said. The outside review of 0.3.0, part B, z4.4.)
    const auto onAnOldWord = [&] {
        return m_retaking && inputWordIsOld() && (m_resumeOn.value_or(-1) >= 0 || m_shownInput >= 0 || m_severalInputs);
    };
    // (This asking, and not one made inside that telling once this one ended, which is sent or ended by its own call.
    // Nor while a word is owed by then, as at its start: a yes heard in that telling was given back, z4.6. Nor once its
    // time to be answered ran out in that telling: its timer did nothing to it unsent, Z5.)
    const auto stillValid = [&] {
        return m_asking && m_askUnsent && isPossible() && m_inFront && live == m_live && target == m_targetTurn &&
               (takeover.isEmpty() || (m_takeoverAllowed && owner == m_live->controlOwner())) && !onAnOldWord() &&
               m_owed.isEmpty() && !m_answerDue.hasExpired();
    };
    if (stillValid()) {
        m_live->chooseRelativeMouse(m_relative);
        if (stillValid()) {
            m_askUnsent = false;
            if (takeover.isEmpty())
                m_live->askControl(true);
            else
                m_live->takeOver(takeover);
            return;
        }
    }
    if (std::exchange(m_askUnsent, false) && m_asking) {
        m_asking = false;
        m_answer.stop();
        // (Said where that word is why: not where another line or machine is shown since, whose word is not it, Z1.)
        if (live == m_live && target == m_targetTurn && onAnOldWord()) {
            m_problem = inputNotKnown();
        }
        tell();
    }
}

void MachineControl::giveBack()
{
    cancelTakeover();
    if (!callOffText()) {
        return;
    }
    stop({});
}

void MachineControl::pauseForText(const QString& machine, const void* owner)
{
    if (machine == m_machine && m_on && !m_textRunning) {
        m_textOwner = owner;
        // (The input they are held on, for a resume: the outside re-check of 0.2.1, n4.2.)
        m_inputAtPause = m_inputTaken;
        // (What looks at the letting go may end this control: nothing of it is touched after that. N3, as R6.)
        const QPointer<MachineControl> guard(this);
        stop({}, Remedy::None, Answer::Owed, true);
        if (guard == nullptr) {
            return;
        }
        m_textHeld = m_live != nullptr && m_live->hasControl();
        tell();
    }
}

bool MachineControl::callOffText(bool resume)
{
    const QPointer<MachineControl> guard(this);
    cancelText(resume);
    return guard != nullptr;
}

void MachineControl::cancelTextOf(const void* owner, bool resume)
{
    // (Also what was to be had again after that text, which is called off with it, as it was.)
    if (owner != nullptr && owner == m_textOwner && (m_textRunning || m_textHeld || retakeWaits())) {
        cancelText(resume);
    }
}

void MachineControl::cancelText(bool resume, bool retakeFollows)
{
    // (What was to be had again here, and whether it is: read before it is dropped.)
    const bool retakeWas = retakeWaits();
    ++m_textTurn;
    m_textDeadline.stop();
    forgetTakingAgain();
    auto refused = std::move(m_textRefused);
    const bool waiting = m_textRunning && !m_textStarted;
    m_textStart = {};
    m_textRunning = false;
    m_textStarted = false;
    const bool held = std::exchange(m_textHeld, false);
    const int heldOn = std::exchange(m_inputAtPause, -1);
    // (What is done for keyboard and mouse that were held may end this control, by what a refusal says that comes
    // inside a call to the line: nothing of it is touched after that, and what waited for the text is still told that
    // it was called off. The seventh re-check of the outside review of 0.2.1, x4.4.)
    const QPointer<MachineControl> guard(this);
    if (held) {
        // Not taken up again on another input than the one they were held on as the text was begun: a switch made at
        // the KVM itself, or from elsewhere, while the text was written is told by a word that finds them not held, and
        // a resume would take them on whatever the KVM shows by then. Given back instead, and said, as any switch made
        // elsewhere; and not before the KVM says which it shows (the outside re-check of 0.2.1, n4.2; the review of its
        // fixes, L1: takeAgain).
        if (resume && isPossible() && m_inFront && m_live->hasControl()) {
            takeAgain(heldOn, Again::Begin);
        } else {
            giveBackWhatTheTextHeld();
        }
        if (guard == nullptr) {
            if (waiting && refused) {
                refused();
            }
            return;
        }
    } else if (retakeWas && !retakeFollows) {
        // (A text, keys or a saved action called off with nothing to be had again after it, or keyboard and mouse that
        // were to be had again a turn of the loop later, or when the KVM says its input, and are not: the switch asked
        // for from this window that was kept for that is this window's no more, as after any giving back. The fourth
        // re-check of the outside review of 0.2.1, u4.1.)
        m_inputAsked.reset();
    }
    tell();
    if (waiting && refused) {
        refused();
    }
}

void MachineControl::textAfterRelease(const QString& machine, TextStart start, std::function<void()> refused,
                                      const QString& mark, const void* owner)
{
    // (Nor while something pressed from here may still be down on that machine: what is sent now could land beside it,
    // a Delete as Ctrl+Delete. Until keyboard and mouse were taken anew there, and it could be let go of.)
    if (m_textRunning || (machine == m_machine && m_asking) || mayBeDownOn(machine, mark)) {
        refused();
        return;
    }
    const bool retakeWas = machine == m_machine && retakeWaits();
    if (machine == m_machine) {
        // (Something else is done on it: what waited to be asked for again is not asked for; what Type text's pause
        // holds at the machine is given back for this, below.)
        forgetTakingAgain();
    }
    if (machine != m_machine || (!m_on && !m_textHeld && m_owed.isEmpty())) {
        if (machine == m_machine) {
            // (A taking again that waits for a turn of the loop, posted as an earlier text, keys or saved action was
            // called off, is no longer this machine's to make: another begins here, and what it sends is not to meet
            // keyboard and mouse asked for beside it. The third re-check of the outside review of 0.2.1, t4.2. Nor is
            // the switch asked for from this window that was kept for it: nothing holds keyboard and mouse for it
            // now, and a later taking by whoever sits here, on the input the KVM shows, is not to follow it. The
            // fourth, u4.1.)
            ++m_textTurn;
            m_retakeTurn = 0;
            if (retakeWas) {
                m_inputAsked.reset();
            }
        }
        start([](bool) {});
        return;
    }
    m_textResume = m_on || m_textHeld;
    // (The switch asked for from this window that this giving back keeps for the taking again: only that one goes where
    // something goes on in the window while the text runs, and one asked for since stays. wentOn, R21.)
    m_retakeKeptNumber = m_inputAskedNumber;
    // (The input they are held on, to be had again on that one alone once this went: takeAgain. Type text's pause
    // noted it as it paused.)
    if (m_on) {
        m_inputAtPause = m_inputTaken;
    }
    m_textStart = std::move(start);
    m_textRefused = std::move(refused);
    m_textOwner = owner;
    m_textRunning = true;
    m_textStarted = false;
    ++m_textTurn;
    m_textDeadline.start();
    m_textDue.setRemainingTime(m_pace.textReleaseWithinMs);
    // Establish the pending state before releasing; a direct device can answer synchronously.
    const QPointer<MachineControl> guard(this);
    stop({});
    if (guard != nullptr) {
        tell();
    }
}

void MachineControl::textReleaseAnswered(bool on, const QString& code, const QString& message)
{
    // (What a text, keys or a saved action says as it is called off is what its caller makes of that, and may end this
    // control or begin another action: after cancelText nothing of this is touched but through the guard, and what a
    // taking again is to wait for is read before. The third re-check of the outside review of 0.2.1, t4.1.)
    const QPointer<MachineControl> guard(this);
    if (m_textHeld && !on) {
        cancelText(false);
        if (guard == nullptr) {
            return;
        }
    }
    if (!m_textRunning || m_textStarted) {
        return;
    }
    // Past its time, the word changes nothing, also where this thread hears it before the deadline's own turn (held
    // up across it): as when the deadline came first, nothing is sent, and nothing is asked for again (the outside
    // review of 0.2.1, 4.10).
    if (m_textDue.hasExpired()) {
        cancelText(false);
        return;
    }
    if (!on && code.isEmpty() && message.isEmpty() && m_owed.isEmpty() && isPossible() && !m_live->hasControl()) {
        // The plain word for the giving back, which a live says also where it could not let go of everything, and
        // said first that something may still be down (Live::leftDown): then nothing is sent, and that is why.
        if (mayBeDownOn(m_machine)) {
            cancelText(false);
        } else {
            startText();
        }
    } else if (!on && (!code.isEmpty() || !message.isEmpty())) {
        // A word of its own for the giving back: nothing is sent, and keyboard and mouse held for it are asked for
        // again on the line they were given back on (a line made anew for the view since calls the text off: have), as
        // the page asks for them again after what it did then (its takeBack; the outside review of 0.2.1). Not where
        // that word did not come in time (the deadline): it is still owed then, and the page's askControl asks nothing
        // while one is.
        const bool resume = m_textResume;
        const int heldOn = m_inputAtPause;
        const QPointer<core::Live> line = m_live;
        const auto target = m_targetTurn;
        // (Nothing was held by Type text's pause here: `resume` only keeps the switch asked for from this window for
        // the taking again below.)
        // (Calling it off makes the turn one more, and ends with the refusal its caller gave, which may begin another
        // action: the taking again waits for the turn that calling off made, not for what that refusal made of it.)
        const quint64 turn = m_textTurn + 1;
        // (The switch that was asked for from this window and is kept for the taking again: only that one goes where
        // the refusal began an action of its own that asked for another. The fifth re-check of the outside review of
        // 0.2.1, v4.4.)
        const std::optional<int> keptFor = m_inputAsked;
        const quint64 keptNumber = m_inputAskedNumber;
        // (Whoever sits here may take keyboard and mouse inside the refusal, and the grant and a report of the input
        // may come inside that call too: the switch kept for the taking again is dropped by that take. And what
        // looks at what is under way may be given up there, with nothing left to hold the taking again to it: it is
        // not made. The seventh re-check of the outside review of 0.2.1, u4.1 and w4.4.)
        const quint64 lookedAtBefore = m_underWayLooksGivenUp;
        const bool decidingBefore = std::exchange(m_retakeDeciding, resume);
        m_retakeKeptNumber = keptNumber;
        cancelText(resume, true);
        // (Something went on in the window inside it: wentOn, the outside review of 0.3.0, z4.3.)
        bool calledOff = false;
        if (guard != nullptr) {
            calledOff = resume && !m_retakeDeciding;
            m_retakeDeciding = decidingBefore;
        }
        // A turn later, on the same line and for the same machine, and only as whoever sits here may take them then:
        // never from inside the giving back this word answers, whose end would undo a yes that came at once (the
        // outside review of 0.2.1, 4.11). And only on the input they were held on (takeAgain). Not once this window
        // left the front, or a text, keys or a saved action called off or began meanwhile (the second re-check of the
        // outside review of 0.2.1, r4.5).
        if (guard != nullptr && resume) {
            if (calledOff || turn != m_textTurn || m_asking || m_on || m_underWayLooksGivenUp != lookedAtBefore) {
                // (Another action began inside that refusal, keyboard and mouse were taken inside it, or something went
                // on in the window: nothing is taken again, and the switch asked for from this window that was kept for
                // it goes. The fourth re-check of the outside review of 0.2.1, u4.1, and the sixth, where they were
                // taken: that take ran before this was posted, and had nothing to drop. Not the one that action asked
                // for itself: the fifth, v4.4.)
                if (m_inputAsked == keptFor && m_inputAskedNumber == keptNumber) {
                    m_inputAsked.reset();
                }
                return;
            }
            m_retakeKeptNumber = keptNumber;
            postTakingAgain(turn, line, target, heldOn);
        }
    }
}

void MachineControl::startText()
{
    m_textDeadline.stop();
    m_textStarted = true;
    auto start = std::move(m_textStart);
    m_textRefused = {};
    const quint64 turn = m_textTurn;
    const QPointer<core::Live> line = m_live;
    const auto target = m_targetTurn;
    // (Asked for again after it only on the input they were held on: takeAgain.)
    const int heldOn = std::exchange(m_inputAtPause, -1);
    start([guard = QPointer<MachineControl>(this), turn, line, target, heldOn](bool success) {
        if (guard == nullptr || turn != guard->m_textTurn || !guard->m_textRunning) {
            return;
        }
        const bool resume = success && guard->m_textResume;
        guard->m_textRunning = false;
        guard->m_textStarted = false;
        if (!resume && guard->m_textResume && guard->m_inputAskedNumber == guard->m_retakeKeptNumber) {
            // (Nothing had again: the switch asked for from this window that its giving back kept is this window's no
            // more. Before the telling: a take there is on the input the KVM shows, and a grant and a report of the
            // input that come inside it do not follow that switch (the outside review of 0.3.0, u4.1); and one asked
            // for there is its own, and stays (z4.7), as one asked for while the text ran (R21).)
            guard->m_inputAsked.reset();
        }
        // (What looks at it as it is told may take keyboard and mouse, and the grant and a report of the input may come
        // inside that call: the switch kept for the taking again is dropped by that take. And what looks at what is
        // under way may be given up there, with nothing left to hold the taking again to it: it is not made. Nor where
        // something went on in the window there (wentOn, z4.3). As inside a refusal of the giving back
        // (textReleaseAnswered); the eighth re-check of the outside review of 0.2.1, w4.4 and u4.1.)
        const std::optional<int> keptFor = guard->m_inputAsked;
        const quint64 keptNumber = guard->m_inputAskedNumber;
        const quint64 lookedAtBefore = guard->m_underWayLooksGivenUp;
        const bool decidingBefore = std::exchange(guard->m_retakeDeciding, resume);
        guard->m_retakeKeptNumber = keptNumber;
        guard->tell();
        if (guard == nullptr) {
            // (What looks at it ended this control: the seventh re-check of the outside review of 0.2.1, t4.1.)
            return;
        }
        const bool calledOff = resume && !guard->m_retakeDeciding;
        guard->m_retakeDeciding = decidingBefore;
        if (!resume) {
            return;
        }
        if (calledOff || turn != guard->m_textTurn || guard->m_asking || guard->m_on ||
            guard->m_underWayLooksGivenUp != lookedAtBefore) {
            // (Another action began inside that telling, keyboard and mouse were taken inside it, something went on in
            // the window, or the look at what is under way was given up: nothing is taken again, and the switch kept
            // for it goes, where it is still that one.)
            if (guard->m_inputAsked == keptFor && guard->m_inputAskedNumber == keptNumber) {
                guard->m_inputAsked.reset();
            }
            return;
        }
        if (guard->m_inputAskedNumber != keptNumber) {
            // A switch of the KVM's input was asked for from this window inside that telling: it is that one's, and is
            // neither cleared by the taking again nor made keyboard and mouse follow beside it, as where the taking
            // again is posted (postTakingAgain; R19).
            return;
        }
        if (!guard->m_stopping) {
            guard->takeAgain(heldOn, Again::Ask);
            return;
        }
        // The giving back that this text waited for is still being done (a live that answered it at once, inside the
        // call, and a text that was written at once): taken a turn later, on the same line and for the same machine,
        // never from inside it, whose end would undo a yes that came at once (the outside re-check of 0.2.1, 4.11).
        // (And not once this window left the front, or another text, keys or saved action began or was called off
        // meanwhile: the second re-check of the outside review of 0.2.1, r4.5. Held to the switch kept for it, as read
        // before the telling: one asked for there is its own, and the taking again is not made beside it, as after a
        // refusal (postTakingAgain; the outside review of 0.3.0, z4.7).)
        guard->m_retakeKeptNumber = keptNumber;
        guard->postTakingAgain(turn, line, target, heldOn);
    });
}

void MachineControl::postTakingAgain(quint64 turn, const QPointer<core::Live>& line, quint64 target, int heldOn)
{
    m_retakeTurn = turn;
    QTimer::singleShot(0, this, [this, line, target, heldOn, turn] {
        // (Not once whoever sits here took keyboard and mouse themselves meanwhile: take().)
        const bool waits = m_retakeTurn == turn;
        if (waits) {
            m_retakeTurn = 0;
        }
        if (!waits || line == nullptr || line != m_live || target != m_targetTurn || turn != m_textTurn || !m_inFront) {
            return;
        }
        if (m_inputAskedNumber != m_retakeKeptNumber) {
            // A switch of the KVM's input was asked for from this window since this was decided (by what a refusal
            // began): it is that one's, and is neither cleared by the busy look below nor made keyboard and mouse
            // follow beside it. The sixth re-check of the outside review of 0.2.1, v4.4.
            return;
        }
        takeAgain(heldOn, Again::Ask);
    });
}

void MachineControl::takeAgain(int heldOn, Again how)
{
    forgetTakingAgain();
    if (m_underWayLook && m_underWayLook(m_machine)) {
        // (Something was begun on the machine since what had them given back ended, in this window or another, or a run
        // of several machines reached it: what it sends is not to meet keyboard and mouse taken beside it, as it is not
        // for another action here. The fourth re-check of the outside review of 0.2.1, t4.2.)
        notAgain(how, words("Something else was begun on this machine before keyboard and mouse were taken again, so "
                            "they were not taken again. Take them when you want them."));
        return;
    }
    if ((heldOn >= 0 || m_shownInput >= 0 || m_severalInputs) && (m_shownInput < 0 || inputWordIsOld())) {
        // Which input it shows is not known (a read of its switch that failed), or not known now: no look has brought a
        // word of it for longer than allowed (a long text, the KVM's reads hanging, a server gone silent; and however
        // often they were taken again meanwhile: the review of the 0.2.1 re-check's fixes, M1 of its third round), and
        // what was known before is not what it shows now (L2 of its second round). Nothing is taken until it says one,
        // and what Type text's pause holds at the machine stays held as it was, nothing swallowed here. Looked at as
        // while they are held. (Also where no input was known before, on a KVM that has several: a yes there would be
        // given back at once, the word being old (begin). R20.)
        m_againOn = heldOn;
        m_againHow = how;
        // (The switch asked for from this window that is kept for this wait: a manual take that comes during it drops
        // that one alone, and keeps a newer one. The seventh re-check of the outside review of 0.2.1, w4.6.)
        m_retakeKeptNumber = m_inputAskedNumber;
        if (how == Again::Begin) {
            m_textHeld = true;
            m_inputAtPause = heldOn;
        }
        // (The time it is over first, and the timer after it: a timer that is overdue as the time is set would see time
        // left and wait it again. The eighth re-check of the outside review of 0.2.1, y4.1.)
        m_againDue.setRemainingTime(m_pace.inputWordOldAfterMs);
        m_againWait.start(m_pace.inputWordOldAfterMs);
        if (m_lookAtInput && !m_machine.isEmpty()) {
            // (Its word may come inside the call, take them again, and what looks at that end this control: nothing of
            // it is read after that. The eighth re-check of the outside review of 0.2.1, t4.1.)
            const QPointer<MachineControl> guard(this);
            m_lookAtInput(m_machine);
            if (guard == nullptr) {
                return;
            }
        }
        tell();
        return;
    }
    // (A switch asked for from this window, kept from the giving back for this (stop) or asked for since, with no end
    // of time while that went: a text may outlast half a minute. The review of the 0.2.1 re-check's fixes, L1 of its
    // third round.)
    if (heldOn >= 0 && m_shownInput != heldOn && m_inputAsked != m_shownInput) {
        notAgain(how, anotherInputShown());
        return;
    }
    // (Held, at once or once given, on the input they were held on: begin.)
    m_resumeOn = heldOn;
    if (how == Again::Begin) {
        begin();
        return;
    }
    const bool askedBefore = m_asking;
    // (Its yes is taken only if nothing is under way on the machine as it comes: begin. Set before it is asked for, as
    // a yes may come inside the call. The fifth re-check of the outside review of 0.2.1, t4.2, and the sixth.)
    m_retaking = !askedBefore && !m_on;
    // (A yes inside the call begins keyboard and mouse, and what looks at that may end this control, as in begin: the
    // seventh re-check of the outside review of 0.2.1, t4.1.)
    const QPointer<MachineControl> guard(this);
    take();
    if (guard == nullptr) {
        return;
    }
    if (!m_asking && !m_on) {
        // (Not asked for after all: the line was not there for it, or the machine still owes a word. It is over, and
        // the switch asked for from this window that was kept for it with it: the fourth re-check of the outside
        // review of 0.2.1, u4.1.)
        m_retaking = false;
        m_resumeOn.reset();
        m_inputAsked.reset();
    }
}

void MachineControl::notAgain(Again how, const QString& why)
{
    if (how == Again::Begin) {
        m_textHeld = false;
        m_inputAtPause = -1;
        if (!giveBackWhatTheTextHeld()) {
            // (The line closed inside the call that lets go, and what that said ended this control: the seventh
            // re-check of the outside review of 0.2.1, x4.4.)
            return;
        }
    }
    // (Given back for good: a switch asked for from this window, which the giving back for a text kept, is no longer
    // this window's.)
    m_inputAsked.reset();
    m_problem = why;
    m_remedy = Remedy::None;
    tell();
}

bool MachineControl::giveBackWhatTheTextHeld()
{
    if (m_live == nullptr) {
        return true;
    }
    if (!letGoAndGiveBack(false, 0, true)) {
        return false;
    }
    m_inputAsked.reset();
    return true;
}

void MachineControl::forgetTakingAgain()
{
    m_againOn.reset();
    m_againWait.stop();
}

bool MachineControl::retakeWaits() const
{
    return (m_textRunning && m_textResume) || m_againOn.has_value() ||
           (m_retakeTurn != 0 && m_retakeTurn == m_textTurn);
}

void MachineControl::wentOn(bool byAKey)
{
    // (Nor are keyboard and mouse that a text, keys or a saved action that goes is to have again after it, or that the
    // telling of its end, or of the refusal of its giving back, is deciding to have again: what is typed or opened here
    // meanwhile is not the machine's when they come. The switch asked for from this window that was kept for them goes,
    // where it is still that one: one asked for while the text runs (R21), or while it is being decided, is its own.
    // The outside review of 0.3.0, z4.3.)
    const bool aTextHoldsARetake = (m_textRunning && m_textResume) || m_retakeDeciding;
    if (m_textRunning && m_textResume) {
        m_textResume = false;
        if (m_inputAskedNumber == m_retakeKeptNumber) {
            m_inputAsked.reset();
        }
    } else if (std::exchange(m_retakeDeciding, false) && m_inputAskedNumber == m_retakeKeptNumber) {
        m_inputAsked.reset();
    }
    if (m_asking) {
        // Said as what happened: the machine was not late, somebody typed, or opened something. (Where the giving back
        // ends this control, as in answerTimeIsOver, nothing of it is written after that. R6.)
        const QPointer<MachineControl> guard(this);
        stop(byAKey ? words("A key was pressed before the machine answered, so keyboard and mouse were not taken.")
                    : words("Something else was opened in this window before the machine answered, so keyboard "
                            "and mouse were not taken."),
             Remedy::AskAgain);
        if (guard != nullptr) {
            m_gaveUp = GaveUp::Otherwise;
        }
    } else if (m_againOn.has_value()) {
        // Keyboard and mouse that wait for the KVM's word to be had again are no different: what is typed or opened
        // here meanwhile is not the machine's when they come, so they do not come. Said as what happened (the second
        // re-check of the outside review of 0.2.1, r4.4).
        const Again how = m_againHow;
        forgetTakingAgain();
        notAgain(how, notTakenAgainBecauseOfWhatWentOn(byAKey));
    } else if (m_retakeTurn != 0 && m_retakeTurn == m_textTurn) {
        // ...nor those that wait for the turn of the loop they were posted for (what a refusal made of them): what is
        // typed here before it comes is not the machine's when they do. The switch asked for from this window that
        // was kept for them goes, and one asked for since stays (as take does). The seventh re-check of the outside
        // review of 0.2.1, x4.3.
        m_retakeTurn = 0;
        if (m_inputAskedNumber == m_retakeKeptNumber) {
            m_inputAsked.reset();
        }
        m_problem = notTakenAgainBecauseOfWhatWentOn(byAKey);
        m_remedy = Remedy::None;
        tell();
    } else if (aTextHoldsARetake) {
        m_problem = notTakenAgainBecauseOfWhatWentOn(byAKey);
        m_remedy = Remedy::None;
        tell();
    }
}

QString MachineControl::notTakenAgainBecauseOfWhatWentOn(bool byAKey)
{
    return byAKey ? words("A key was pressed before keyboard and mouse were taken again, so they were not taken "
                          "again. Take them when you want them.")
                  : words("Something else was opened in this window before keyboard and mouse were taken again, so "
                          "they were not taken again. Take them when you want them.");
}

void MachineControl::oweForAGivingBack(bool ofAnAsking, int restOfTheAskingMs)
{
    // (The machine answers in the order it was asked: its word for the giving back comes no
    // sooner than its answer to the asking that the giving back ended, which has the rest of
    // its time.)
    const qint64 until = m_clock.elapsed() + (ofAnAsking ? restOfTheAskingMs : 0) + m_pace.owedForMs;
    if (ofAnAsking) {
        m_owed.add({true, until});
    }
    m_owed.add({false, until});
    waitForWhatIsOwed();
}

bool MachineControl::letGoAndGiveBack(bool ofAnAsking, int restOfTheAskingMs, bool tellTheLine)
{
    const QPointer<MachineControl> guard(this);
    const QPointer<core::Live> line = m_live;
    if (line == nullptr) {
        return true;
    }
    line->releaseAll();
    if (guard == nullptr) {
        // (Its line closed inside the call, and a refusal that came with it ended this control: the sixth re-check of
        // the outside review of 0.2.1, t4.1.)
        return false;
    }
    if (!tellTheLine) {
        return true;
    }
    // (Its line closed inside that call as well, and whoever shows it said there is none, or showed another: the word
    // for this giving back is the old line's, which nothing here listens to any more, and is owed here by nobody. The
    // line that went is still told where it stands: it is the one that was given keyboard and mouse. The seventh
    // re-check of the outside review of 0.2.1, x4.4.) Owed before the line is told, which may answer inside the call
    // (x4.8).
    if (line == m_live) {
        oweForAGivingBack(ofAnAsking, restOfTheAskingMs);
    }
    if (line != nullptr) {
        line->askControl(false);
    }
    return guard != nullptr;
}

std::size_t MachineControl::OwedWords::firstAnswer() const noexcept
{
    for (std::size_t at = 0; at < m_count; ++at) {
        if (m_words[at].anAnswer) {
            return at;
        }
    }
    return most;
}

qint64 MachineControl::OwedWords::firstOverMs() const noexcept
{
    qint64 first = m_count > 0 ? m_words[0].untilMs : 0;
    for (std::size_t at = 1; at < m_count; ++at) {
        first = std::min(first, m_words[at].untilMs);
    }
    return first;
}

void MachineControl::OwedWords::add(const Owed& word) noexcept
{
    if (m_count == most) {
        dropFirst(1);
    }
    m_words[m_count] = word;
    ++m_count;
}

void MachineControl::OwedWords::dropFirst(std::size_t count) noexcept
{
    const std::size_t gone = std::min(count, m_count);
    for (std::size_t at = gone; at < m_count; ++at) {
        m_words[at - gone] = m_words[at];
    }
    m_count -= gone;
}

void MachineControl::OwedWords::dropOverdue(qint64 nowMs) noexcept
{
    std::size_t kept = 0;
    for (std::size_t at = 0; at < m_count; ++at) {
        if (m_words[at].untilMs > nowMs) {
            m_words[kept] = m_words[at];
            ++kept;
        }
    }
    m_count = kept;
}

void MachineControl::OwedWords::noLongerThan(qint64 untilMs) noexcept
{
    for (std::size_t at = 0; at < m_count; ++at) {
        m_words[at].untilMs = std::min(m_words[at].untilMs, untilMs);
    }
}

void MachineControl::forgetWhatIsOverdue()
{
    m_owed.dropOverdue(m_clock.elapsed());
    lookWhetherAWordIsOwed();
}

void MachineControl::lookWhetherAWordIsOwed()
{
    // (Nothing is begun as this one ends.)
    if (m_owed.isEmpty() || m_ending) {
        m_owedIsSaid.stop();
        m_owedForLong = false;
        return;
    }
    // From when one is owed, and not anew with each that is owed beside it: the button has
    // been busy since then.
    if (!m_owedForLong && !m_owedIsSaid.isActive()) {
        m_owedIsSaid.start();
    }
}

bool MachineControl::takeTheAnswerThatIsOwed()
{
    const std::size_t answer = m_owed.firstAnswer();
    if (answer == OwedWords::most) {
        return false;
    }
    // (And whatever is owed before it: the machine answers in the order it was asked.)
    m_owed.dropFirst(answer + 1);
    return true;
}

void MachineControl::theMachineSpoke()
{
    // What it still owes was asked before now, and it has come as far as what it just said: none
    // of that is owed for longer than a word is, from here.
    m_owed.noLongerThan(m_clock.elapsed() + m_pace.owedForMs);
    waitForWhatIsOwed();
    tell();
}

void MachineControl::waitForWhatIsOwed()
{
    lookWhetherAWordIsOwed();
    // (Nothing is begun as this one ends.)
    if (m_owed.isEmpty() || m_ending) {
        m_owing.stop();
        return;
    }
    const qint64 left = m_owed.firstOverMs() - m_clock.elapsed();
    m_owing.start(static_cast<int>(std::clamp<qint64>(left, 1, std::numeric_limits<int>::max())));
}

void MachineControl::answered(bool on, const QString& code, const QString& message)
{
    if (m_on) {
        // Held: a no is theirs, and they are taken away. (Nothing is owed while they are held:
        // nothing was as they were asked for.)
        if (!on) {
            stop(message.isEmpty() ? words("Keyboard and mouse of this machine were taken away.") : message);
        }
        return;
    }
    // (An asking not sent yet, told inside its own telling (requestControl), has no answer: such a word is nobody's, as
    // below. The outside review of 0.3.0, part B, z4.6.)
    if (m_asking && !m_askUnsent && m_answerDue.hasExpired()) {
        // Heard after the time the machine was given was over, ahead of the timer's own turn (this thread was held up
        // across it): as where the timer came first, the asking is over, and this is a word that nobody waits for any
        // more (the outside review of 0.3.0, z4.5). Giving it up may end this control: nothing of it is touched then.
        const QPointer<MachineControl> guard(this);
        const QPointer<core::Live> line = m_live;
        answerTimeIsOver();
        if (guard == nullptr) {
            return;
        }
        if (line != m_live || m_asking) {
            // What looks at that giving up showed another line, or asked anew: this word is the old asking's, of the
            // line it was asked on, and is neither the new asking's answer nor given back on the line shown now. R23.
            return;
        }
    }
    if (m_asking && !m_askUnsent) {
        // Nothing was owed as they were asked for (`take`), and nothing is owed since: this is
        // the asking's own answer, whatever it is.
        if (on) {
            begin();
            return;
        }
        // A no: shown as what the machine said, where it said a sentence. (Its answer has come:
        // of this asking only the word for the giving back is owed from here.)
        stop(message.isEmpty() ? words("Keyboard and mouse of this machine were not given.") : message, Remedy::None,
             Answer::Came);
        return;
    }
    // Nobody waits: what the machine says is nobody's, and is held against what it owes.
    forgetWhatIsOverdue();
    if (!on && code == QLatin1String("given_up")) {
        // Its answer to an asking that was called off from here before it had answered: the
        // answer that is owed, and nothing to show. Its sentence says what was done here, and
        // why that was done was said then and stands: that the machine did not answer in time,
        // where it was that. (No yes comes for that asking any more; and its word for the
        // giving back that called it off comes behind this one, and stays owed.)
        static_cast<void>(takeTheAnswerThatIsOwed());
        m_gaveUp = GaveUp::No;
        theMachineSpoke();
        return;
    }
    if (!on && message.isEmpty()) {
        // A no without a sentence: the first of what is owed, whichever that is. (Where nothing
        // is owed, nothing.)
        m_owed.dropFirst(1);
        theMachineSpoke();
        return;
    }
    // A yes, or a no with its sentence: the answer to an asking, and never the machine's word
    // for a giving back. The first answer that is owed, with whatever is owed before it; where
    // none is owed, it comes after everything that was asked, and nothing of that is owed.
    if (!takeTheAnswerThatIsOwed()) {
        m_owed.clear();
    }
    if (on) {
        // Given, and nobody waits for them: given back at once. What is typed by now is typed
        // into something else. (And the machine's word for that is owed.) A line that answers at once, inside the
        // call, may end this control by what a text, keys or a saved action says as it is called off: nothing of it
        // is touched after that (the sixth re-check of the outside review of 0.2.1, t4.1). Nor does it close its line
        // under the call, which whoever shows it then gives up, to be met again afterwards (x4.4), and what it says
        // inside the call is owed before it is told (x4.8): letGoAndGiveBack.
        if (!letGoAndGiveBack(false, 0, true)) {
            return;
        }
        // (Why they were no longer waited for was said then. Where it was the time, the machine
        // has answered late, and that is what is said now.)
        if (m_gaveUp == GaveUp::TimeOver) {
            m_problem = words("Keyboard and mouse were not taken: the machine answered late.");
            m_remedy = Remedy::None;
        }
    } else if (m_gaveUp == GaveUp::TimeOver) {
        // Nobody waits any more, because the machine was late with this: it did answer, and
        // what it said is said in the place of "did not answer".
        m_problem = message;
        m_remedy = Remedy::None;
    }
    m_gaveUp = GaveUp::No;
    theMachineSpoke();
}

void MachineControl::answerTimeIsOver()
{
    // Not answered within the time the machine is given: said. The asking is over; its answer
    // and the machine's word for the giving back are owed from here, and nobody's. (Not an asking not sent yet, whose
    // telling ran past its time: nothing was asked, and requestControl ends it unsent, Z5.)
    if (m_asking && !m_askUnsent) {
        // (A line that answers the giving back at once, inside the call, can end this control through what that says:
        // nothing of it is written after that. R6.)
        const QPointer<MachineControl> guard(this);
        stop(words("The machine did not answer when its keyboard and mouse were asked for."));
        if (guard != nullptr) {
            m_gaveUp = GaveUp::TimeOver;
        }
    }
}

void MachineControl::heardNoMore(const QString& why, Remedy remedy)
{
    // (While nothing is taken, it is nothing.)
    if (m_on) {
        stop(why, remedy);
    }
}

void MachineControl::begin()
{
    ++m_inputTurn;
    m_localInput = false;
    m_asking = false;
    m_answer.stop();
    m_on = true;
    // (Had again after what the program did (takeAgain): held on the input they were held on, which the KVM showed as
    // they were asked for; another said by the time they are given is told below, and none is waited out as while they
    // are held. The review of the 0.2.1 re-check's fixes, M1 and L1. A switch asked for from this window that the text
    // kept is expected from here as after its answer: L1 of its third round. Taken by whoever sits here: they have
    // Pace::inputWordOldAfterMs for a first word of the input from now; a taking again has no such time, and makes no
    // word young: M1 of its third round.)
    const std::optional<int> resumedOn = std::exchange(m_resumeOn, std::nullopt);
    m_inputTaken = resumedOn.value_or(-1) >= 0 ? *resumedOn : m_shownInput;
    if (resumedOn) {
        m_inputAskedDue.setRemainingTime(m_pace.switchExpectedForMs);
        // (The time to a first word is the manual take's alone: a taking again soon after one stands on the word as it
        // is, and is given back at once where that is old. The seventh re-check of the outside review of 0.2.1, x4.1.)
        m_ownTakingDue.setRemainingTime(0);
    } else {
        m_ownTakingDue.setRemainingTime(m_pace.inputWordOldAfterMs);
    }
    if (heldOnAnOldWord()) {
        // (A yes that came after the input's word had grown old, and that the one-second look has not met yet: given
        // back now, not within a second's capture. The second re-check of the outside review of 0.2.1, r4.1.)
        stop(inputNotKnown());
        return;
    }
    if (std::exchange(m_retaking, false) && m_underWayLook && m_underWayLook(m_machine)) {
        // (Asked for again after what had them given back, and something is under way on the machine as this yes comes,
        // begun since the asking, in this window or another, or a run of several machines reached it: what it sends is
        // not to meet keyboard and mouse taken beside it, as takeAgain does not ask while it goes. What began and was
        // over in between is not seen: the lookup says what is under way now. The fifth re-check of the outside review
        // of 0.2.1, t4.2; the sixth, w4.1.)
        stop(words("Something else was begun on this machine while keyboard and mouse were being taken again, so they "
                   "were given back. Take them when you want them."));
        return;
    }
    if (resumedOn && m_shownInput >= 0 && m_shownInput != m_inputTaken && !askedHere(m_shownInput)) {
        // (Had again on the input they were held on, and the KVM shows another by the time they are given, one not
        // asked for here: given back before anything of them begins, as the word of it does below. The outside review
        // of 0.3.0, part B, z4.2, where the keys began and the view was told they were on first.)
        stop(anotherInputShown());
        return;
    }
    m_control.emplace(m_view.leaveKey());
    m_down.emplace();
    m_there.clear();
    m_windowsKey.reset();
    m_typed = false;
    touched();
    // What had been kept from Windows before, in whichever window, and was not heard to be let
    // go since, was not pressed for the machine now: Windows does not have it as down, and a key
    // source that begins anew did not hear it. (Noted before anything is swallowed for this
    // time.)
    m_keptBack = m_kept.all();
    m_fromBefore.clear();
    // Said at every taking: a key source that listens goes on, and one whose listening ended by
    // itself, or was lost, begins anew. Then swallowing, and what is down only after that: from
    // here on every key that goes down is told, with whether it was kept from Windows, so that
    // none goes down unknown between the two.
    m_listens = m_keys.begin(m_view.leaveKey());
    if (m_listens) {
        m_keys.stillThere();
        m_keys.setSwallowing(true);
    }
    if (!m_listens || !m_keys.swallows()) {
        stop(words("Windows did not let qKVM listen for keys. Keyboard and mouse were given back."));
        return;
    }
    m_counted = true;
    m_kept.controlBegan();
    // Those are the keys that are held from before, each silent since this moment, from which
    // the keys are heard: not since before the listening began, which may have taken a while.
    const qint64 heardFromMs = m_clock.elapsed();
    for (const std::uint16_t usage : m_keptBack) {
        m_fromBefore.emplace(usage, heardFromMs);
    }
    // Nor was what is down at this moment.
    for (const input::Pressed& key : m_keys.whatIsDown()) {
        if (const std::uint16_t usage = input::usageOf(key); usage != 0 && !m_there.contains(usage)) {
            m_keptBack.insert(usage);
        }
    }
    m_watched = m_keys.isWatched();
    m_goingIsTold = m_keys.isToldOfKeyboardsGoing();
    m_alive.start();
    // (Whoever sits here has the machine's keyboard again: what may have stayed down there can be pressed and let go.
    // In every window.)
    m_kept.setMayBeDown(m_machine, m_mark, false);
    // (What looks at what is shown here may begin keys, whose release is refused at once, and what that refusal does
    // may end this control: nothing of it is read after that. The seventh re-check of the outside review of 0.2.1,
    // t4.1.)
    const QPointer<MachineControl> guard(this);
    tell();
    if (guard == nullptr) {
        return;
    }
    if (m_shownInput >= 0 && m_shownInput != m_inputTaken) {
        setShownInput(m_shownInput);
    }
}

void MachineControl::lookWhetherItGoesDownAnew(std::uint16_t usage)
{
    const auto held = m_fromBefore.find(usage);
    if (held == m_fromBefore.end()) {
        return;
    }
    const qint64 now = m_clock.elapsed();
    if (now - held->second <= m_pace.repeatsWithinMs) {
        // It may be held, and only said again: it stays kept back, until it goes up.
        held->second = now;
        return;
    }
    // A key that is held and said again is never silent for this long, and the keys were heard
    // all that time: the finger had left it, where nobody heard. This is a press.
    m_fromBefore.erase(held);
    m_keptBack.erase(usage);
    m_kept.letGo(usage);
}

void MachineControl::keyCame(const input::Pressed& key, bool down, bool swallowed, quint64 number)
{
    takeKey(key, down, swallowed);
    if (!m_on) {
        return;
    }
    // A key was told, going down or up: where it is one of those that were on their way when
    // the mouse did something (its number is no higher than the last of them had), one fewer of
    // them is to come before that, and what need not wait any longer goes to the machine now,
    // after this key. A key that was heard later and is told sooner is none of them.
    for (Waited& one : m_mouse) {
        if (number <= one.behind) {
            one.keysBefore = std::max(0, one.keysBefore - 1);
        }
    }
    passTheMouse();
    // (Which keys are kept back may be others now, and the bar names the modifiers among them.)
    tell();
}

void MachineControl::nothingIsDown()
{
    if (!m_on || m_localInput) {
        return;
    }
    // By the account of where the keys are heard, no key that it heard go down is down any
    // more, and everything that is down on the machine went down in its hearing: nothing stays
    // down there. This is the net beneath what the key source does itself: it tells of every
    // key it heard go down that it went up, or says that it hears no more (ui/win/
    // keyboard_hook), so by this word nothing is down on the machine any more, as far as this
    // one kept to what it was told. Where it did not, what is still down there is let go now.
    // (A Windows key that still waited to be said was pressed and let go.)
    sayTheWindowsKey();
    while (m_on && !m_there.empty()) {
        const std::uint16_t usage = *m_there.begin();
        m_kept.letGo(usage);
        say(usage, false);
        // (Out of the set whatever became of saying it: none is gone through twice.)
        m_there.erase(usage);
    }
}

void MachineControl::takeKey(const input::Pressed& key, bool down, bool swallowed)
{
    const std::uint16_t usage = input::usageOf(key);
    if (m_on && down && usage != 0) {
        lookWhetherItGoesDownAnew(usage);
    }
    // Somebody is at the keyboard: a key went up, or one went down that was not down. (A key
    // that is held and said again and again is nobody: something may lie on it.)
    const bool isSaidAgain =
        down && (usage == 0 || m_kept.isIn(usage) || m_keptBack.contains(usage) || m_there.contains(usage));
    if (m_on && !isSaidAgain) {
        touched();
    }
    if (usage != 0) {
        if (!down) {
            m_fromBefore.erase(usage);
            m_kept.letGo(usage);
        } else if (swallowed && (m_on || isKeptWhereTheKeysAreHeard(key))) {
            // Kept from Windows: remembered for as long as it is held, whatever becomes of the
            // control. (Told while nothing is taken, it was kept from Windows in the very moment
            // in which they were given back: so the key source says, which is asked.)
            m_kept.keep(usage);
        }
    }
    if (!m_on) {
        // (Only waited for: the keys that were kept from Windows, to be let go.)
        listenNoLongerThanNeeded();
        return;
    }
    if (m_localInput) {
        // Delayed hook events belong to the old capture, never to the remote panel.
        if (usage != 0) {
            if (down)
                m_keptBack.insert(usage);
            else
                m_keptBack.erase(usage);
        }
        return;
    }
    if (usage != 0) {
        const bool wasThere = m_there.contains(usage);
        if (down && !swallowed && !wasThere) {
            // It went to Windows (Windows had it already): it was typed into this PC, and is
            // kept back as a key that was down when they were taken. (One that is down on the
            // machine and is only said again stays the machine's.)
            m_keptBack.insert(usage);
        } else {
            pass(usage, down, key.virtualKey == nameOfL);
        }
        if (!m_on) {
            return;
        }
    }
    // Nothing is swallowed any more where the keys are heard, and this one was not told why. The
    // key source may know (keys are heard no more, and the word for it is on its way behind this
    // very key): asked for before anything is made of it, and that reason is the one that is
    // said. Where it has none, the leave-key gave the keyboard back there, where it is decided:
    // the machine's is given back here, whatever was made of the key itself.
    if (!m_keys.swallows()) {
        m_keys.tellNow();
        if (m_on) {
            stop({});
        }
    }
}

bool MachineControl::isKeptWhereTheKeysAreHeard(const input::Pressed& key) const
{
    const std::vector<input::Pressed> kept = m_keys.whatIsKept();
    return std::ranges::any_of(
        kept, [&](const input::Pressed& one) { return one.scanCode == key.scanCode && one.extended == key.extended; });
}

void MachineControl::pass(std::uint16_t usage, bool down, bool isL)
{
    if (!m_control) {
        return;
    }
    if (m_keptBack.contains(usage)) {
        if (!down) {
            m_keptBack.erase(usage);
            // (It never went down there. Were it down there all the same, it would go up there.)
            say(usage, false);
        }
        return;
    }
    using Does = input::ControlKeys::Does;
    // (A key that went down under the leave-key is nothing until it was let go itself, said
    // again or not, the leave-key up by then or not: that is input::ControlKeys' rule. And one
    // that is down on the machine and is only said again is no key going down: it uses the
    // leave-key for nothing.)
    const input::ControlKeys::Step step = m_control->take(usage, down, down && m_there.contains(usage));
    if (!down) {
        // The Windows key goes up by itself: it was no Win+L. Down and up together.
        if (m_windowsKey == usage) {
            sayTheWindowsKey();
        }
        // Whatever was made of the key: where it is down on the machine it goes up there. An
        // "up" that is lost leaves a key down on a production server.
        say(usage, false);
    } else if (step.does == Does::Send) {
        if (holdsBackAModifier()) {
            // On the machine that modifier is up: this key would arrive there bare.
            m_keptBack.insert(usage);
        } else if (isL && m_windowsKey.has_value()) {
            // L under a Windows key: with the two Windows locks this PC, whoever they were meant
            // for. Where the keys are heard that ends the control before L comes here. Were it
            // to come all the same, neither goes to the machine.
            m_keptBack.insert(usage);
            m_keptBack.insert(*m_windowsKey);
            m_windowsKey.reset();
        } else if (isWindowsKey(usage) && !m_there.contains(usage)) {
            // Not said yet: what comes next shows whether it is a Win+L. (The other Windows key
            // going down under it shows that it is none.)
            if (m_windowsKey != usage) {
                sayTheWindowsKey();
                m_windowsKey = usage;
            }
        } else {
            sayTheWindowsKey();
            say(usage, true);
        }
    }
    if (step.does == Does::Leave) {
        stop({});
    } else if (step.does == Does::CtrlAltDel) {
        ctrlAltDel();
    }
}

void MachineControl::say(std::uint16_t usage, bool down)
{
    if (m_on && m_down && m_live != nullptr && m_down->take(usage, down)) {
        if (down) {
            m_there.insert(usage);
        } else {
            m_there.erase(usage);
        }
        m_live->key(usage, down);
    }
}

void MachineControl::sayTheWindowsKey()
{
    if (m_windowsKey.has_value()) {
        const std::uint16_t waited = *m_windowsKey;
        m_windowsKey.reset();
        say(waited, true);
    }
}

bool MachineControl::holdsBackAModifier() const
{
    // One that is kept back here; or one that went down under the leave-key and is kept back
    // where the leave-key is known.
    const auto modifier = m_keptBack.lower_bound(input::usageLeftCtrl);
    return (modifier != m_keptBack.end() && input::isModifier(*modifier)) ||
           (m_control.has_value() && m_control->keepsBackAModifier());
}

void MachineControl::touched()
{
    m_touchedAtMs = m_clock.elapsed();
}

void MachineControl::ctrlAltDel()
{
    if (!m_on) {
        return;
    }
    touched();
    static constexpr std::array<std::uint16_t, 2> modifiers = {input::usageLeftCtrl, input::usageLeftAlt};
    const std::array<bool, 2> wasThere = {m_there.contains(modifiers[0]), m_there.contains(modifiers[1])};
    // Del that is down there already is let go first: it has to go down last, after Ctrl and
    // Alt, or the three are no Ctrl+Alt+Del. It stays up there afterwards, and is not pressed
    // again by its repeat: kept back until it was let go here.
    if (m_there.contains(input::usageDelete)) {
        say(input::usageDelete, false);
        m_keptBack.insert(input::usageDelete);
    }
    // Down in the order a hand presses them (one that is down there already is not said a
    // second time), and up the other way round.
    say(modifiers[0], true);
    say(modifiers[1], true);
    say(input::usageDelete, true);
    say(input::usageDelete, false);
    say(modifiers[1], false);
    say(modifiers[0], false);
    // What fingers still hold is as it was before: a modifier that was down there is down there
    // again, and the next key does not arrive bare.
    for (std::size_t which = 0; which < modifiers.size(); ++which) {
        if (wasThere.at(which)) {
            say(modifiers.at(which), true);
        }
    }
}

void MachineControl::releasePressed()
{
    // Remember physical presses before releasing the remote state; held repeats must
    // not become fresh input after a menu closes or after a screen-key chord.
    m_keptBack.insert(m_there.begin(), m_there.end());
    if (m_windowsKey)
        m_keptBack.insert(*m_windowsKey);
    m_there.clear();
    m_windowsKey.reset();
    m_control.emplace(m_view.leaveKey());
    m_down.emplace();
    m_buttons.clear();
    m_mouse.clear();
    m_moves.stop();
    m_place.reset();
    m_at.reset();
    m_said.reset();
    m_over = false;
    m_delta = {};
    m_turned = {};
    if (m_live != nullptr)
        m_live->releaseAll();
}

void MachineControl::setLocalInput(bool local)
{
    if (!m_on || !m_inFront || !isPossible() || local == m_localInput)
        return;
    const auto live = m_live;
    const quint64 turn = ++m_inputTurn;
    m_localInput = local;
    if (local) {
        m_captured = false;
        m_keys.setSwallowing(false);
        releasePressed();
    } else {
        m_keys.stillThere();
        m_keys.setSwallowing(true);
        if (!m_keys.swallows()) {
            stop(words("Windows did not let qKVM listen for keys. Keyboard and mouse were given back."));
            return;
        }
    }
    if (!m_on || live != m_live || turn != m_inputTurn)
        return;
    const auto down = m_keys.whatIsDown();
    if (!m_on || live != m_live || turn != m_inputTurn)
        return;
    for (const auto& key : down) {
        if (const auto usage = input::usageOf(key); usage != 0)
            m_keptBack.insert(usage);
    }
    touched();
    emit m_view.inputReset();
    if (m_on && live == m_live && turn == m_inputTurn)
        tell();
}

void MachineControl::tapKeys(const QList<int>& usages)
{
    if (!m_on || !m_inFront || !isPossible() || !m_live->hasControl() || usages.isEmpty() || usages.size() > 9)
        return;
    std::set<int> unique;
    int ordinary = 0;
    for (const int usage : usages) {
        if (usage < 4 || usage > 0xe7 || usage == 0x66 || !unique.insert(usage).second)
            return;
        if (!input::isModifier(static_cast<std::uint16_t>(usage)) && ++ordinary > 1)
            return;
    }
    const auto live = m_live;
    const quint64 turn = ++m_inputTurn;
    const auto current = [&] {
        return m_on && m_inFront && isPossible() && live == m_live && turn == m_inputTurn && live->hasControl();
    };
    const auto down = m_keys.whatIsDown();
    if (!current())
        return;
    for (const auto& key : down) {
        if (const auto usage = input::usageOf(key); usage != 0)
            m_keptBack.insert(usage);
    }
    releasePressed();
    if (!current())
        return;
    emit m_view.inputReset();
    if (!current())
        return;
    touched();
    for (const int usage : usages) {
        if (!current())
            return;
        say(static_cast<std::uint16_t>(usage), true);
    }
    for (auto key = usages.crbegin(); key != usages.crend(); ++key) {
        if (!current())
            return;
        say(static_cast<std::uint16_t>(*key), false);
    }
}

void MachineControl::pointerAt(double x, double y)
{
    if (!m_on || m_localInput || m_relative) {
        return;
    }
    touched();
    m_over = x >= 0.0 && x <= 1.0 && y >= 0.0 && y <= 1.0;
    if (!m_over) {
        m_place.reset();
        m_at.reset();
        return;
    }
    m_place = QPoint(static_cast<int>(std::lround(x * farthest)), static_cast<int>(std::lround(y * farthest)));
    m_at = m_place;
    // The first at once; while one was said a moment ago, the last of what follows.
    if (!m_moves.isActive()) {
        sayThePlace();
    }
}

void MachineControl::sayThePlace()
{
    if (m_relative) {
        sayRelative();
        return;
    }
    // (Not while something of the mouse waits behind a key: each of those lands where the
    // pointer was for it, and where the pointer is by now is said after them.)
    if (!m_on || !m_place || m_live == nullptr || !m_mouse.empty()) {
        return;
    }
    // (Noted as said before it is said: the live may end in the middle of being told, and then
    // nothing of this is as it was.)
    const QPoint place = *m_place;
    m_place.reset();
    m_said = place;
    m_moves.start();
    m_live->pointerAt(place.x(), place.y());
}

void MachineControl::setRelative(bool relative)
{
    if (m_on || m_asking || !m_owed.isEmpty() || !isPossible()) {
        return;
    }
    if (m_live->pointerMode() != core::Live::Pointer::Both) {
        return;
    }
    m_relative = relative;
    tell();
}

void MachineControl::followPointerMode()
{
    if (m_live == nullptr) {
        return;
    }
    const auto mode = m_live->pointerMode();
    if (mode == core::Live::Pointer::Both) {
        tell();
        return;
    }
    const bool relative = mode == core::Live::Pointer::Relative;
    if (relative != m_relative || mode == core::Live::Pointer::Unknown) {
        if (m_on || m_asking) {
            // (What looks at the giving back may end this control: nothing of it is touched after that. N3, as R6.)
            const QPointer<MachineControl> guard(this);
            stop(words("The machine's mouse mode changed. Take control again to use the new mode."));
            if (guard == nullptr) {
                return;
            }
        }
        m_relative = relative;
    }
    tell();
}

void MachineControl::pointerBy(int dx, int dy)
{
    if (!m_on || m_localInput || !m_relative || !m_captured || (dx == 0 && dy == 0)) {
        return;
    }
    const qint64 x = static_cast<qint64>(m_delta.x()) + dx;
    const qint64 y = static_cast<qint64>(m_delta.y()) + dy;
    // Bound both memory and transport work. A corrupt or stalled input stream ends
    // control rather than sending a large jump, truncating it or replaying it later.
    if (std::abs(x) > 32767 || std::abs(y) > 32767) {
        stop(notInTime());
        return;
    }
    touched();
    m_delta = {static_cast<int>(x), static_cast<int>(y)};
    if (!m_moves.isActive()) {
        sayRelative();
    }
}

void MachineControl::sayRelative()
{
    if (!m_on || !m_relative || !m_captured || m_delta.isNull()) {
        return;
    }
    const QPoint delta = std::exchange(m_delta, {});
    m_moves.start();
    if (theMouseWaits()) {
        holdBack({Waited::What::Move, 0, 0, 0, delta});
    } else {
        moveRelative(delta);
    }
}

void MachineControl::moveRelative(QPoint delta)
{
    // Stay below the per-message limit of both live transports (kvmd accepts up
    // to 32 HID steps of 127). Keep the whole distance and its direction.
    constexpr int part = 2048;
    const int count = (std::max(std::abs(delta.x()), std::abs(delta.y())) + part - 1) / part;
    for (int step = 1; step <= count && m_on && m_relative && m_captured && m_live != nullptr; ++step) {
        m_live->pointerBy(delta.x() * step / count - delta.x() * (step - 1) / count,
                          delta.y() * step / count - delta.y() * (step - 1) / count);
    }
}

bool MachineControl::theMouseWaits() const
{
    return !m_mouse.empty() || m_keys.onTheirWay().count > 0;
}

void MachineControl::holdBack(Waited what)
{
    if (m_mouse.size() >= mostWaiting) {
        // More than waits at a time: as with keys that there is no room to tell of.
        stop(notInTime());
        return;
    }
    // Behind the keys that are on their way at this moment, those that go up as those that go
    // down (a modifier that was let go before a click is up on the machine before the click),
    // and behind what waits already.
    const KeySource::OnTheirWay way = m_keys.onTheirWay();
    what.behind = way.last;
    what.keysBefore = std::max(0, way.count);
    what.sinceMs = m_clock.elapsed();
    m_mouse.push_back(what);
}

void MachineControl::passTheMouse()
{
    while (m_on && !m_mouse.empty()) {
        const Waited next = m_mouse.front();
        if (m_clock.elapsed() - next.sinceMs >= m_pace.lateAfterMs) {
            // What waited too long is not sent late, and nothing behind it is sent at all.
            stop(notInTime());
            return;
        }
        if (next.keysBefore > 0) {
            return;
        }
        m_mouse.erase(m_mouse.begin());
        switch (next.what) {
        case Waited::What::Press:
            press(next.number, next.place);
            break;
        case Waited::What::Release:
            release(next.number, next.place);
            break;
        case Waited::What::Wheel:
            turn(next.away, next.right, next.place);
            break;
        case Waited::What::Move:
            moveRelative(next.place);
            break;
        }
        // (Where the pointer is by now, after the last of them, where that is another place.)
        if (m_on && m_mouse.empty()) {
            m_place = m_at != m_said ? m_at : std::optional<QPoint>();
            sayThePlace();
        }
    }
}

void MachineControl::sayWhereItWas(const std::optional<QPoint>& at)
{
    if (m_relative) {
        // A queued click/turn already has its preceding movement in the queue.
        // Movement received since that click belongs after it.
        if (!at.has_value()) {
            sayRelative();
        }
        return;
    }
    if (!at.has_value()) {
        // Now: where the pointer is, where that was not said yet.
        sayThePlace();
        return;
    }
    // Where it was then, unless that is where the machine has the pointer already. (Noted as
    // said before it is said: the live may end in the middle of being told.)
    if (m_said == at || m_live == nullptr) {
        return;
    }
    m_said = at;
    m_moves.start();
    m_live->pointerAt(at->x(), at->y());
}

void MachineControl::button(int number, bool down)
{
    if (!m_on || m_localInput || m_live == nullptr) {
        return;
    }
    touched();
    // What waits of this button, where something does: the last of it says whether the button
    // will be down on the machine once all of it went out.
    const auto last = std::find_if(m_mouse.crbegin(), m_mouse.crend(), [number](const Waited& one) {
        return (one.what == Waited::What::Press || one.what == Waited::What::Release) && one.number == number;
    });
    const bool waits = last != m_mouse.crend();
    const bool isDown = waits ? last->what == Waited::What::Press : m_buttons.contains(number);
    if (!down) {
        // Behind its own going down, where that still waits (let go beside the picture: where
        // it went down). One whose press has gone out goes up at once: letting go needs
        // nobody's word.
        if (!waits) {
            release(number, std::nullopt);
        } else if (isDown) {
            holdBack({Waited::What::Release, number, 0, 0, m_at.has_value() ? *m_at : last->place});
        }
        return;
    }
    if (number < 1 || number > 5 || (m_relative ? !m_captured : (!m_over || !m_at.has_value())) || isDown) {
        return;
    }
    // Not before a key that was pressed before it and is still to be told: Shift, then a click,
    // is no bare click.
    if (m_relative) {
        sayRelative();
    }
    if (theMouseWaits()) {
        holdBack({Waited::What::Press, number, 0, 0, m_at.value_or(QPoint())});
        return;
    }
    press(number, std::nullopt);
}

void MachineControl::press(int number, const std::optional<QPoint>& at)
{
    if (!m_on || m_live == nullptr || holdsBackAModifier() || m_buttons.contains(number)) {
        return;
    }
    // A click lands where the pointer is, not where it was said to be last.
    sayWhereItWas(at);
    // A click under a Windows key that waited is a click with the Windows key, and no Win+L.
    sayTheWindowsKey();
    // The live may have ended under that, and with it the holding: then nothing is pressed, and
    // nothing is noted as down for the next time.
    if (!m_on || m_live == nullptr) {
        return;
    }
    m_buttons.insert(number);
    m_live->button(number, true);
}

void MachineControl::release(int number, const std::optional<QPoint>& at)
{
    // Up only where it went down there, and where the pointer is by now: what is dragged is
    // dropped there.
    if (!m_on || m_live == nullptr || m_buttons.erase(number) == 0) {
        return;
    }
    sayWhereItWas(at);
    // (Where the live ended under that, everything was let go there already.)
    if (m_on && m_live != nullptr) {
        m_live->button(number, false);
    }
}

void MachineControl::wheel(int angleX, int angleY)
{
    if (m_on) {
        touched();
    }
    if (!m_on || m_localInput || (m_relative ? !m_captured : (!m_over || !m_at.has_value())) || m_live == nullptr) {
        m_turned = {};
        return;
    }
    m_turned += QPoint(angleX, angleY);
    // Away from the hand is positive, as Windows has it (WM_MOUSEWHEEL) and Qt after it: the
    // machine scrolls up, as this PC would. Sideways Windows says a turn to the right as
    // positive (WM_MOUSEHWHEEL) and Qt one to the left: turned around here.
    const int away = std::clamp(m_turned.y() / notch, -mostNotches, mostNotches);
    const int right = std::clamp(-(m_turned.x() / notch), -mostNotches, mostNotches);
    m_turned = {m_turned.x() % notch, m_turned.y() % notch};
    if (away == 0 && right == 0) {
        return;
    }
    // (Not before a key that was pressed before it and is still to be told, as a click.)
    if (m_relative) {
        sayRelative();
    }
    if (theMouseWaits()) {
        holdBack({Waited::What::Wheel, 0, away, right, m_at.value_or(QPoint())});
        return;
    }
    turn(away, right, std::nullopt);
}

void MachineControl::turn(int away, int right, const std::optional<QPoint>& at)
{
    if (!m_on || m_live == nullptr) {
        return;
    }
    sayWhereItWas(at);
    // (Each only while they are still held: the live may end under any of them.)
    for (int said = 0; said < std::abs(away) && m_on && m_live != nullptr; ++said) {
        m_live->wheel(0, away > 0 ? 1 : -1);
    }
    for (int said = 0; said < std::abs(right) && m_on && m_live != nullptr; ++said) {
        m_live->wheel(right > 0 ? 1 : -1, 0);
    }
}

void MachineControl::stop(const QString& problem, Remedy remedy, Answer answer, bool keepOwnership)
{
    // (A line that answers the giving back at once, inside the call, with a word of its own can end this control
    // through what a text, keys or saved action says as it is called off: nothing of it is touched after that. The
    // third re-check of the outside review of 0.2.1, t4.1; the fourth, here.)
    const QPointer<MachineControl> guard(this);
    const bool wasStopping = std::exchange(m_stopping, true);
    const auto notStopping = qScopeGuard([&guard, wasStopping] {
        if (guard != nullptr) {
            guard->m_stopping = wasStopping;
        }
    });
    // (Whether an outer stop() of keyboard and mouse that were held is still at its giving back: this one's end, or its
    // own, is not to take that away from the destructor. The sixth re-check of the outside review of 0.2.1, v4.1.)
    const bool keepsOnEndBefore = m_keepsOnEnd;
    ++m_inputTurn;
    m_localInput = false;
    m_retaking = false;
    // (An asking that ends here begins nothing; nor is what Type text's pause held taken up again once it ends here:
    // takeAgain.)
    m_resumeOn.reset();
    if (m_againOn.has_value() && m_againHow == Again::Begin) {
        forgetTakingAgain();
    }
    // (Given back: a switch asked for here before is no longer this window's to keep them across. The outside re-check
    // of 0.2.1, n4.1. Except for a text, keys, a saved action or Type text, after which they are to be had again: one
    // still expected as they are given back for it, and not yet said by the KVM, is still this window's then
    // (takeAgain), until they are had again (begin), or that ends without a taking: the review of the 0.2.1 re-check's
    // fixes, L1 of its second round and of its third.)
    if (!(keepOwnership || (m_textRunning && m_textResume)) || (m_on && m_inputAskedDue.hasExpired())) {
        m_inputAsked.reset();
    }
    const bool held = m_on || std::exchange(m_textHeld, false);
    // (An asking not sent yet was never made: nothing is let go of nor owed for it, y4.2. Why it ended is said all the
    // same, below.)
    const bool unsent = m_asking && std::exchange(m_askUnsent, false);
    const bool asked = m_asking && !unsent;
    // (What an asking that ends here had left of its time: its answer may still come within
    // that, and is owed for as long. See below.)
    const int restOfTheAsking = asked ? std::max(0, m_answer.remainingTime()) : 0;
    m_on = false;
    m_asking = false;
    m_answer.stop();
    m_alive.stop();
    m_moves.stop();
    m_control.reset();
    m_down.reset();
    m_there.clear();
    m_keptBack.clear();
    m_fromBefore.clear();
    m_windowsKey.reset();
    m_buttons.clear();
    m_place.reset();
    m_at.reset();
    m_said.reset();
    m_over = false;
    m_captured = false;
    m_delta = {};
    m_turned = {};
    // What the mouse did and still waited behind a key never reached the machine: dropped.
    m_mouse.clear();
    m_typed = false;
    // (This control's part in the count of the windows that hold keyboard and mouse ends here, before the line is told:
    // keyboard and mouse that are taken again inside that call (a refusal's observer, a line that grants at once) count
    // for themselves, and are not undone by the end of this. The seventh re-check of the outside review of 0.2.1,
    // x4.5.)
    if (m_counted) {
        m_counted = false;
        m_kept.controlEnded();
    }
    if (held || asked) {
        // The machine first: everything that is down there is let go, and the live is told,
        // where it still stands. (What it answers to that finds nothing held or asked for: its
        // word for it is owed, and where an asking ends so that the machine has not answered,
        // its answer to that asking before it. They are not asked for again while either is.)
        // (And what the key source kept from Windows is put in the memory after it, or by the destructor where a
        // refusal that comes at once ends this control from there: the fifth re-check of the outside review of 0.2.1,
        // v4.1.)
        m_keepsOnEnd = keepsOnEndBefore || held;
        // (The reason as it stands before that call: one said inside the call is told from it, below. R24.)
        const QString saidBefore = m_problem;
        // (A line that closes inside the call that lets go, and a refusal that comes with it, ends this control: the
        // sixth re-check of the outside review of 0.2.1, t4.1. Where whoever shows the line says by then that there is
        // none, or shows another, the line that was let go of is the one that is told, and nothing is owed here for
        // it: the seventh, x4.4. letGoAndGiveBack.)
        if (!letGoAndGiveBack(asked && answer == Answer::Owed, restOfTheAsking, !keepOwnership)) {
            return;
        }
        // (Keyboard and mouse taken again, or asked for again, inside that call are their own: what they began is not
        // answered with this one's reason, nor is the swallowing that they began ended below (keepWhatWasKept). Nor
        // is a reason said inside it undone by none: something opened in the window as the end of a text written
        // inside it was told (wentOn). R24.)
        if (!m_on && !m_asking && (!problem.isEmpty() || m_problem == saidBefore)) {
            m_problem = problem;
            m_remedy = remedy;
        }
        if (held) {
            // What it has kept from Windows and has not heard go up is still held, told of or
            // not: a press that was kept in the moment in which keys were heard no more is told
            // to nobody, and Windows does not know of it either.
            keepWhatWasKept();
        }
        m_keepsOnEnd = keepsOnEndBefore;
    } else if (unsent) {
        // (An asking that ended before it went out: nothing to let go of, and why it ended is said as for one that
        // went. The review of the eighth re-check's fixes, N2.)
        m_problem = problem;
        m_remedy = remedy;
    }
    if (keepsOnEndBefore) {
        // (The giving back of keyboard and mouse that were held, which this one began inside, has not put what the key
        // source kept from Windows in the memory yet: now, before the listening ends below, which forgets it. The sixth
        // re-check of the outside review of 0.2.1, v4.1.)
        keepWhatWasKept();
    }
    listenNoLongerThanNeeded();
    tell();
}

void MachineControl::keepWhatWasKept()
{
    // (Not where keyboard and mouse are held again: what swallows the keys is theirs then. The seventh re-check of the
    // outside review of 0.2.1, x4.5.)
    if (!m_on) {
        m_keys.setSwallowing(false);
    }
    // Set, and not shown by a test: that no key is kept from Windows between the line
    // above and this one. A key that was looked at on the keys' own thread in that
    // very instant may be: it would be unknown at the next taking.
    for (const input::Pressed& key : m_keys.whatIsKept()) {
        m_kept.keep(input::usageOf(key));
    }
}

void MachineControl::listenNoLongerThanNeeded()
{
    if (!m_listens || m_on) {
        return;
    }
    if (!m_kept.isEmpty() && !m_ending) {
        // A finger is still on a key that Windows never saw go down. Were they taken again now,
        // nobody but the key source would hear it go up: it listens on, swallowing nothing,
        // until the key was let go, and not for ever (the memory forgets, and says so).
        return;
    }
    m_listens = false;
    m_keys.end();
}

QString MachineControl::note() const
{
    if (!m_on) {
        return {};
    }
    // A modifier that is kept back keeps everything else from the machine: said, with which key
    // it is and what ends it, so that nothing is eaten without a word. Whyever it is kept back:
    // held from before (it goes on being so until it is let go or seen to go down anew), or
    // kept back since they were taken (down then; gone to Windows; pressed under another that
    // is kept back, or under the leave-key), each until it is let go.
    QStringList notes;
    // A KVM whose mouse is set to move by steps only: where that is changed is said (the web's focus note, 0.4.0: a
    // Comet on GL.iNet's newer firmware was set so in its own settings; C7).
    if (m_live != nullptr && m_live->pointerMode() == core::Live::Pointer::Relative) {
        notes.append(words("This KVM's mouse moves by steps only: it can be set to absolute on the KVM's own page."));
    }
    QStringList fromBefore;
    std::set<std::uint16_t> since;
    for (const auto& key : m_fromBefore) {
        if (input::isModifier(key.first)) {
            fromBefore.append(nameOf(key.first));
        }
    }
    for (const std::uint16_t usage : m_keptBack) {
        if (input::isModifier(usage) && !m_fromBefore.contains(usage)) {
            since.insert(usage);
        }
    }
    if (m_control.has_value()) {
        for (const std::uint16_t usage : m_control->keptBack()) {
            if (input::isModifier(usage)) {
                since.insert(usage);
            }
        }
    }
    if (!fromBefore.isEmpty()) {
        notes.append(words("Held when keyboard and mouse were last given back, and not heard to be let go since: "
                           "%1. Until each is let go or pressed anew, no other key and no click goes to the machine.")
                         .arg(fromBefore.join(QStringLiteral(", "))));
    }
    if (!since.empty()) {
        QStringList names;
        for (const std::uint16_t usage : since) {
            names.append(nameOf(usage));
        }
        notes.append(words("Kept back from the machine until it is let go: %1. Until then, no other key and no "
                           "click goes to the machine.")
                         .arg(names.join(QStringLiteral(", "))));
    }
    // What another program types goes to no machine: said from the first such key on.
    if (m_typed) {
        notes.append(words("Keys that another program types (a remote-control program, a keyboard shared over the "
                           "network, the on-screen keyboard) are not sent to the machine: only what is pressed on "
                           "this PC's own keyboard is."));
    }
    // This PC gives no second account of its keyboard: said short, while they are taken.
    if (!m_watched) {
        notes.append(words("If Windows stops passing keys to qKVM, that is not noticed on this PC: click "
                           "Control to give keyboard and mouse back."));
    }
    // Nor does it say when a keyboard is taken away: a key that was held on one stays down on
    // the machine, and nothing here would end that. (Of a keyboard whose wireless link drops
    // behind a receiver that stays plugged in, Windows says nothing on any PC: that is not
    // claimed by the line's absence, and stands as open.)
    if (!m_goingIsTold) {
        notes.append(words("If a keyboard is unplugged while a key is held, that is not noticed on this PC, and the "
                           "key stays down on the machine: click Control to give keyboard and mouse back."));
    }
    return notes.join(QLatin1Char(' '));
}

QString MachineControl::whyControlIsNotOffered() const
{
    // Said once a word has been owed for a moment, and not before: a machine that says its
    // words has said them by then, and the bar does not change twice at every giving back.
    // True whatever the giving back came of (it was asked for; an asking was given up, was
    // refused or got no answer; they were taken away): the machine was told that keyboard and
    // mouse are asked of it no longer, has not said its word for that, and they are not asked
    // for until it has, or the time for that is over. And only where Control is there to be
    // clicked: of a machine that is not had live any more, or by whoever may not act, nothing
    // is said of it.
    if (m_owed.isEmpty() || !m_owedForLong || !isPossible()) {
        return {};
    }
    return words("The machine has still to confirm that its keyboard and mouse are no longer held or asked for here. "
                 "Control can be clicked again once it has, or after a few seconds.");
}

QString MachineControl::problemAsItIsSaid() const
{
    if (!m_problem.isEmpty() && m_remedy == Remedy::AskAgain) {
        // What can be done about it is said as it is at this moment: nothing is asked of a
        // machine that still owes a word, and nobody is told to click what does nothing.
        return m_problem + QLatin1Char(' ') +
               (m_owed.isEmpty() ? words("Click Control again.")
                                 : words("Control can be clicked again once the machine has answered, or after the "
                                         "time it is given for that."));
    }
    // And where nothing was said of clicking: why Control does nothing, for as long as that is
    // so. (It was dead for the whole time a word was owed, with nothing on the screen for why.)
    const QString why = whyControlIsNotOffered();
    if (m_problem.isEmpty() || why.isEmpty()) {
        return m_problem + why;
    }
    return m_problem + QLatin1Char(' ') + why;
}

void MachineControl::tell()
{
    // (Said at every change of whether they are held, and of which machine: so its input is asked about from then on,
    // or no longer.)
    watchInput();
    ControlView::Shown shown;
    shown.possible = isPossible();
    shown.on = m_on;
    shown.localInput = m_localInput;
    shown.asking = m_asking;
    // (The machine owes a word: they are not asked for until it has come, or its time is over.)
    shown.busy = !m_owed.isEmpty() || m_textHeld || m_textRunning;
    shown.watched = !m_on || m_watched;
    // What may still be down on the machine is said where the bar says things: behind why
    // keyboard and mouse went, or before the notes of a time of holding them.
    // (What to do about it is said as it can be done: they are held, or have to be taken first.)
    QString mayBeDown;
    if (mayBeDownOn(m_machine)) {
        mayBeDown = m_on ? words("Something that was pressed before may still be down on this machine: the word "
                                 "that lets go of it may not have arrived. Press and let go of it.")
                         : words("Something that was pressed may still be down on this machine: the word that lets "
                                 "go of it may not have arrived. Take keyboard and mouse again, and press and let "
                                 "go of it.");
    }
    const auto both = [](const QString& first, const QString& second) {
        return first.isEmpty() || second.isEmpty() ? first + second : first + u' ' + second;
    };
    shown.problem = both(problemAsItIsSaid(), m_on ? QString() : mayBeDown);
    shown.note = both(m_on ? mayBeDown : QString(), note());
    shown.picture = m_picture;
    shown.relative = m_relative;
    shown.mouseSelectable = m_live != nullptr && m_live->pointerMode() == core::Live::Pointer::Both;
    shown.textAllowed = m_textAllowed;
    shown.pointerCaptured = m_captured;
    const auto owner = m_live != nullptr && m_live->isOpen() ? m_live->controlOwner() : core::Live::ControlOwner{};
    shown.ownerName = owner.name;
    shown.ownerInAnotherWindow = owner.anotherWindow;
    shown.takeoverPossible = mayTakeOver();
    shown.takeoverPending = m_takeover.has_value();
    shown.takeoverOwner = m_takeover ? m_takeover->name : QString();
    // (The line, by the turn of the target that every change of line or machine makes one more, and the input they are
    // on: what a question that was asked of whoever sits here is held to. The seventh re-check of the outside review of
    // 0.2.1, x4.2.)
    shown.aim = m_on ? QString::number(m_targetTurn) + u'/' + QString::number(m_inputMoves) : QString();
    m_view.show(shown);
}

} // namespace qkvm::ui
