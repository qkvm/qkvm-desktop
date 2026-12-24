#include "janus_by_hand.h"
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QFile>
#include <QHostAddress>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUdpSocket>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <qkvm/base/clock.h>
#include <qkvm/core/kvmd_live.h>
#include <qkvm/core/kvmd_webrtc.h>
#include <qkvm/core/video_diagnostics.h>
#include <qkvm/core/webrtc_receiver.h>
#include <qkvm/engine/gpu.h>
#include <qkvm/engine/scene.h>
#include <thread>
#include <vector>

using namespace Qt::StringLiterals;
using namespace qkvm;
using namespace qkvm::core::testing;

namespace {
// How long a wait of these cases may take before it is taken to hang. It is never a verdict on what the program did:
// a case that comes to it says that it hung.
constexpr int hangMs = 10'000;

// The thread's own loop, as the program's: it waits for what comes and takes it at once (QTest::qWait sleeps up to
// 10 ms between its looks), until `done`, or until `ms` have gone (a hang). A timer of its own keeps it turning where
// nothing else comes. True where done.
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

// A picture of the far end's as a window was handed it: the number it was sent as (FilmSender::numbered), when it
// became whole (Live::Picture::arrivedUs) and when it was handed.
struct Handed {
    qint64 number = -1;
    qint64 arrivedUs = 0;
    qint64 handedUs = 0;
};

// Whether `live` let a picture go since it stood at `from` (Live::picturesLetGo, as it stands).
std::function<bool()> lostFrom(const core::Live& live, quint64 from)
{
    return [&live, from] { return live.picturesLetGo() != from; };
}

// A Comet's pace of asking for a key frame (webrtc_receiver.cpp, cometPace): twice a second at most.
constexpr qint64 paceUs = 500'000;

// The receiver's moments of deciding to ask for a key frame (WebRtcReceiver::keyFrameAsks), from the `from`th on, on
// its own clock: the moments its pace counts from. Empty where more than it keeps came since.
QList<qint64> asksSince(quint64 from)
{
    const core::WebRtcReceiver::KeyFrameAsks asks = core::WebRtcReceiver::keyFrameAsks();
    const auto kept = static_cast<quint64>(asks.atUs.size());
    if (asks.count < from || asks.count - from > kept) {
        return {};
    }
    return asks.atUs.mid(static_cast<qsizetype>(kept - (asks.count - from)));
}

// Where two of these moments are closer than the pace, what is said of them; empty where none is.
QString paceBroken(const QList<qint64>& atUs)
{
    for (qsizetype at = 1; at < atUs.size(); ++at) {
        if (atUs.at(at) - atUs.at(at - 1) < paceUs) {
            return u"asked %1 us after the asking before, within the pace"_s.arg(atUs.at(at) - atUs.at(at - 1));
        }
    }
    return {};
}

QString said(const QList<qint64>& numbers)
{
    QStringList all;
    for (const qint64 number : numbers) {
        all.append(QString::number(number));
    }
    return u"["_s + all.join(u' ') + u"]"_s;
}

// The far end taken in hand (FilmSender::sendBelow): its pictures let go a number at a time, each step ended by what
// the receiver made whole (its count, WebRtcReceiver::picturesMadeWhole, said only once it asked for the drain that
// hands them), and then by a call queued behind that drain. So what the mailbox is given is what the case let go,
// however slow the PC; what was handed by the time that call ran was handed in the drain's own turn; and a time is
// there only to stop a hang.
class InHand {
public:
    InHand(FilmSender& film, const QList<Handed>& handed) : m_film(film), m_handed(handed) {}

    struct Step {
        qint64 first = 0;      // the number of the first let go
        qint64 count = 0;      // how many
        qsizetype from = 0;    // where what was handed of them begins in the window's list
        qsizetype byThen = 0;  // and where that list stood when the call queued behind their drain ran
        QList<qint64> numbers; // the numbers handed in between, in the order handed
    };

    // From a far end that sent freely: the film's next key frame, and nothing after it (FilmSender::keyFrameThenHold),
    // until that key frame is handed (what was sent before it may have been let go of, while the PC kept the interface
    // thread: a key frame is kept whatever waits).
    bool takeInHand()
    {
        m_film.keyFrameThenHold = true;
        const bool done = turnUntil(hangMs, [this] {
            const qint64 below = m_film.sendBelow;
            return below >= 0 && !m_handed.isEmpty() && m_handed.last().number == below - 1;
        });
        if (!done) {
            m_hung = u"hung: the far end's key frame, sent to take it in hand, was not handed in %1 s (it sent %2)"_s
                         .arg(hangMs / 1000)
                         .arg(m_film.sent.load());
        }
        return done;
    }
    // Lets `count` more go. `away`: with this thread away from its loop (a busy wait, as a thread busy elsewhere) until
    // the receiver has made them all whole; otherwise turning as the program's does. The step ends sooner where `lost`
    // says the program let a picture go (a loss of its own count ends it as soon as it comes: a run lost is followed by
    // nothing made whole up to a key frame, and would otherwise only end as a hang). `letGoUs` and `wholeUs`, where
    // given: one at a time, each let go only once the one before was made whole, and the moments of both said (on the
    // steady clock: each picture became whole after its first and before its second).
    bool letGo(qint64 count, bool away, Step& step, const std::function<bool()>& lost = {},
               std::vector<qint64>* letGoUs = nullptr, std::vector<qint64>* wholeUs = nullptr)
    {
        step = {};
        step.first = m_film.sendBelow;
        step.count = count;
        step.from = m_handed.size();
        const quint64 whole = core::WebRtcReceiver::picturesMadeWhole();
        const auto madeWhole = [whole] { return core::WebRtcReceiver::picturesMadeWhole() - whole; };
        const QDeadlineTimer until(hangMs, Qt::PreciseTimer);
        const auto wait = [&](quint64 made) {
            const auto over = [&] { return madeWhole() >= made || (lost && lost()); };
            if (away) {
                while (!over() && !until.hasExpired()) {
                    std::this_thread::yield();
                }
                return over();
            }
            return turnUntil(hangMs, over);
        };
        bool done = true;
        if (letGoUs != nullptr && wholeUs != nullptr) {
            for (qint64 one = 0; one < count && done && !(lost && lost()); ++one) {
                letGoUs->push_back(base::steadyNowUs());
                m_film.sendBelow = step.first + one + 1;
                done = wait(static_cast<quint64>(one) + 1);
                wholeUs->push_back(base::steadyNowUs());
            }
        } else {
            m_film.sendBelow = step.first + count;
            done = wait(static_cast<quint64>(count));
        }
        if (!done) {
            m_hung = u"hung: the receiver made %1 of the %2 pictures let go whole in %3 s, the far end sent %4"_s;
            m_hung = m_hung.arg(madeWhole()).arg(count).arg(hangMs / 1000).arg(m_film.sent - step.first);
            return false;
        }
        // (Its context goes with this step: a call that has not run by then never does.)
        QObject behind;
        qsizetype byThen = -1;
        QMetaObject::invokeMethod(&behind, [&] { byThen = m_handed.size(); }, Qt::QueuedConnection);
        if (!turnUntil(hangMs, [&] { return byThen >= 0; })) {
            m_hung = u"hung: a call queued behind the receiver's drain had not run in %1 s"_s.arg(hangMs / 1000);
            return false;
        }
        step.byThen = byThen;
        for (qsizetype at = step.from; at < byThen; ++at) {
            step.numbers.append(m_handed.at(at).number);
        }
        return true;
    }
    // The numbers from `first`, `count` of them.
    static QList<qint64> run(qint64 first, qint64 count)
    {
        QList<qint64> numbers;
        for (qint64 number = first; number < first + count; ++number) {
            numbers.append(number);
        }
        return numbers;
    }
    QString hung() const { return m_hung; }

private:
    FilmSender& m_film;
    const QList<Handed>& m_handed;
    QString m_hung;
};
} // namespace

class TestNativeVideo : public QObject {
    Q_OBJECT
private slots:
    // M-D4. libdatachannel calls the receiver's mailbox on its own thread while holding a lock of
    // its own; the program must never call into the library while holding a mailbox lock, or each
    // thread can wait for the other for good. The seam counts every such call, from the answer made
    // when gathering ends to the key requests: here sixteen at every turn of a timer of a millisecond,
    // against pictures sent up to 60 times a second, with a watchdog on the Qt loop, until more than
    // 30,000 requests and 1,800 pictures were made (a minute on the build box). That much is the case's
    // proof that it did enough, not a measure of the PC: a slow one takes longer (2026-11-24, a builder VM
    // with no card sent 1,693 in a minute), and it hangs only where nothing more was sent or asked for 10 s.
    // (Before: requestKey() held the lock while it asked the library; the stress may or may not hang, the
    // seam always counts.)
    void theLibraryIsNeverCalledUnderTheMailboxLock()
    {
        const int before = core::WebRtcReceiver::libraryCallsUnderOwnLock();
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.paceEvery(16);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        int frames = 0;
        connect(live.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                ++frames;
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(frames >= 4, 15000);
        QCOMPARE(live->transport(), u"webrtc"_s);
        std::atomic<qint64> beat = base::steadyNowUs();
        std::atomic<bool> finished = false;
        std::thread watchdog([&] {
            while (!finished) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                if (!finished && base::steadyNowUs() - beat > 10'000'000) {
                    std::fputs("M-D4 watchdog: the Qt loop has not turned for 10 s; the receiver is deadlocked\n",
                               stderr);
                    std::fflush(stderr);
                    std::_Exit(3);
                }
            }
        });
        QTimer asking;
        asking.setTimerType(Qt::PreciseTimer);
        asking.setInterval(1);
        int asked = 0;
        // (A Windows timer of one millisecond turns about every eight, or every 15.6 at Windows' default
        // resolution: sixteen requests a turn keep the bar below at half of what the coarsest gives.)
        connect(&asking, &QTimer::timeout, this, [&] {
            beat = base::steadyNowUs();
            for (int each = 0; each < 16; ++each) {
                live->askForAKeyFrame();
                ++asked;
            }
        });
        const int packetsBefore = janus.packets;
        QElapsedTimer ran;
        ran.start();
        asking.start();
        // (No check in between: the watchdog's thread is joined before any.)
        int sentThen = 0;
        int askedThen = 0;
        QElapsedTimer sentStill;
        sentStill.start();
        QElapsedTimer askedStill;
        askedStill.start();
        bool hung = false;
        while ((asked <= 30'000 || janus.packets - packetsBefore <= 1'800) && !hung) {
            QTest::qWait(100);
            if (janus.packets - packetsBefore != sentThen) {
                sentThen = janus.packets - packetsBefore;
                sentStill.restart();
            }
            if (asked != askedThen) {
                askedThen = asked;
                askedStill.restart();
            }
            hung = (sentThen <= 1'800 && sentStill.elapsed() >= 10'000) ||
                   (askedThen <= 30'000 && askedStill.elapsed() >= 10'000);
        }
        asking.stop();
        finished = true;
        watchdog.join();
        const int sent = janus.packets - packetsBefore;
        qInfo() << "key requests:" << asked << "pictures sent:" << sent << "in" << ran.elapsed() << "ms";
        QVERIFY2(!hung, qPrintable(u"hung: nothing more sent or asked for 10 s, after %1 key requests and %2 pictures"_s
                                       .arg(asked)
                                       .arg(sent)));
        QCOMPARE(live->transport(), u"webrtc"_s);
        live->close();
        QCOMPARE(core::WebRtcReceiver::libraryCallsUnderOwnLock() - before, 0);
    }
    // M6 increment 2a (design 3.2, L7): each picture is stamped on this PC's steady clock as it
    // becomes whole, on the library's thread, before it waits in the mailbox for the interface thread;
    // and the stamp goes with it to whoever is handed it (Live::Picture::arrivedUs). Janus sends from a
    // thread of its own, taken in hand (InHand): while the Qt loop is away, eight pictures are let go one
    // at a time, each only once the receiver has made the one before whole. They are handed over in the
    // one turn after, and each carries a stamp after the moment it was let go and before the moment the
    // receiver had made it whole: so their stamps step as they came, and not by the microseconds between
    // two handings. Said by the order of what happened, never by how long it took: a busy PC only makes
    // the steps longer. (Before: no stamp; a stamp taken at the drain comes after every one of those
    // moments. 2a's mailbox held two; since 2b it holds eight.)
    void picturesCarryWhenTheyBecameWhole()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(16);
        janus.answersKeyFrameRequests = true;
        FilmSender& film = janus.film();
        film.numbered = true;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        QList<Handed> handed;
        connect(live.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                const auto size = static_cast<std::size_t>(picture.data.size());
                handed.append(
                    {FilmSender::numberIn(picture.data.constData(), size), picture.arrivedUs, base::steadyNowUs()});
            }
        });
        QVERIFY2(turnUntil(15'000, [&] { return handed.size() >= 4; }), "hung: fewer than 4 pictures in 15 s");
        QCOMPARE(live->transport(), u"webrtc"_s);
        InHand farEnd(film, handed);
        QVERIFY2(farEnd.takeInHand(), qPrintable(farEnd.hung()));
        InHand::Step step;
        std::vector<qint64> letGoUs;
        std::vector<qint64> wholeUs;
        const std::function<bool()> lost = lostFrom(*live, live->picturesLetGo());
        QVERIFY2(farEnd.letGo(8, true, step, lost, &letGoUs, &wholeUs), qPrintable(farEnd.hung()));
        live->close();
        QVERIFY2(step.numbers == InHand::run(step.first, 8),
                 qPrintable(u"handed in the turn after: %1, let go: %2"_s.arg(said(step.numbers))
                                .arg(said(InHand::run(step.first, 8)))));
        qint64 steps = 0;
        for (qsizetype one = 0; one < 8; ++one) {
            const Handed& picture = handed.at(step.from + one);
            const auto at = static_cast<std::size_t>(one);
            QVERIFY2(letGoUs[at] <= picture.arrivedUs && picture.arrivedUs <= wholeUs[at],
                     qPrintable(u"picture %1 was stamped %2 us after it was let go, which was %3 us before it was "
                                u"made whole"_s.arg(picture.number)
                                    .arg(picture.arrivedUs - letGoUs[at])
                                    .arg(wholeUs[at] - letGoUs[at])));
            QVERIFY(picture.arrivedUs <= picture.handedUs);
            steps += one > 0 ? picture.arrivedUs - handed.at(step.from + one - 1).arrivedUs : 0;
        }
        qInfo() << "eight handed in one turn, their stamps' steps in all:" << steps << "us";
    }
    // M6 increment 2b (design 3.2, M1, F1): the mailbox holds as many pictures as the engine lets wait,
    // eight, so that a stall of the interface thread of up to about 130 ms with the engine's queue
    // empty loses nothing. The program's rule (picture_box.cpp, keep), which this case holds it to:
    // - while the interface thread is away, up to eight pictures that become whole wait for it, none
    //   let go;
    // - at its first turn back the drain hands all that wait, in the order they came, and the engine,
    //   its queue empty, takes them all;
    // - a ninth that comes before that turn is let go of by the rule alone: a key frame stands by itself;
    //   otherwise the run from the newest key frame held is kept, where that is not the first; otherwise
    //   all nine go.
    // Every picture carries the number it is sent as, and Janus, sending from a thread of its own, is
    // taken in hand (InHand): it sends only what the case lets go. So a loss is a number missing,
    // counted and never inferred, and what waits is what was let go, never more, however slow the PC.
    // Each stall:
    // - three pictures as they come, each handed in its own drain's turn;
    // - the decoding held right after it decoded one more (in what the engine tells its host, on the
    //   decoding thread), so that the engine's queue is empty and takes nothing until all is in;
    // - this thread away from its loop while six, eight or (last) nine are let go, until the receiver
    //   has made them all whole (its count, said once its drain is asked for), never for a time;
    // - a call queued behind that drain: what was handed by the time it ran is exactly what the rule
    //   keeps, in order; the mailbox let go exactly what the rule lets go; the engine dropped none;
    // - the decoding let go, which then decodes them all, refusing none.
    // What fails it, on any PC: a mailbox that holds fewer than eight (seven too, counted or not), or
    // more (the engine then drops); a picture lost in the mailbox or after it, uncounted (its number
    // missing); an engine that lets fewer wait; a drain that hands them in a later turn (on a timer or a
    // frame's tick, asked again after a wait or work, queued behind what came after the stall). One lost
    // before the mailbox is never made whole, and the step fails as one that hung. A busy PC only makes
    // each step slower: a time is there only to stop a hang, said as one. What no count can tell, and so this
    // case does not: how long the program holds the thread in the turn in which it drains (a wait, work
    // before or after it). That only shortens the stall the thread may take before a ninth comes, and
    // tells itself from the PC's own holding of the thread by its time alone. (Before 2b: the mailbox
    // held two, and at the third threw them away and waited for the next key frame. The case of 0.2.0
    // stalled the thread for 100 ms of the clock and counted what reached the stream against what was
    // sent: on a busy PC a stall the PC made longer let a ninth in, 2026-11-18 on the build box (103
    // sent, 86 handed) and once in 0.2.0's release run on Windows on Arm (112 sent, 88 handed).)
    void aStallOfAHundredMsLosesNoPicture()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(16);
        // (A key frame asked for is the film's next: the start is quicker.)
        janus.answersKeyFrameRequests = true;
        FilmSender& film = janus.film();
        film.numbered = true;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        // The decoding held where the case says: in what the engine tells its host of the picture it decoded as the
        // `at`th (its count, which it takes before it tells, on the decoding thread with the stream's decoding in
        // hand; never on this one, which it would stop). That one alone: a slow decoding thread may still be in the
        // telling of the one before as the hold is asked for.
        struct Held {
            std::mutex lock;
            std::condition_variable changed;
            bool holding = false;
            std::uint64_t at = 0;
            bool came = false; // the decoding is held there
        };
        Held decoding;
        const auto holdAt = [&decoding](std::uint64_t at) {
            const std::lock_guard guard(decoding.lock);
            decoding.holding = true;
            decoding.at = at;
            decoding.came = false;
        };
        const auto letTheDecodingGo = [&decoding] {
            {
                const std::lock_guard guard(decoding.lock);
                decoding.holding = false;
            }
            decoding.changed.notify_all();
        };
        const auto cameHeld = [&decoding] {
            const std::lock_guard guard(decoding.lock);
            return decoding.came;
        };
        const std::thread::id interfaceThread = std::this_thread::get_id();
        engine::Stream* told = nullptr;
        engine::Host host;
        host.somethingNew = [&decoding, &told, interfaceThread] {
            if (std::this_thread::get_id() == interfaceThread || told == nullptr) {
                return;
            }
            const std::uint64_t decoded = told->stats().decoded;
            std::unique_lock guard(decoding.lock);
            if (decoding.holding && decoded == decoding.at) {
                decoding.came = true;
                decoding.changed.wait(guard, [&decoding] { return !decoding.holding; });
            }
        };
        auto made = engine::Gpu::create({.software = true, .packetTaken = {}});
        QVERIFY(made);
        auto gpu = std::move(made).value();
        auto scene = gpu->makeScene(host);
        // (However the case ends, the decoding is let go before the scene ends it.)
        const auto letGoAtTheEnd = qScopeGuard([&letTheDecodingGo] { letTheDecodingGo(); });
        auto& stream = scene->add(1, engine::Codec::H264);
        stream.shownAt({1280, 720}, engine::Importance::ShownLarge);
        told = &stream;
        QList<Handed> handed;
        connect(live.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                const auto size = static_cast<std::size_t>(picture.data.size());
                handed.append(
                    {FilmSender::numberIn(picture.data.constData(), size), picture.arrivedUs, base::steadyNowUs()});
                stream.push(
                    {std::as_bytes(std::span(picture.data.constData(), size)), picture.arrivedUs, picture.keyFrame});
            }
        });
        // The engine through what it was handed: each decoded, dropped or refused.
        const auto through = [&stream] {
            const engine::Stats stats = stream.stats();
            return stats.pushed == stats.decoded + stats.droppedBehind + stats.refused;
        };
        const auto notThrough = [&stream] {
            const engine::Stats stats = stream.stats();
            const QString words = u"hung: the engine was handed %1 and in %2 s decoded %3, dropped %4 and refused %5"_s;
            const QString handedIn = words.arg(stats.pushed).arg(hangMs / 1000).arg(stats.decoded);
            return handedIn.arg(stats.droppedBehind).arg(stats.refused);
        };
        QVERIFY2(turnUntil(20'000, [&] { return stream.stats().decoded >= 30; }),
                 "hung: the stream decoded fewer than 30 pictures in 20 s");
        QCOMPARE(live->transport(), u"webrtc"_s);
        InHand farEnd(film, handed);
        QVERIFY2(farEnd.takeInHand(), qPrintable(farEnd.hung()));
        QVERIFY2(turnUntil(hangMs, through), qPrintable(notThrough()));
        const std::uint64_t droppedAtTheStart = stream.stats().droppedBehind;
        const std::uint64_t refusedAtTheStart = stream.stats().refused;
        constexpr qint64 holds = 8; // what may wait in the mailbox (webrtc_receiver.cpp, cometPace), as in the engine
        for (const qint64 stall : {6, 8, 6, 8, 6, 8, 9}) {
            for (int one = 0; one < 3; ++one) {
                InHand::Step step;
                const quint64 letGoThen = live->picturesLetGo();
                QVERIFY2(farEnd.letGo(1, false, step, lostFrom(*live, letGoThen)), qPrintable(farEnd.hung()));
                const QString handedThen = said(step.numbers);
                const QString asTheyCome = u"picture %1 let go as they come; handed in its turn: %2"_s.arg(step.first);
                QVERIFY2(step.numbers == QList<qint64>{step.first}, qPrintable(asTheyCome.arg(handedThen)));
                QVERIFY2(turnUntil(hangMs, through), qPrintable(notThrough()));
            }
            // (The engine through, from the last picture let go as it came: the next it decodes is the one before.)
            holdAt(stream.stats().decoded + 1);
            InHand::Step before;
            const quint64 letGoThen = live->picturesLetGo();
            QVERIFY2(farEnd.letGo(1, false, before, lostFrom(*live, letGoThen)), qPrintable(farEnd.hung()));
            const QString handedThen = said(before.numbers);
            const QString first = u"picture %1 let go before the stall; handed in its turn: %2"_s.arg(before.first);
            QVERIFY2(before.numbers == QList<qint64>{before.first}, qPrintable(first.arg(handedThen)));
            const QString notTold = u"hung: the decoding was not told of picture %1 in %2 s"_s.arg(before.first);
            QVERIFY2(turnUntil(hangMs, cameHeld), qPrintable(notTold.arg(hangMs / 1000)));
            const quint64 letGoBefore = live->picturesLetGo();
            const std::uint64_t droppedBefore = stream.stats().droppedBehind;
            InHand::Step step;
            QVERIFY2(farEnd.letGo(stall, true, step, lostFrom(*live, letGoBefore)), qPrintable(farEnd.hung()));
            // What the rule keeps of them, and lets go.
            QList<qint64> kept = InHand::run(step.first, std::min(stall, holds));
            quint64 letGo = 0;
            if (stall > holds) {
                const std::vector<bool> keys = film.keyFramesSent();
                const auto key = [&keys](qint64 number) { return keys.at(static_cast<std::size_t>(number)); };
                qint64 newest = -1;
                for (qint64 at = 0; at < holds; ++at) {
                    newest = key(step.first + at) ? at : newest;
                }
                if (key(step.first + holds)) {
                    letGo = holds;
                    kept = {step.first + holds};
                } else if (newest > 0) {
                    letGo = static_cast<quint64>(newest);
                    kept = InHand::run(step.first + newest, holds - newest + 1);
                } else {
                    letGo = holds + 1;
                    kept.clear();
                }
            }
            const quint64 wentThen = live->picturesLetGo() - letGoBefore;
            const std::uint64_t droppedThen = stream.stats().droppedBehind - droppedBefore;
            qInfo() << "a stall of" << stall << "pictures from" << step.first << "- handed in the thread's first turn"
                    << "back:" << qPrintable(said(step.numbers)) << "; let go:" << wentThen << "; the rule keeps"
                    << qPrintable(said(kept)) << "and lets go" << letGo << "; dropped behind:" << droppedThen;
            const QString stallOf = u"a stall of %1 from picture %2: "_s.arg(stall).arg(step.first);
            const QString handedBack = u"handed in the thread's first turn back %1, the rule keeps %2 (let go: %3)"_s;
            const QString notKept = stallOf + handedBack.arg(said(step.numbers)).arg(said(kept)).arg(wentThen);
            QVERIFY2(step.numbers == kept, qPrintable(notKept));
            const QString went = stallOf + u"the mailbox let %1 go, the rule %2"_s.arg(wentThen).arg(letGo);
            QVERIFY2(wentThen == letGo, qPrintable(went));
            const QString dropped = stallOf + u"the engine, its queue empty, dropped %1"_s.arg(droppedThen);
            QVERIFY2(droppedThen == 0, qPrintable(dropped));
            letTheDecodingGo();
            QVERIFY2(turnUntil(hangMs, through), qPrintable(notThrough()));
        }
        live->close();
        QCOMPARE(stream.stats().droppedBehind, droppedAtTheStart);
        QCOMPARE(stream.stats().refused, refusedAtTheStart);
    }
    // A longer stall (thirty pictures made whole while the thread is away: half a second at 60 a second,
    // and after the run is lost, nothing is made whole up to the film's next key frame) is more than may
    // wait: the run is lost, at least nine let go, and a key frame is asked of the far end; the pictures go
    // on from the film's next key frame. (A Comet's pace: twice a second at most, as before 2b.) The stall
    // ends by what came, the receiver's count of pictures made whole, never after a time: a busy PC that
    // holds the far end's sending or the library's thread back only makes it longer. (Before: half a
    // second of the clock, in which a busy PC could have the library make fewer than nine whole.)
    void aLongerStallLosesTheRunAndAsksForAKeyFrame()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(16);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        int handed = 0;
        connect(live.get(), &core::Live::pictureCame, this,
                [&](const core::Live::Picture& picture) { handed += picture.h264 ? 1 : 0; });
        QTRY_VERIFY_WITH_TIMEOUT(handed >= 40, 15000);
        QCOMPARE(live->transport(), u"webrtc"_s);
        // While all goes well nothing is asked (2c, the second reading: put back, said only where nothing
        // was let go meanwhile either: a busy PC may lose a run of its own then, and ask for that).
        const int quietAsked = janus.keyFrameAsks;
        const quint64 quietLetGo = live->picturesLetGo();
        QTest::qWait(600);
        if (live->picturesLetGo() == quietLetGo) {
            QCOMPARE(janus.keyFrameAsks.load(), quietAsked);
        }
        const int asked = janus.keyFrameAsks;
        const quint64 letGoBefore = live->picturesLetGo();
        const quint64 wholeBefore = core::WebRtcReceiver::picturesMadeWhole();
        const QDeadlineTimer until(hangMs, Qt::PreciseTimer);
        while (core::WebRtcReceiver::picturesMadeWhole() < wholeBefore + 30 && !until.hasExpired()) {
            std::this_thread::yield();
        }
        QVERIFY2(core::WebRtcReceiver::picturesMadeWhole() >= wholeBefore + 30,
                 qPrintable(u"hung: the receiver made %1 pictures whole in %2 s"_s
                                .arg(core::WebRtcReceiver::picturesMadeWhole() - wholeBefore)
                                .arg(hangMs / 1000)));
        // Said as it stands, not as of the mailbox's last drain, which has not come yet (L6).
        QVERIFY2(live->picturesLetGo() >= letGoBefore + 9,
                 qPrintable(u"%1 let go before the drain"_s.arg(live->picturesLetGo() - letGoBefore)));
        QTRY_VERIFY_WITH_TIMEOUT(janus.keyFrameAsks > asked, 5000);
        const int after = handed;
        QTRY_VERIFY_WITH_TIMEOUT(handed > after + 30, 5000);
        // Every picture let go is counted, and said to whoever shows the machine (2b, after its reading),
        // also across the native connection made anew after the line fell.
        const quint64 letGo = live->picturesLetGo();
        qInfo() << "let go:" << letGo;
        QVERIFY2(letGo >= 9, qPrintable(QString::number(letGo)));
        janus.fall();
        const int beforeTheFall = handed;
        QTRY_VERIFY_WITH_TIMEOUT(handed > beforeTheFall + 10 && live->transport() == u"webrtc"_s, 15000);
        QVERIFY2(live->picturesLetGo() >= letGo && live->picturesLetGo() < letGo + 1000,
                 qPrintable(u"%1 after the fall, %2 before"_s.arg(live->picturesLetGo()).arg(letGo)));
        live->close();
    }
    // The outside re-check of 0.2.1, 5.2: a loss the library's thread decided to ask a key frame for, whose drain this
    // thread has not run (it is held), and a window's wish asked here once the pace since that deciding is over, are
    // one asking of the far end, not two a few microseconds apart (the window's, and then the drain's for the loss):
    // the window's takes the loss's with it. The far end sends nothing more after the stall, so that no packet asks
    // anew, and hears one request. (Before: two, the second as this thread's turn came to the drain.)
    void aLossAskedAndAWishAskedBeforeTheDrainIsOneAsking()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(16);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        int handed = 0;
        connect(live.get(), &core::Live::pictureCame, this,
                [&](const core::Live::Picture& picture) { handed += picture.h264 ? 1 : 0; });
        QTRY_VERIFY_WITH_TIMEOUT(handed >= 40, 15000);
        QCOMPARE(live->transport(), u"webrtc"_s);
        QTest::qWait(600);
        const quint64 asksBefore = core::WebRtcReceiver::keyFrameAsks().count;
        const quint64 wholeBefore = core::WebRtcReceiver::picturesMadeWhole();
        // The stall: this thread is held (no event is run, so that no drain is) while the library's thread makes 30
        // pictures whole, more than may wait, and decides the loss's asking.
        const auto holdUntil = [](qint64 us) {
            while (base::steadyNowUs() < us) {
                std::this_thread::yield();
            }
        };
        const QDeadlineTimer until(hangMs, Qt::PreciseTimer);
        while (core::WebRtcReceiver::picturesMadeWhole() < wholeBefore + 30 && !until.hasExpired()) {
            std::this_thread::yield();
        }
        QVERIFY2(core::WebRtcReceiver::picturesMadeWhole() >= wholeBefore + 30,
                 "hung: 30 pictures were not made whole");
        // (The far end's film is sent from a thread of its own, which goes on while this one is held: told to stop at
        // once and not through the fake's timer, which only this thread's turns run. A packet more after the pace is
        // over would decide another asking, and move the moment the pace counts from.)
        janus.film().sending = false;
        janus.sendPictures = false;
        // What was on its way comes in, and the receiver decides what it will: this thread is held until no packet came
        // for as long as the pace lasts and a little more, a packet that comes beginning the wait again (the second
        // re-check of the outside review of 0.2.1, r5.3: a fixed 300 ms stood for that silence, and a packet that came
        // after it moved the pace, so that the window's wish was rightly deferred and the case said it was not asked).
        bool quiet = false;
        for (int tries = 0; tries < 50 && !quiet; ++tries) {
            const quint64 packets = core::WebRtcReceiver::packetsCame();
            holdUntil(base::steadyNowUs() + paceUs + 50'000);
            quiet = core::WebRtcReceiver::packetsCame() == packets;
        }
        QVERIFY2(quiet, "packets kept coming after the far end was told to stop");
        const quint64 decided = core::WebRtcReceiver::keyFrameAsks().count;
        QVERIFY2(decided > asksBefore, "the receiver decided no asking in the stall");
        const int heardBefore = janus.keyFrameAsks;
        const quint64 sentBefore = core::WebRtcReceiver::keyRequestsSent();
        // The second window's wish, the pace being over: asked here and now, with the drain still waiting for this
        // thread.
        auto second = source.open({});
        const quint64 sentAtOnce = core::WebRtcReceiver::keyRequestsSent() - sentBefore;
        QVERIFY2(sentAtOnce == 1, qPrintable(u"the window's wish was asked %1 times as it opened"_s.arg(sentAtOnce)));
        QTRY_VERIFY_WITH_TIMEOUT(janus.keyFrameAsks > heardBefore, 5000);
        // (This thread's turn comes to the drain: what it asks, the far end hears. A call queued behind it has run once
        // the drain has.)
        const auto behind = std::make_shared<bool>(false);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [behind] { *behind = true; }, Qt::QueuedConnection);
        QVERIFY2(turnUntil(hangMs, [&] { return *behind; }), "hung: a call queued behind the drain had not run");
        // What the receiver put to the library is told by the receiver, whatever the library makes of two asks at once.
        QCOMPARE(core::WebRtcReceiver::keyRequestsSent() - sentBefore, quint64{1});
        QCOMPARE(janus.keyFrameAsks.load() - heardBefore, 1);
        second->close();
        live->close();
    }
    // 2b, after its reading (a medium): a window's wish that the pace refused is asked once the pace has passed, and
    // the far end's answer reaches that window long before the film's own next key frame, 2 s off. Told by the
    // receiver's own moments of deciding to ask (a test seam, its clock) and by the pictures' numbers, never by how
    // long the test waited. Once the pace since the newest asking is over, a second window opens (its wish asked
    // there, or a key frame answers it); once it has a picture, a third opens. Where that opening was within the pace
    // since the newest asking (by this thread's clock after it, which can only make it look later), the third's wish
    // is refused there and then; it is asked once the pace has passed and not before, unless a key frame came first,
    // one made whole before the pace had passed (made whole after it, its first packet asked); the far end answers,
    // and the third window's first picture is no later than that answer. No two askings of the case are closer than
    // the pace. Where
    // the PC held this thread past the pace before the third opened, or the film's own key frame came within the pace,
    // that round tells nothing, and it is made again (five at the most). (Before: the third's wish was dropped,
    // nothing asked, and it waited for the film's own.)
    void aWishThePaceRefusedIsAskedOnceThePaceHasPassed()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(67);
        janus.answersKeyFrameRequests = true;
        FilmSender& film = janus.film();
        film.numbered = true;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        const quint64 asksAtTheStart = core::WebRtcReceiver::keyFrameAsks().count;
        auto first = source.open({});
        int firstPictures = 0;
        connect(first.get(), &core::Live::pictureCame, this,
                [&](const core::Live::Picture& picture) { firstPictures += picture.h264 ? 1 : 0; });
        QVERIFY2(turnUntil(15'000, [&] { return firstPictures >= 4; }), "hung: fewer than 4 pictures in 15 s");
        const auto asked = [] { return core::WebRtcReceiver::keyFrameAsks().count; };
        bool told = false;
        QStringList untold;
        for (int round = 1; round <= 5 && !told; ++round) {
            // (The pace since the newest asking over first, so that the second's wish is asked as it opens; a key
            // frame may answer it as well, which a wish that waits takes for its own.)
            const auto paceOver = [&] { return base::steadyNowUs() - asksSince(asked() - 1).value(0) >= paceUs; };
            QVERIFY2(turnUntil(hangMs, paceOver), "hung: the receiver went on asking for a key frame for 10 s");
            auto second = source.open({});
            bool secondShown = false;
            connect(second.get(), &core::Live::pictureCame, this,
                    [&](const core::Live::Picture& picture) { secondShown = secondShown || picture.h264; });
            QVERIFY2(turnUntil(hangMs, [&] { return secondShown; }), "hung: the second window had no picture in 10 s");
            const quint64 beforeTheThird = asked();
            const qint64 newestUs = asksSince(beforeTheThird - 1).value(0);
            auto third = source.open({});
            const qint64 openedUs = base::steadyNowUs();
            qint64 thirdFirst = -1;
            qint64 thirdFirstWholeUs = 0;
            connect(third.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
                if (picture.h264 && thirdFirst < 0) {
                    const auto size = static_cast<std::size_t>(picture.data.size());
                    thirdFirst = FilmSender::numberIn(picture.data.constData(), size);
                    thirdFirstWholeUs = picture.arrivedUs;
                }
            });
            if (openedUs - newestUs >= paceUs) {
                const QString late = u"round %1: the third opened %2 us after the newest asking"_s.arg(round);
                untold.append(late.arg(openedUs - newestUs));
                continue;
            }
            const QString atOnce = u"the third window's wish was asked as it opened, %1 us after the asking before"_s;
            QVERIFY2(asked() == beforeTheThird, qPrintable(atOnce.arg(openedUs - newestUs)));
            const bool came = turnUntil(hangMs, [&] { return asked() > beforeTheThird || thirdFirst >= 0; });
            QVERIFY2(came, "hung: in 10 s, the third window's wish was not asked and it had no picture");
            if (asked() == beforeTheThird) {
                const qint64 afterThePace = thirdFirstWholeUs - (newestUs + paceUs);
                const QString forgotten =
                    u"the third window's wish was never asked, its first picture made whole %1 us after the pace"_s;
                QVERIFY2(afterThePace < 0, qPrintable(forgotten.arg(afterThePace)));
                untold.append(u"round %1: a key frame came within the pace"_s.arg(round));
                continue;
            }
            const qint64 thirdAskedUs = asksSince(beforeTheThird).value(0);
            const QString early = u"the third window's wish was asked %1 us after the asking before, within the pace"_s;
            QVERIFY2(thirdAskedUs - newestUs >= paceUs, qPrintable(early.arg(thirdAskedUs - newestUs)));
            // The far end's answer to it: the first key frame it sent in answer after that asking.
            qint64 answer = -1;
            const auto answered = [&] {
                const std::vector<bool> answers = film.answersSent();
                const std::vector<std::int64_t> sentAt = film.sentAt();
                for (std::size_t at = 0; at < answers.size() && answer < 0; ++at) {
                    answer = answers[at] && sentAt[at] >= thirdAskedUs ? static_cast<qint64>(at) : -1;
                }
                return answer >= 0 && thirdFirst >= 0;
            };
            QVERIFY2(turnUntil(hangMs, answered), "hung: in 10 s, the far end sent no answer after the third's asking, "
                                                  "or the third window had no picture");
            const QString later = u"the third window's first picture was %1, after the answer to its asking, %2"_s;
            QVERIFY2(thirdFirst <= answer, qPrintable(later.arg(thirdFirst).arg(answer)));
            qInfo() << "round" << round << "- the third's wish asked" << thirdAskedUs - newestUs
                    << "us after the asking before; its first picture" << thirdFirst << ", the answer" << answer;
            told = true;
        }
        QVERIFY2(told, qPrintable(u"no round told: "_s + untold.join(u"; "_s)));
        const QString broken = paceBroken(asksSince(asksAtTheStart));
        QVERIFY2(broken.isEmpty(), qPrintable(broken));
        first->close();
    }
    // 2c, the second reading (L3): a wish the pace refused is asked once the pace has passed also where the far end
    // sends nothing meanwhile (a screen that stands still, a device that sends only what changes): no packet comes to
    // ask it at, and a timer does. By the receiver's own moments of asking, as above: the third window opened within
    // the pace since the newest asking (by this thread's clock after the opening) has its wish refused there, and asked
    // once the pace has passed, not before, and the far end hears it. (Where the PC held this thread past the pace
    // before the third opened, it is made again, five times at the most.)
    void aWishIsAskedOnceThePaceHasPassedAlsoWhereNothingComes()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(67);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        const quint64 asksAtTheStart = core::WebRtcReceiver::keyFrameAsks().count;
        auto first = source.open({});
        int firstPictures = 0;
        connect(first.get(), &core::Live::pictureCame, this,
                [&](const core::Live::Picture& picture) { firstPictures += picture.h264 ? 1 : 0; });
        QVERIFY2(turnUntil(15'000, [&] { return firstPictures >= 4; }), "hung: fewer than 4 pictures in 15 s");
        janus.sendPictures = false;
        turnUntil(200, [] { return false; }); // (what was on its way comes in)
        const auto asked = [] { return core::WebRtcReceiver::keyFrameAsks().count; };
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
                const QString late = u"round %1: the third opened %2 us after the newest asking"_s.arg(round);
                untold.append(late.arg(openedUs - newestUs));
                continue;
            }
            const QString atOnce = u"the third window's wish was asked as it opened, %1 us after the asking before"_s;
            QVERIFY2(asked() == beforeTheThird, qPrintable(atOnce.arg(openedUs - newestUs)));
            // (Nothing comes, so no key frame takes the wish's place: it is asked, or forgotten, said as a hang. The
            // wait ends as a packet comes as well: a key frame late on its way clears the wish rightly, nothing is
            // asked then by a far end that is silent, and the round tells nothing; made again, not a hang. The outside
            // re-check of 0.2.1, n5.5d.)
            const auto askedAndHeard = [&] { return asked() > beforeTheThird && janus.keyFrameAsks >= heard + 2; };
            const auto overtaken = [&] { return core::WebRtcReceiver::packetsCame() != packetsAtTheThird; };
            QVERIFY2(turnUntil(hangMs, [&] { return overtaken() || askedAndHeard(); }),
                     "hung: in 10 s, the third window's wish was not asked (forgotten), or the far end missed it");
            // (Only where no packet came meanwhile, of a picture late on its way: one that is not whole, as one whole,
            // asks the wish where the timer did not, and then the round tells nothing. Outside review of 0.2.1, 5.6;
            // the outside re-check of 0.2.1, n5.5d: the packets are counted, not the pictures made whole, which a
            // picture missing a packet is not.)
            if (overtaken()) {
                untold.append(u"round %1: a packet came while the third's wish waited"_s.arg(round));
                continue;
            }
            const qint64 thirdAskedUs = asksSince(beforeTheThird).value(0);
            const QString early = u"the third window's wish was asked %1 us after the asking before, within the pace"_s;
            QVERIFY2(thirdAskedUs - newestUs >= paceUs, qPrintable(early.arg(thirdAskedUs - newestUs)));
            told = true;
        }
        QVERIFY2(told, qPrintable(u"no round told: "_s + untold.join(u"; "_s)));
        const QString broken = paceBroken(asksSince(asksAtTheStart));
        QVERIFY2(broken.isEmpty(), qPrintable(broken));
        first->close();
    }
    // Wishes within the pace are asked once: fifty from the windows at once go out as one request (2b, after its
    // reading: the receiver asks the box, not only the box itself is held to it), and those refused are one wish, asked
    // once more after the pace where no key frame came first. By the receiver's own moments of asking: of the fifty, as
    // many asked as the pace allows in the time they took (one, where they took less than the pace by this thread's
    // clock); after them, in 1.2 s, one more at the most, unless a picture was let go meanwhile (a loss of the PC's
    // making asks too); and no two askings of the case closer than the pace.
    void manyWishesWithinThePaceAreAskedOnce()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(16);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        const quint64 asksAtTheStart = core::WebRtcReceiver::keyFrameAsks().count;
        auto live = source.open({});
        int handed = 0;
        connect(live.get(), &core::Live::pictureCame, this,
                [&](const core::Live::Picture& picture) { handed += picture.h264 ? 1 : 0; });
        QVERIFY2(turnUntil(15'000, [&] { return handed >= 10; }), "hung: fewer than 10 pictures in 15 s");
        turnUntil(700, [] { return false; }); // (the pace since the first asking over, as a rule)
        const quint64 before = core::WebRtcReceiver::keyFrameAsks().count;
        const qint64 newestUs = before > 0 ? asksSince(before - 1).value(0) : 0;
        const qint64 begunUs = base::steadyNowUs();
        for (int wish = 0; wish < 50; ++wish) {
            live->askForAKeyFrame();
        }
        const qint64 endedUs = base::steadyNowUs();
        const quint64 inTheWishes = core::WebRtcReceiver::keyFrameAsks().count - before;
        const auto allowed = static_cast<quint64>(1 + (endedUs - begunUs) / paceUs);
        const QString many = u"%1 of the fifty wishes asked in %2 us"_s.arg(inTheWishes).arg(endedUs - begunUs);
        QVERIFY2(inTheWishes <= allowed, qPrintable(many));
        // (The pace since the newest asking over before the first wish, by the receiver's clock and this thread's
        // before it: the first is asked there and then.)
        QVERIFY2(inTheWishes >= 1 || begunUs - newestUs < paceUs, "none of the fifty wishes was asked, the pace over");
        const quint64 letGoBefore = live->picturesLetGo();
        const quint64 afterTheWishes = core::WebRtcReceiver::keyFrameAsks().count;
        QTest::qWait(1200);
        const quint64 more = core::WebRtcReceiver::keyFrameAsks().count - afterTheWishes;
        if (live->picturesLetGo() == letGoBefore) {
            QVERIFY2(more <= 1, qPrintable(u"%1 more asked after the fifty, with nothing let go"_s.arg(more)));
        }
        const QString broken = paceBroken(asksSince(asksAtTheStart));
        QVERIFY2(broken.isEmpty(), qPrintable(broken));
        live->close();
    }
    // M6 increment 2b (design 3.2, M2): a window that joins a shared connection asks for a key frame,
    // and the asking throws nothing away: the window that was there goes on, and is handed every picture.
    // Janus sends at the film's own 15 a second, whose key frames are 30 pictures apart, and answers no
    // request for one; it is taken in hand (InHand) and kept at most eight ahead of what the first window
    // was handed, so that a busy PC only slows it and no picture goes for want of room. A second window
    // opens, four times, each for nine of the first window's pictures: the first is handed every picture
    // sent, none missing, by the number each was sent as. (Before: the asking threw away what was being
    // put together and waited for the next key frame, which froze every window for up to 2 s: here
    // pictures missing, or, the next key frame more than eight ahead, none more handed, said as a hang. A
    // gap of 400 ms of the clock was the measure until 0.2.1, which a busy PC could make.) The second
    // windows, which begin at a key frame, have pictures between them: of their 36 one or more is a key
    // frame (2b, after its reading; answered requests are aWishThePaceRefusedIsAskedOnceThePaceHasPassed's).
    void aSecondWindowDoesNotFreezeTheFirst()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.fromAThread(67);
        FilmSender& film = janus.film();
        film.numbered = true;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto first = source.open({});
        QList<Handed> handed;
        bool keptNear = false; // the far end at most eight ahead of what the first window was handed
        connect(first.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                const auto size = static_cast<std::size_t>(picture.data.size());
                const qint64 number = FilmSender::numberIn(picture.data.constData(), size);
                handed.append({number, picture.arrivedUs, base::steadyNowUs()});
                if (keptNear && number >= 0) {
                    film.sendBelow = std::max<qint64>(film.sendBelow, number + 1 + 8);
                }
            }
        });
        QVERIFY2(turnUntil(15'000, [&] { return handed.size() >= 4; }), "hung: fewer than 4 pictures in 15 s");
        QCOMPARE(first->transport(), u"webrtc"_s);
        InHand farEnd(film, handed);
        QVERIFY2(farEnd.takeInHand(), qPrintable(farEnd.hung()));
        const qsizetype from = handed.size() - 1;
        keptNear = true;
        film.sendBelow = handed.last().number + 1 + 8;
        int secondPictures = 0;
        for (int round = 0; round < 4; ++round) {
            auto second = source.open({});
            connect(second.get(), &core::Live::pictureCame, this,
                    [&](const core::Live::Picture& picture) { secondPictures += picture.h264 ? 1 : 0; });
            const qsizetype before = handed.size();
            const bool nine = turnUntil(hangMs, [&] { return handed.size() >= before + 9; });
            const QString handedSo = u"hung: the first window was handed %1 of nine in %2 s while a second was open"_s;
            const QString farEndSent = u"; the far end, held at most eight ahead of it, sent up to picture %1"_s;
            const QString soFar = handedSo.arg(handed.size() - before).arg(hangMs / 1000);
            const QString notNine = soFar + farEndSent.arg(film.sent - 1);
            QVERIFY2(nine, qPrintable(notNine));
            second->close();
        }
        keptNear = false;
        first->close();
        QList<qint64> numbers;
        for (qsizetype at = from; at < handed.size(); ++at) {
            numbers.append(handed.at(at).number);
        }
        qInfo() << "pictures:" << numbers.size() << "from" << numbers.first()
                << "pictures of the second windows:" << secondPictures;
        QVERIFY2(numbers == InHand::run(numbers.first(), numbers.size()),
                 qPrintable(u"the first window was handed %1"_s.arg(said(numbers))));
        QVERIFY(secondPictures > 0);
    }
    void signalingRejectsMalformedUtf8()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        std::unique_ptr<core::DeviceLine> line;
        driver.openVideoLine([&](auto answer) {
            if (answer) {
                line = std::move(answer).value();
            }
        });
        QTRY_VERIFY(line != nullptr);
        QSignalSpy text(line.get(), &core::DeviceLine::textCame);
        QSignalSpy ended(line.get(), &core::DeviceLine::ended);
        line->open();
        QTRY_VERIFY(line->isIn());
        // An invalid UTF-8 continuation arrives after a fragmented ASCII character.
        janus.frame(QByteArray::fromHex("010161890170800182"));
        QTRY_COMPARE(ended.size(), 1); // invalid UTF-8 continuation is refused
        QCOMPARE(text.size(), 0);
    }
    void fragmentedSignalingKeepsUtf8AcrossFrames()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        std::unique_ptr<core::DeviceLine> line;
        driver.openVideoLine([&](auto answer) {
            if (answer) {
                line = std::move(answer).value();
            }
        });
        QTRY_VERIFY(line != nullptr);
        QSignalSpy text(line.get(), &core::DeviceLine::textCame);
        QSignalSpy ended(line.get(), &core::DeviceLine::ended);
        line->open();
        QTRY_VERIFY(line->isIn());
        janus.frame(QByteArray::fromHex("0101c38901708001a9"));
        QTRY_COMPARE(text.size(), 1);
        QCOMPARE(text[0][0].toByteArray(), QByteArray::fromHex("c3a9"));
        QCOMPARE(ended.size(), 0);
        // Each fragment fits, but their combined message exceeds 128 KiB.
        const QByteArray body(70000, 'a');
        janus.frame(QByteArray::fromHex("017f0000000000011170") + body);
        janus.frame(QByteArray::fromHex("807f0000000000011170") + body);
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(text.size(), 1);
    }
    // A Comet's Janus is held to the rule a JetKVM's addresses are (rtc_sdp.h, judgeAddress; 852bf06 and 2e's
    // second reading): an address it trickles is taken only where it is UDP to a host by its number (no name is
    // looked up), one that may be reached (not unspecified, multicast, the broadcast, nor this PC's loopback
    // unless the KVM itself is spoken to there), each refusal counted by its reason. (Before: each went to the
    // library as it came, names among them.) Every address here that is taken, or would have been before, is on
    // this PC: its loopback, or a multicast group that never leaves it.
    void aJanusAddressIsUdpToAHostByItsNumber_data()
    {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<bool>("loopbackAllowed");
        QTest::addColumn<QByteArray>("reason"); // empty: taken
        const QByteArray at = "candidate:1 1 udp 2015363327 ";
        QTest::newRow("loopback, the KVM on it") << at + "127.0.0.1 9 typ host" << true << QByteArray();
        QTest::newRow("TCP") << QByteArray("candidate:1 1 TCP 2015363327 127.0.0.1 9 typ host tcptype active") << true
                             << QByteArray("notUdp");
        QTest::newRow("a name") << at + "localhost 9 typ host" << true << QByteArray("named");
        QTest::newRow("unspecified") << at + "0.0.0.0 9 typ host" << true << QByteArray("unreachable");
        QTest::newRow("unspecified IPv6") << at + ":: 9 typ host" << true << QByteArray("unreachable");
        QTest::newRow("multicast of this PC alone") << at + "ff01::1 9 typ host" << true << QByteArray("unreachable");
        QTest::newRow("loopback, the KVM not on it")
            << at + "127.0.0.1 9 typ host" << false << QByteArray("unreachable");
        QTest::newRow("IPv6 loopback, the KVM not on it")
            << at + "::1 9 typ host" << false << QByteArray("unreachable");
        QTest::newRow("a tab after its type") << at + "127.0.0.1 9 typ host x\ty" << true << QByteArray("malformed");
        QTest::newRow("no port") << at + "127.0.0.1 0 typ host" << true << QByteArray("malformed");
        QTest::newRow("a part with a nought first") << at + "127.0.0.01 9 typ host" << true << QByteArray("malformed");
    }
    void aJanusAddressIsUdpToAHostByItsNumber()
    {
        QFETCH(QByteArray, text);
        QFETCH(bool, loopbackAllowed);
        QFETCH(QByteArray, reason);
        JanusOfferByHand janus;
        core::WebRtcReceiver::Setup setup;
        setup.loopbackAllowed = loopbackAllowed;
        core::WebRtcReceiver receiver(setup);
        const QByteArray offer = janus.offer();
        QVERIFY(!offer.isEmpty());
        QVERIFY(receiver.offer(offer));
        const core::WebRtcReceiver::Refused before = receiver.refused();
        QCOMPARE(receiver.candidate(text), reason.isEmpty());
        const core::WebRtcReceiver::Refused after = receiver.refused();
        QCOMPARE(after.candidates - before.candidates, quint64(reason.isEmpty() ? 0 : 1));
        QCOMPARE(after.malformedCandidates - before.malformedCandidates, quint64(reason == "malformed" ? 1 : 0));
        QCOMPARE(after.candidatesNotUdp - before.candidatesNotUdp, quint64(reason == "notUdp" ? 1 : 0));
        QCOMPARE(after.namedCandidates - before.namedCandidates, quint64(reason == "named" ? 1 : 0));
        QCOMPARE(after.unreachableCandidates - before.unreachableCandidates, quint64(reason == "unreachable" ? 1 : 0));
        receiver.close();
    }

    // 5-F3 of the outside security review of 0.3.0: an address of this PC's own on a network is refused as its
    // loopback is, where the KVM is not on loopback (each as this PC's interfaces say it, without its interface's
    // name; refused before it is handed on, and one handed on stays on this PC).
    void aJanusAddressOfThisPcsOwnIsRefusedAsItsLoopbackIs()
    {
        QList<QByteArray> own;
        for (QHostAddress one : QNetworkInterface::allAddresses()) {
            if (!one.isLoopback()) {
                one.setScopeId(QString());
                own.append(one.toString().toLatin1());
            }
        }
        QVERIFY2(!own.isEmpty(), "This PC says no address of its own on a network.");
        for (const QByteArray& address : own) {
            JanusOfferByHand janus;
            core::WebRtcReceiver receiver(core::WebRtcReceiver::Setup{});
            const QByteArray offer = janus.offer();
            QVERIFY(!offer.isEmpty());
            QVERIFY(receiver.offer(offer));
            const core::WebRtcReceiver::Refused before = receiver.refused();
            QVERIFY2(!receiver.candidate("candidate:1 1 udp 2015363327 " + address + " 9 typ host"),
                     address.constData());
            QCOMPARE(receiver.refused().unreachableCandidates - before.unreachableCandidates, quint64(1));
            receiver.close();
        }
    }

    // The addresses inside Janus's offer are taken out of it and go the way every address goes, after it: judged,
    // and counted toward the 64 with those trickled after it. Here its own, then one by a name, one of TCP, one
    // unspecified, 70 more of loopback and an end of candidates.
    void addressesInAJanusOfferGoTheWayEveryAddressGoes()
    {
        JanusOfferByHand janus;
        const QList<QByteArray> own = janus.addresses();
        QVERIFY(!own.isEmpty());
        // (Those refused first: only those taken count toward the 64.)
        QByteArray offer = janus.offer();
        offer += "a=candidate:9 1 UDP 1 localhost 9 typ host\r\na=candidate:9 1 TCP 1 127.0.0.1 9 typ host\r\n"
                 "a=candidate:9 1 UDP 1 0.0.0.0 9 typ host\r\n";
        for (int port = 0; port < 70; ++port) {
            offer += "a=candidate:9 1 UDP 1 127.0.0.1 " + QByteArray::number(20000 + port) + " typ host\r\n";
        }
        offer += "a=end-of-candidates\r\n";
        core::WebRtcReceiver::Setup setup;
        setup.loopbackAllowed = true;
        core::WebRtcReceiver receiver(setup);
        QVERIFY(receiver.offer(offer));
        const core::WebRtcReceiver::Refused refused = receiver.refused();
        QCOMPARE(refused.namedCandidates, quint64{1});
        QCOMPARE(refused.candidatesNotUdp, quint64{1});
        QCOMPARE(refused.unreachableCandidates, quint64{1});
        QCOMPARE(refused.candidatesBeyond, quint64(own.size() + 70 - 64));
        QCOMPARE(refused.candidates, quint64(own.size() + 70 - 64 + 3));
        // (And the 64 taken are no more: one more trickled is beyond.)
        QVERIFY(!receiver.candidate("candidate:9 1 UDP 1 127.0.0.1 30000 typ host"));
        QCOMPARE(receiver.refused().candidatesBeyond, quint64(own.size() + 70 - 64 + 1));
        receiver.close();
        // Outside review of 0.2.1, 5.11: a receiver takes one offer, for good. Offered again after its close, it kept
        // the 64 taken and refused every address of the second connection; it refuses the offer itself now, and a
        // connection made anew is a receiver made anew, which takes them.
        JanusOfferByHand again;
        QVERIFY(!receiver.offer(again.offer()));
        QVERIFY(!receiver.candidate("candidate:9 1 UDP 1 127.0.0.1 30001 typ host"));
        core::WebRtcReceiver anew(setup);
        QVERIFY(anew.offer(again.offer()));
        QVERIFY(anew.candidate("candidate:9 1 UDP 1 127.0.0.1 30001 typ host"));
        QCOMPARE(anew.refused().candidatesBeyond, quint64{0});
        anew.close();
    }

    // What is refused is never asked of the network: an address of this PC's loopback, by its number or by a
    // name, where the KVM is not spoken to there, has no STUN sent to it (a service of this PC's that listens
    // there hears nothing). Where it is, the same address is asked (the test can see it).
    void anAddressRefusedIsNeverAsked()
    {
        for (const bool kvmOnLoopback : {false, true}) {
            QUdpSocket service;
            QVERIFY(service.bind(QHostAddress::LocalHost, 0));
            const QByteArray port = QByteArray::number(service.localPort());
            int heard = 0;
            connect(&service, &QUdpSocket::readyRead, this, [&] {
                while (service.hasPendingDatagrams()) {
                    service.receiveDatagram();
                    ++heard;
                }
            });
            JanusOfferByHand janus;
            core::WebRtcReceiver::Setup setup;
            setup.loopbackAllowed = kvmOnLoopback;
            core::WebRtcReceiver receiver(setup);
            // Said inside its offer, and trickled after it.
            QVERIFY(
                receiver.offer(janus.offer() + "a=candidate:3 1 UDP 2015363327 127.0.0.1 " + port + " typ host\r\n"));
            receiver.candidate("candidate:1 1 UDP 2015363327 127.0.0.1 " + port + " typ host");
            if (!kvmOnLoopback) {
                receiver.candidate("candidate:2 1 UDP 2015363327 localhost " + port + " typ host");
                QTest::qWait(2000);
                QCOMPARE(heard, 0);
            } else {
                QTRY_VERIFY_WITH_TIMEOUT(heard > 0, 10000);
            }
            receiver.close();
        }
    }

    // F2 of the outside security review of 0.4.0: this PC's own addresses are read as each address of the KVM's is
    // judged, and not once as the receiver is made: one this PC was given after that is refused as its own. Where they
    // cannot be read (not one said, its loopback's neither), every one is refused. (Each address said is one of this
    // PC's own, so that one handed on stays on this PC.)
    void aJanusAddressIsJudgedByThisPcsAddressesAsTheyAreNow_data()
    {
        QTest::addColumn<bool>("unread");
        QTest::newRow("given to this PC after the receiver was made") << false;
        QTest::newRow("its addresses unread") << true;
    }
    void aJanusAddressIsJudgedByThisPcsAddressesAsTheyAreNow()
    {
        QFETCH(bool, unread);
        QList<QByteArray> own;
        for (QHostAddress one : QNetworkInterface::allAddresses()) {
            if (!one.isLoopback()) {
                one.setScopeId(QString());
                own.append(one.toString().toLatin1());
            }
        }
        QVERIFY2(!own.isEmpty(), "This PC says no address of its own on a network.");
        for (const QByteArray& address : own) {
            JanusOfferByHand janus;
            core::WebRtcReceiver::Setup setup;
            auto given = std::make_shared<bool>(false);
            setup.ownAddresses = [given, unread] {
                if (unread) {
                    return QList<QHostAddress>();
                }
                return *given ? QNetworkInterface::allAddresses() : QList<QHostAddress>{QHostAddress::LocalHost};
            };
            core::WebRtcReceiver receiver(setup);
            const QByteArray offer = janus.offer();
            QVERIFY(!offer.isEmpty());
            QVERIFY(receiver.offer(offer));
            *given = true;
            const core::WebRtcReceiver::Refused before = receiver.refused();
            QVERIFY2(!receiver.candidate("candidate:1 1 udp 2015363327 " + address + " 9 typ host"),
                     address.constData());
            QCOMPARE(receiver.refused().unreachableCandidates - before.unreachableCandidates, quint64(1));
            receiver.close();
        }
    }

    // F13 of the outside code review of 0.4.0, and F1 of its security review, for Janus's: this PC's own addresses
    // are read only for an address that would be taken, never for one its own text refuses or one beyond the most
    // taken; every address said counts toward the most said, taken or refused, past which none is read at all. (None
    // is taken here: one that would be is beyond.)
    void thisPcsAddressesAreReadOnlyForAJanusAddressThatWouldBeTaken()
    {
        QList<QByteArray> own;
        for (QHostAddress one : QNetworkInterface::allAddresses()) {
            if (!one.isLoopback()) {
                one.setScopeId(QString());
                own.append(one.toString().toLatin1());
            }
        }
        QVERIFY2(!own.isEmpty(), "This PC says no address of its own on a network.");
        const QByteArray ours = "candidate:1 1 udp 2015363327 " + own.first() + " 9 typ host";
        JanusOfferByHand janus;
        core::WebRtcReceiver::Setup setup;
        setup.mostCandidates = 0;
        const auto reads = std::make_shared<int>(0);
        setup.ownAddresses = [reads] {
            ++*reads;
            return QNetworkInterface::allAddresses();
        };
        core::WebRtcReceiver receiver(setup);
        const QByteArray offer = janus.offer();
        QVERIFY(!offer.isEmpty());
        QVERIFY(receiver.offer(offer));
        QCOMPARE(*reads, 0); // (its own, in its offer: none taken)
        const quint64 before = receiver.refused().candidates;
        const QList<QByteArray> refusedByTheirText{
            "candidate:1 1 UDP 1 0.0.0.0 9 typ host", "candidate:x", "candidate:1 1 TCP 1 192.0.2.1 9 typ host",
            "candidate:1 1 UDP 1 n1.example 9 typ host", "candidate:1 1 UDP 1 127.0.0.1 9 typ host"};
        for (const QByteArray& text : refusedByTheirText) {
            QVERIFY2(!receiver.candidate(text), text.constData());
        }
        QVERIFY(!receiver.candidate(ours));
        QCOMPARE(*reads, 0);
        for (quint64 said = before + 6; said < quint64(setup.mostReceived); ++said) {
            QVERIFY(!receiver.candidate(refusedByTheirText.first()));
        }
        QCOMPARE(receiver.refused().candidates, quint64(setup.mostReceived));
        QCOMPARE(receiver.refused().candidatesPastBudget, quint64{0});
        QVERIFY(!receiver.candidate(ours));
        QVERIFY(!receiver.candidate(refusedByTheirText.at(1)));
        QCOMPARE(*reads, 0);
        QCOMPARE(receiver.refused().candidatesPastBudget, quint64{2});
        QCOMPARE(receiver.refused().candidates, quint64(setup.mostReceived + 2));
        receiver.close();
    }

    // A Janus that says addresses the rule refuses, in its offer and trickled after it, more than 64 among
    // them, is still shown: they are let go and counted, and nothing ends. (Before: the 65th trickled ended it
    // as "an invalid connection candidate".)
    void aJanusWithAddressesNotTakenIsStillShown()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        janus.moreInItsOffer = {"candidate:9 1 UDP 1 localhost 9 typ host", "candidate:9 1 TCP 1 127.0.0.1 9 typ host",
                                "candidate:9 1 UDP 1 0.0.0.0 9 typ host"};
        for (int port = 0; port < 70; ++port) {
            janus.trickledAfterItsOffer.append("candidate:9 1 UDP 1 127.0.0.1 " + QByteArray::number(21000 + port) +
                                               " typ host");
        }
        janus.trickledAfterItsOffer.append("candidate:9 1 UDP 1 localhost 9 typ host");
        // (The reading of 56258cd, L2: what was refused is in the video's diagnostics, as the answer goes and as
        // the session ends.)
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        {
            core::VideoDiagnostics log(path);
            QVERIFY(log.isOpen());
            core::KvmdDevice driver(kvm.where(), kvm.password);
            core::KvmdWebRtc attempt(driver);
            QSignalSpy pictures(&attempt, &core::KvmdWebRtc::pictureCame);
            QSignalSpy ended(&attempt, &core::KvmdWebRtc::ended);
            attempt.start();
            QTRY_VERIFY_WITH_TIMEOUT(pictures.size() >= 10, 15000);
            QVERIFY2(ended.isEmpty(), ended.isEmpty() ? "" : qPrintable(ended.first().at(1).toString()));
            QVERIFY(!janus.protocolError);
            janus.fall();
            QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        }
        QFile written(path);
        QVERIFY(written.open(QIODevice::ReadOnly));
        QList<QJsonObject> said;
        for (const QByteArray& line : written.readAll().split('\n')) {
            const QJsonObject one = QJsonDocument::fromJson(line).object();
            if (one.value(u"event"_s).toString() == u"rtc_addresses_refused"_s) {
                said.append(one);
            }
        }
        QCOMPARE(said.size(), 2);
        // At the answer: the three in its offer (and of those trickled after it, what came before the answer
        // was made: its name may); at the end, those trickled too (beyond the 64, and a name).
        QVERIFY(said.first().value(u"values"_s).toObject().value(u"named"_s).toInteger() >= 1);
        QCOMPARE(said.first().value(u"values"_s).toObject().value(u"not_udp"_s).toInteger(), 1);
        QCOMPARE(said.first().value(u"values"_s).toObject().value(u"unreachable"_s).toInteger(), 1);
        QCOMPARE(said.last().value(u"values"_s).toObject().value(u"named"_s).toInteger(), 2);
        QVERIFY(said.last().value(u"values"_s).toObject().value(u"beyond"_s).toInteger() >= 6);
        QCOMPARE(said.last().value(u"values"_s).toObject().value(u"all"_s).toInteger(),
                 said.last().value(u"values"_s).toObject().value(u"named"_s).toInteger() + 2 +
                     said.last().value(u"values"_s).toObject().value(u"beyond"_s).toInteger());
    }
    // The reading of 56258cd (L1): what the library is handed of Janus's addresses is made anew of what was
    // judged, inside its offer and trickled after it alike: its transport as UDP, its numbers as numbers, nothing
    // after its type.
    void theLibraryReadsAJanusAddressAsItWasJudged()
    {
        JanusOfferByHand janus;
        core::WebRtcReceiver::Setup setup;
        setup.loopbackAllowed = true;
        core::WebRtcReceiver receiver(setup);
        QVERIFY(receiver.offer(janus.offer() + "a=candidate:8 01 udp 0212232 127.0.0.1 10 typ host generation 0\r\n"));
        QVERIFY(receiver.candidate("candidate:7 01 udp 0212231 127.0.0.1 9 typ host generation 0 ufrag Ab12"));
        const QByteArray held = receiver.remoteDescription();
        QVERIFY2(held.contains("a=candidate:7 1 UDP 212231 127.0.0.1 9 typ host"), held.constData());
        QVERIFY2(held.contains("a=candidate:8 1 UDP 212232 127.0.0.1 10 typ host"), held.constData());
        QVERIFY2(!held.contains("generation") && !held.contains(" udp "), held.constData());
        receiver.close();
    }
    void signalingRequiresTheJanusSubprotocol()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        janus.noSubprotocol();
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdWebRtc attempt(driver);
        QSignalSpy ended(&attempt, &core::KvmdWebRtc::ended);
        attempt.start();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(janus.creates, 0);
    }
    void authenticatedVideoReachesExistingDecoder()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        QVERIFY(janus.fixtureLoaded());
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        auto made = engine::Gpu::create({.software = true, .packetTaken = {}});
        QVERIFY(made);
        auto gpu = std::move(made).value();
        auto scene = gpu->makeScene({});
        auto& stream = scene->add(1, engine::Codec::H264);
        stream.shownAt({1280, 720}, engine::Importance::ShownLarge);
        int frames = 0;
        connect(live.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                ++frames;
                stream.push(
                    {std::as_bytes(std::span(picture.data.constData(), static_cast<std::size_t>(picture.data.size()))),
                     base::steadyNowUs(), picture.keyFrame});
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(frames >= 8, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(stream.stats().decoded >= 5, 10000);
        QCOMPARE(stream.stats().picture.width, 1280);
        QCOMPARE(stream.stats().picture.height, 720);
        QCOMPARE(stream.stats().decoding, engine::Decoding::InSoftware);
        QCOMPARE(live->transport(), u"webrtc"_s);
        QVERIFY(live->fallbackReason().isEmpty());
        QVERIFY(janus.cookieSeen);
        QCOMPARE(kvm.signIns, 1);
        QVERIFY(!janus.protocolError);
        live->close();
    }
    void sharedReceiverFallsBackAndReconnects()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive::Pace pace;
        pace.nativeAgainMs = 250;
        core::KvmdLive source(driver, pace);
        auto first = source.open({});
        auto second = source.open({});
        int h264 = 0;
        int jpeg = 0;
        connect(first.get(), &core::Live::pictureCame, this, [&](const core::Live::Picture& picture) {
            if (picture.h264) {
                ++h264;
            } else {
                ++jpeg;
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(h264 >= 2, 15000);
        QCOMPARE(janus.creates, 1);
        const int beforeJpeg = jpeg;
        const int beforeH264 = h264;
        janus.fall();
        QTRY_VERIFY_WITH_TIMEOUT(jpeg > beforeJpeg, 6000);
        QTRY_VERIFY_WITH_TIMEOUT(janus.creates >= 2 && h264 > beforeH264 + 1, 15000);
        QCOMPARE(second->transport(), u"webrtc"_s);
        first->close();
        QVERIFY(second->isOpen());
        const int connections = janus.connections;
        second->close();
        QTest::qWait(800);
        QCOMPARE(janus.connections, connections);
    }
    void unsupportedCodecUsesJpegWithoutRetryStorm()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        janus.unsupported = true;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        QTRY_VERIFY_WITH_TIMEOUT(!live->fallbackReason().isEmpty(), 6000);
        QTRY_VERIFY(live->transport() == u"snapshots"_s || live->transport() == u"mjpeg"_s);
        QTest::qWait(500);
        QCOMPARE(janus.creates, 1);
        QCOMPARE(janus.answers, 0);
    }
    void nativeVideoCanStartWhenTheJpegStreamBreaks()
    {
        MadeUpKvm kvm;
        Answered fallen;
        fallen.hangUp = true;
        kvm.instead["/streamer/stream"_ba] = fallen;
        JanusByHand janus(kvm);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        QSignalSpy closed(live.get(), &core::Live::closed);
        QTRY_COMPARE_WITH_TIMEOUT(live->transport(), u"webrtc"_s, 8000);
        QCOMPARE(closed.size(), 0);
    }
    void decoderFailureSelectsAlternateVideo()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdLive source(driver);
        auto live = source.open({});
        QTRY_COMPARE_WITH_TIMEOUT(live->transport(), u"webrtc"_s, 15000);
        live->videoFailed();
        QTRY_VERIFY(live->transport() == u"snapshots"_s || live->transport() == u"mjpeg"_s);
        QVERIFY(live->fallbackReason().contains(u"decoded"_s));
        QTest::qWait(400);
        QCOMPARE(janus.creates, 1);
    }
    void timeoutAndWrongSessionCannotProducePictures()
    {
        for (const bool wrong : {false, true}) {
            MadeUpKvm kvm;
            JanusByHand janus(kvm);
            janus.silent = !wrong;
            janus.wrongSession = wrong;
            core::KvmdDevice driver(kvm.where(), kvm.password);
            core::KvmdWebRtc::Pace pace;
            pace.firstPictureMs = 1200;
            core::KvmdWebRtc receiver(driver, pace);
            QSignalSpy pictures(&receiver, &core::KvmdWebRtc::pictureCame);
            QSignalSpy ended(&receiver, &core::KvmdWebRtc::ended);
            receiver.start();
            QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
            QCOMPARE(pictures.size(), 0);
            QCOMPARE(ended.first().first().toString(), u"video_timeout"_s);
        }
    }
    void repeatedCloseDuringNegotiationHasNoLatePicture()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        for (int cycle = 0; cycle < 5; ++cycle) {
            auto receiver = std::make_unique<core::KvmdWebRtc>(driver);
            QSignalSpy pictures(receiver.get(), &core::KvmdWebRtc::pictureCame);
            receiver->start();
            QTest::qWait(100);
            receiver->close();
            receiver->close();
            QTest::qWait(100);
            QCOMPARE(pictures.size(), 0);
            receiver.reset();
        }
    }
    void mediaSilenceEndsAndKeepalivesAreAnswered()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdWebRtc::Pace pace;
        pace.pictureMs = 700;
        pace.keepaliveMs = 150;
        core::KvmdWebRtc receiver(driver, pace);
        QSignalSpy pictures(&receiver, &core::KvmdWebRtc::pictureCame);
        QSignalSpy ended(&receiver, &core::KvmdWebRtc::ended);
        receiver.start();
        QTRY_VERIFY_WITH_TIMEOUT(pictures.size() >= 2, 10000);
        QTRY_VERIFY(janus.keepalives >= 1);
        janus.sendPictures = false;
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        QCOMPARE(ended.first().first().toString(), u"video_timeout"_s);
    }
    void rejectedVideoSessionRefreshesOnlyOnceWithinTheHold_data()
    {
        // (The web's `_line`: a kvmd KVM's line refused as not signed in, or as not allowed, is asked for once more
        // under a new session.)
        QTest::addColumn<int>("status");
        QTest::addColumn<QString>("name");
        QTest::newRow("not signed in (401)") << 401 << u"Unauthorized"_s;
        QTest::newRow("not allowed (403)") << 403 << u"Forbidden"_s;
    }
    void rejectedVideoSessionRefreshesOnlyOnceWithinTheHold()
    {
        QFETCH(int, status);
        QFETCH(QString, name);
        MadeUpKvm kvm;
        kvm.stand->handsLinesOver = false;
        kvm.instead["/janus/ws"_ba] = refusal(status, name);
        core::KvmdDevice driver(kvm.where(), kvm.password);
        for (int attempt = 0; attempt < 4; ++attempt) {
            core::KvmdWebRtc receiver(driver);
            QSignalSpy ended(&receiver, &core::KvmdWebRtc::ended);
            receiver.start();
            QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        }
        QCOMPARE(kvm.signIns, 2);
    }
    void signalingUsesTheKnownCertificate()
    {
        const Tls tls{QStringLiteral(QKVM_TESTDATA "/tls/first.crt"), QStringLiteral(QKVM_TESTDATA "/tls/first.key")};
        MadeUpKvm kvm(tls);
        JanusByHand janus(kvm);
        auto where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls.certificateFile).digest(QCryptographicHash::Sha256);
        core::KvmdDevice driver(where, kvm.password);
        core::KvmdWebRtc receiver(driver);
        QSignalSpy pictures(&receiver, &core::KvmdWebRtc::pictureCame);
        receiver.start();
        QTRY_VERIFY_WITH_TIMEOUT(pictures.size() > 0, 15000);
        QVERIFY(janus.cookieSeen);
        receiver.close();
        const int before = janus.connections;
        core::DeviceLine::Where wrong;
        wrong.address = kvm.address();
        wrong.asking = "/janus/ws"_ba;
        wrong.cookie = "auth_token=test-token"_ba;
        wrong.knownByCertificate = true;
        wrong.certificate =
            StandIn::certificateIn(QStringLiteral(QKVM_TESTDATA "/tls/second.crt")).digest(QCryptographicHash::Sha256);
        core::DeviceLine refused(wrong, {});
        refused.receiveText("janus-protocol"_ba);
        QSignalSpy ended(&refused, &core::DeviceLine::ended);
        refused.open();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        QCOMPARE(ended.first().first().value<core::DeviceLine::End>(), core::DeviceLine::End::CertificateChanged);
        QCOMPARE(janus.connections, before);
    }
    void malformedSignalingEndsAttempt()
    {
        MadeUpKvm kvm;
        JanusByHand janus(kvm);
        janus.sendPictures = false;
        core::KvmdDevice driver(kvm.where(), kvm.password);
        core::KvmdWebRtc receiver(driver);
        QSignalSpy ended(&receiver, &core::KvmdWebRtc::ended);
        receiver.start();
        QTRY_VERIFY_WITH_TIMEOUT(janus.answers > 0, 8000);
        janus.raw(u"{broken"_s);
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(ended.first().first().toString(), u"video_protocol"_s);
    }
};
QTEST_GUILESS_MAIN(TestNativeVideo)
#include "test_native_video.moc"
