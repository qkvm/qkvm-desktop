#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QVariant>

#include <qkvm/core/kvmd_device.h>

#include "held_in_the_clear.h"
#include "line_threads.h"
#include "lost_with_its_line.h"
#include "made_up_kvm.h"
#include "stand_in.h"
#include "turns_of_this_thread.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::KvmdDevice;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::good;
using core::testing::heldInTheClear;
using core::testing::LostWithItsLine;
using core::testing::MadeUpKvm;
using core::testing::refusal;
using core::testing::StandIn;
using core::testing::TurnsOfThisThread;

// How soon keys, a text and Ctrl+Alt+Del follow the read of a KVM's switch that judged them, and on which connection
// (KvmdDevice::keysFor, DeviceAsker::Ask::outBy; the web's KEYS_AFTER_READ): at once on the connection the read came
// on where the KVM keeps it, else on one made for them and let in within Pace::keysAfterReadMs of the read, and not at
// all otherwise. A KVM that closes its connection after each answer, saying so or not, has them sent all the same (the
// outside review of 0.2.1: they were refused there, every one, over HTTPS and after a polite close), and one slow to
// let a connection in has none sent late (the same review's 21 s over plain HTTP). Apart from test_core_kvmd_device,
// whose program stands near its limit of time.
class TestKvmdKeys : public QObject {
    Q_OBJECT

private:
    // The times a real KVM is given, made short (test_kvmd_device's), with room for TLS on a busy PC: to be let in, to
    // read the switch, and for keys to follow it where a case is not about how soon.
    static KvmdDevice::Pace quick()
    {
        KvmdDevice::Pace pace;
        pace.connectWithinMs = 5000;
        pace.quietMs = 3000;
        pace.transferMs = 3000;
        pace.holdMs = 400;
        pace.longestHoldMs = 1600;
        pace.refusedHoldMs = 1200;
        pace.signInRetryMs = 800;
        pace.freshMs = 200;
        // (Whoever asks for a picture waits for the first look, and then for the picture itself: no case here looks at
        // how long that is, and with 400 ms each a busy PC was over it, 442 ms seen.)
        pace.firstContactMs = 10'000;
        pace.patienceMs = 10'000;
        pace.restAfterMs = 900;
        pace.inputReadWithinMs = 5000;
        pace.keysAfterReadMs = 3000;
        pace.boards = std::make_shared<core::BoardHolds>();
        return pace;
    }
    static core::testing::Tls tls(const char* name)
    {
        const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
        return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
    }
    static QByteArray sha256Of(const char* name)
    {
        return StandIn::certificateIn(tls(name).certificateFile).digest(QCryptographicHash::Sha256);
    }
    static KvmdDevice::Where whereOf(const MadeUpKvm& kvm, bool https)
    {
        KvmdDevice::Where where = kvm.where();
        if (https) {
            where.knownByCertificate = true;
            where.certificate = sha256Of("first");
        }
        return where;
    }
    template <typename Answer>
    static base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
    {
        QList<base::Result<Answer>> answers;
        ask([&](base::Result<Answer> answer) { answers.append(std::move(answer)); });
        if (!QTest::qWaitFor([&] { return !answers.isEmpty(); }, 30'000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return answers.takeFirst();
    }
    static base::Result<core::Done> doneBy(KvmdDevice& device, const core::Action& what)
    {
        return answerTo<core::Done>([&](auto done) { device.act(what, std::move(done)); });
    }
    static core::Status lookedAt(KvmdDevice& device)
    {
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        if (!over.wait(30'000) || !QTest::qWaitFor([&device] { return !device.asksItsDrive(); }, 30'000)) {
            core::Status never;
            never.state = u"the look never ended"_s;
            return never;
        }
        return device.status();
    }
    // How the KVM stands after a look, and where that is not "online", why.
    static QString said(const core::Status& status)
    {
        return status.errorCode.isEmpty() ? status.state
                                          : u"%1 (%2: %3)"_s.arg(status.state, status.errorCode, status.errorMessage);
    }
    // How long a sign-in took and keys took, beside the time each has to be answered in (KvmdDevice: a sign-in's is two
    // and a half times a question's).
    static LostWithItsLine::Line ofASignIn(const QElapsedTimer& watch, const KvmdDevice::Pace& pace)
    {
        return {.tls = true, .tookMs = watch.elapsed(), .itsTimeMs = qint64{pace.quietMs} * 5 / 2};
    }
    static LostWithItsLine::Line ofKeys(bool https, const QElapsedTimer& watch, const KvmdDevice::Pace& pace)
    {
        return {.tls = https, .tookMs = watch.elapsed(), .itsTimeMs = pace.quietMs};
    }
    static base::Error whyOf(const core::Status& status)
    {
        return {status.errorCode.toStdString(), status.errorMessage.toStdString()};
    }
    static QString said(const base::Result<core::Done>& done)
    {
        return done.ok() ? u"(done)"_s : QString::fromStdString(done.error().code + ": " + done.error().message);
    }
    // Whether they went, and where not, that they are asked for anew.
    static bool wentOrBegunAnew(const QString& went)
    {
        if (went != u"(done)"_s) {
            qInfo().noquote() << "begun anew: refused," << went;
        }
        return went == u"(done)"_s;
    }
    static QString said(const base::Result<core::Snapshot>& picture)
    {
        return picture.ok() ? u"(a picture)"_s
                            : QString::fromStdString(picture.error().code + ": " + picture.error().message);
    }
    // What its switch says of two inputs, one of them on screen; what its streamer says of the video on screen.
    static Answered twoInputsWith(int shown)
    {
        return good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}, QJsonObject{}}}}},
                     {u"summary"_s, QJsonObject{{u"active_port"_s, shown}}},
                     {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{true, true}}}}});
    }
    static Answered streamerSays(bool signal, int width, int height)
    {
        const QJsonObject source{{u"online"_s, signal},
                                 {u"captured_fps"_s, 60},
                                 {u"resolution"_s, QJsonObject{{u"width"_s, width}, {u"height"_s, height}}}};
        return good(
            {{u"streamer"_s, QJsonObject{{u"hdmi"_s, QJsonObject{{u"signal"_s, signal}}}, {u"source"_s, source}}}});
    }
    // An answer that is written once the test lets it (Answered::held), and not by how long a loaded PC took over
    // what the test waits for meanwhile.
    static Answered heldBy(Answered answer, const std::shared_ptr<std::atomic<bool>>& gate)
    {
        answer.held = gate;
        return answer;
    }
    static std::shared_ptr<std::atomic<bool>> shut() { return std::make_shared<std::atomic<bool>>(true); }
    // Room for answers that are held.
    static KvmdDevice::Pace patient()
    {
        KvmdDevice::Pace pace = quick();
        pace.quietMs = 20'000;
        pace.transferMs = 20'000;
        return pace;
    }
    // A short press of a KVM that has shown several inputs, whose board says off, once a look has said the video of the
    // computer on screen: refused for the board, whatever that video is (test_kvmd_board's; the second security review
    // of 0.3.0). In other words than those of the video not known: a refusal in these says that a look has said it.
    static void refusedForItsBoard(KvmdDevice& device, const MadeUpKvm& kvm)
    {
        const base::Result<core::Done> refused = doneBy(device, core::Action::plain(u"atx_power"_s));
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, std::string("power_unknown"));
        QCOMPARE(refused.error().message,
                 std::string("Nothing was pressed: whether this machine is on is not known. Its KVM's board says the "
                             "power light is off, and on a KVM with several inputs the board may be wired to another "
                             "computer than the one on screen, and what the screen shows says nothing of that "
                             "computer's power, so a press of the power button could shut a running machine down. A "
                             "hold of the power button still goes; to switch on the computer the board is wired to, "
                             "press the power button on the KVM's own page."));
        QVERIFY2(!kvm.did.contains("atx power"), kvm.did.join(", ").constData());
    }

    LostWithItsLine m_lost; // (a KVM that closes its connections without a word)

private slots:
    void init() { m_lost.rowBegins(); }
    void initTestCase()
    {
        // (Windows' own TLS is chosen before anything else touches TLS.)
        const KvmdDevice first(KvmdDevice::Where{}, QString());
    }

    // The web's KEYS_AFTER_READ: half a second.
    void keysFollowTheirReadWithinHalfASecond() { QCOMPARE(KvmdDevice::Pace{}.keysAfterReadMs, 500); }

    void keysGoTwiceInARowWhetherTheKvmKeepsItsConnectionsOrNot_data()
    {
        QTest::addColumn<bool>("https");
        QTest::addColumn<QString>("lines");
        QTest::addColumn<bool>("several");
        for (const bool https : {false, true}) {
            for (const QString& lines : {u"kept"_s, u"closed saying so"_s, u"closed without a word"_s}) {
                for (const bool several : {true, false}) {
                    QTest::addRow("%s, %s, %s", https ? "HTTPS" : "plain HTTP", qPrintable(lines),
                                  several ? "for one computer of several" : "as for one input")
                        << https << lines << several;
                }
            }
        }
    }

    // Keys twice in a row and a text, named for one computer of several or as for a KVM of one input, each right after
    // a read of its switch: on the connection it came on where the KVM keeps it, on one made for them where it closes
    // it after its answer, saying so or not. (Red before: refused at a polite close, and over HTTPS at every close.)
    // And each within half a second of that answer, the program's own pace, as the KVM has them: from its answer's
    // going out to their coming in, whatever this test's pace lets them. (The outside review of 0.2.1, 2.11: only the
    // three seconds of this test's pace were held, and keys a second late passed.) That half second is one of this
    // thread's turns (TurnsOfThisThread) and not of the PC's clock, by which a PC that stood still for a moment, or
    // had other work, was over it.
    void keysGoTwiceInARowWhetherTheKvmKeepsItsConnectionsOrNot()
    {
        QFETCH(bool, https);
        QFETCH(QString, lines);
        QFETCH(bool, several);
        const auto made = https ? std::make_unique<MadeUpKvm>(tls("first")) : std::make_unique<MadeUpKvm>();
        MadeUpKvm& kvm = *made;
        const bool kept = lines == u"kept"_s;
        const bool silently = lines == u"closed without a word"_s;
        if (kept) {
            kvm.stand->keepsLines = true;
        } else if (https) {
            kvm.closesAfterEachAnswer(silently);
        }
        if (several) {
            kvm.ports = {true, true};
        }
        KvmdDevice::Pace pace = patient();
        pace.keysAfterReadMs = 10'000;
        KvmdDevice device(whereOf(kvm, https), u"secret"_s, pace);
        QElapsedTimer watch;
        watch.start();
        const core::Status first = lookedAt(device);
        if (https && silently &&
            m_lost.beginsAnew("no_sign_in", whyOf(first), kvm.asked("/api/auth/login"), ofASignIn(watch, pace))) {
            keysGoTwiceInARowWhetherTheKvmKeepsItsConnectionsOrNot();
            return;
        }
        QCOMPARE(said(first), u"online"_s);
        if (!kept && !https) {
            // (Over plain HTTP signed in first: no password goes to a KVM closing its check's line, 2-C2.)
            kvm.closesAfterEachAnswer(silently);
        }
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        core::Action text = core::Action::type(u"ls"_s, true);
        if (several) {
            keys.input = 0;
            text.input = 0;
        }
        TurnsOfThisThread turns;
        QList<qint64> readAnsweredAt;
        QList<qint64> keysCameAt;
        kvm.stand->afterAnswer = [&] {
            if (kvm.stand->asked.constLast().path == "/api/switch") {
                readAnsweredAt.append(turns.ms());
            }
        };
        kvm.stand->beforeAnswer = [&] {
            if (kvm.stand->asked.constLast().path.startsWith("/api/hid/")) {
                keysCameAt.append(turns.ms());
            }
        };
        for (const core::Action& one : {keys, keys, text}) {
            const qsizetype before = kvm.did.size();
            watch.start();
            const base::Result<core::Done> done = doneBy(device, one);
            if (silently && !done &&
                m_lost.beginsAnew("dropped", done.error(), kvm.did.size() - before, ofKeys(https, watch, pace))) {
                keysGoTwiceInARowWhetherTheKvmKeepsItsConnectionsOrNot();
                return;
            }
            QCOMPARE(said(done), u"(done)"_s);
        }
        QCOMPARE(readAnsweredAt.size(), 3);
        QCOMPARE(keysCameAt.size(), 3);
        for (qsizetype at = 0; at < 3; ++at) {
            const qint64 afterMs = keysCameAt.at(at) - readAnsweredAt.at(at);
            QVERIFY2(afterMs >= 0 && afterMs < KvmdDevice::Pace{}.keysAfterReadMs,
                     qPrintable(u"keys came %1 ms after the read's answer"_s.arg(afterMs)));
        }
        QCOMPARE(kvm.did, (QList<QByteArray>{"keys ShiftLeft"_ba, "keys ShiftLeft"_ba, "type ls\n"_ba}));
        int sent = 0;
        for (qsizetype at = 1; at < kvm.stand->asked.size(); ++at) {
            const Asked& one = kvm.stand->asked.at(at);
            if (one.path.startsWith("/api/hid/")) {
                ++sent;
                const Asked& before = kvm.stand->asked.at(at - 1);
                QCOMPARE(before.path, "/api/switch"_ba);
                // On the line kept, right after its read; on one made for them where it closed that one.
                if (kept) {
                    QCOMPARE(one.line, before.line);
                } else {
                    QVERIFY2(one.line != before.line, qPrintable(u"line %1"_s.arg(one.line)));
                }
            }
        }
        QCOMPARE(sent, 3);
    }

    void keysAreNotSentOnAConnectionLetInLaterThanTheirTime_data()
    {
        QTest::addColumn<bool>("https");
        QTest::addColumn<bool>("silently");
        QTest::addColumn<bool>("several");
        for (const bool https : {true, false}) {
            for (const bool silently : {false, true}) {
                for (const bool several : {true, false}) {
                    QTest::addRow("%s, closed %s, %s", https ? "HTTPS" : "plain HTTP",
                                  silently ? "without a word" : "saying so",
                                  several ? "for one computer of several" : "as for one input")
                        << https << silently << several;
                }
            }
        }
    }

    // A KVM that closes its connection after the read of its switch, and lets the next one in only after their time:
    // the keys are not sent, and that is said when their time is over, not when it lets them in: nothing of them went,
    // over HTTPS and over plain HTTP alike, and it is said so (the web's words of _TooLate). Afterwards, let in at
    // once, they go. (Red at first: over plain HTTP they went when it let them in; then, over plain HTTP they were
    // said to have perhaps gone: the outside review of 0.2.1.)
    void keysAreNotSentOnAConnectionLetInLaterThanTheirTime()
    {
        QFETCH(bool, https);
        QFETCH(bool, silently);
        QFETCH(bool, several);
        constexpr int letInAfterMs = 3000;
        const auto made =
            https ? std::make_unique<MadeUpKvm>(tls("first")) : std::make_unique<MadeUpKvm>(heldInTheClear());
        MadeUpKvm& kvm = *made;
        QVERIFY(kvm.stand->isListening());
        if (https) {
            kvm.closesAfterEachAnswer(silently);
        }
        if (several) {
            kvm.ports = {true, true};
        }
        KvmdDevice::Pace pace = quick();
        pace.keysAfterReadMs = 600;
        KvmdDevice device(whereOf(kvm, https), u"secret"_s, pace);
        QElapsedTimer watch;
        watch.start();
        const core::Status first = lookedAt(device);
        if (https && silently &&
            m_lost.beginsAnew("no_sign_in", whyOf(first), kvm.asked("/api/auth/login"), ofASignIn(watch, pace))) {
            keysAreNotSentOnAConnectionLetInLaterThanTheirTime();
            return;
        }
        QCOMPARE(said(first), u"online"_s);
        if (!https) {
            kvm.closesAfterEachAnswer(silently); // (over plain HTTP signed in first, 2-C2)
        }
        // From the read of its switch on, the next connection is let in late.
        QElapsedTimer read;
        bool letLate = true;
        kvm.stand->beforeAnswer = [&] {
            if (!letLate || kvm.stand->asked.constLast().path != "/api/switch") {
                return;
            }
            read.start();
            if (https) {
                QVERIFY(kvm.stand->letInOnlyAfter(letInAfterMs));
            } else {
                kvm.stand->holdCallers(true);
                QTimer::singleShot(letInAfterMs, kvm.stand.get(), [&kvm] { kvm.stand->holdCallers(false); });
            }
        };
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        if (several) {
            keys.input = 0;
        }
        // (When it was answered, as the answer came: not when this thread looked next. The outside review of 0.2.1,
        // 2.11.)
        qint64 answeredMs = -1;
        // (Asked again where the read of its switch never came to the KVM, and nothing was late: it had gone out on a
        // line that the KVM was closing.)
        std::optional<base::Result<core::Done>> answered;
        for (int asking = 0; asking < 5 && !read.isValid(); ++asking) {
            if (asking > 0) {
                qInfo("begun anew: the read of its switch never came to the KVM");
            }
            watch.start();
            answered.emplace(answerTo<core::Done>([&](auto done) {
                device.act(keys, [&answeredMs, &read, done = std::move(done)](base::Result<core::Done> answer) {
                    answeredMs = read.isValid() ? read.elapsed() : -1;
                    done(std::move(answer));
                });
            }));
        }
        const base::Result<core::Done>& refused = *answered;
        if (silently && !refused &&
            m_lost.beginsAnew("dropped", refused.error(), kvm.did.size(), ofKeys(https, watch, pace))) {
            keysAreNotSentOnAConnectionLetInLaterThanTheirTime();
            return;
        }
        QVERIFY2(answeredMs >= 0, qPrintable(said(refused)));
        QVERIFY(!refused.ok());
        QCOMPARE(said(refused),
                 u"input_changed: qKVM could not tell which computer it shows now (its keys waited for a connection to "
                 "it after it was asked), and keys and text go to the one on screen. Nothing was sent: look at it "
                 "again."_s);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        // Said at their time, not when it let them in.
        QVERIFY2(answeredMs < letInAfterMs - 1000, qPrintable(u"answered %1 ms after the read"_s.arg(answeredMs)));
        // And nothing reached it, also once it let that connection in.
        QTest::qWait(std::max(0, letInAfterMs + 1000 - static_cast<int>(read.elapsed())));
        QVERIFY(kvm.did.isEmpty());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
        // Let in at once again: they go.
        letLate = false;
        if (https) {
            kvm.stand->letInOnlyAfter(0);
        }
        // (Asked until they are gone, for the same.)
        QString went;
        QVERIFY2(QTest::qWaitFor(
                     [&] {
                         went = said(doneBy(device, keys));
                         return wentOrBegunAnew(went);
                     },
                     20'000),
                 qPrintable(went));
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
    }

    void keysAreNotSentWhereTheirReadsAnswerWasTakenUpLate_data()
    {
        QTest::addColumn<bool>("https");
        QTest::addColumn<bool>("kept");
        for (const bool https : {true, false}) {
            for (const bool kept : {true, false}) {
                QTest::addRow("%s, its connection %s", https ? "HTTPS" : "plain HTTP", kept ? "kept" : "closed")
                    << https << kept;
            }
        }
    }

    // The half second runs from the answer of its switch, not from when this thread took that answer up: the answer
    // came, this thread (the interface's, which is the stand-in's here) was busy elsewhere for longer than the half
    // second, and another computer was put on screen meanwhile. The keys named for the one it showed are not sent, and
    // that is said as what it was; held no longer, they go. (Red before: the half second began when the answer was
    // taken up, and the keys went to the computer on screen then: the outside review of 0.2.1, 2.1.)
    void keysAreNotSentWhereTheirReadsAnswerWasTakenUpLate()
    {
        QFETCH(bool, https);
        QFETCH(bool, kept);
        // (Held for three times the half second of its pace, the program's own; and well within the read's own bounds,
        // so that the read is answered whole once this thread is free again, as a busy interface finds it.)
        constexpr int busyMs = 1500;
        const auto made = https ? std::make_unique<MadeUpKvm>(tls("first")) : std::make_unique<MadeUpKvm>();
        MadeUpKvm& kvm = *made;
        if (kept) {
            kvm.stand->keepsLines = true;
        } else if (https) {
            kvm.closesAfterEachAnswer(false);
        }
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = quick();
        pace.keysAfterReadMs = KvmdDevice::Pace{}.keysAfterReadMs;
        pace.quietMs = 8000;
        pace.transferMs = 8000;
        QCOMPARE(pace.keysAfterReadMs * 3, busyMs);
        KvmdDevice device(whereOf(kvm, https), u"secret"_s, pace);
        QCOMPARE(said(lookedAt(device)), u"online"_s);
        if (!kept && !https) {
            kvm.closesAfterEachAnswer(false); // (over plain HTTP signed in first, 2-C2)
        }
        bool busy = true;
        kvm.stand->afterAnswer = [&] {
            if (!busy || kvm.stand->asked.constLast().path != "/api/switch") {
                return;
            }
            busy = false;
            kvm.shown = 1; // (another of its clients puts the other computer on screen, right after its answer)
            QThread::msleep(busyMs);
        };
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        const base::Result<core::Done> refused = doneBy(device, keys);
        QVERIFY(!busy);
        QCOMPARE(said(refused),
                 u"input_changed: qKVM could not tell which computer it shows now (this PC was too busy to send them "
                 "within half a second of its answer), and keys and text go to the one on screen. Nothing was sent: "
                 "look at it again."_s);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        QTest::qWait(300);
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
        // This thread not held: they go, to the one it shows now, as named.
        keys.input = 1;
        // (Asked until they are gone: a PC that stands still for half a second here has them refused as above, with
        // nothing sent.)
        QString went;
        QVERIFY2(QTest::qWaitFor(
                     [&] {
                         went = said(doneBy(device, keys));
                         return wentOrBegunAnew(went);
                     },
                     20'000),
                 qPrintable(went));
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
    }

    void keysFollowASlowAnswerOfTheirSwitch_data()
    {
        QTest::addColumn<bool>("https");
        QTest::addColumn<QString>("lines");
        for (const bool https : {true, false}) {
            for (const QString& lines : {u"kept"_s, u"closed saying so"_s, u"closed without a word"_s}) {
                QTest::addRow("%s, %s", https ? "HTTPS" : "plain HTTP", qPrintable(lines)) << https << lines;
            }
        }
    }

    // The half second runs from the answer of its switch as it came, not from the read's going out: a KVM whose switch
    // answers later than that after it was asked (a slow round trip, or a KVM busy for a moment), and that keeps its
    // connection or closes it after each answer, saying so or not, has its keys sent, and within that time of its
    // answer. (Red before: counted from the read's going out, they were refused there, every one, as "this PC was too
    // busy": the review of the 0.2.1 round, L2.)
    void keysFollowASlowAnswerOfTheirSwitch()
    {
        QFETCH(bool, https);
        QFETCH(QString, lines);
        constexpr int answersAfterMs = 1500;
        const auto made = https ? std::make_unique<MadeUpKvm>(tls("first")) : std::make_unique<MadeUpKvm>();
        MadeUpKvm& kvm = *made;
        const bool silently = lines == u"closed without a word"_s;
        if (lines == u"kept"_s) {
            kvm.stand->keepsLines = true;
        } else if (https) {
            kvm.closesAfterEachAnswer(silently);
        }
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = quick();
        pace.keysAfterReadMs = 1000; // (shorter than its switch takes to answer; room for TLS on a busy PC)
        pace.quietMs = 8000;
        pace.transferMs = 8000;
        QVERIFY(answersAfterMs > pace.keysAfterReadMs);
        KvmdDevice device(whereOf(kvm, https), u"secret"_s, pace);
        QElapsedTimer watch;
        watch.start();
        const core::Status first = lookedAt(device);
        if (https && silently &&
            m_lost.beginsAnew("no_sign_in", whyOf(first), kvm.asked("/api/auth/login"), ofASignIn(watch, pace))) {
            keysFollowASlowAnswerOfTheirSwitch();
            return;
        }
        QCOMPARE(said(first), u"online"_s);
        if (lines != u"kept"_s && !https) {
            // (Over plain HTTP signed in first: no password goes to a KVM closing its check's line, 2-C2.)
            kvm.closesAfterEachAnswer(silently);
        }
        kvm.switchAfterMs = answersAfterMs;
        QElapsedTimer clock;
        clock.start();
        TurnsOfThisThread turns;
        qint64 askedAt = -1;
        qint64 keysCameAt = -1;
        qint64 inTurns = 0;
        kvm.stand->beforeAnswer = [&] {
            const QByteArray& path = kvm.stand->asked.constLast().path;
            if (path == "/api/switch") {
                askedAt = clock.elapsed();
                turns.again();
            } else if (path.startsWith("/api/hid/")) {
                keysCameAt = clock.elapsed();
                inTurns = turns.ms();
            }
        };
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        watch.start();
        const base::Result<core::Done> done = doneBy(device, keys);
        if (silently && !done &&
            m_lost.beginsAnew("dropped", done.error(), kvm.did.size(), ofKeys(https, watch, pace))) {
            keysFollowASlowAnswerOfTheirSwitch();
            return;
        }
        QCOMPARE(said(done), u"(done)"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
        // (After its answer, which came answersAfterMs after it was asked at the soonest; and within the half second of
        // the pace after that, on a PC whose timers come late by a few tens of milliseconds.)
        QVERIFY(askedAt >= 0);
        const qint64 afterMs = keysCameAt - askedAt;
        QVERIFY2(
            afterMs >= answersAfterMs && inTurns < answersAfterMs + pace.keysAfterReadMs + 250,
            qPrintable(u"keys came %1 ms after their read was asked, %2 of them turns"_s.arg(afterMs).arg(inTurns)));
    }

    // Over plain HTTP, a KVM (or whatever answers in its place) that says something on the connection made for the keys
    // before they go: what it said is no answer to them, nothing of them goes, and that is said by its own words. The
    // connection was let in in time, so that they waited for one, as it was said, was not why (the outside review of
    // 0.2.1). Where the next says nothing first, they go.
    void keysWhoseConnectionSpeaksFirstAreNotSentAndSaidSo()
    {
        std::unique_ptr<QTcpServer> held = heldInTheClear();
        QTcpServer* const server = held.get(); // (its words first: held_in_the_clear.h)
        MadeUpKvm kvm(std::move(held));
        QVERIFY(kvm.stand->isListening());
        KvmdDevice::Pace pace = quick();
        pace.keysAfterReadMs = 10'000; // (room on a busy PC)
        KvmdDevice device(whereOf(kvm, false), u"secret"_s, pace);
        QCOMPARE(said(lookedAt(device)), u"online"_s);
        kvm.closesAfterEachAnswer(false); // (over plain HTTP signed in first, 2-C2)
        std::atomic<bool> notThere{false};
        kvm.stand->beforeAnswer = [&kvm, server, &notThere] {
            if (kvm.stand->asked.constLast().path == "/api/switch") {
                // (The outside re-check of 0.2.1, n1.7: the words are sent as this thread takes the line, and the
                // keys' line, on a thread of its own, may ask in that same moment, and ask first. So that thread is
                // held, once it is about to hand its question over, until the words are in its socket: the question
                // cannot be first then, however busy this PC is. The second re-check, r2.7: until Windows says that
                // the other end has them, which is what the count of the fixture is, and not a sleep after it; and
                // that they were is looked at once the keys are answered.)
                core::lines::aboutToGive([server, &notThere] {
                    QElapsedTimer waited;
                    waited.start();
                    while (core::testing::saidFirstTo(*server) == 0 && waited.elapsed() < 60'000) {
                        QThread::msleep(1);
                    }
                    if (core::testing::saidFirstTo(*server) == 0) {
                        notThere = true;
                    }
                    return true;
                });
                server->setProperty(
                    "saysFirst", "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n{}"_ba);
            }
        };
        const core::Action keys = core::Action::press(u"ShiftLeft"_s);
        const base::Result<core::Done> refused = doneBy(device, keys);
        kvm.stand->beforeAnswer = {};
        core::lines::aboutToGive({});
        server->setProperty("saysFirst", QVariant());
        QVERIFY2(!notThere, "the words were not in the keys' line's socket within a minute, and the line asked");
        QVERIFY(!refused.ok());
        QCOMPARE(said(refused),
                 u"input_changed: qKVM could not tell which computer it shows now (it sent something before its keys "
                 "were sent), and keys and text go to the one on screen. Nothing was sent: look at it again."_s);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        QTest::qWait(300);
        QVERIFY(kvm.did.isEmpty());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
        QCOMPARE(said(doneBy(device, keys)), u"(done)"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
    }

    // The second re-check of the outside review of 0.2.1, r2.2: what a look's read of the switch says after a read that
    // was asked after it was shown (here, one right before keys) is no fresh word of the input on screen: it does not
    // renew what the card asking for the input hears (lookAtItsInput), nor put its own words in place of the newer
    // read's. (Red before: a read that failed late was said as a word of the input, and held keyboard and mouse on the
    // input shown before.)
    void aLooksOlderReadThatFailsLateIsNoFreshWordOfTheInputOnScreen()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        QCOMPARE(lookedAt(device).shownPort, 0);
        const auto gate = shut();
        kvm.first["/api/switch"_ba].append(heldBy(Answered{502, "502 Bad Gateway"_ba}, gate));
        const int reads = kvm.asked("/api/switch");
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/switch"), reads + 1, 30'000);
        // Keys for the first input read its switch afresh, which says it is on screen, and are sent.
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        QCOMPARE(said(doneBy(device, keys)), u"(done)"_s);
        QCOMPARE(kvm.asked("/api/switch"), reads + 2);
        QVERIFY(over.isEmpty());
        std::optional<bool> word;
        device.lookAtItsInput(60'000, [&word](bool read) { word = read; });
        gate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(word.has_value(), 60'000);
        QVERIFY(!*word);
        QCOMPARE(over.count(), 1);
        QCOMPARE(device.status().shownPort, 0);
    }

    // ...nor does a read beside a look that is held by a slow detail, asked before the keys' read and answered after
    // it.
    void aReadBesideALookThatFailsLateIsNoFreshWordOfTheInputOnScreen()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        QCOMPARE(lookedAt(device).shownPort, 0);
        const auto infoGate = shut();
        kvm.instead["/api/info"_ba] = heldBy(good({{u"health"_s, QJsonObject{}}}), infoGate);
        const QSignalSpy came(&device, &KvmdDevice::switchReadCame);
        const QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        // (Its own read of the switch is shown, the look held by its info.)
        QTRY_COMPARE_WITH_TIMEOUT(came.count(), 1, 30'000);
        const auto sideGate = shut();
        std::atomic<bool> written{false};
        Answered unsaid = heldBy(Answered{502, "502 Bad Gateway"_ba}, sideGate);
        unsaid.whenOver = [&written] { written = true; };
        kvm.first["/api/switch"_ba].append(unsaid);
        const int reads = kvm.asked("/api/switch");
        std::optional<bool> beforeKeys;
        device.lookAtItsInput(60'000, [&beforeKeys](bool read) { beforeKeys = read; });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/switch"), reads + 1, 30'000);
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        QCOMPARE(said(doneBy(device, keys)), u"(done)"_s);
        // (A read for keys is a word of the input for whoever asked before it.)
        QTRY_VERIFY_WITH_TIMEOUT(beforeKeys.has_value(), 30'000);
        QVERIFY(*beforeKeys);
        std::optional<bool> afterKeys;
        device.lookAtItsInput(30'000, [&afterKeys](bool read) { afterKeys = read; });
        sideGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(written, 30'000);
        infoGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(afterKeys.has_value(), 60'000);
        QVERIFY(!*afterKeys);
        QCOMPARE(device.status().shownPort, 0);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 30'000);
    }

    // The second re-check of the outside review of 0.2.1, r2.4: a look that begins while a read of the switch beside
    // another look is out takes what that read says, as its own, and asks none of its own: one read at a time (SPEC
    // section 8). (Red before: both went out, and both were shown, the later one's word being the older state.)
    // The third re-check, t2.7: and it is not over before that read is in, and says what the read said when it is (a
    // look that neither asked nor took the read was over as soon as its other questions were answered, and the test saw
    // the read's word in the status afterwards all the same). So what the look is over for is counted by its own
    // questions answered, and not by a time, and what it says is looked at as it ends. (Planted: a look that neither
    // asks nor takes: red at its end, with the status before the read.)
    void aLookThatBeginsWhileASwitchReadBesideItIsOutTakesWhatItSaysAndAsksNoSecond()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        QCOMPARE(lookedAt(device).shownPort, 0);
        const auto streamerGate = shut();
        kvm.first["/api/streamer"_ba].append(heldBy(streamerSays(true, 1920, 1080), streamerGate));
        // (It says the second input is on screen; the KVM itself, asked afresh, would say the first.)
        const auto sideGate = shut();
        kvm.first["/api/switch"_ba].append(heldBy(twoInputsWith(1), sideGate));
        // The look's other questions, answered as the stand-in does but counted once written.
        const auto answered = std::make_shared<std::atomic<int>>(0);
        const auto counted = [answered](Answered answer) {
            answer.whenOver = [answered] { answered->fetch_add(1); };
            return answer;
        };
        kvm.first["/api/info"_ba].append(counted(good({{u"health"_s, QJsonObject{}}})));
        kvm.first["/api/hid"_ba].append(
            counted(good({{u"keyboard"_s, QJsonObject{{u"online"_s, true}}},
                          {u"mouse"_s, QJsonObject{{u"online"_s, true}, {u"absolute"_s, true}}}})));
        kvm.first["/api/atx"_ba].append(
            counted(good({{u"enabled"_s, false},
                          {u"busy"_s, false},
                          {u"leds"_s, QJsonObject{{u"power"_s, false}, {u"hdd"_s, false}}}})));
        const int reads = kvm.asked("/api/switch");
        const QSignalSpy over(&device, &KvmdDevice::looked);
        // What the look says as it ends.
        std::optional<int> shownAtTheEnd;
        std::optional<qsizetype> portsAtTheEnd;
        const QMetaObject::Connection watching = connect(&device, &KvmdDevice::looked, &device, [&] {
            shownAtTheEnd = device.status().shownPort;
            portsAtTheEnd = device.status().ports.size();
        });
        std::optional<bool> word;
        device.look();
        device.lookAtItsInput(60'000, [&word](bool read) { word = read; });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/switch"), reads + 1, 30'000);
        streamerGate->store(false);
        // (Its look is under way when its details are asked, and has every answer to them once they are written: all
        // it still waits for is the read.) The fourth re-check, t2.7: written is not taken. The stand-in counts the
        // replies it wrote, and a look may not have read the last of them when the read beside it is let go of: a look
        // that skipped the join could then take the read's published port as its own and pass every assertion below.
        // So the case waits for the driver's own count (KvmdDevice::lookWaits): every part of the look is in but one,
        // and that one is its wait for the read beside it. A look that neither asked nor took that read is over by now,
        // and never comes to this state. (Planted: red at this wait.)
        QTRY_COMPARE_WITH_TIMEOUT(answered->load(), 3, 30'000);
        QTRY_VERIFY2_WITH_TIMEOUT(device.lookWaits().parts == 1 && device.lookWaits().switchRead == 1,
                                  "the look does not wait for the read of the switch that is out beside it", 30'000);
        QVERIFY(over.isEmpty());
        sideGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        disconnect(watching);
        QTRY_VERIFY_WITH_TIMEOUT(word.has_value(), 30'000);
        QVERIFY(*word);
        QCOMPARE(kvm.asked("/api/switch"), reads + 1);
        QCOMPARE(shownAtTheEnd.value_or(-9), 1);
        QCOMPARE(portsAtTheEnd.value_or(-9), 2);
        QCOMPARE(device.status().shownPort, 1);
        QCOMPARE(device.status().ports.size(), 2);
    }

    // The second re-check of the outside review of 0.2.1, r2.10: where its switch says another computer is on screen
    // than the one the video was of, before the look that asked is over, the card says nothing of the video (its
    // signal and its size) until that look has said it, and not what the computer before it had. (Red before: the
    // card showed the second computer with the first's missing signal.)
    void theVideoOfAnotherInputIsNotShownBeforeALookHasSeenIt()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.signal = false;
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        // (The first look of a driver of a KVM with a switch says nothing of the video, as its streamer was asked
        // before its switch: the sixth re-check of the outside review of 0.2.1, u2.7. The second look says it.)
        static_cast<void>(lookedAt(device));
        const core::Status before = lookedAt(device);
        QCOMPARE(before.shownPort, 0);
        QCOMPARE(before.state, u"no_signal"_s);
        QCOMPARE(before.signal, std::optional<bool>(false));
        // The other computer, with a picture, is on screen.
        kvm.shown = 1;
        kvm.signal = true;
        kvm.width = 1280;
        kvm.height = 720;
        const auto infoGate = shut();
        kvm.instead["/api/info"_ba] = heldBy(good({{u"health"_s, QJsonObject{}}}), infoGate);
        std::optional<core::Status> meanwhile;
        device.lookAtItsInput(60'000, [&](bool read) {
            if (read) {
                meanwhile = device.status();
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(meanwhile.has_value(), 60'000);
        const core::Status seen = meanwhile.value_or(core::Status{});
        QCOMPARE(seen.shownPort, 1);
        QVERIFY(!seen.signal.has_value());
        QCOMPARE(seen.width, 0);
        QCOMPARE(seen.height, 0);
        QVERIFY2(seen.state != u"no_signal"_s, qPrintable(seen.state));
        // The look that was under way ends: it began before the other computer came onto the screen, so what its
        // streamer said is no word of this one (the fifth re-check of the outside review of 0.2.1, u2.7: it was
        // shown as that one's), and the card says nothing of the video yet. The next look says it. (Planted: the
        // look's own word shown, red at the first.)
        const QSignalSpy over(&device, &KvmdDevice::looked);
        infoGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        QCOMPARE(device.status().shownPort, 1);
        QVERIFY(!device.status().signal.has_value());
        QCOMPARE(device.status().width, 0);
        QCOMPARE(device.status().height, 0);
        kvm.instead.remove("/api/info"_ba);
        const core::Status said = lookedAt(device);
        QCOMPARE(said.signal, std::optional<bool>(true));
        QCOMPARE(said.width, 1280);
        QCOMPARE(said.height, 720);
        QCOMPARE(said.shownPort, 1);
        QCOMPARE(said.state, u"online"_s);
    }

    // What a board's press takes of time, made short (test_kvmd_board's).
    static KvmdDevice::Pace pressing()
    {
        KvmdDevice::Pace pace = patient();
        pace.pressHeldMs = 250;
        pace.longPressHeldMs = 700;
        pace.boardAnswerMs = 1200;
        pace.seenWithinMs = 1500;
        pace.seenEveryMs = 100;
        return pace;
    }

    // The third re-check of the outside review of 0.2.1, t2.1: the video of the computer that was on screen is let go
    // of when another comes onto it (r2.10), and that is no "no picture": a board that says off, beside a computer
    // whose video no look has said, is no witness of its power, and a short press of the power button (its board's or
    // its Fingerbot's) is refused in that look, as it is beside a picture, with nothing pressed. Only a look that began
    // after the other computer came onto the screen says its video (the look under way when it came may have asked its
    // streamer before; one that failed says nothing); the press is refused for its board alone from there, as on any
    // KVM that has shown several inputs (the second security review of 0.3.0). (Planted, in turn: no refusal for the
    // unknown video, red at the press; a look that began before taken as one that has said it, red at the status after
    // it; one that failed taken as one that has, red at the failed look; no clearing, red at the last press's words.)
    void aShortPressIsRefusedWhileNoLookHasSaidTheVideoOfTheInputThatCameOnScreen()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.fingerbot = true;
        kvm.ports = {true, true};
        kvm.signal = true;
        KvmdDevice device(kvm.where(), u"secret"_s, pressing());
        // (The first look of a driver of a KVM with a switch says nothing of the video, as its streamer was asked
        // before its switch: the sixth re-check of the outside review of 0.2.1, u2.7. The second look says it.)
        static_cast<void>(lookedAt(device));
        const core::Status before = lookedAt(device);
        QCOMPARE(before.shownPort, 0);
        QCOMPARE(before.power, std::optional<bool>(false));
        QCOMPARE(before.signal, std::optional<bool>(true));
        QVERIFY(!before.videoUnsure);
        // Another computer, running, is put on screen at the KVM; its video is not looked at yet (the look that reads
        // its switch is held by its info).
        kvm.shown = 1;
        const auto infoGate = shut();
        kvm.instead["/api/info"_ba] = heldBy(good({{u"health"_s, QJsonObject{}}}), infoGate);
        std::optional<core::Status> meanwhile;
        device.lookAtItsInput(60'000, [&](bool read) {
            if (read) {
                meanwhile = device.status();
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(meanwhile.has_value(), 60'000);
        const core::Status unsaid = meanwhile.value_or(core::Status{});
        QCOMPARE(unsaid.shownPort, 1);
        QVERIFY(!unsaid.signal.has_value());
        QVERIFY(unsaid.videoUnsure);
        QCOMPARE(unsaid.power, std::optional<bool>(false));
        for (const char* kind : {"atx_power", "fingerbot_power"}) {
            const base::Result<core::Done> refused = doneBy(device, core::Action::plain(QString::fromLatin1(kind)));
            QVERIFY2(!refused, kind);
            QCOMPARE(refused.error().code, std::string("power_unknown"));
            QVERIFY2(QString::fromStdString(refused.error().message).contains(u"has not been looked at yet"_s),
                     refused.error().message.c_str());
        }
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        // The look that was under way ends, with a video of its own (its streamer was asked before the switch was
        // read): that is no word of the computer now on screen, and the press is refused still.
        const QSignalSpy over(&device, &KvmdDevice::looked);
        infoGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        QVERIFY(device.status().videoUnsure);
        // The fifth re-check of the outside review of 0.2.1, u2.7: and what that look's streamer said (a picture, and
        // its size) is not shown under the other computer's port as if it were a word of it. (Planted: the look's
        // fields kept, red here.)
        const core::Status ended = device.status();
        QCOMPARE(ended.shownPort, 1);
        QVERIFY(!ended.signal.has_value());
        QCOMPARE(ended.width, 0);
        QCOMPARE(ended.height, 0);
        QVERIFY2(ended.state != u"no_signal"_s, qPrintable(ended.state));
        const base::Result<core::Done> stillRefused = doneBy(device, core::Action::plain(u"atx_power"_s));
        QVERIFY(!stillRefused);
        QCOMPARE(stillRefused.error().code, std::string("power_unknown"));
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        // A look that failed says nothing of any video: the press is refused for it as before.
        // (An answer that is none of a KVM's own, and not a line that dropped: that holds the KVM down for a while.)
        kvm.instead["/api/streamer"_ba] = refusal(500, u"InternalError"_s, u"broken"_s);
        const core::Status failed = lookedAt(device);
        QVERIFY2(!failed.errorCode.isEmpty(), "the look was to fail");
        QVERIFY(failed.videoUnsure);
        kvm.instead.remove("/api/streamer"_ba);
        // A look that began after: no picture there, and the video said. (Its board's word is no witness all the same,
        // on a KVM of several inputs: the press is refused for that, in its own words.)
        kvm.instead.remove("/api/info"_ba);
        kvm.signal = false;
        const core::Status after = lookedAt(device);
        QCOMPARE(after.signal, std::optional<bool>(false));
        QVERIFY(!after.videoUnsure);
        refusedForItsBoard(device, kvm);
    }

    // The fourth re-check of the outside review of 0.2.1, t2.1 (the part that was left): a look that began after the
    // other computer came onto the screen and answered, with a streamer that says nothing of a picture (one at rest
    // says none), has not said the video either: a short press stays refused, as the card says nothing of the power,
    // until a look says whether there is a picture, by its streamer's word or by what a picture of the computer said
    // (the answer to a snapshot says it). (Planted: any answered look clears the mark, red at the first press.)
    void aShortPressIsRefusedStillWhereTheLooksAfterTheSwitchSayNothingOfAPicture()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.fingerbot = true;
        kvm.ports = {true, true};
        kvm.signal = true;
        // (What a picture said is believed for as long as the KVM is kept awake after it, here a minute: a PC may stand
        // still between the picture and the look after it.)
        KvmdDevice::Pace pace = pressing();
        pace.restAfterMs = 60'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        // (The first look of a driver of a KVM with several inputs says nothing of its video, which holds a short press
        // until the next look says it: the sixth re-check of the outside review of 0.2.1, u2.7.)
        QVERIFY(lookedAt(device).videoUnsure);
        QVERIFY(!lookedAt(device).videoUnsure);
        // Another computer, running, is put on screen at the KVM; the look that reads its switch finds it, and its
        // streamer says nothing of a picture from then on (as one does that rests).
        kvm.shown = 1;
        kvm.instead["/api/streamer"_ba] = good({{u"streamer"_s, QJsonValue::Null}});
        const core::Status found = lookedAt(device);
        QCOMPARE(found.shownPort, 1);
        QVERIFY(found.videoUnsure);
        // The look after it began after the switch, and answered, with no word of a picture.
        const core::Status silent = lookedAt(device);
        QVERIFY2(silent.errorCode.isEmpty(), qPrintable(silent.errorCode));
        QCOMPARE(silent.shownPort, 1);
        QVERIFY(!silent.signal.has_value());
        QCOMPARE(silent.power, std::optional<bool>(false));
        QVERIFY(silent.videoUnsure);
        for (const char* kind : {"atx_power", "fingerbot_power"}) {
            const base::Result<core::Done> refused = doneBy(device, core::Action::plain(QString::fromLatin1(kind)));
            QVERIFY2(!refused, kind);
            QCOMPARE(refused.error().code, std::string("power_unknown"));
        }
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        // A picture of the computer on screen says there is none (the answer to its snapshot says it), and the look
        // that follows has said the video, by that picture (the press is refused for its board alone then).
        kvm.signal = false;
        std::optional<base::Result<core::Snapshot>> picture;
        device.askSnapshot(400, [&picture](const base::Result<core::Snapshot>& answer) { picture = answer; });
        QTRY_VERIFY_WITH_TIMEOUT(picture.has_value(), 30'000);
        QVERIFY2(picture.has_value() && picture->ok(), "the picture was to be had");
        const core::Status said = lookedAt(device);
        QVERIFY2(said.errorCode.isEmpty(), qPrintable(said.errorCode));
        QCOMPARE(said.signal, std::optional<bool>(false));
        QVERIFY(!said.videoUnsure);
        refusedForItsBoard(device, kvm);
    }

    // The same where the program itself put the other computer on screen (act, "port"): the video said before is of the
    // computer before, here a machine with no picture whose board's "off" was believed, and a short press went through
    // on the one that is running now. (Planted: no refusal for the unknown video: red at the press.)
    void aShortPressIsRefusedAfterTheProgramSwitchedItsKvmUntilALookHasSaidTheVideo()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.ports = {true, true};
        kvm.signal = false;
        KvmdDevice device(kvm.where(), u"secret"_s, pressing());
        // (The first look of a driver of a KVM with a switch says nothing of the video, as its streamer was asked
        // before its switch: the sixth re-check of the outside review of 0.2.1, u2.7. The second look says it.)
        static_cast<void>(lookedAt(device));
        const core::Status before = lookedAt(device);
        QCOMPARE(before.signal, std::optional<bool>(false));
        QCOMPARE(before.state, u"no_signal"_s);
        QCOMPARE(before.width, 1920);
        QCOMPARE(before.keyboard, std::optional<bool>(true));
        QVERIFY(!before.videoUnsure);
        // (Its board, as ever, with no picture: believed.)
        kvm.signal = true;
        QVERIFY2(doneBy(device, core::Action::show(1)), "the other computer on screen");
        QCOMPARE(kvm.shown, 1);
        QVERIFY(device.status().videoUnsure);
        // The fourth re-check of the outside review of 0.2.1, u2.7: what the status said of the computer before (its
        // signal and size, its keyboard) is not shown under the other one's port until a look has said it: the card
        // showed the old signal and size for that moment. (Planted: the fields kept, red here.)
        const core::Status meanwhile = device.status();
        QCOMPARE(meanwhile.shownPort, 1);
        QVERIFY(!meanwhile.signal.has_value());
        QCOMPARE(meanwhile.width, 0);
        QCOMPARE(meanwhile.height, 0);
        QVERIFY2(meanwhile.state != u"no_signal"_s, qPrintable(meanwhile.state));
        QVERIFY(!meanwhile.keyboard.has_value());
        const base::Result<core::Done> refused = doneBy(device, core::Action::plain(u"atx_power"_s));
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, std::string("power_unknown"));
        QVERIFY2(!kvm.did.contains("atx power"), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        // A look of the computer now on screen: it has a picture, and the press is refused as ever.
        const core::Status seen = lookedAt(device);
        QCOMPARE(seen.signal, std::optional<bool>(true));
        QVERIFY(!seen.videoUnsure);
        const base::Result<core::Done> besidePicture = doneBy(device, core::Action::plain(u"atx_power"_s));
        QVERIFY(!besidePicture);
        QCOMPARE(besidePicture.error().code, std::string("power_unknown"));
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
    }

    // The fifth re-check of the outside review of 0.2.1, v2.6: the driver a password edit (or any change of what a
    // driver is made of) makes in place of the one before goes on as that one was where another computer came onto
    // the screen and no look has said its video yet: the new driver has no word of it either, and a board's "off" is
    // no witness of the power for it, so a short press stays refused until a look of its own says the video. (Red
    // before: the new driver took the board's "off" for a machine that is off, and pressed. Planted: the guard not
    // handed on, red at the press.) A driver of another KVM takes nothing of it.
    void aDriverMadeInPlaceOfOneWhoseVideoWasUnknownGoesOnWithoutItsVideo()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.fingerbot = true;
        kvm.ports = {true, true};
        kvm.signal = false;
        const auto kept = std::make_shared<core::KvmdKept>();
        KvmdDevice before(kvm.where(), u"secret"_s, pressing());
        before.keepWith(kept);
        // (The first look of a driver of a KVM with several inputs says nothing of its video, which holds a short press
        // until the next look says it: the sixth re-check of the outside review of 0.2.1, u2.7.)
        QVERIFY(lookedAt(before).videoUnsure);
        QVERIFY(!lookedAt(before).videoUnsure);
        kvm.signal = true;
        QVERIFY2(doneBy(before, core::Action::show(1)), "the other computer on screen");
        QVERIFY(before.status().videoUnsure);
        // (Its streamer rests from here: it says nothing of a picture.)
        kvm.instead["/api/streamer"_ba] = good({{u"streamer"_s, QJsonValue::Null}});
        {
            // A driver made for it as it is: the same KVM, its password edited.
            kvm.password = u"another"_s;
            KvmdDevice after(kvm.where(), u"another"_s, pressing());
            after.keepWith(kept);
            // The sixth re-check of the outside review of 0.2.1, v2.6: and before it has looked at all (a confirmation
            // of a press, opened before the edit, may reach it first) nothing of its board says anything, and a short
            // press, its board's or its Fingerbot's, is refused as well, with nothing pressed. (Planted: the refusal
            // only where a look has been, red here.)
            for (const char* kind : {"atx_power", "fingerbot_power"}) {
                const base::Result<core::Done> early = doneBy(after, core::Action::plain(QString::fromLatin1(kind)));
                QVERIFY2(!early, kind);
                QCOMPARE(early.error().code, std::string("power_unknown"));
            }
            QVERIFY2(!kvm.did.contains("atx power"), kvm.did.join(", ").constData());
            QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
            const core::Status found = lookedAt(after);
            QVERIFY(!found.signal.has_value());
            QVERIFY(found.videoUnsure);
            const base::Result<core::Done> refused = doneBy(after, core::Action::plain(u"atx_power"_s));
            QVERIFY(!refused);
            QCOMPARE(refused.error().code, std::string("power_unknown"));
            QVERIFY2(!kvm.did.contains("atx power"), kvm.did.join(", ").constData());
            QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        }
        // One of another KVM (another address) takes nothing of it.
        {
            KvmdDevice::Where elsewhere = kvm.where();
            elsewhere.keptAs = u"http://127.0.0.1:1"_s;
            // (Its streamer says the picture again, as that of a KVM that does not rest.)
            kvm.instead.remove("/api/streamer"_ba);
            KvmdDevice other(elsewhere, u"another"_s, pressing());
            other.keepWith(kept);
            QVERIFY(!other.status().videoUnsure);
            // (Its own first look says nothing of its video, as every first look of a KVM with several inputs does:
            // the sixth re-check of the outside review of 0.2.1, u2.7. The second says it, and leaves nothing in the
            // guard.)
            QVERIFY(lookedAt(other).videoUnsure);
            QVERIFY(!lookedAt(other).videoUnsure);
            QVERIFY(kept->videoUnknownBy.isEmpty());
        }
    }

    // The seventh re-check of the outside review of 0.2.1, v2.6: the first look of a driver made in the place of one
    // whose KVM had another computer come onto its screen with no look to say its video since (it stands in that guard
    // from the start) is its first of all, and has no read of the switch before it to say which computer its streamer
    // was asked of. Where its own read of the switch fails too, its streamer's word of "no picture", beside a board
    // that says off, is no witness of the power for a short press either: the guard stays until a look that began
    // where the input on screen is known says the video. (Planted: the guard cleared by any look that says a signal,
    // red at the card and at the first press.)
    void theFirstLookOfADriverStandingInAGuardLeavesItWhereItsSwitchIsNotRead()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.fingerbot = true;
        kvm.ports = {true, true};
        kvm.signal = false;
        const auto kept = std::make_shared<core::KvmdKept>();
        {
            KvmdDevice before(kvm.where(), u"secret"_s, pressing());
            before.keepWith(kept);
            QVERIFY(lookedAt(before).videoUnsure);
            QVERIFY(!lookedAt(before).videoUnsure);
            QVERIFY2(doneBy(before, core::Action::show(1)), "the other computer on screen");
            QVERIFY(!kept->videoUnknownBy.isEmpty());
        }
        // Its switch does not answer from here (kvmd's, while it restarts), and its streamer says that the computer on
        // screen sends no picture, which its board's "off" agrees with.
        kvm.instead["/api/switch"_ba] = Answered{502, "502 Bad Gateway"_ba};
        KvmdDevice after(kvm.where(), u"secret"_s, pressing());
        after.keepWith(kept);
        const core::Status found = lookedAt(after);
        QVERIFY2(found.errorCode.isEmpty(), qPrintable(found.errorCode));
        QCOMPARE(found.power, std::optional<bool>(false));
        QVERIFY(found.videoUnsure);
        for (const char* kind : {"atx_power", "fingerbot_power"}) {
            const base::Result<core::Done> refused = doneBy(after, core::Action::plain(QString::fromLatin1(kind)));
            QVERIFY2(!refused, kind);
            QCOMPARE(refused.error().code, std::string("power_unknown"));
        }
        QVERIFY2(!kvm.did.contains("atx power"), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        // Its switch answers again: the look that reads it finds the input on screen, and says nothing of the video yet
        // (as every first sight of the input does); the look after it says it, and the press is refused for its board
        // alone, as on any KVM that has shown several inputs.
        kvm.instead.remove("/api/switch"_ba);
        QVERIFY(lookedAt(after).videoUnsure);
        const core::Status said = lookedAt(after);
        QVERIFY(!said.videoUnsure);
        QCOMPARE(said.signal, std::optional<bool>(false));
        refusedForItsBoard(after, kvm);
    }

    // The eighth re-check of the outside review of 0.2.1, of v2.6: and a later look of such a driver, after one whose
    // read of the switch found the input on screen, whose own read of it fails: the input found then may not be the one
    // on screen any more, and what its streamer says ("no picture", beside a board that says off) is no witness of the
    // power either. The guard stays until a look whose read of the switch says the input on screen says the video.
    // (Planted: the input found before taken for the one on screen, red at the card and at the first press.)
    void aLookWhoseSwitchIsNotReadLeavesTheGuardAfterOneThatFoundTheInputOnScreen()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.fingerbot = true;
        kvm.ports = {true, true};
        kvm.signal = false;
        const auto kept = std::make_shared<core::KvmdKept>();
        {
            KvmdDevice before(kvm.where(), u"secret"_s, pressing());
            before.keepWith(kept);
            QVERIFY(lookedAt(before).videoUnsure);
            QVERIFY(!lookedAt(before).videoUnsure);
            QVERIFY2(doneBy(before, core::Action::show(1)), "the other computer on screen");
            QVERIFY(!kept->videoUnknownBy.isEmpty());
        }
        KvmdDevice after(kvm.where(), u"secret"_s, pressing());
        after.keepWith(kept);
        // Its first look reads its switch, and finds the input on screen: it says nothing of the video yet.
        const core::Status first = lookedAt(after);
        QCOMPARE(first.shownPort, 1);
        QVERIFY(first.videoUnsure);
        // Its switch does not answer from here (kvmd's, while it restarts).
        kvm.instead["/api/switch"_ba] = Answered{502, "502 Bad Gateway"_ba};
        const core::Status found = lookedAt(after);
        QVERIFY2(found.errorCode.isEmpty(), qPrintable(found.errorCode));
        QCOMPARE(found.power, std::optional<bool>(false));
        QVERIFY(found.videoUnsure);
        for (const char* kind : {"atx_power", "fingerbot_power"}) {
            const base::Result<core::Done> refused = doneBy(after, core::Action::plain(QString::fromLatin1(kind)));
            QVERIFY2(!refused, kind);
            QCOMPARE(refused.error().code, std::string("power_unknown"));
        }
        QVERIFY2(!kvm.did.contains("atx power"), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        // Its switch answers again, with the same input on screen: that look says the video (and the press is refused
        // for its board alone).
        kvm.instead.remove("/api/switch"_ba);
        const core::Status said = lookedAt(after);
        QVERIFY(!said.videoUnsure);
        QCOMPARE(said.signal, std::optional<bool>(false));
        refusedForItsBoard(after, kvm);
    }

    // The sixth re-check of the outside review of 0.2.1, u2.7 (the part that was left): the first look of a driver
    // (also of one made in the place of another) has no read of the switch before it to say which computer was on
    // screen when its streamer was asked, and a look whose switch shows another input than the streamer may have been
    // asked of showed that one's signal and size under this one's port as a fresh word. Here the streamer says there is
    // no picture and the switch, answering later, says another input is on screen: the card shows the input and says
    // nothing of the video; the next look says it. (Planted: the look's own word kept, red at its status.)
    void theFirstLookOfADriverShowsNoVideoWhereItsSwitchSaysAnotherInputThanItsStreamerMayHaveBeenAskedOf()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.ports = {true, true};
        kvm.signal = false;
        const auto switchGate = shut();
        kvm.instead["/api/switch"_ba] = heldBy(twoInputsWith(1), switchGate);
        KvmdDevice device(kvm.where(), u"secret"_s, pressing());
        const QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        // (The look asks its switch once its streamer has answered.)
        QTRY_VERIFY_WITH_TIMEOUT(kvm.asked("/api/switch"_ba) >= 1, 60'000);
        QVERIFY(kvm.asked("/api/streamer"_ba) >= 1);
        switchGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        const core::Status first = device.status();
        QCOMPARE(first.shownPort, 1);
        QVERIFY(!first.signal.has_value());
        QCOMPARE(first.width, 0);
        QCOMPARE(first.height, 0);
        QVERIFY2(first.state != u"no_signal"_s, qPrintable(first.state));
        // And it is unsure, as it is where another computer came onto the screen: the card does not say Power off, and
        // a short press, its board's or its Fingerbot's, is refused where the board says off, with nothing pressed.
        // (Planted: the first look not noting it, red here and at the board's test of the press.)
        QVERIFY(first.videoUnsure);
        for (const char* kind : {"atx_power", "fingerbot_power"}) {
            const base::Result<core::Done> refused = doneBy(device, core::Action::plain(QString::fromLatin1(kind)));
            QVERIFY2(!refused, kind);
            QCOMPARE(refused.error().code, std::string("power_unknown"));
        }
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        // The next look says the video of the computer on screen.
        kvm.instead.remove("/api/switch"_ba);
        kvm.shown = 1;
        kvm.signal = true;
        kvm.width = 1280;
        kvm.height = 720;
        const core::Status said = lookedAt(device);
        QCOMPARE(said.shownPort, 1);
        QCOMPARE(said.signal, std::optional<bool>(true));
        QCOMPARE(said.width, 1280);
        QCOMPARE(said.height, 720);
        QCOMPARE(said.state, u"online"_s);
    }

    // The seventh re-check of the outside review of 0.2.1, u2.7 (the rest of it): what was seen of the screen before
    // any read of the switch said which computer is on it was seen of no computer known, and the first sight of the
    // input on screen lets go of it as a change of input does. A picture taken then (its signal, its size) does not
    // stand in, under the input that look finds, for the video that look leaves unsaid. (Planted: the first sight
    // letting go of nothing, at the look and at the read of the switch, red at the status.)
    void aPictureTakenBeforeTheFirstSightOfTheInputOnScreenDoesNotStandInUnderIt()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.signal = true;
        // Its switch does not answer at first (kvmd's, while it restarts): its looks and its pictures are of whichever
        // computer is on screen, which nothing says.
        kvm.instead["/api/switch"_ba] = Answered{502, "502 Bad Gateway"_ba};
        KvmdDevice::Pace pace = pressing();
        pace.restAfterMs = 600'000; // (a picture stays new for the case: not what it looks at)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        std::optional<base::Result<core::Snapshot>> picture;
        device.askSnapshot(400, [&picture](const base::Result<core::Snapshot>& answer) { picture = answer; });
        QTRY_VERIFY_WITH_TIMEOUT(picture.has_value(), 30'000);
        QVERIFY2(picture.has_value() && picture->ok(), "the picture was to be had");
        QVERIFY(kvm.asked("/api/switch"_ba) >= 1);
        // Its switch answers, and the other computer is on screen, and sends no picture.
        kvm.instead.remove("/api/switch"_ba);
        kvm.signal = false;
        kvm.shown = 1;
        const core::Status first = lookedAt(device);
        QCOMPARE(first.shownPort, 1);
        QVERIFY(!first.signal.has_value());
        QCOMPARE(first.width, 0);
        QCOMPARE(first.height, 0);
        QVERIFY2(first.state != u"no_signal"_s, qPrintable(first.state));
        QVERIFY(first.videoUnsure);
    }

    // ...and one still on its way when that look finds the input on screen was asked of the screen as it was: it is
    // handed to nobody, and whoever waits for it asks anew. (Planted: the first sight not advancing the screen, red at
    // the number of pictures asked for.)
    void aPictureOnItsWayWhenTheFirstLookFindsTheInputOnScreenIsAskedAnew()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.shown = 1;
        // (Its switch does not answer at first: nothing says which computer the picture is of.)
        kvm.instead["/api/switch"_ba] = Answered{502, "502 Bad Gateway"_ba};
        const auto gate = shut();
        Answered held(200, core::testing::jpeg(1920, 1080), "image/jpeg"_ba);
        held.more = {"X-UStreamer-Online: true"_ba};
        kvm.instead["/api/streamer/snapshot"_ba] = heldBy(held, gate);
        KvmdDevice::Pace pace = pressing();
        pace.patienceMs = 60'000; // (it waits for the picture while the case holds it)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        // (Opened at the end of the case, whatever it comes to, and before the driver is gone: the made-up KVM and
        // the driver wait for what is held.)
        struct Opens {
            std::shared_ptr<std::atomic<bool>> gate;
            ~Opens() { gate->store(false); }
        } opensAtTheEnd{gate};
        std::optional<base::Result<core::Snapshot>> picture;
        device.askSnapshot(400, [&picture](const base::Result<core::Snapshot>& answer) { picture = answer; });
        // (Counted by the stand-in: a path it answers instead of the usual is not among the pictures it was asked for.)
        const QByteArray snapshot = "/api/streamer/snapshot"_ba;
        QTRY_VERIFY_WITH_TIMEOUT(kvm.asked(snapshot) == 1, 60'000);
        QVERIFY(!picture.has_value());
        // Its switch answers, and says which computer is on screen: a first sight of it, with the picture on its way.
        // (Not lookedAt: that waits for the driver to ask nothing, and the picture is held.)
        kvm.instead.remove("/api/switch"_ba);
        const QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        QCOMPARE(device.status().shownPort, 1);
        QVERIFY(!picture.has_value());
        gate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(picture.has_value(), 60'000);
        QVERIFY2(picture.has_value() && picture->ok(), "the picture was to be had");
        QCOMPARE(kvm.asked(snapshot), 2);
    }

    // The eighth re-check of the outside review of 0.2.1, y2.2: and one on its way then that fails is no word of the
    // computer on screen now: its failure is not held against the pictures asked of that one (before: the next asking
    // was answered with it, unasked, until the hold was over; planted: the failure held whatever screen it was of, red
    // at the second picture).
    void aPictureOnItsWayWhenTheFirstLookFindsTheInputOnScreenThatFailsIsNotHeldAgainstTheNext()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.shown = 1;
        // (Its switch does not answer at first: nothing says which computer the picture is of.)
        kvm.instead["/api/switch"_ba] = Answered{502, "502 Bad Gateway"_ba};
        const auto gate = shut();
        kvm.instead["/api/streamer/snapshot"_ba] = heldBy(Answered{500, "500 Internal Server Error"_ba}, gate);
        KvmdDevice::Pace pace = pressing();
        pace.patienceMs = 60'000; // (it waits for the picture while the case holds it)
        pace.holdMs = 30'000;     // (a failure that is held would be held for the rest of the case)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        struct Opens {
            std::shared_ptr<std::atomic<bool>> gate;
            ~Opens() { gate->store(false); }
        } opensAtTheEnd{gate};
        std::optional<base::Result<core::Snapshot>> picture;
        device.askSnapshot(400, [&picture](const base::Result<core::Snapshot>& answer) { picture = answer; });
        const QByteArray snapshot = "/api/streamer/snapshot"_ba;
        QTRY_VERIFY_WITH_TIMEOUT(kvm.asked(snapshot) == 1, 60'000);
        // Its switch answers, and says which computer is on screen: a first sight of it, with the picture on its way.
        kvm.instead.remove("/api/switch"_ba);
        const QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        QCOMPARE(device.status().shownPort, 1);
        QVERIFY(!picture.has_value());
        // The picture of the screen as it was fails.
        gate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(picture.has_value(), 60'000);
        QVERIFY(picture.has_value() && !picture->ok());
        // The next asking asks the KVM, and has the picture of the computer on screen now.
        kvm.instead.remove(snapshot);
        picture.reset();
        device.askSnapshot(400, [&picture](const base::Result<core::Snapshot>& answer) { picture = answer; });
        QTRY_VERIFY_WITH_TIMEOUT(picture.has_value(), 60'000);
        QVERIFY2(picture.has_value() && picture->ok(),
                 picture.has_value() && !picture->ok() ? picture->error().message.c_str() : "");
        QCOMPARE(kvm.asked(snapshot), 2);
    }

    // ...and one that failed before another computer came onto the screen, and is held: no word of that computer
    // either, and let go of with what was seen of the screen (y2.2; planted: what failed kept through the change, red
    // at the picture after it).
    void aPictureThatFailedBeforeAnotherComputerCameOntoTheScreenIsNotHeldAgainstItsPictures()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.shown = 0;
        const QByteArray snapshot = "/api/streamer/snapshot"_ba;
        kvm.instead[snapshot] = Answered{500, "500 Internal Server Error"_ba};
        KvmdDevice::Pace pace = pressing();
        pace.holdMs = 30'000; // (a failure that is held would be held for the rest of the case)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        const auto pictureNow = [&device] {
            const auto picture = std::make_shared<std::optional<base::Result<core::Snapshot>>>();
            device.askSnapshot(400, [picture](const base::Result<core::Snapshot>& answer) { *picture = answer; });
            if (!QTest::qWaitFor([&picture] { return picture->has_value(); }, 60'000)) {
                return base::Result<core::Snapshot>(base::Error{"(test)", "no answer"});
            }
            return **picture;
        };
        QVERIFY(!pictureNow().ok());
        // (Held: the next asking is told the same, and the KVM is not asked.)
        QVERIFY(!pictureNow().ok());
        QCOMPARE(kvm.asked(snapshot), 1);
        // Somebody pressed the KVM's button: the other computer is on screen, and sends a picture.
        kvm.instead.remove(snapshot);
        kvm.shown = 1;
        QCOMPARE(lookedAt(device).shownPort, 1);
        const base::Result<core::Snapshot> picture = pictureNow();
        QVERIFY2(picture.ok(), picture.ok() ? "" : picture.error().message.c_str());
        QCOMPARE(kvm.asked(snapshot), 2);
    }

    // The outside review of 0.3.0, part B, z2.7: a picture of the screen as it was when it was to be handed out, where
    // another computer comes onto the screen in the turn it is handed in, is handed to nobody: whoever asked is handed
    // one picture, of the computer on screen now (Pace::handBy holds that turn). (Planted: the screen not looked at in
    // that turn, red at the picture handed.)
    void aPictureOfTheScreenBeforeIsNotHandedOutInTheTurnAnotherComputerComes()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.shown = 0;
        const QByteArray before = core::testing::jpeg(1920, 1080, 100);
        const QByteArray now = core::testing::jpeg(1920, 1080, 200);
        kvm.picture = before;
        const auto held = std::make_shared<QList<std::function<void()>>>();
        KvmdDevice::Pace pace = patient();
        pace.patienceMs = 60'000; // (it waits for the picture while the case holds its turn)
        pace.handBy = [held](std::function<void()> hand) { held->append(std::move(hand)); };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        QList<base::Result<core::Snapshot>> pictures;
        device.askSnapshot(400, [&pictures](const base::Result<core::Snapshot>& answer) { pictures.append(answer); });
        QTRY_COMPARE_WITH_TIMEOUT(held->size(), 1, 30'000);
        const QByteArray snapshot = "/api/streamer/snapshot"_ba;
        QCOMPARE(kvm.asked(snapshot), 1);
        // In the turn it is to be handed in, the other computer comes onto the screen, and a look finds it.
        kvm.shown = 1;
        kvm.picture = now;
        QCOMPARE(lookedAt(device).shownPort, 1);
        held->takeFirst()();
        QTRY_VERIFY_WITH_TIMEOUT(held->size() == 1 || !pictures.isEmpty(), 30'000);
        QVERIFY2(pictures.isEmpty(), "the picture of the computer before was handed out");
        // Asked anew, of the computer on screen now, and that one is handed out.
        QCOMPARE(kvm.asked(snapshot), 2);
        held->takeFirst()();
        QTRY_COMPARE_WITH_TIMEOUT(pictures.size(), 1, 30'000);
        QVERIFY2(pictures.constFirst().ok(), qPrintable(said(pictures.constFirst())));
        QVERIFY(pictures.constFirst().value().picture == now);
        QTest::qWait(200);
        QCOMPARE(pictures.size(), 1);
        QVERIFY(held->isEmpty());
    }

    // The outside review of 0.3.0, part B, z2.6: and where the patience of whoever asked is spent by that turn, they
    // are told it is slow, at once, and the KVM is not asked for another picture nobody waits for. (Red before: asked
    // anew, and the KVM asked for a second picture, before the patience was looked at.)
    void aPictureAskedAnewInItsTurnAfterThePatienceIsSpentIsNotFetched()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.shown = 0;
        const auto held = std::make_shared<QList<std::function<void()>>>();
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        KvmdDevice::Pace pace = patient();
        pace.patienceMs = 60'000; // (by the drivers' clock, which the case moves)
        pace.clockBy = [clockMs] { return *clockMs; };
        pace.handBy = [held](std::function<void()> hand) { held->append(std::move(hand)); };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        QList<base::Result<core::Snapshot>> pictures;
        device.askSnapshot(400, [&pictures](const base::Result<core::Snapshot>& answer) { pictures.append(answer); });
        QTRY_COMPARE_WITH_TIMEOUT(held->size(), 1, 30'000);
        const QByteArray snapshot = "/api/streamer/snapshot"_ba;
        QCOMPARE(kvm.asked(snapshot), 1);
        kvm.shown = 1;
        QCOMPARE(lookedAt(device).shownPort, 1);
        // The patience of whoever asked is over by the time its turn comes.
        *clockMs += pace.patienceMs + 1;
        held->takeFirst()();
        // (Whatever is to be handed in a turn of its own after that is let be handed.)
        QTRY_VERIFY_WITH_TIMEOUT(!pictures.isEmpty() || !held->isEmpty(), 30'000);
        while (!held->isEmpty()) {
            held->takeFirst()();
        }
        QTRY_COMPARE_WITH_TIMEOUT(pictures.size(), 1, 30'000);
        QCOMPARE(said(pictures.constFirst()), u"no_stream: The KVM is slow to answer"_s);
        QTest::qWait(300);
        QCOMPARE(pictures.size(), 1);
        QCOMPARE(kvm.asked(snapshot), 1);
        QVERIFY(held->isEmpty());
    }

    // The outside review of 0.3.0, part B, z2.9: a picture of the screen before another computer came onto it that the
    // KVM answers as resting (503) says nothing of the video on screen now: the line that keeps that one awake is left
    // as it is. (Red before: a line older than an answer may be waited for was let go of, and another asked for.)
    void aLateRestingAnswerOfTheScreenBeforeLeavesTheLineThatKeepsItAwake()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.shown = 0;
        const QByteArray snapshot = "/api/streamer/snapshot"_ba;
        kvm.instead[snapshot] = refusal(503, u"UnavailableError"_s);
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        KvmdDevice::Pace pace = patient();
        pace.patienceMs = 60'000; // (it waits for the picture while the case holds it)
        pace.clockBy = [clockMs] { return *clockMs; };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        // A picture it answers as resting: the line that keeps it awake is asked for.
        std::optional<base::Result<core::Snapshot>> picture;
        device.askSnapshot(400, [&picture](const base::Result<core::Snapshot>& answer) { picture = answer; });
        QTRY_VERIFY_WITH_TIMEOUT(picture.has_value(), 30'000);
        QTRY_COMPARE_WITH_TIMEOUT(kvm.stand->live.lines, 1, 30'000);
        QVERIFY(device.isKeptAwake());
        // Longer than an answer may be waited for after, the next picture is asked for, and its answer is held.
        const auto gate = shut();
        struct Opens {
            std::shared_ptr<std::atomic<bool>> gate;
            ~Opens() { gate->store(false); }
        } opensAtTheEnd{gate};
        kvm.instead[snapshot] = heldBy(refusal(503, u"UnavailableError"_s), gate);
        const int asked = kvm.asked(snapshot);
        *clockMs += pace.quietMs + 1000;
        picture.reset();
        device.askSnapshot(400, [&picture](const base::Result<core::Snapshot>& answer) { picture = answer; });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked(snapshot), asked + 1, 30'000);
        // The other computer comes onto its screen, and a look finds it; then the held answer comes.
        kvm.shown = 1;
        QCOMPARE(lookedAt(device).shownPort, 1);
        QVERIFY(!picture.has_value());
        gate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(picture.has_value(), 30'000);
        QVERIFY(picture.has_value() && !picture->ok());
        QTest::qWait(1000);
        QCOMPARE(kvm.stand->live.lines, 1);
        QVERIFY(device.isKeptAwake());
    }

    // The outside review of 0.3.0, part B, z2.1: a read of its switch for keys, answered after another read asked after
    // it was shown that did not say which computer is on screen (it failed, as kvmd's does while it restarts): the
    // older answer is superseded by one that knows less, and the keys go nowhere. (Red before: only a newer read that
    // named another computer stopped them, and they went on the older word.)
    void keysWhoseReadOfTheSwitchWasOvertakenByANewerOneSayingNothingOfTheInputAreNotSent()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = patient();
        pace.inputReadWithinMs = 20'000; // (room for its answer, held below)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        // Its answer to the read for keys is held until the look below has ended, and says the first computer is on
        // screen. (By the stand-in's gate, not by a 2.5 s answer and a look within 2 s, which a loaded PC could hold
        // past it: L6.)
        const auto gate = shut();
        struct Opens {
            std::shared_ptr<std::atomic<bool>> gate;
            ~Opens() { gate->store(false); }
        } opensAtTheEnd{gate};
        kvm.first["/api/switch"_ba].append(heldBy(twoInputsWith(0), gate));
        const int reads = kvm.asked("/api/switch");
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        std::optional<base::Result<core::Done>> answer;
        device.act(keys, [&answer](base::Result<core::Done> came) { answer = std::move(came); });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/switch"), reads + 1, 30'000);
        // A look's read of its switch, asked after the keys' and answered first, fails.
        kvm.instead["/api/switch"_ba] = Answered{502, "502 Bad Gateway"_ba};
        const QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 30'000);
        QVERIFY(!answer.has_value());
        gate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(answer.has_value(), 30'000);
        const base::Result<core::Done> refused = answer.value_or(core::Done{});
        QCOMPARE(said(refused),
                 u"input_changed: qKVM could not tell which computer it shows now (a newer read of its switch does not "
                 "say which input is on screen), and keys and text go to the one on screen. Nothing was sent: look at "
                 "it again."_s);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        QTest::qWait(300);
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
    }

    // The outside review of 0.3.0, part B, z2.3: a switch this program asked for, and the KVM confirmed, is a word of
    // the computer on screen newer than any read of its switch asked before it: a look under way whose own read said
    // the computer before does not put that one back when it ends. (Red before: the input before came back on the card,
    // and what was seen was let go of, until the next look.)
    void aLookUnderWayDoesNotPutBackTheInputBeforeASwitchConfirmedMeanwhile()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        QCOMPARE(lookedAt(device).shownPort, 0);
        // The next look reads its switch (the first computer), and the rest of it is held.
        const auto gate = shut();
        struct Opens {
            std::shared_ptr<std::atomic<bool>> gate;
            ~Opens() { gate->store(false); }
        } opensAtTheEnd{gate};
        kvm.instead["/api/info"_ba] = heldBy(good({{u"health"_s, QJsonObject{}}}), gate);
        const QSignalSpy read(&device, &KvmdDevice::switchReadCame);
        const QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        QTRY_VERIFY_WITH_TIMEOUT(read.count() == 1, 30'000);
        QCOMPARE(device.status().shownPort, 0);
        QVERIFY(over.isEmpty());
        // Meanwhile the other computer is put on screen, as asked here, and the KVM says it is.
        QVERIFY2(doneBy(device, core::Action::show(1)), "the other computer on screen");
        QCOMPARE(device.status().shownPort, 1);
        gate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 30'000);
        QCOMPARE(device.status().shownPort, 1);
    }

    // The outside review of 0.3.0, part B, z2.4: a stop said by whoever is told of the read of its switch for keys, as
    // it is told (switchReadCame, statusChanged), answers the keys "stopped", and nothing of them goes. (Red before:
    // answered "stopped", and the keys went all the same.)
    void keysStoppedAsTheReadOfTheirSwitchIsToldAreNotSent()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).shownPort, 0);
        QMetaObject::Connection stops;
        stops = connect(
            &device, &KvmdDevice::switchReadCame, &device,
            [&device, &stops] {
                QObject::disconnect(stops);
                device.stopTyping();
            },
            Qt::DirectConnection);
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        const base::Result<core::Done> stopped = doneBy(device, keys);
        QObject::disconnect(stops);
        QCOMPARE(said(stopped), u"stopped: It was not done: whoever asked for it may no longer do that"_s);
        QTest::qWait(300);
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
    }

    // The sixth re-check of the outside review of 0.2.1, w2.3: a driver that is let go of (the wall makes another in
    // its place, and retires it: the seventh re-check, x2.3) goes on to the end of the look it had under way, and what
    // that look finds is no word for the driver that comes after it: it does not clear what the next one stands in (the
    // one before it said the video, and the next had not). (Planted: the retiring left out, red at the guard.)
    void aDriverLetGoOfLeavesNothingToTheNextOneWhereItsLateLookEnds()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.ports = {true, true};
        kvm.signal = false;
        const auto kept = std::make_shared<core::KvmdKept>();
        KvmdDevice before(kvm.where(), u"secret"_s, pressing());
        before.keepWith(kept);
        // (The first look of a driver of a KVM with several inputs says nothing of its video, which holds a short press
        // until the next look says it: the sixth re-check of the outside review of 0.2.1, u2.7.)
        QVERIFY(lookedAt(before).videoUnsure);
        QVERIFY(!lookedAt(before).videoUnsure);
        kvm.signal = true;
        QVERIFY2(doneBy(before, core::Action::show(1)), "the other computer on screen");
        QVERIFY(!kept->videoUnknownBy.isEmpty());
        // A look of it that began after, which will say the video, is under way (held by its info).
        const auto infoGate = shut();
        kvm.instead["/api/info"_ba] = heldBy(good({{u"health"_s, QJsonObject{}}}), infoGate);
        const QSignalSpy over(&before, &KvmdDevice::looked);
        before.look();
        QTRY_VERIFY_WITH_TIMEOUT(kvm.asked("/api/info"_ba) >= 1, 60'000);
        // The driver made in its place stands in the guard; this one is let go of, as the wall does it.
        KvmdDevice after(kvm.where(), u"secret"_s, pressing());
        after.keepWith(kept);
        before.retire();
        infoGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        QVERIFY2(!kept->videoUnknownBy.isEmpty(), "a driver let go of cleared the guard the next one stands in");
    }

    // The seventh re-check of the outside review of 0.2.1, x2.7: and the read of the switch that tells it is out when
    // the driver is let go of. A look of it, whose read of the switch was asked before, finds late another computer on
    // the screen, and leaves nothing for the next driver to find that the next never clears. The read is asked before
    // the retiring and held across it, so that what the driver does with what is kept when the read comes is what is
    // looked at, and not what it was made with. (Planted: no retiring, red at the guard.)
    void aReadOfTheSwitchThatIsOutWhenADriverIsLetGoOfLeavesNothingToTheNextOne()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.signal = false;
        const auto kept = std::make_shared<core::KvmdKept>();
        KvmdDevice before(kvm.where(), u"secret"_s, pressing());
        before.keepWith(kept);
        QVERIFY(lookedAt(before).videoUnsure);
        QVERIFY(!lookedAt(before).videoUnsure);
        QVERIFY(kept->videoUnknownBy.isEmpty());
        const auto switchGate = shut();
        kvm.instead["/api/switch"_ba] = heldBy(twoInputsWith(1), switchGate);
        const int reads = kvm.asked("/api/switch"_ba);
        const QSignalSpy over(&before, &KvmdDevice::looked);
        before.look();
        QTRY_VERIFY_WITH_TIMEOUT(kvm.asked("/api/switch"_ba) > reads, 60'000);
        KvmdDevice after(kvm.where(), u"secret"_s, pressing());
        after.keepWith(kept);
        before.retire();
        switchGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        QCOMPARE(before.status().shownPort, 1); // (it did see the other computer)
        QVERIFY2(kept->videoUnknownBy.isEmpty(), "a driver let go of left a guard for the next one");
    }

    // The seventh re-check of the outside review of 0.2.1, x2.3: a driver let go of, whose first read of the switch
    // lists several inputs late, tells it to what is kept for the KVM (and so to whoever keeps it across a start), and
    // the driver made in its place has it from then on: where the KVM then restarts and its switch says it has none,
    // what names no input is refused for it all the same, with nothing sent or asked, and not sent to the computer on
    // screen. A driver let go of that was for another place than the one after it tells that one nothing. (Planted: the
    // telling left out, red at what is kept and at the refusal; and told without the key looked at, red at the second
    // part.)
    void aDriverLetGoOfThatSeesSeveralInputsLateTellsTheOneInItsPlace()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        const auto kept = std::make_shared<core::KvmdKept>();
        QList<QByteArray> told;
        kept->changed = [&told](const core::KvmdKept& now) { told.append(now.shownSeveralBy); };
        const auto switchGate = shut();
        kvm.instead["/api/switch"_ba] = heldBy(twoInputsWith(0), switchGate);
        KvmdDevice before(kvm.where(), u"secret"_s, pressing());
        const QByteArray key = before.keptKey();
        QVERIFY(!key.isEmpty());
        before.keepWith(kept);
        const QSignalSpy over(&before, &KvmdDevice::looked);
        before.look();
        QTRY_VERIFY_WITH_TIMEOUT(kvm.asked("/api/switch"_ba) >= 1, 60'000);
        // Its first read of the switch is out. The driver made in its place has not looked, and this one is let go of.
        KvmdDevice after(kvm.where(), u"secret"_s, pressing());
        after.keepWith(kept);
        before.retire();
        QVERIFY(!after.status().severalInputs);
        switchGate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(over.count() == 1, 60'000);
        QCOMPARE(kept->shownSeveralBy, key);
        QCOMPARE(told, QList<QByteArray>{key});
        QVERIFY(after.status().severalInputs);
        // The KVM restarts: its switch says that it has none, as it does while it comes up.
        kvm.instead["/api/switch"_ba] = refusal(503, u"UnavailableError"_s);
        const int reads = kvm.asked("/api/switch"_ba);
        QCOMPARE(said(doneBy(after, core::Action::press(u"ShiftLeft"_s))),
                 u"input_changed: It has several inputs, and keys and text go to the computer on screen: this was sent "
                 "as for a KVM of one input. Nothing was sent: look at it again."_s);
        QCOMPARE(kvm.asked("/api/switch"_ba), reads);
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        // One that was for another place than the next one tells it nothing.
        const auto movedKept = std::make_shared<core::KvmdKept>();
        QList<QByteArray> toldAgain;
        movedKept->changed = [&toldAgain](const core::KvmdKept& now) { toldAgain.append(now.shownSeveralBy); };
        const auto gate = shut();
        kvm.instead["/api/switch"_ba] = heldBy(twoInputsWith(0), gate);
        KvmdDevice from(kvm.where(), u"secret"_s, pressing());
        from.keepWith(movedKept);
        const QSignalSpy fromOver(&from, &KvmdDevice::looked);
        from.look();
        QTRY_VERIFY_WITH_TIMEOUT(kvm.asked("/api/switch"_ba) > reads, 60'000);
        KvmdDevice::Where elsewhere = kvm.where();
        elsewhere.keptAs = u"http://127.0.0.1:1"_s;
        KvmdDevice there(elsewhere, u"secret"_s, pressing());
        there.keepWith(movedKept);
        from.retire();
        gate->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(fromOver.count() == 1, 60'000);
        QVERIFY(movedKept->shownSeveralBy.isEmpty());
        QVERIFY(toldAgain.isEmpty());
        QVERIFY(!there.status().severalInputs);
    }

    // The second re-check of the outside review of 0.2.1, r2.7: the fixture that speaks first counts a caller once the
    // caller's end has its words, as Windows says, and not once they were handed over: a caller that is let in has them
    // to read at the moment the count says so, with no wait of its own. (Planted: a count with nothing sent fails it.)
    void aServerThatSpeaksFirstIsCountedOnlyOnceTheCallerHasItsWords()
    {
        const std::unique_ptr<QTcpServer> held = heldInTheClear();
        QVERIFY(held != nullptr && held->isListening());
        const QByteArray words = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}"_ba;
        held->setProperty("saysFirst", words);
        QCOMPARE(core::testing::saidFirstTo(*held), 0);
        QTcpSocket caller;
        caller.connectToHost(QHostAddress(QHostAddress::LocalHost), held->serverPort());
        // (Let in once the server takes the line, on this thread's loop; the count is made as it does.)
        QVERIFY(QTest::qWaitFor([&] { return core::testing::saidFirstTo(*held) == 1; }, 60'000));
        QByteArray read = caller.readAll();
        if (read.isEmpty() && caller.waitForReadyRead(0)) {
            read = caller.readAll();
        }
        QCOMPARE(read, words);
        // A server that has nothing to say counts no caller.
        held->setProperty("saysFirst", QVariant());
        QTcpSocket another;
        another.connectToHost(QHostAddress(QHostAddress::LocalHost), held->serverPort());
        QVERIFY(QTest::qWaitFor([&] { return another.state() == QAbstractSocket::ConnectedState; }, 60'000));
        QCOMPARE(core::testing::saidFirstTo(*held), 1);
    }

    // The review of the 0.2.1 round, L3: keys that could get no line of their own to the KVM say why: that the program
    // is closing where it is, and where it is not (no thread could be had for them, or Windows still holds so many of
    // that place's) that no line to it could be had just now, and to ask again. Nothing was asked of the KVM, nothing
    // is sent, and asked again once a line can be had, they go.
    void keysThatCouldGetNoLineSayWhyAsClosingOrAsNoLineJustNow_data()
    {
        QTest::addColumn<bool>("closing");
        QTest::addColumn<QString>("words");
        QTest::newRow("the program is closing")
            << true
            << u"input_changed: qKVM could not tell which computer it shows now (its switch was not asked: qKVM is "
               "closing), and keys and text go to the one on screen. Nothing was sent: look at it again."_s;
        QTest::newRow("no line to it could be had")
            << false
            << u"input_changed: qKVM could not tell which computer it shows now (its switch was not asked: no line "
               "to it could be had just now, ask again), and keys and text go to the one on screen. Nothing was sent: "
               "look at it again."_s;
    }

    void keysThatCouldGetNoLineSayWhyAsClosingOrAsNoLineJustNow()
    {
        QFETCH(bool, closing);
        QFETCH(QString, words);
        MadeUpKvm kvm;
        QVERIFY(kvm.stand->isListening());
        KvmdDevice device(whereOf(kvm, false), u"secret"_s, quick());
        QCOMPARE(said(lookedAt(device)), u"online"_s);
        const core::Action keys = core::Action::press(u"ShiftLeft"_s);
        // (As keysLine names the place of their line's thread.)
        const QUrl address = kvm.where().address;
        const QString place = u"keys "_s + address.host() + u':' + QString::number(address.port(80));
        std::vector<QPointer<QThread>> held;
        if (closing) {
            core::lines::pretendEnding(true);
        } else {
            // So many threads of that place's lines, let go of by their lines and never ended: as Windows holds them.
            for (int one = 0; one < core::lines::mostHeldToOnePlace; ++one) {
                QThread* const thread = core::lines::aThreadOfItsOwn(u"qKVM keys line"_s, place);
                QVERIFY(thread != nullptr);
                core::lines::letGo(thread);
                held.emplace_back(thread);
            }
            QTest::qWait(core::lines::heldAfterMs + 300);
        }
        const int switchAsked = kvm.asked("/api/switch");
        const base::Result<core::Done> refused = doneBy(device, keys);
        core::lines::pretendEnding(false);
        for (const QPointer<QThread>& thread : held) {
            thread->quit();
        }
        QVERIFY(!refused.ok());
        QCOMPARE(said(refused), words);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        QCOMPARE(kvm.asked("/api/switch"), switchAsked);
        QVERIFY(kvm.did.isEmpty());
        // Once their threads have ended, they go.
        QTRY_VERIFY_WITH_TIMEOUT(
            std::ranges::all_of(held, [](const QPointer<QThread>& thread) { return thread.isNull(); }), 10'000);
        QCOMPARE(said(doneBy(device, keys)), u"(done)"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
    }
};

QTEST_GUILESS_MAIN(TestKvmdKeys)
#include "test_kvmd_keys.moc"
