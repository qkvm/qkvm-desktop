// test_engine_native_video_realtime: whether the native video keeps up in real time: its hand-over, a second window's
// opening, and a window's wish that the pace made wait. It judges by the clock (a stall of 100 ms of it, what the far
// end sent meanwhile, how long a window or a wish waited), so it runs alone: registered with RUN_SERIAL, never beside
// other test programs. There, a busy PC that holds the interface thread is the same event as a program that comes
// late, and only the program's own lateness is left to fail it. What no load can turn red is judged by count and by
// the receiver's own moments in test_engine_native_video: whether the mailbox loses a picture by its rule, whether a
// second window costs the first a picture, whether a wish is refused within the pace and asked once it is over. How
// late at the most each of those may be is judged here, as 0.2.0 judged it (the review of 0.2.1).
#include "janus_by_hand.h"
#include <QDeadlineTimer>
#include <QSet>
#include <QTest>
#include <QTimer>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <qkvm/base/clock.h>
#include <qkvm/core/kvmd_live.h>
#include <qkvm/core/webrtc_receiver.h>
#include <qkvm/engine/gpu.h>
#include <qkvm/engine/scene.h>
#include <span>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;
using namespace qkvm;
using namespace qkvm::core::testing;

namespace {
// How long a wait may take before it is taken to hang. It is never a verdict: a case that comes to it says it hung.
constexpr int hangMs = 10'000;

// A Comet's pace of asking for a key frame (webrtc_receiver.cpp, cometPace): twice a second at most.
constexpr qint64 paceUs = 500'000;

// How late a wish the pace made wait may be decided once the pace is over: the receiver's timer is set for what is left
// of it, or the next packet asks it, which here is some tens of milliseconds at the most.
constexpr qint64 wishLateUs = 250'000;

// The thread's own loop, as the program's (and test_native_video.cpp's): it waits for what comes and takes it at once
// (QTest::qWait sleeps up to 10 ms between its looks), until `done`, or until `ms` have gone. A timer of its own keeps
// it turning where nothing else comes. True where done.
template <class Done>
bool turnUntil(int ms, const Done& done)
{
    QTimer turning;
    turning.start(5);
    const QDeadlineTimer until(ms, Qt::PreciseTimer);
    while (!done() && !until.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return done();
}

// The receiver's moments of deciding to ask for a key frame (WebRtcReceiver::keyFrameAsks), from the `from`th on, on
// its own clock: the moments its pace counts from (as test_native_video.cpp reads them). Empty where more than it keeps
// came since.
QList<qint64> asksSince(quint64 from)
{
    const core::WebRtcReceiver::KeyFrameAsks asks = core::WebRtcReceiver::keyFrameAsks();
    const auto kept = static_cast<quint64>(asks.atUs.size());
    if (asks.count < from || asks.count - from > kept) {
        return {};
    }
    return asks.atUs.mid(static_cast<qsizetype>(kept - (asks.count - from)));
}

quint64 asked()
{
    return core::WebRtcReceiver::keyFrameAsks().count;
}

// The longest time between two of these moments, from the `from`th on (each with the one before it).
qint64 longestGap(const QList<qint64>& atUs, qsizetype from)
{
    qint64 longest = 0;
    for (qsizetype at = std::max<qsizetype>(from, 1); at < atUs.size(); ++at) {
        longest = std::max(longest, atUs.at(at) - atUs.at(at - 1));
    }
    return longest;
}

// Whether a native session was opened in this process before (each case notes its own as it opens it).
bool aSessionBefore = false;

// A picture as it was handed: the number it was sent as (FilmSender::numbered), when it became whole and when handed.
struct Numbered {
    qint64 number = -1;
    qint64 arrivedUs = 0;
    qint64 handedUs = 0;
};

QString ms(qint64 us)
{
    return QString::number(static_cast<double>(us) / 1000.0, 'f', 1);
}

// Where a moment of this PC's steady clock falls among the stalls (each from its beginning to its end).
QString amongTheStalls(qint64 us, const QList<qint64>& fromUs, const QList<qint64>& backUs)
{
    qsizetype stall = -1;
    for (qsizetype at = 0; at < fromUs.size(); ++at) {
        stall = fromUs.at(at) <= us ? at : stall;
    }
    if (stall < 0) {
        return u"%1 ms before stall 1"_s.arg(ms(fromUs.value(0) - us));
    }
    if (us < backUs.at(stall)) {
        return u"%1 ms into stall %2"_s.arg(ms(us - fromUs.at(stall))).arg(stall + 1);
    }
    return u"%1 ms after stall %2 ended"_s.arg(ms(us - backUs.at(stall))).arg(stall + 1);
}

// The pictures sent from the `sentFrom`th on (FilmSender::sentAt, keyFramesSent) that were never handed, as runs of
// numbers: when the first of each was sent, among the stalls, and whether the run ends at a key frame (what a loss
// waits for). And for each stall, how many the far end sent from the last handing before it to its end: what the
// mailbox had to hold (eight at the most), but for a picture in flight at either edge (sent before that handing and
// made whole after it: one more; sent before the end and made whole after it: one less); and what was handed after it
// that had become whole by then (what the mailbox held, where it let none go): how many, the first how soon, the
// oldest how old. Said, never judged.
QString missedAndStalls(const QList<Numbered>& handed, qsizetype handedFrom, std::int64_t sentFrom,
                        const std::vector<std::int64_t>& sentAt, const std::vector<bool>& keys,
                        const QList<qint64>& fromUs, const QList<qint64>& backUs)
{
    QSet<qint64> got;
    for (qsizetype at = handedFrom; at < handed.size(); ++at) {
        got.insert(handed.at(at).number);
    }
    const auto sentAll = static_cast<std::int64_t>(std::min(sentAt.size(), keys.size()));
    QStringList runs;
    QStringList keyFrames;
    for (std::int64_t number = sentFrom; number < sentAll; ++number) {
        if (keys[static_cast<std::size_t>(number)]) {
            keyFrames.append(QString::number(number));
        }
    }
    for (std::int64_t number = sentFrom; number < sentAll;) {
        if (got.contains(number)) {
            ++number;
            continue;
        }
        std::int64_t last = number;
        while (last + 1 < sentAll && !got.contains(last + 1)) {
            ++last;
        }
        const bool toAKey = last + 1 < sentAll && keys[static_cast<std::size_t>(last + 1)];
        runs.append(u"%1-%2 (%3, the first sent %4%5)"_s.arg(number)
                        .arg(last)
                        .arg(last - number + 1)
                        .arg(amongTheStalls(sentAt[static_cast<std::size_t>(number)], fromUs, backUs))
                        .arg(toAKey ? u", up to the key frame %1"_s.arg(last + 1) : QString()));
        number = last + 1;
    }
    QStringList stalls;
    for (qsizetype stall = 0; stall < fromUs.size() && stall < backUs.size(); ++stall) {
        const qint64 from = fromUs.at(stall);
        const qint64 back = backUs.at(stall);
        const qint64 next = stall + 1 < fromUs.size() ? fromUs.at(stall + 1) : std::numeric_limits<qint64>::max();
        qint64 lastBefore = 0;
        qint64 firstAfter = -1;
        int waited = 0;
        qint64 oldestUs = 0;
        for (const Numbered& one : handed) {
            lastBefore = one.handedUs < from ? one.handedUs : lastBefore;
            if (one.handedUs >= back && one.handedUs < next) {
                firstAfter = firstAfter < 0 ? one.handedUs : firstAfter;
                if (one.arrivedUs <= back) {
                    ++waited;
                    oldestUs = std::max(oldestUs, one.handedUs - one.arrivedUs);
                }
            }
        }
        const auto sentMeanwhile =
            std::ranges::count_if(sentAt, [&](std::int64_t at) { return at > lastBefore && at <= back; });
        stalls.append(
            u"%1: %2 sent from the last handing before it (%3 ms before it began) to its end (it lasted %4 ms); "
            u"after it %5 handed that were whole by then, the first %6, the oldest %7 ms old"_s.arg(stall + 1)
                .arg(sentMeanwhile)
                .arg(ms(from - lastBefore))
                .arg(ms(back - from))
                .arg(waited)
                .arg(firstAfter < 0 ? u"never"_s : ms(firstAfter - back) + u" ms after it"_s)
                .arg(ms(oldestUs)));
    }
    return u"never handed: %1; stalls: %2; key frames sent: %3"_s.arg(runs.isEmpty() ? u"none"_s : runs.join(u", "_s))
        .arg(stalls.join(u"; "_s))
        .arg(keyFrames.join(u" "_s));
}
} // namespace

class TestNativeVideoRealtime : public QObject {
    Q_OBJECT
private slots:
    // Each picture is handed in time: within half a picture's time at 60 a second (8 ms) of the moment it could first
    // be, the later of when it became whole and when the interface thread came back from the stall it waited out, all
    // but three at the most, counted per hold of the PC (at the end of this), and those at two places at the most (a
    // place: the late ones handed within 50 ms of its first, what one hold of the PC's makes late). The same far end;
    // three stalls of a busy 100 ms, the thread turning
    // as the program's loop does for 500 ms after each (it waits for what comes and takes it at once; QTest::qWait
    // sleeps up to 10 ms between its looks), then 3.6 s more of that loop and no stall: 5.4 s judged. At least 90
    // pictures handed in the stalls' 1.8 s, and 180 in all: shares, against a run that judged too little (112 to 114
    // handed in the stalls on the build box and the builder VMs, 107 to 114 on the Arm test PC), not a count of what
    // was lost: theHandOverKeepsUpInRealTime's count holds that, sent against handed (and test_engine_native_video's).
    // The 90 fails the mailbox of two (before 2b) at every phase of the far end's key frames: it loses each stall's
    // pictures up to the next key frame, one every 30 pictures (480 ms), and handed 34 to 79 in the stalls at 50
    // phases planted, 79 at the most, where stall 3 ends with its key frame (a builder VM and the build box,
    // 2026-11-27); 60 let it pass at 12 of 30 phases 16 ms apart. A mailbox that loses fewer passes it (one that keeps
    // only the newest loses five or six a stall). What it fails, where nothing loses a picture: a hand-over that
    // waits or works in the turn that drains (12 ms before it hands what it took), that comes behind 12 ms of work
    // queued with the drain, or behind work after each drain that the thread cannot keep up with (20 ms after half of
    // them, at a picture every 16.7 ms: late by more at each that comes during one). Each is late for a stall's whole
    // burst of six or seven, or for more (6, 112 and 25 of some 113 with three stalls, 2026-11-25). It fails too a
    // hand-over that is late at each of the three stalls, at three places: one late picture at the end of each stall's
    // burst, which the count alone lets pass (the review of 0.2.1); and a hand-over about seven times
    // slower than its own (1.35 ms more a picture, where the box's is some 0.2), which makes the last picture of a
    // burst of six late and the last two of a burst of seven: each, with the count's verdict let go, red in 20 of 20
    // runs on the build box, at three places each time (2026-11-27). Late only where seven wait (a stall at a random
    // moment has seven one time in four), it is red where all three had seven, some 1.6% of runs, if it makes one late
    // at each; and where two had, some 16%, if it makes two late at each, four (the review of 0.2.1). Six
    // times slower (1.25 ms more) is on the 8 ms edge: late only at a stall of seven, or where the drain starts late
    // (the review of 0.2.1). And it fails work of the program's that holds the interface thread again and
    // again, which no other case holds (test_engine_native_video judges by count and by the receiver's own moments, and
    // its mailbox of eight loses nothing to a hold of 25 ms; theHandOverKeepsUpInRealTime judges counts; a second
    // window's pictures may be 400 ms apart, a wish 250 ms late; test_engine_realtime has no receiver). A hold of H ms
    // makes late a picture that becomes whole in its first H - 8 ms, where one does: they come some 16 ms apart, but
    // unevenly, and in 1 of 42 holds of 24 ms none came in the first 16 (on the build box, 2026-11-27). Work once a
    // second holds the thread five times in the 5.4 s, whatever its phase, six times in some 38% of runs; 24 ms of it
    // each second, a timer of the receiver's, was red in 20 of 20 runs on the build box, at four to six places.
    // What it lets pass of such work (the review of 0.2.1): once a second, a hold of 16 ms or less in some
    // 44% of runs or more, and of 12 ms in some 87% (three of its five or six holds must make a picture late, each one
    // with a chance of (H - 8) / 16); a hold of up to 24 ms that comes less often than every 2.7 s, in most runs, not
    // in every one (two places at the most; but one that comes during a stall holds up that stall's whole burst, red by
    // the count, as 24 ms once a second held stall 1's, seven late, in 2 of its 20 runs on the build box, and so the
    // shares once a second are a little under those; the review of 0.2.1), and of up to some 35 ms in most
    // runs too (where each makes two late, the four are red); and one between every 1.8 and 2.7 s, in part (it comes
    // two or three times in the 5.4 s). It
    // passed every run with 1.8 s judged (aac05436: once a second is twice in it at the most), and was red in 17 and in
    // 14 of 20 only with five stalls, 3.0 s (the review of 0.2.1). No stall comes after the third: with
    // nine, 500 ms of the loop after each (b5363edd), the drains of stalls 4 to 9, 1.8 to 5.4 s into the case, were
    // handed late for a whole burst, at one or two stalls of the six, where nothing of the program's was late. On the
    // Arm test PC, alone: 13 of their 480 drains, 11 of them for two pictures or more, against 3 of 240 at stalls 1 to
    // 3, none for two, and 5 of 80 runs red; on the build box the same, more often (the review of 0.2.1).
    // Those drains were the PC's, the thread on a slow core: on the build box, the same build run after run, held to
    // its fast cores or not (2026-11-27), the interface thread ended stalls 4 to 9 on a slow core in 223 of 240 where
    // it was not held, and every late drain was there (15, 6 of 40 runs red); held, or with Windows' power throttling
    // of the process's speed turned off, it ended all 360 on a fast core, and no drain was late; stalls 1 to 3 ended on
    // a fast core in every run. The PC alone, counted as late drains and holds of the thread, not as single late
    // pictures: on the Arm test PC, alone, in the 320 runs of this case's first 1.8 s (at fab83b75, 31a0dcd5, aac05436
    // and b5363edd, 2026-11-27), 10 of the 960 drains were handed late, one of them for two pictures and one for
    // three; between them 16 holds made a picture late, one in some 27 s looked at, one of them two; and in the 80
    // runs of b5363edd, in the 3.0 s of the loop after their third stall (their later drains left out, some 0.6 s of
    // it), 7 holds, one in some 27 s of the loop looked at, one of them three (a hold of 48 ms). Judged as this case
    // judges, none of the 320 runs is red; from those counts, if independent, some 0.3% of runs would be, 2 to 3% of
    // the Arm release legs (eight first runs each). By leg, 0.01 to 0.6% of runs; and half of it is two places that
    // make four late, which rests on the two of the 33 that made three late (the drain and the hold of 48 ms; the
    // review of 0.2.1). The program's own: on the build box with a whole build beside it (the asan build
    // of every target from nothing, eight at once below normal priority, 2026-11-27), 2.2 ms at the latest in 30
    // sessions, a stall's burst handed one after the other; on the Arm test PC, alone, in the debug build, 7.6 ms twice
    // in ten runs, each time one picture between the stalls (a run of 522bfa1a there, 2026-11-25), which a verdict of
    // none late would have left 0.4 ms of room. Judged in a process's first native session, and red where it is not: a
    // process's later sessions were up to 3 ms later in the review of 0.2.1, and beside that build 0.8 ms
    // at the most.
    // Counted per hold of the PC (A1): the Arm leg of 2026-12-12, in the debug build with real windows, run alone, was
    // red by the count of all and green by the places: within stall 1's drain the thread was held, its handings 2.4 to
    // 14 ms apart where a hand-over takes well under one (the receiver's drain hands what it took one after the other,
    // and this case's handler only notes and pushes each), and the five behind it were late, the latest 31.2 ms, at one
    // place. A hold in a drain makes late the rest of a burst, which waited together; in the loop, where the pictures
    // come one at a time, each late one is some 16 ms more of a hold. So where one stall's drain is the only one late,
    // its late ones count as one (a place is at a drain where its first late picture waited through the stall, whole
    // before its end); everywhere else each counts as before. What the count of all failed and this lets pass: a hold
    // of the program's that comes once, at one stall's drain, and nowhere else, which is the PC's own hold there by
    // every mark this case has (24 ms once a second held stall 1's seven in 2 of its 20 runs on the build box, and was
    // red at four to six places in all 20). Late at two drains, or at more places, the pictures count one each: a
    // hand-over too slow for a burst, late only at the stalls where seven wait, is red where two had seven and it made
    // two late at each, as before; and so are two holds in the loop that make two late each. Planted on a builder VM in
    // the debug build (2026-12-12): a hold of 30 ms after the second picture of stall 1's drain, six late at one place,
    // red by the count of all, is green; the hand-over's 12 ms wait in the turn that drains, its 1.35 ms more a
    // picture, 24 ms once a second, 45 ms every 2 s from stall 1's drain on and 25 ms at every drain stay red (339, 5,
    // 5, 4 and 15 counted).
    void eachPictureIsHandedOverInTime()
    {
        QVERIFY2(!aSessionBefore, "judged in a process's first native session only, and another came before it: run "
                                  "it first, or by itself");
        aSessionBefore = true;
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(16);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        auto made = engine::Gpu::create({.software = true, .packetTaken = {}});
        QVERIFY(made);
        auto gpu = std::move(made).value();
        auto scene = gpu->makeScene({});
        auto& stream = scene->add(1, engine::Codec::H264);
        stream.shownAt({1280, 720}, engine::Importance::ShownLarge);
        struct Handed {
            qint64 arrivedUs = 0;
            qint64 handedUs = 0;
        };
        QList<Handed> handed;
        connect(live.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                handed.append({picture.arrivedUs, base::steadyNowUs()});
                stream.push(
                    {std::as_bytes(std::span(picture.data.constData(), static_cast<std::size_t>(picture.data.size()))),
                     picture.arrivedUs, picture.keyFrame});
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(stream.stats().decoded >= 30, 20000);
        QCOMPARE(live->transport(), u"webrtc"_s);
        // The thread's own loop, as the program's, for `ms`.
        const auto turnFor = [](qint64 ms) {
            QTimer turning;
            turning.start(5);
            const QDeadlineTimer until(ms, Qt::PreciseTimer);
            while (!until.hasExpired()) {
                QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        turnFor(500);
        const qsizetype from = handed.size();
        QList<qint64> backUs;
        for (int stall = 0; stall < 3; ++stall) {
            const qint64 until = base::steadyNowUs() + 100'000;
            while (base::steadyNowUs() < until) {
            }
            backUs.append(base::steadyNowUs());
            turnFor(500);
        }
        // (Then the program's loop, and no stall: what holds the thread again and again shows there, and no drain.)
        const qsizetype inTheStalls = handed.size() - from;
        const qint64 loopFromUs = base::steadyNowUs();
        turnFor(3'600);
        live->close();
        // Half a picture's time at 60 a second; and the span within which one hold of the PC's makes pictures late.
        constexpr qint64 inTimeUs = 8'000;
        constexpr qint64 oneHoldUs = 50'000;
        qint64 latest = 0;
        qsizetype worst = -1;
        qsizetype late = 0;
        qint64 firstLateUs = 0;
        qint64 spanUs = 0; // (from the first late one's handing to the last's: they are handed in order)
        qsizetype places = 0;
        qint64 placeUs = 0; // (the handing of the first late one of the place)
        // (The places at a stall's drain, whose first late one waited through the stall, and the late ones there.)
        qsizetype drains = 0;
        qsizetype lateAtDrains = 0;
        bool atADrain = false;
        QStringList lateOnes;
        const QString oneLate = u"picture %1 %2 us late, handed %3 us after the first late one (place %4%5)"_s;
        // (For each stall, when the first picture was handed after its end, and how many late after it until the next
        // stall or the loop; and how many late in the loop.)
        QList<qint64> firstAfterUs(backUs.size(), -1);
        QList<qsizetype> lateAfter(backUs.size() + 1, 0);
        qsizetype lateInTheLoop = 0;
        for (qsizetype at = from; at < handed.size(); ++at) {
            const Handed& one = handed.at(at);
            qint64 dueUs = one.arrivedUs;
            qsizetype ended = 0;
            for (const qint64 back : std::as_const(backUs)) {
                dueUs = back <= one.handedUs ? std::max(dueUs, back) : dueUs;
                ended += back <= one.handedUs ? 1 : 0;
            }
            if (ended > 0 && firstAfterUs.at(ended - 1) < 0) {
                firstAfterUs[ended - 1] = one.handedUs - backUs.at(ended - 1);
            }
            const qint64 tookUs = one.handedUs - dueUs;
            if (tookUs > inTimeUs) {
                if (one.handedUs >= loopFromUs) {
                    ++lateInTheLoop;
                } else {
                    ++lateAfter[ended];
                }
                firstLateUs = late == 0 ? one.handedUs : firstLateUs;
                spanUs = one.handedUs - firstLateUs;
                if (places == 0 || one.handedUs - placeUs > oneHoldUs) {
                    ++places;
                    placeUs = one.handedUs;
                    atADrain = dueUs > one.arrivedUs;
                    drains += atADrain ? 1 : 0;
                }
                lateAtDrains += atADrain ? 1 : 0;
                ++late;
                const QString where = atADrain ? u", at a stall's drain"_s : QString();
                lateOnes.append(oneLate.arg(at - from).arg(tookUs).arg(spanUs).arg(places).arg(where));
            }
            if (tookUs > latest) {
                latest = tookUs;
                worst = at - from;
            }
        }
        const qsizetype pictures = handed.size() - from;
        // (Counted per hold of the PC: where one stall's drain is the only one late, its late ones are one.)
        const qsizetype counted = drains == 1 ? late - lateAtDrains + 1 : late;
        qInfo() << "pictures:" << pictures << "the latest handed" << latest << "us after it could be (picture" << worst
                << "); over 8 ms:" << late << "at" << places << "places," << drains << "of them at a stall's drain,"
                << counted << "counted per hold; the first and the last" << spanUs
                << "us apart:" << lateOnes.join(u"; "_s);
        QStringList stalls;
        for (qsizetype stall = 0; stall < backUs.size(); ++stall) {
            stalls.append(u"%1: the first handed %2 after its end, %3 late after it"_s.arg(stall + 1)
                              .arg(firstAfterUs.at(stall) < 0 ? u"never"_s : ms(firstAfterUs.at(stall)) + u" ms"_s)
                              .arg(lateAfter.at(stall + 1)));
        }
        qInfo() << "stalls:" << stalls.join(u"; "_s) << "- late before the first ended:" << lateAfter.at(0)
                << "- in the loop's 3.6 s after them:" << lateInTheLoop << "of" << handed.size() - from - inTheStalls;
        QVERIFY2(inTheStalls >= 90, qPrintable(u"only %1 handed in the stalls' 1.8 s"_s.arg(inTheStalls)));
        QVERIFY2(pictures >= 180, qPrintable(u"only %1 handed in 5.4 s"_s.arg(pictures)));
        const QString words = u"%1 of %2 pictures handed more than 8 ms after they could be, %3 counted per hold of "
                              u"the PC (where one stall's drain is the only one late, its late ones as one), the "
                              u"latest %4 us"_s;
        QVERIFY2(counted <= 3, qPrintable(words.arg(late).arg(pictures).arg(counted).arg(latest)));
        const QString apart = u"pictures handed more than 8 ms late at %1 places (a place: those handed within 50 ms "
                              u"of its first), where two holds of the PC's make two at the most: %2"_s;
        QVERIFY2(places <= 2, qPrintable(apart.arg(places).arg(lateOnes.join(u"; "_s))));
    }
    // M6 increment 2b (design 3.2, M1, F1), the case as 0.2.0 shipped it (aStallOfAHundredMsLosesNoPicture then), in
    // all it judges: the mailbox holds as many pictures as the engine lets wait, eight, so that a stall of the
    // interface thread of up to about 130 ms with the engine's queue empty loses nothing, and the hand-over after it
    // keeps up with what the far end goes on sending. Janus sends from a thread of its own at 60 a second into a
    // stream that decodes; the Qt loop is stalled by a busy 100 ms, three times, with half a second between: every
    // picture sent meanwhile reaches the stream (at most the two in flight at the edges missing), and the stream drops
    // none behind. A program that hands over too late for the far end, which does not wait for it (a wait or work of
    // 150 ms after a burst, 30 ms of work queued with each drain), loses pictures here. (Before 2b: the mailbox held
    // two, and at the third threw them away and waited for the next key frame, half a second of pictures here.)
    // Where the pictures went is said in its info and in the FAIL! line of its count, stage by stage, and judged by
    // nothing: sent, made whole by the receiver, let go by its mailbox, handed, and the stream's pushed, decoded,
    // refused and dropped; the key frames the receiver asked for and the far end heard; the numbers never handed (each
    // picture carries the number it is sent as, FilmSender::numbered), when the first of each run was sent among the
    // stalls, and whether the run waited for a key frame; and for each stall, what the far end sent from the last
    // handing before it to its end (what the mailbox had to hold, but for a picture in flight at either edge), and
    // what was handed after it. Each stall begins in the turn in which a picture is handed, the thread turning as the
    // program's loop does until one is (waiting for what comes and taking it at once), and so for 500 ms before the
    // first and between the others: what the mailbox holds after a stall is what came during it, in the rest of that
    // turn (up to 11.4 ms on the Arm test PC), and a picture in flight at the handing (sent before it and made whole
    // after it: one more). With QTest::qWait between the stalls, which looks, sleeps up to 10 ms (on Windows some 15.6)
    // and returns after a sleep without a last look, and QTRY's waits before the first, what became whole in their last
    // 18 to 43 ms waited through the stall too, nine where the mailbox holds eight (once eight sent and one in flight),
    // and the mailbox let all go by its rule: 4 of 80 runs on the Arm test PC, alone, at fab83b75, and 1 of 20 on the
    // build box. Turning as the program does, 160 of 160 there at 31a0dcd5: six or seven waiting at a stall (five once,
    // and eight once, seven sent and one in flight), the oldest 106.8 ms. But stall 1 still followed QTRY's waits, and
    // began at the handing of a picture that could be whole already: seven or eight waited at it in 33 of 80 runs
    // there, and in 36 of 80 at aac05436 (eight three times), against 7 of 320 at stalls 2 and 3, so stall 1 was a
    // random moment of the loop or worse; now it too follows 500 ms of the program's loop (the review of
    // 0.2.1). A stall that begins at a handing is the most lenient moment of the program's loop: the next
    // picture comes some 16 ms later, so a stall of 100 ms lets six wait (at a random moment, seven one time in four),
    // and leaves some 44 ms, less that rest of a turn, before a ninth. So this case does not hold the mailbox's eight,
    // nor a first drain that comes late after a stall: test_engine_native_video holds those by count
    // (aStallOfAHundredMsLosesNoPicture: stalls of six, eight and nine, all handed in the thread's first turn back),
    // and eachPictureIsHandedOverInTime above by the clock (a stall's burst handed more than 8 ms late at two stalls or
    // more; at one alone, it counts as one hold of the PC's), whose stalls begin at a random moment of the loop (the
    // review of 0.2.1).
    void theHandOverKeepsUpInRealTime()
    {
        aSessionBefore = true;
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(16);
        FilmSender& film = janus.film();
        film.numbered = true;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        auto made = engine::Gpu::create({.software = true, .packetTaken = {}});
        QVERIFY(made);
        auto gpu = std::move(made).value();
        auto scene = gpu->makeScene({});
        auto& stream = scene->add(1, engine::Codec::H264);
        stream.shownAt({1280, 720}, engine::Importance::ShownLarge);
        QList<Numbered> handed;
        connect(live.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                const auto size = static_cast<std::size_t>(picture.data.size());
                handed.append(
                    {FilmSender::numberIn(picture.data.constData(), size), picture.arrivedUs, base::steadyNowUs()});
                stream.push(
                    {std::as_bytes(std::span(picture.data.constData(), size)), picture.arrivedUs, picture.keyFrame});
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(stream.stats().decoded >= 30, 20000);
        QCOMPARE(live->transport(), u"webrtc"_s);
        // (Before the first stall as between the others: after QTRY's waits, the handing it began at could be of a
        // picture already whole.)
        turnUntil(500, [] { return false; });
        const int sentBefore = film.sent;
        const qsizetype handedBefore = handed.size();
        const engine::Stats statsBefore = stream.stats();
        const std::uint64_t droppedBefore = statsBefore.droppedBehind;
        const quint64 wholeBefore = core::WebRtcReceiver::picturesMadeWhole();
        const quint64 letGoBefore = live->picturesLetGo();
        const quint64 askedBefore = asked();
        const int heardBefore = janus.keyFrameAsks;
        QList<qint64> fromUs;
        QList<qint64> backUs;
        for (int stall = 0; stall < 3; ++stall) {
            // (The stall begins at a handing, the thread turning as the program's loop does until one comes.)
            const qsizetype seen = handed.size();
            QVERIFY2(turnUntil(hangMs, [&] { return handed.size() > seen; }), "hung: no picture handed in 10 s");
            fromUs.append(base::steadyNowUs());
            const qint64 until = fromUs.last() + 100'000;
            while (base::steadyNowUs() < until) {
            }
            backUs.append(base::steadyNowUs());
            turnUntil(500, [] { return false; });
        }
        const int sent = film.sent - sentBefore;
        const auto got = static_cast<int>(handed.size() - handedBefore);
        const std::uint64_t dropped = stream.stats().droppedBehind - droppedBefore;
        const quint64 whole = core::WebRtcReceiver::picturesMadeWhole() - wholeBefore;
        const quint64 letGo = live->picturesLetGo() - letGoBefore;
        const quint64 askedNow = asked() - askedBefore;
        const int heard = janus.keyFrameAsks - heardBefore;
        live->close();
        // (What the stream has been handed is decoded meanwhile: a second at the most for it to be done, then said.)
        const auto engineDone = [&] {
            const engine::Stats now = stream.stats();
            return now.decoded + now.droppedBehind + now.refused >= now.pushed;
        };
        const bool engineThrough = turnUntil(hangMs, engineDone);
        const engine::Stats statsAfter = stream.stats();
        const QString stages =
            u"made whole %1 (%2 sent and never made whole: lost on the way, or put aside after a loss until a key "
            u"frame), let go by the mailbox %3, handed %4; the stream: pushed %5, decoded %6, refused %7, dropped %8; "
            u"key frames asked %9, heard %10"_s.arg(whole)
                .arg(static_cast<qint64>(sent) - static_cast<qint64>(whole))
                .arg(letGo)
                .arg(got)
                .arg(statsAfter.pushed - statsBefore.pushed)
                .arg(statsAfter.decoded - statsBefore.decoded)
                .arg(statsAfter.refused - statsBefore.refused)
                .arg(statsAfter.droppedBehind - statsBefore.droppedBehind)
                .arg(askedNow)
                .arg(heard);
        const QString where =
            stages + u"; "_s +
            missedAndStalls(handed, handedBefore, sentBefore, film.sentAt(), film.keyFramesSent(), fromUs, backUs);
        qInfo() << "sent:" << sent << "handed:" << got << "dropped behind:" << dropped << "-" << where;
        QVERIFY2(sent >= 60, qPrintable(u"only %1 sent in some 1.8 s"_s.arg(sent)));
        QVERIFY2(got >= sent - 2, qPrintable(u"%1 sent, %2 handed: %3"_s.arg(sent).arg(got).arg(where)));
        QCOMPARE(dropped, std::uint64_t{0});
        // (Outside review of 0.2.1, 5.6: two sent to it at its two ends may be on their way, but none in between is
        // missing, handed twice or out of turn, whatever the count above lets through; and the stream decoded all it
        // was handed, refusing none.)
        for (qsizetype at = handedBefore + 1; at < handed.size(); ++at) {
            const QString out = u"picture %1 handed after %2: %3"_s;
            QVERIFY2(handed[at].number == handed[at - 1].number + 1,
                     qPrintable(out.arg(handed[at].number).arg(handed[at - 1].number).arg(where)));
        }
        QVERIFY2(engineThrough, qPrintable(u"hung: the stream had not decoded what it was handed in 10 s: "_s + where));
        QCOMPARE(statsAfter.refused, statsBefore.refused);
        // (As it stands once everything handed is through, not as of the sample above: a picture the stream dropped
        // after that sample would make `engineDone` true without failing it. The outside re-check of 0.2.1, 5.6.)
        QVERIFY2(statsAfter.droppedBehind == droppedBefore,
                 qPrintable(u"the stream dropped %1 pictures behind, after the stalls as well: "_s.arg(
                                statsAfter.droppedBehind - droppedBefore) +
                            where));
    }
    // 0.2.0's aSecondWindowDoesNotFreezeTheFirst, by the clock (M6 2b, design 3.2, M2): a window that joins a shared
    // connection asks for a key frame, and neither that nor its opening and closing holds up the window that was there.
    // Janus sends freely at the film's own 15 a second, whose key frames are 2 s apart, and answers no request for one;
    // a second window opens, four times, 700 ms apart: the first window's pictures are made whole, and handed, never
    // more than 400 ms apart (six pictures' time). What it fails that no count does: an opening or a closing that holds
    // the interface thread or the drain a while (a blocking call into the library as a window joins), which a far end
    // that does not wait makes a loss of in use. Whether a picture of the first window goes missing at all is
    // test_engine_native_video's (aSecondWindowDoesNotFreezeTheFirst, by the pictures' numbers). (0.2.0 held the time
    // between pictures made whole; the time between pictures handed is held as well.)
    void aSecondWindowHoldsUpNothingOfTheFirst()
    {
        aSessionBefore = true;
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(67);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto first = source.open({});
        QList<qint64> wholeUs;
        QList<qint64> handedUs;
        connect(first.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                wholeUs.append(picture.arrivedUs);
                handedUs.append(base::steadyNowUs());
            }
        });
        QVERIFY2(turnUntil(15'000, [&] { return wholeUs.size() >= 4; }), "hung: fewer than 4 pictures in 15 s");
        QCOMPARE(first->transport(), u"webrtc"_s);
        const qsizetype from = wholeUs.size();
        int secondPictures = 0;
        qint64 lastClosedUs = 0;
        for (int round = 0; round < 4; ++round) {
            auto second = source.open({});
            connect(second.get(), &core::Live::pictureCame, this,
                    [&](const core::Live::Picture& picture) { secondPictures += picture.h264 ? 1 : 0; });
            turnUntil(700, [] { return false; });
            second->close();
            lastClosedUs = base::steadyNowUs();
        }
        // (The first window is kept open until it has a picture made whole and handed after the last closing, so that
        // the gap across that closing is one of those held below: one that froze it for good after the last closing,
        // its 30 pictures had before, passed with no gap measured across the freeze. Outside review of 0.2.1, 5.6.)
        const auto afterTheLast = [&] { return !wholeUs.isEmpty() && wholeUs.last() > lastClosedUs; };
        QVERIFY2(turnUntil(hangMs, afterTheLast),
                 "the first window had no picture after the last second window closed, in 10 s: it froze");
        first->close();
        const qsizetype pictures = wholeUs.size() - from;
        const qint64 longestWhole = longestGap(wholeUs, from);
        const qint64 longestHanded = longestGap(handedUs, from);
        qInfo() << "pictures:" << pictures << "the longest gap made whole" << longestWhole << "us, handed"
                << longestHanded << "us; pictures of the second windows:" << secondPictures;
        QVERIFY2(pictures >= 30, qPrintable(u"only %1 pictures"_s.arg(pictures)));
        const QString apart = u"the first window's pictures were %1 %2 ms apart"_s;
        QVERIFY2(longestWhole <= 400'000, qPrintable(apart.arg(u"made whole"_s).arg(longestWhole / 1000)));
        QVERIFY2(longestHanded <= 400'000, qPrintable(apart.arg(u"handed"_s).arg(longestHanded / 1000)));
        QVERIFY(secondPictures > 0);
    }
    // 0.2.0's aWishIsAskedOnceThePaceHasPassedAlsoWhereNothingComes, by the clock (2c, the second reading, L3): a wish
    // the pace refused is asked once the pace has passed also where the far end sends nothing meanwhile, by a timer,
    // and in time: the receiver decides to ask it no later than a quarter of a second after the pace since the newest
    // asking is over (its timer is set for what is left of the pace), and the far end hears it within 1.6 s of the
    // window's opening, as 0.2.0 held. What it fails that no moment does: a timer set too long (twice what is left:
    // some 350 ms late), and an asking that reaches the far end late. That the wish is refused as the window opens, and
    // asked no sooner than the pace allows, is test_engine_native_video's. (Where the PC held this thread past the pace
    // before the third window opened, the round tells nothing and is made again, five at the most.)
    void aWishWhereNothingComesIsAskedInTime()
    {
        aSessionBefore = true;
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(67);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto first = source.open({});
        int firstPictures = 0;
        connect(first.get(), &core::Live::pictureCame, this,
                [&](const core::Live::Picture& picture) { firstPictures += picture.h264 ? 1 : 0; });
        QVERIFY2(turnUntil(15'000, [&] { return firstPictures >= 4; }), "hung: fewer than 4 pictures in 15 s");
        janus.sendPictures = false;
        turnUntil(200, [] { return false; }); // (what was on its way comes in)
        bool told = false;
        QStringList untold;
        for (int round = 1; round <= 5 && !told; ++round) {
            const auto paceOver = [&] { return base::steadyNowUs() - asksSince(asked() - 1).value(0) >= paceUs; };
            QVERIFY2(turnUntil(hangMs, paceOver), "hung: the receiver went on asking for a key frame for 10 s");
            const int heard = janus.keyFrameAsks;
            const quint64 beforeTheSecond = asked();
            auto second = source.open({});
            QVERIFY2(turnUntil(hangMs, [&] { return asked() > beforeTheSecond; }),
                     "hung: in 10 s, the second window's wish was not asked");
            const quint64 beforeTheThird = asked();
            const qint64 newestUs = asksSince(beforeTheThird - 1).value(0);
            const quint64 packetsAtTheThird = core::WebRtcReceiver::packetsCame();
            auto third = source.open({});
            const qint64 openedUs = base::steadyNowUs();
            if (openedUs - newestUs >= paceUs) {
                untold.append(
                    u"round %1: the third opened %2 us after the newest asking"_s.arg(round).arg(openedUs - newestUs));
                continue;
            }
            // (The wait ends as a packet comes as well: a key frame late on its way clears the wish rightly, nothing is
            // asked then by a far end that is silent, and the round tells nothing; made again, not a hang. The outside
            // re-check of 0.2.1, n5.5d.)
            const auto askedAndHeard = [&] { return asked() > beforeTheThird && janus.keyFrameAsks >= heard + 2; };
            const auto overtaken = [&] { return core::WebRtcReceiver::packetsCame() != packetsAtTheThird; };
            QVERIFY2(turnUntil(hangMs, [&] { return overtaken() || askedAndHeard(); }),
                     "hung: in 10 s, the third window's wish was not asked (forgotten), or the far end missed it");
            // (Heard when the far end heard it, by its own stamp, not when this thread looked; and only where no packet
            // came meanwhile, of a picture late on its way: one that is not whole, as one whole, asks the wish where
            // the timer did not, and then the round tells nothing. Outside review of 0.2.1, 5.6; the outside re-check
            // of 0.2.1, n5.5d: the packets are counted, not the pictures made whole.)
            const qint64 heardUs = janus.keyFrameAskHeardUs;
            if (overtaken()) {
                untold.append(u"round %1: a packet came while the third's wish waited"_s.arg(round));
                continue;
            }
            const qint64 lateUs = asksSince(beforeTheThird).value(0) - (newestUs + paceUs);
            qInfo() << "round" << round << "- the third's wish asked" << lateUs << "us after the pace, heard"
                    << heardUs - openedUs << "us after its opening";
            const QString late = u"the third window's wish was asked %1 us after the pace was over"_s;
            QVERIFY2(lateUs <= wishLateUs, qPrintable(late.arg(lateUs)));
            const QString heardLate = u"the far end heard the third window's wish %1 us after it opened"_s;
            QVERIFY2(heardUs - openedUs <= 1'600'000, qPrintable(heardLate.arg(heardUs - openedUs)));
            told = true;
        }
        QVERIFY2(told, qPrintable(u"no round told: "_s + untold.join(u"; "_s)));
        first->close();
    }
    // 0.2.0's aWishThePaceRefusedIsAskedOnceThePaceHasPassed, by the clock (2b, after its reading): a window's wish
    // that the pace refused is asked once the pace has passed, and the far end's answer reaches that window long before
    // the film's own next key frame, 2 s off: its first picture within 1.2 s of its opening, as 0.2.0 held; and where
    // it was asked (a key frame of the film's may come first and answer it), no later than a quarter of a second after
    // the pace. What it fails that no number does: a wish asked late, an answer that reaches the window late. That the
    // wish is refused within the pace, asked no sooner, and that the window's first picture is no later than the
    // answer, is test_engine_native_video's. (Where the PC held this thread past the pace before the third window
    // opened, the round tells nothing and is made again, five at the most.)
    void aWishThePaceRefusedIsAnsweredInTime()
    {
        aSessionBefore = true;
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(67);
        janus.answersKeyFrameRequests = true;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto first = source.open({});
        int firstPictures = 0;
        connect(first.get(), &core::Live::pictureCame, this,
                [&](const core::Live::Picture& picture) { firstPictures += picture.h264 ? 1 : 0; });
        QVERIFY2(turnUntil(15'000, [&] { return firstPictures >= 4; }), "hung: fewer than 4 pictures in 15 s");
        bool told = false;
        QStringList untold;
        for (int round = 1; round <= 5 && !told; ++round) {
            bool secondShown = false;
            qint64 thirdFirstUs = 0;
            const auto paceOver = [&] { return base::steadyNowUs() - asksSince(asked() - 1).value(0) >= paceUs; };
            QVERIFY2(turnUntil(hangMs, paceOver), "hung: the receiver went on asking for a key frame for 10 s");
            auto second = source.open({});
            connect(second.get(), &core::Live::pictureCame, this,
                    [&](const core::Live::Picture& picture) { secondShown = secondShown || picture.h264; });
            QVERIFY2(turnUntil(hangMs, [&] { return secondShown; }), "hung: the second window had no picture in 10 s");
            const quint64 beforeTheThird = asked();
            const qint64 newestUs = asksSince(beforeTheThird - 1).value(0);
            auto third = source.open({});
            const qint64 openedUs = base::steadyNowUs();
            connect(third.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
                if (picture.h264 && thirdFirstUs == 0) {
                    thirdFirstUs = base::steadyNowUs();
                }
            });
            if (openedUs - newestUs >= paceUs) {
                untold.append(
                    u"round %1: the third opened %2 us after the newest asking"_s.arg(round).arg(openedUs - newestUs));
                continue;
            }
            QVERIFY2(turnUntil(hangMs, [&] { return thirdFirstUs != 0; }),
                     "hung: the third window had no picture in 10 s");
            const QList<qint64> askings = asksSince(beforeTheThird);
            const qint64 tookUs = thirdFirstUs - openedUs;
            qInfo() << "round" << round << "- the third's first picture" << tookUs << "us after its opening; asked"
                    << (askings.isEmpty() ? -1 : askings.first() - (newestUs + paceUs)) << "us after the pace";
            const QString slow = u"the third window's first picture came %1 us after it opened"_s;
            QVERIFY2(tookUs <= 1'200'000, qPrintable(slow.arg(tookUs)));
            if (!askings.isEmpty()) {
                const qint64 lateUs = askings.first() - (newestUs + paceUs);
                const QString late = u"the third window's wish was asked %1 us after the pace was over"_s;
                QVERIFY2(lateUs <= wishLateUs, qPrintable(late.arg(lateUs)));
            }
            told = true;
        }
        QVERIFY2(told, qPrintable(u"no round told: "_s + untold.join(u"; "_s)));
        first->close();
    }
};
QTEST_GUILESS_MAIN(TestNativeVideoRealtime)
#include "test_native_video_realtime.moc"
