#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEvent>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QSignalSpy>
#include <QSslConfiguration>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QWebSocket>

#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/kvmd_device.h>

#include "made_up_kvm.h"
#include "stand_in.h"
#include "turns_of_this_thread.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::KvmdDevice;
using core::testing::Answered;
using core::testing::aPictureOf;
using core::testing::Asked;
using core::testing::askedAgainUntil;
using core::testing::FirstPicture;
using core::testing::firstPictureOf;
using core::testing::good;
using core::testing::jpeg;
using core::testing::MadeUpKvm;
using core::testing::oneLineAWaking;
using core::testing::refusal;
using core::testing::sign;
using core::testing::StandIn;
using core::testing::theDriversOwnLine;
using core::testing::Waited;
using core::testing::Woke;

namespace {

// Reproduce a received request whose send notification was not recorded. This
// only changes the reply's observation flag; the loopback exchange still occurs.
class UnreportedSend final : public QObject {
public:
    int forgotten = 0;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::DynamicPropertyChange && qobject_cast<QNetworkReply*>(watched) != nullptr &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "wentOut"_ba &&
            watched->property("wentOut").toBool()) {
            ++forgotten;
            watched->setProperty("wentOut", false);
        }
        return false;
    }
};

// What became of the word that a question had gone out (the reply's "wentOut", which the driver sets where Qt says the
// question went, and where its answer begins): for the first question to each path asked while this is there, whether
// that word came while its answer had not begun. Watched as UnreportedSend watches it, and nothing changed. (By path
// alone: no reply is known by its address, which one let go of leaves to the next; a set of the replies seen once
// skipped a streamer question made where the print's had been, 2 runs in 44.)
class SentWords final : public QObject {
public:
    // By path: true where the word came before the answer began, false where it came with the answer only.
    QHash<QByteArray, bool> beforeTheAnswer;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        auto* reply = qobject_cast<QNetworkReply*>(watched);
        if (event->type() == QEvent::DynamicPropertyChange && reply != nullptr &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "wentOut"_ba &&
            reply->property("wentOut").toBool()) {
            const QByteArray path = reply->url().path().toUtf8();
            if (!beforeTheAnswer.contains(path)) {
                beforeTheAnswer.insert(path, !reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid());
            }
        }
        return false;
    }
};

// While one of these is there, the program's lines trust what these makers of certificates signed,
// as they trust what the makers that Windows knows signed.
class VouchedFor {
public:
    explicit VouchedFor(const QString& makersFile) : m_before(QSslConfiguration::defaultConfiguration())
    {
        QSslConfiguration with = m_before;
        with.addCaCertificates(QSslCertificate::fromPath(makersFile, QSsl::Pem));
        QSslConfiguration::setDefaultConfiguration(with);
    }
    ~VouchedFor() { QSslConfiguration::setDefaultConfiguration(m_before); }
    VouchedFor(const VouchedFor&) = delete;
    VouchedFor& operator=(const VouchedFor&) = delete;
    VouchedFor(VouchedFor&&) = delete;
    VouchedFor& operator=(VouchedFor&&) = delete;

private:
    QSslConfiguration m_before;
};

} // namespace

// One KVM spoken to by the program itself, against a made-up one that answers as kvmd does.
class TestKvmdDevice : public QObject {
    Q_OBJECT

private:
    // The times a real KVM is given, made short.
    static KvmdDevice::Pace quick()
    {
        KvmdDevice::Pace pace;
        pace.connectWithinMs = 3000;
        pace.quietMs = 3000;
        pace.transferMs = 3000;
        pace.holdMs = 400;
        pace.longestHoldMs = 1600;
        pace.refusedHoldMs = 1200;
        pace.signInRetryMs = 800;
        pace.freshMs = 200;
        // (A picture waits for the first look's end, and for the picture itself, however long they take: what the cases
        // look at is what comes of them, and a PC that stands still for a second took more than 400 ms each. A case
        // that looks at one of those moments itself has hasty().)
        pace.firstContactMs = 10'000;
        pace.patienceMs = 10'000;
        pace.restAfterMs = 900;
        // (The power board's: test_kvmd_board has what they hold.)
        pace.pressHeldMs = 100;
        pace.longPressHeldMs = 300;
        pace.boardAnswerMs = 1500;
        pace.seenWithinMs = 600;
        pace.seenEveryMs = 100;
        // (Keys and a text go within half a second of the read of their KVM's switch, or are refused, with nothing
        // sent: a PC that stood still between the two had them refused here, where no case looks at how soon they go.
        // test_kvmd_keys holds that half second, and what is said past it.)
        pace.keysAfterReadMs = 10'000;
        pace.boards = std::make_shared<core::BoardHolds>();
        return pace;
    }
    // The same, with far longer to be let in: for a test of what happens to a question that has
    // gone out. Under load, being let in has taken longer than quick() gives, and such a test
    // then heard "unreachable" of a KVM that was there, where it looks for "dropped".
    static KvmdDevice::Pace patient()
    {
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 10'000;
        return pace;
    }
    // The same, for a test of how long a picture waits itself.
    static KvmdDevice::Pace hasty()
    {
        KvmdDevice::Pace pace = quick();
        pace.firstContactMs = 400;
        pace.patienceMs = 400;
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
    // Keys that named no input refused for a KVM that has several (the web's one_input_refused, of a KVM that is not
    // named: whoever tells it names it).
    static QString sentAsForOne()
    {
        return u"It has several inputs, and keys and text go to the computer on screen: this was sent as for a KVM of "
               "one input. Nothing was sent: look at it again."_s;
    }

    // Asks, lets the program's loop run until the answer is there, and gives it.
    template <typename Answer>
    static base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
    {
        QList<base::Result<Answer>> answers;
        ask([&](base::Result<Answer> answer) { answers.append(std::move(answer)); });
        if (!QTest::qWaitFor([&] { return !answers.isEmpty(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return answers.takeFirst();
    }
    // What an answer came to, for a case that asks no more than whether it was done: "ok", or its code and its words,
    // so that the log of a red run says by itself which refusal it was.
    template <typename Answer>
    static QString cameTo(const base::Result<Answer>& answer)
    {
        return answer.ok() ? u"ok"_s : QString::fromStdString(answer.error().code + ": " + answer.error().message);
    }
    static base::Result<core::Snapshot> pictureOf(KvmdDevice& device, int width = 400)
    {
        return answerTo<core::Snapshot>([&](auto done) { device.askSnapshot(width, std::move(done)); });
    }
    static base::Result<core::Done> doneBy(KvmdDevice& device, const core::Action& what)
    {
        return answerTo<core::Done>([&](auto done) { device.act(what, std::move(done)); });
    }
    // Has the KVM looked at, and says how it is once that look is over (waited for withinMs at the most).
    static core::Status lookedAt(KvmdDevice& device, int withinMs = 20000)
    {
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        // (And the question of its drive that it asks beside the look: what the KVM is changed to after this is
        // asked nothing of the look's.)
        if (!over.wait(withinMs) || !QTest::qWaitFor([&device] { return !device.asksItsDrive(); }, withinMs)) {
            core::Status never;
            never.state = u"the look never ended"_s;
            return never;
        }
        return device.status();
    }

private slots:
    void initTestCase()
    {
        // The device chooses Windows' own TLS, which is refused once TLS is in use: so one is
        // made before anything else touches TLS (the stand-ins do).
        const KvmdDevice first(KvmdDevice::Where{}, QString());
    }

    void qtSaysWhenAQuestionHasGoneOut()
    {
        // What the driver leans on: whether a question has gone out decides between "the KVM is
        // not there" and "it may have been done", and Qt is what says so.
        StandIn silent([](const Asked&) {
            Answered never;
            never.never = true;
            return never;
        });
        QNetworkAccessManager network;
        QNetworkRequest request(QUrl(silent.address() + u"/x"_s));
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        QNetworkReply* asked = network.get(request);
        QSignalSpy askedWent(asked, &QNetworkReply::requestSent);
        const bool getSaid = askedWent.wait(3000);
        request.setRawHeader("Content-Type"_ba, "text/plain"_ba);
        QNetworkReply* full = network.post(request, "abc"_ba);
        QSignalSpy fullWent(full, &QNetworkReply::requestSent);
        const bool fullSaid = fullWent.wait(3000);
        QVERIFY(getSaid);
        QVERIFY(fullSaid);
        // (Qt says it went as it is written; the stand-in has it a moment later.)
        QTRY_COMPARE(silent.asked.size(), 2);

        // With nothing to send along, Qt does not say it, although the question went. So the
        // driver puts no limit on such a question's being let in: it could not tell a button the
        // KVM holds for seconds from a KVM that is not there. (If this ever fails, Qt has mended
        // it, and the driver may treat all questions alike.)
        request.setRawHeader("Content-Type"_ba, "application/octet-stream"_ba);
        QNetworkReply* bare = network.post(request, QByteArray());
        QSignalSpy bareWent(bare, &QNetworkReply::requestSent);
        QVERIFY(!bareWent.wait(1500));
        QCOMPARE(silent.asked.size(), 3);

        // And Qt's other way of sending one, by the name of its kind, is no way: what stands
        // behind the question mark is then moved into the question, where a KVM does not look.
        StandIn noting([](const Asked&) { return Answered{200, "{}"_ba}; });
        QNetworkRequest named(QUrl(noting.address() + u"/api/atx/click?button=power"_s));
        named.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        named.setRawHeader("Content-Type"_ba, "application/octet-stream"_ba);
        QNetworkReply* byName = network.sendCustomRequest(named, "POST"_ba);
        QSignalSpy byNameOver(byName, &QNetworkReply::finished);
        QVERIFY(byNameOver.wait(5000));
        QCOMPARE(noting.asked.constLast().path, "/api/atx/click"_ba);
        QCOMPARE(noting.asked.constLast().body, "button=power"_ba);
        QNetworkReply* plainWay = network.post(named, QByteArray());
        QSignalSpy plainWayOver(plainWay, &QNetworkReply::finished);
        QVERIFY(plainWayOver.wait(5000));
        QCOMPARE(noting.asked.constLast().path, "/api/atx/click?button=power"_ba);
        QVERIFY(noting.asked.constLast().body.isEmpty());
    }

    void itIsSaidWhenAQuestionWentOnALineThatWasThereAlready()
    {
        // The same, where the line was made for an earlier question and kept: a real KVM keeps
        // its lines, and most questions go out on one that is there. The word that each went comes from Qt, before
        // its answer, which comes late here, as a slow KVM's does: the driver's limit on being let in waits for that
        // word, and gives up only a question it never had.
        // Nothing here rests on how soon anything happens. (It gave questions 400 ms to be said to have gone out, and
        // in a gate on the loaded build box the looks before the two late ones had questions given up so, their
        // answers and Qt's word both later than that. Qt ends the line of a question given up: those looks left 13
        // lines where 6 or 7 are usual, none kept, and the print went on a fourteenth, made for it.) So every limit is
        // far longer than anything here takes, a look gives up nothing and its lines are kept, and what the case is
        // about is read of the word itself: for the look's streamer question after the print, that it came before the
        // answer began, and for both that each went on a line an earlier question had gone on. (The print's word is
        // not read here: the print goes from a thread of its own since the review of the 0.2.1 round, L2, and a
        // watcher on the application sees only what lives on the program's first thread. Its asker waits for that
        // word as any asker does, which test_core_device_asker reads.)
        MadeUpKvm kvm;
        kvm.stand->keepsLines = true;
        KvmdDevice::Pace pace = patient();
        pace.quietMs = 10'000;
        pace.transferMs = 10'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const qsizetype askedBefore = kvm.stand->asked.size();
        QSet<int> carried;
        for (qsizetype at = 0; at < askedBefore; ++at) {
            carried.insert(kvm.stand->asked.at(at).line);
        }
        Answered late = good({{u"streamer"_s, QJsonObject{}}});
        late.afterMs = 1200;
        kvm.first["/api/hid/print"_ba].append(late);
        kvm.first["/api/streamer"_ba].append(late);
        SentWords words;
        QCoreApplication::instance()->installEventFilter(&words);
        const QString done = cameTo(doneBy(device, core::Action::type(u"a long text"_s, false)));
        const QString afterIt = lookedAt(device).state;
        QCoreApplication::instance()->removeEventFilter(&words);
        QCOMPARE(done, u"ok"_s);
        QCOMPARE(afterIt, u"online"_s);
        QCOMPARE(kvm.asked("/api/hid/print"), 1);
        // (The text goes on the line its read of the switch was answered on right before it, a line of their own: one
        // that was there as it went, too, and the line an earlier question, that read, had gone on.)
        QStringList lateOnes;
        bool printSeen = false;
        bool streamerSeen = false;
        int switchLine = 0;
        for (qsizetype at = askedBefore; at < kvm.stand->asked.size(); ++at) {
            const Asked& one = kvm.stand->asked.at(at);
            const QByteArray path = one.path.split('?').value(0);
            if (path == "/api/switch" && !printSeen) {
                switchLine = one.line;
            }
            if ((path == "/api/hid/print" && !std::exchange(printSeen, true)) ||
                (path == "/api/streamer" && !std::exchange(streamerSeen, true))) {
                const QString name = QString::fromLatin1(path);
                lateOnes.append(u"%1 on line %2"_s.arg(name).arg(one.line));
                // (The print on the line of its read of the switch; the look's streamer question on one a question of
                // the looks before had gone on, which is one of those there were before it.)
                const bool print = path == "/api/hid/print";
                const QString fresh =
                    print ? u"%1 went on line %2, not on line %3 its read of the switch went on"_s.arg(name)
                                .arg(one.line)
                                .arg(switchLine)
                          : u"%1 went on line %2, where no earlier question went"_s.arg(name).arg(one.line);
                QVERIFY2(print ? one.line >= 1 && one.line == switchLine : carried.contains(one.line),
                         qPrintable(fresh));
                if (print) {
                    continue;
                }
                const QString never = u"%1 was never said to have gone out"_s.arg(name);
                QVERIFY2(words.beforeTheAnswer.contains(path), qPrintable(never));
                const QString onlyThen = u"%1 was said to have gone out only as its answer began"_s.arg(name);
                QVERIFY2(words.beforeTheAnswer.value(path), qPrintable(onlyThen));
            }
        }
        QVERIFY2(printSeen && streamerSeen, qPrintable(lateOnes.join(u", "_s)));
    }

    void anAnswerThatTakesLongerThanBeingLetInIsWaitedFor()
    {
        // To be let in a KVM has a few seconds; to answer, as long as what was asked takes it.
        // The two must not be taken for each other: a look's question that Qt said had gone out is waited for past
        // the limit on being let in, and a button the KVM holds is not "the KVM is not there", which would have it
        // pressed again.
        // Nothing here rests on how soon anything happens. (It gave every question 400 ms to be said to have gone out,
        // the looks' too, which is what turned gate box30 red in the case before this one: on the loaded build box a
        // question whose word came later than that was given up, and here the look after the actions, whose first
        // question, the streamer's, is vital, would have said "offline".) So the limit on being let in is patient()'s
        // 10 s, far past the moment Qt's word takes, and only the one question this is about, that look's streamer
        // question, is answered after it, a second past it; what Qt waits through on a quiet line (quietMs) and the
        // whole's limit are far past that. A driver that gave up a question it had been told went (the limit no
        // longer asking whether it went, device_asker.cpp) gives that one up at 10 s, and the look says "offline".
        // (The button and the typing, answered after a second, are each asked once and done: which questions the limit
        // takes at all, a change's or one Qt never says went, is test_core_device_asker's.) The button's answer is
        // waited for a minute (boardAnswerMs, the press's own quiet): with the 1.5 s of quick() then, half a second
        // past the second its answer takes, a VM that held this thread that long had the press told "the KVM did not
        // say whether its board pressed the button", which is not this case's subject (once, in a whole debug suite on
        // a builder VM).
        MadeUpKvm kvm;
        kvm.atx = true;
        KvmdDevice::Pace pace = patient();
        pace.quietMs = 30'000;
        pace.transferMs = 10'000;
        pace.boardAnswerMs = 60'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        Answered late = good();
        late.afterMs = 1000;
        kvm.instead.insert("/api/atx/click"_ba, late);
        kvm.instead.insert("/api/hid/print"_ba, late);
        kvm.instead.insert("/api/streamer"_ba, good({{u"streamer"_s, QJsonObject{}}}));
        Answered pastTheLimit = good();
        pastTheLimit.afterMs = pace.connectWithinMs + 1000;
        kvm.first["/api/streamer"_ba].append(pastTheLimit);
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"atx_power_long"_s))), u"ok"_s);
        QCOMPARE(cameTo(doneBy(device, core::Action::type(u"a long text"_s, false))), u"ok"_s);
        // (Nothing before the look asked for the streamer: the answer past the limit is its.)
        QCOMPARE(kvm.first.value("/api/streamer"_ba).size(), 1);
        QCOMPARE(lookedAt(device, 60'000).state, u"online"_s);
        QVERIFY(kvm.first.value("/api/streamer"_ba).isEmpty());
        QCOMPARE(kvm.asked("/api/atx/click"), 1);
        QCOMPARE(kvm.asked("/api/hid/print"), 1);
    }

    void itSignsInOnceAndCarriesThePass()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(device.status().state, u"connecting"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);

        const Asked* signIn = kvm.last("/api/auth/login");
        QVERIFY(signIn != nullptr);
        QCOMPARE(signIn->method, "POST"_ba);
        QCOMPARE(signIn->body, "user=admin&passwd=secret"_ba);
        QCOMPARE(signIn->headers.value("content-type"), "application/x-www-form-urlencoded"_ba);
        QVERIFY(!signIn->headers.contains("cookie"));
        // Before it, whether it signs this program in, with nothing to sign in with: a password goes only on a line
        // shown to be up. Every question after it carries the pass, and asks for an answer that is not packed.
        QCOMPARE(kvm.stand->asked.first().path, "/api/auth/check"_ba);
        QVERIFY(!kvm.stand->asked.first().headers.contains("cookie"));
        for (qsizetype index = 0; index < kvm.stand->asked.size(); ++index) {
            const Asked& one = kvm.stand->asked.at(index);
            QCOMPARE(one.headers.value("accept-encoding"), "identity"_ba);
            if (index > 0 && one.path != "/api/auth/login") {
                QCOMPARE(one.headers.value("cookie"), "auth_token=pass1"_ba);
            }
        }
    }

    void aPasswordArrivesAsItWasTyped()
    {
        MadeUpKvm kvm;
        kvm.password = u"p+a s&s=w%rd#"_s + sign(0xE4) + sign(0x1F600);
        KvmdDevice device(kvm.where(), kvm.password, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
    }

    void theOtherMakersPassComesAsACookie()
    {
        MadeUpKvm kvm;
        kvm.passAsCookie = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.last("/api/streamer")->headers.value("cookie"), "auth_token=pass1"_ba);
    }

    void aRefusedPasswordIsSaidAndNotSentAgainForAWhile()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"not it"_s, quick());
        core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorCode, u"auth_failed"_s);
        QCOMPARE(
            status.errorMessage,
            u"Login rejected - check the username and password, and whether this KVM asks for a two-factor code"_s);
        // Every look, every picture and whatever somebody asks for ends up at the same sign-in:
        // a KVM locks an account out, and the password is not hammered at it.
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(pictureOf(device).error().code, std::string("auth_failed"));
        QCOMPARE(doneBy(device, core::Action::plain(u"atx_power"_s)).error().code, std::string("auth_failed"));
        QCOMPARE(kvm.signIns, 1);
        // After a while it is tried once more.
        QTest::qWait(quick().refusedHoldMs + 100);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(kvm.signIns, 2);
    }

    void aPasswordRefusedAgainWaitsLongerEachTime()
    {
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice device(kvm.where(), u"not it"_s, pace);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(kvm.signIns, 1);
        // The first wait, and it is offered once more: refused again.
        QTest::qWait(pace.refusedHoldMs + 100);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(kvm.signIns, 2);
        // Now five times as long: after the first wait again it is not offered.
        QTest::qWait(pace.refusedHoldMs + 100);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(kvm.signIns, 2);
        QTest::qWait(4 * pace.refusedHoldMs);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(kvm.signIns, 3);
    }

    void aDriverMadeAnewWaitsForTheNoTheOneBeforeItHeard()
    {
        // The wall makes a KVM's driver anew whenever the KVM is changed: the new one is not a reason to
        // offer a refused password again at once.
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        {
            KvmdDevice before(kvm.where(), u"not it"_s, pace);
            QCOMPARE(lookedAt(before).state, u"auth"_s);
        }
        QCOMPARE(kvm.signIns, 1);
        KvmdDevice anew(kvm.where(), u"not it"_s, pace);
        const core::Status status = lookedAt(anew);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorCode, u"auth_failed"_s);
        QCOMPARE(
            status.errorMessage,
            u"Login rejected - check the username and password, and whether this KVM asks for a two-factor code"_s);
        QCOMPARE(kvm.signIns, 1);
        // Another password is another sign-in; and the refused one, typed anew by a person, is offered
        // at once (the boxes that sign in with a typed one say so: KvmdDevice::tryAfresh).
        KvmdDevice other(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(other).state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
        // A sign-in that was let in leaves nothing behind: one more driver with that password signs in
        // at once, and is not held back as if it had come to nothing.
        KvmdDevice again(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(again).state, u"online"_s);
        QCOMPARE(kvm.signIns, 3);
        KvmdDevice::tryAfresh(kvm.where(), u"not it"_s, pace);
        KvmdDevice typed(kvm.where(), u"not it"_s, pace);
        QCOMPARE(lookedAt(typed).state, u"auth"_s);
        QCOMPARE(kvm.signIns, 4);
    }

    void whatWaitedForASignInThatGotNoAnswerWasNeverSent()
    {
        // The sign-in went out and nothing answered it. What waited for it went nowhere, and is not told
        // so in words that say it may have been done; nor is a restart taken for done (a KVM that goes
        // down may never answer its own restart). Nothing is sent while the sign-in is held back.
        MadeUpKvm kvm;
        Answered silent;
        silent.never = true;
        kvm.instead.insert("/api/auth/login"_ba, silent);
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const auto first = doneBy(device, core::Action::plain(u"reboot"_s));
        QVERIFY(!first.ok());
        QCOMPARE(first.error().code, std::string("no_sign_in"));
        QCOMPARE(first.error().message,
                 std::string("The device does not sign qKVM in (Device did not respond in time). It is asked again "
                             "shortly."));
        QVERIFY(!KvmdDevice::mayHaveBeenDone(first.error()));
        const auto held = doneBy(device, core::Action::plain(u"reboot"_s));
        QVERIFY(!held.ok());
        QCOMPARE(held.error().code, std::string("no_sign_in"));
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 1);
        QVERIFY(kvm.did.isEmpty());
        // What it came to replaced the hold it went out with (as long as it could be out): held as one that came to
        // nothing, and sent again after that wait.
        QTest::qWait(pace.signInRetryMs + 200);
        static_cast<void>(doneBy(device, core::Action::plain(u"reboot"_s)));
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 2);
    }

    // (Web 0.3.2: a GL.iNet firmware's nginx answers the KVM's plain address with 301 to HTTPS at the same host, once
    // HTTPS is its only way in. Said with that address, which the boxes offer; never followed.)
    void aKvmWhosePlainAddressSendsEverybodyOnToHttpsIsSaidSoAndHearsNoPassword()
    {
        MadeUpKvm kvm;
        kvm.httpsAt = u"https://127.0.0.1:8443"_s;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.signInRetryMs = 60'000; // (held for all of it)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const QString said = QString::fromStdString(core::kvm::httpsOnly(QUrl(u"https://127.0.0.1:8443"_s)).message);
        for (int look = 0; look < 3; ++look) {
            const core::Status status = lookedAt(device);
            QCOMPARE(status.state, u"error"_s); // (there, and wants HTTPS: no machine gone)
            QCOMPARE(status.errorCode, u"https_only"_s);
            QCOMPARE(status.errorMessage, said);
        }
        // Said before the password went the plain way to be sent on: its question asked first with none tells it,
        // once, and nothing is asked at every look after it.
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 0);
        QCOMPARE(kvm.asked("/api/auth/check"_ba), 1);
        QVERIFY(std::ranges::none_of(kvm.stand->asked, [](const Asked& one) {
            return one.body.contains("secret") || one.headers.contains("cookie");
        }));
        // What is asked of it is refused in the same words, and nothing is sent.
        const auto done = doneBy(device, core::Action::plain(u"reboot"_s));
        QVERIFY(!done.ok());
        QCOMPARE(done.error().code, std::string("https_only"));
        QVERIFY(kvm.did.isEmpty());
        // A redirect elsewhere (another host) is no such word: the sign-in says only that it was not let in.
        MadeUpKvm elsewhere;
        elsewhere.httpsAt = u"https://localhost:8443"_s;
        KvmdDevice other(elsewhere.where(), u"secret"_s, pace);
        const core::Status status = lookedAt(other);
        QVERIFY2(status.errorCode != u"https_only"_s, qPrintable(status.errorCode));
    }

    void aKvmThatSendsItsPlainAddressOnToHttpsSinceItWasSignedInToIsSaidSo()
    {
        // On the wall over plain HTTP first; HTTPS made its only way in afterwards: what it answers with its pass is
        // the same redirect, said so; and a sign-in that goes at once (the KVM was heard just now) and is answered so
        // is held back as one that came to neither yes nor no, the password not sent again at every look.
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.signInRetryMs = 60'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const int signedIn = kvm.asked("/api/auth/login"_ba);
        const qsizetype beforeTheRedirect = kvm.stand->asked.size();
        kvm.httpsAt = u"https://127.0.0.1"_s;
        core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"https_only"_s);
        QVERIFY2(status.errorMessage.contains(u"sends everybody to https://127.0.0.1."_s),
                 qPrintable(status.errorMessage));
        QCOMPARE(kvm.asked("/api/auth/login"_ba), signedIn);
        // Its pass went on the one question that heard the redirect, and on nothing after it: the driver lets go of it
        // there, and holds what needs a pass back as a sign-in answered so is held (the merged review of 0.2.0, B-M1:
        // the pass went in the clear at every look, to an address that only sends everybody on). Three more looks and
        // an action carry no cookie and no password, and say the same.
        qsizetype heardTheRedirect = beforeTheRedirect;
        while (heardTheRedirect < kvm.stand->asked.size() &&
               !kvm.stand->asked.at(heardTheRedirect).headers.contains("cookie")) {
            ++heardTheRedirect;
        }
        QVERIFY2(heardTheRedirect < kvm.stand->asked.size(), "no question carried the pass to the redirect");
        ++heardTheRedirect;
        for (int look = 0; look < 3; ++look) {
            QCOMPARE(lookedAt(device).errorCode, u"https_only"_s);
        }
        const auto refused = doneBy(device, core::Action::plain(u"reboot"_s));
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("https_only"));
        QVERIFY(kvm.did.isEmpty());
        QVERIFY(std::ranges::none_of(kvm.stand->asked.mid(heardTheRedirect), [](const Asked& one) {
            return one.body.contains("secret") || one.headers.contains("cookie");
        }));
        QCOMPARE(kvm.asked("/api/auth/login"_ba), signedIn);
        // (Held: nothing at all is asked of it meanwhile, not even whether it signs qKVM in.)
        QCOMPARE(kvm.stand->asked.size(), heardTheRedirect);

        // Once that hold is over, the next sign-in asks first with no password, though the KVM was heard a moment
        // before: the redirect is said again, and no password goes the plain way to be sent on.
        MadeUpKvm soon;
        KvmdDevice::Pace brief = quick();
        brief.pacing = std::make_shared<core::SignInPacing>();
        brief.connectWithinMs = 6000; // (heard "just now" for the whole of it)
        brief.signInRetryMs = 300;
        KvmdDevice held(soon.where(), u"secret"_s, brief);
        QCOMPARE(lookedAt(held).state, u"online"_s);
        const int firstSignIns = soon.asked("/api/auth/login"_ba);
        const qsizetype soonBefore = soon.stand->asked.size();
        soon.httpsAt = u"https://127.0.0.1"_s;
        QCOMPARE(lookedAt(held).errorCode, u"https_only"_s);
        QTest::qWait(brief.signInRetryMs + 200);
        for (int look = 0; look < 2; ++look) {
            QCOMPARE(lookedAt(held).errorCode, u"https_only"_s);
        }
        QCOMPARE(soon.asked("/api/auth/login"_ba), firstSignIns);
        const QList<Asked> afterIt = soon.stand->asked.mid(soonBefore + 1);
        QVERIFY(std::ranges::any_of(afterIt, [](const Asked& one) { return one.path == "/api/auth/check"; }));
        QVERIFY(std::ranges::none_of(
            afterIt, [](const Asked& one) { return one.body.contains("secret") || one.headers.contains("cookie"); }));

        MadeUpKvm again;
        KvmdDevice anew(again.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(anew).state, u"online"_s);
        const int before = again.asked("/api/auth/login"_ba);
        // (kvmd started anew behind its new front: the pass is forgotten, and only the sign-in is sent on.)
        again.passes.clear();
        again.httpsAt = u"https://127.0.0.1:8443"_s;
        again.sendsOn = [](const QByteArray& path) { return path == "/api/auth/login"; };
        for (int look = 0; look < 3; ++look) {
            status = lookedAt(anew);
            QCOMPARE(status.state, u"error"_s);
            QCOMPARE(status.errorCode, u"https_only"_s);
        }
        QCOMPARE(again.asked("/api/auth/login"_ba), before + 1);
    }

    void aSignInHeldWhenTheRedirectBeganAsksFirstThoughItsKvmWasHeardJustNow()
    {
        // (Round 2 of the merged review of 0.2.0, L1.) A sign-in on hold (a refused password) holds no pass. HTTPS is
        // made the KVM's only way in meanwhile: a look during the hold asks only whether it is there, with nothing, and
        // hears the redirect. The hold ends a moment later: the next sign-in asks first with no password all the same,
        // and no password goes the plain way to be sent on.
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.connectWithinMs = 8000; // (heard "just now" for the whole of it)
        pace.stillThereEveryMs = 200;
        KvmdDevice device(kvm.where(), u"not it"_s, pace);
        QCOMPARE(lookedAt(device).errorCode, u"auth_failed"_s);
        const int logins = kvm.asked("/api/auth/login"_ba);
        QCOMPARE(logins, 1);
        const int checks = kvm.asked("/api/auth/check"_ba);
        kvm.httpsAt = u"https://127.0.0.1"_s;
        QTest::qWait(pace.stillThereEveryMs + 100);
        QCOMPARE(lookedAt(device).errorCode, u"auth_failed"_s); // (the hold's own words; the redirect heard apart)
        QVERIFY(kvm.asked("/api/auth/check"_ba) > checks);
        QTest::qWait(pace.refusedHoldMs + 100);
        QCOMPARE(lookedAt(device).errorCode, u"https_only"_s);
        QCOMPARE(kvm.asked("/api/auth/login"_ba), logins);
    }

    void aKvmThatDoesNotSignTheProgramInIsSaidSoUntilItIsGone()
    {
        // Held back after a sign-in that brought no pass, the card says so, and not that the KVM is away.
        // While it is held, nothing that needs a sign-in is asked, and whether the KVM is there at all is
        // asked now and then, with no password: once it is gone, it is offline.
        auto kvm = std::make_unique<MadeUpKvm>();
        kvm->signInStatus = 500;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.signInRetryMs = 60'000;   // held for all of it
        pace.stillThereEveryMs = 1500; // (room for a look that is "at once" on a slow machine)
        pace.holdMs = 3000;            // and away, once it is gone, for long enough to be asked of it
        pace.longestHoldMs = 3000;
        KvmdDevice device(kvm->where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"error"_s);
        // Looked at again at once: it answered of late, and is not asked whether it is there.
        const int checks = kvm->asked("/api/auth/check"_ba);
        QCOMPARE(lookedAt(device).state, u"error"_s);
        QCOMPARE(kvm->asked("/api/auth/check"_ba), checks);
        // Later it is, and it answers.
        QTest::qWait(pace.stillThereEveryMs + 100);
        QCOMPARE(lookedAt(device).state, u"error"_s);
        QCOMPARE(kvm->asked("/api/auth/check"_ba), checks + 1);
        QCOMPARE(kvm->signIns, 1);
        // What anybody may ask: no password, no session, nothing in it, in none of the ways a KVM signs one
        // in. (This driver was never let in and has no session to carry: that none goes is its own state's
        // doing, and this guards against one that is sent all the same.)
        const auto check =
            std::ranges::find_if(kvm->stand->asked, [](const Asked& one) { return one.path == "/api/auth/check"; });
        QVERIFY(check != kvm->stand->asked.end());
        QCOMPARE(check->method, "GET"_ba);
        QVERIFY(check->body.isEmpty());
        for (const auto& [name, value] : check->headers.asKeyValueRange()) {
            QVERIFY2(name != "cookie" && name != "authorization" && !name.startsWith("x-kvmd"), name.constData());
            QVERIFY2(!value.contains("secret"), name.constData());
        }
        // Gone: it hangs up on the one question it is asked while its sign-in is held, whether it is there.
        // (Its port stays held by this test: one that is let go of is given by Windows to whoever asks next,
        // another test program's server among them.)
        Answered hangsUp;
        hangsUp.hangUp = true;
        kvm->instead.insert("/api/auth/check"_ba, hangsUp);
        QTest::qWait(pace.stillThereEveryMs + 100);
        const core::Status gone = lookedAt(device);
        QCOMPARE(gone.state, u"offline"_s);
        QCOMPARE(gone.errorCode, u"dropped"_s);
        // And away as any KVM that is away: whoever wants its picture is told so, and nothing is asked of it
        // (counted once the loop has run: a question sent meanwhile is on its way for a while).
        const qsizetype asked = kvm->stand->asked.size();
        QCOMPARE(pictureOf(device).error().code, std::string("dropped"));
        QTest::qWait(pace.stillThereEveryMs);
        QCOMPARE(kvm->stand->asked.size(), asked);
    }

    void aHoldThatIsLiftedIsLiftedForTheDriverThatWasHeld()
    {
        // A driver keeps no time of its own for a hold the pacing keeps: once the password is typed afresh,
        // the driver that was held signs in with it at once, and does not wait out a time it noted itself.
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.refusedHoldMs = 60'000;
        pace.signInRetryMs = 60'000;
        // Refused; then the password is made the KVM's own on the KVM, and typed afresh in a box.
        KvmdDevice refused(kvm.where(), u"the new one"_s, pace);
        QCOMPARE(lookedAt(refused).state, u"auth"_s);
        kvm.password = u"the new one"_s;
        KvmdDevice::tryAfresh(kvm.where(), u"the new one"_s, pace);
        QCOMPARE(lookedAt(refused).state, u"online"_s);
        // Held after an answer that brought no pass; the KVM mended, and the password typed afresh.
        kvm.signInStatus = 500;
        KvmdDevice held(kvm.where(), u"the new one"_s, pace);
        QCOMPARE(lookedAt(held).state, u"error"_s);
        kvm.signInStatus = 200;
        KvmdDevice::tryAfresh(kvm.where(), u"the new one"_s, pace);
        QCOMPARE(lookedAt(held).state, u"online"_s);
    }

    void aHoldIsSaidInTheWordsOfTheOneThatStands()
    {
        // A driver says its own words of a hold only while the hold it noted is the one that stands: once
        // another driver of the KVM has a sign-in out, it is said as that one.
        MadeUpKvm kvm;
        kvm.signInStatus = 500;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice first(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(first).errorMessage,
                 u"The device does not sign qKVM in (Login failed (HTTP 500)). It is asked again shortly."_s);
        // Its hold waited out, another driver of the KVM signs in, and nothing answers that one.
        QTest::qWait(pace.signInRetryMs + 100);
        Answered silent;
        silent.never = true;
        kvm.instead.insert("/api/auth/login"_ba, silent);
        KvmdDevice second(kvm.where(), u"secret"_s, pace);
        second.look();
        QTRY_COMPARE(kvm.asked("/api/auth/login"_ba), 2);
        const core::Status status = lookedAt(first);
        QCOMPARE(status.errorCode, u"no_sign_in"_s);
        QCOMPARE(status.errorMessage, u"The device does not sign qKVM in (a sign-in to it is under way, or the last "
                                      "one came to nothing). It is asked again shortly."_s);
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 2);
    }

    void aNoThatTakesItsTimeIsStillANo()
    {
        // Some KVMs hold a no back on purpose: a sign-in's answer is waited for two and a half times as
        // long as any other's, and a no that comes after the usual wait is a no, and paced as one.
        MadeUpKvm kvm;
        Answered slowNo = refusal(403, u"ForbiddenError"_s);
        slowNo.afterMs = quick().quietMs * 7 / 4;
        kvm.instead.insert("/api/auth/login"_ba, slowNo);
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice device(kvm.where(), u"not it"_s, pace);
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorCode, u"auth_failed"_s);
        QCOMPARE(
            pace.pacing->times(core::SignInPacing::what(u"login", kvm.where().address, kvm.where().user, u"not it"_s)),
            1);
    }

    void aSignInThatGotNoAnswerAfterANoIsSaidAsTheNo()
    {
        // Refused, and the next sign-in, after its wait, gets no answer: nothing has shown meanwhile that the
        // password is right, and it is said as the refused password it was (the web's `_held_back`).
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice device(kvm.where(), u"not it"_s, pace);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QTest::qWait(pace.refusedHoldMs + 100);
        Answered silent;
        silent.never = true;
        kvm.instead.insert("/api/auth/login"_ba, silent);
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorCode, u"auth_failed"_s);
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 2);
    }

    void aKvmThatRefusedThePasswordAndWentAwayIsOffline()
    {
        // While a refused password waits to be offered again (up to an hour), the KVM is asked now and then
        // whether it is there at all: once it is gone, its card says so, and not that the password was refused.
        auto kvm = std::make_unique<MadeUpKvm>();
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.refusedHoldMs = 60'000;
        pace.stillThereEveryMs = 300;
        KvmdDevice device(kvm->where(), u"not it"_s, pace);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        // Gone: the one question it is asked while its password waits, whether it is there, gets no answer at
        // all (its port held by this test, as in aKvmThatDoesNotSignTheProgramInIsSaidSoUntilItIsGone, where
        // the KVM hangs up instead).
        Answered silent;
        silent.never = true;
        kvm->instead.insert("/api/auth/check"_ba, silent);
        QTest::qWait(pace.stillThereEveryMs + 100);
        const core::Status gone = lookedAt(device);
        QCOMPARE(gone.state, u"offline"_s);
        QCOMPARE(gone.errorCode, u"timeout"_s);
    }

    void aDriverLetGoOfWhileItsSignInIsOutLeavesItsMark()
    {
        // A sign-in is counted as it goes out: a driver let go of before the KVM answered it (the wall
        // made it anew, a window was closed) leaves its mark, and the one made in its place does not
        // send that password again as if it had never gone. Its line outlives it and hears what it comes to:
        // here nothing, its line giving up at its own end. The one made anew waits for that, is not said to be in
        // error meanwhile, and then is told the KVM does not sign it in: nothing more went.
        MadeUpKvm kvm;
        Answered silent;
        silent.never = true;
        kvm.instead.insert("/api/auth/login"_ba, silent);
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        QElapsedTimer watch;
        {
            KvmdDevice before(kvm.where(), u"secret"_s, pace);
            before.look();
            QTRY_COMPARE(kvm.asked("/api/auth/login"_ba), 1);
            watch.start();
        }
        KvmdDevice anew(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        anew.identify([&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        });
        QTest::qWait(2000);
        QVERIFY(codes.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 1, 15000);
        QCOMPARE(codes, QList<std::string>{"no_sign_in"});
        QVERIFY(watch.elapsed() >= pace.quietMs * 5 / 2 - 500); // (at its line's end: nothing heard for its wait)
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 1);
    }

    void aDriverThatWaitsForOneLetGoOfIsLetInWhenTheKvmAnswersIt()
    {
        // (The pacing's second and third readings, M1.) The Edit box signs in, slowly; the wall's driver waits for it;
        // the person presses Cancel, and the box's driver is let go of with its sign-in out. Its line outlives it and
        // hears the yes: the wall's driver signs in itself then, not when that sign-in could no longer be out (a
        // Cancel, then Save again, waited 49.5 s for that).
        MadeUpKvm kvm;
        kvm.signInAfterMs = 1000;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        auto box = std::make_unique<KvmdDevice>(kvm.where(), u"secret"_s, pace);
        KvmdDevice wall(kvm.where(), u"secret"_s, pace);
        box->identify([](const base::Result<KvmdDevice::Identity>&) {});
        QTRY_COMPARE(kvm.signIns, 1);
        QElapsedTimer watch;
        watch.start();
        QList<std::string> codes;
        wall.identify([&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        });
        QTest::qWait(200);
        box.reset();
        QTest::qWait(400);
        QVERIFY(codes.isEmpty());
        QCOMPARE(kvm.signIns, 1);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 1, 15000);
        QCOMPARE(codes, QList<std::string>{"ok"});
        QCOMPARE(kvm.signIns, 2);
        QVERIFY2(watch.elapsed() < 4000, QByteArray::number(watch.elapsed()));
    }

    void theCertificateIsSaidOnceThoughTheSignInHasALineOfItsOwn()
    {
        // (The pacing's third reading.) The sign-in's own line shows the certificate too: said once for each driver, as
        // own_device.h has it (the wall keeps it beside its fingerprint once).
        const MadeUpKvm kvm(tls("first"));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice::Pace pace = patient();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice device(where, u"secret"_s, pace);
        QSignalSpy showed(&device, &KvmdDevice::showedItsCertificate);
        QCOMPARE(cameTo(answerTo<KvmdDevice::Identity>([&](auto done) { device.identify(std::move(done)); })), u"ok"_s);
        QCOMPARE(showed.count(), 1);
        QVERIFY(lookedAt(device).state == u"online"_s);
        QCOMPARE(showed.count(), 1);
    }

    void aSignInHeldOpenPastItsTimeHoldsTheOtherToItsLinesEnd()
    {
        // (The pacing's third reading, M1.) The hold ended by the clock as long as the sign-in could be out, a moment
        // before its line gave up (Qt's timer for that is a coarse one, and late): a driver that waited woke at the
        // hold's end and sent the same password while the first was still on its line, two strikes. Out until its line
        // ends: here the KVM sends its answer a byte at a time, and the pacing's clock is past that time.
        MadeUpKvm kvm;
        Answered trickles = good({{u"token"_s, QString(10'000, u'x')}});
        trickles.byteEveryMs = 100;
        kvm.first["/api/auth/login"_ba] = {trickles};
        qint64 nowMs = 1'000'000;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>(2048, [&nowMs] { return nowMs; });
        KvmdDevice one(kvm.where(), u"secret"_s, pace);
        KvmdDevice other(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        const auto keep = [&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        };
        one.identify(keep);
        QTRY_COMPARE(kvm.asked("/api/auth/login"_ba), 1);
        nowMs += core::SignInPacing::outFor(pace.connectWithinMs, pace.quietMs * 5 / 2, pace.transferMs) + 1000;
        other.identify(keep);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 2, 20000);
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 1);
        QCOMPARE(codes, (QList<std::string>{"no_sign_in", "no_sign_in"}));
    }

    void aDriverLetGoOfAfterSignInsThatCameToNothingHoldsNobodyOnceItIsAnswered()
    {
        // (The pacing's third reading, M2.) Three sign-ins in a row came to nothing, then the KVM is well again. The
        // wall's driver signs in and is let go of mid sign-in (a saved edit, a window closed): the hold it went out
        // with is 80, 160, up to 300 s. Its line hears the yes, and the box with the same password typed waits for that
        // alone, and is let in.
        MadeUpKvm kvm;
        kvm.signInAfterMs = 1000;
        qint64 nowMs = 1'000'000;
        KvmdDevice::Pace pace = quick();
        pace.signInRetryMs = 1000;
        pace.pacing = std::make_shared<core::SignInPacing>(2048, [&nowMs] { return nowMs; });
        const core::SignInPacing::Mark mark =
            core::SignInPacing::what(u"login", kvm.where().address, kvm.where().user, u"secret"_s);
        const core::SignInPacing::Steps steps{
            pace.refusedHoldMs, pace.signInRetryMs,
            core::SignInPacing::outFor(pace.connectWithinMs, pace.quietMs * 5 / 2, pace.transferMs)};
        for (int one = 0; one < 5; ++one) {
            pace.pacing->unanswered(mark, steps, pace.pacing->sent(mark, steps));
            nowMs += 600'000;
        }
        auto wall = std::make_unique<KvmdDevice>(kvm.where(), u"secret"_s, pace);
        wall->identify([](const base::Result<KvmdDevice::Identity>&) {});
        QTRY_COMPARE(kvm.signIns, 1);
        // (Thirty times the wait after one that came to nothing, here: longer than twice the time it can be out.)
        QCOMPARE(pace.pacing->waitLeftMs(mark), 30 * pace.signInRetryMs);
        wall.reset();
        KvmdDevice::tryAfresh(kvm.where(), u"secret"_s, pace);
        KvmdDevice box(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        box.identify([&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        });
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 1, 10000);
        QCOMPARE(codes, QList<std::string>{"ok"});
        QCOMPARE(kvm.signIns, 2);
    }

    void threeDriversSignInOneAtATimeAndEachIsLetIn()
    {
        // (The pacing's second reading, L3.) Two wait for the first's yes; told at once, one of them sends first, and
        // the other waits again for that one (within its own time) rather than being told the KVM does not sign it in.
        MadeUpKvm kvm;
        kvm.signInAfterMs = 1000;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice one(kvm.where(), u"secret"_s, pace);
        KvmdDevice two(kvm.where(), u"secret"_s, pace);
        KvmdDevice three(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        const auto keep = [&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        };
        one.identify(keep);
        QTRY_COMPARE(kvm.signIns, 1);
        two.identify(keep);
        three.identify(keep);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 3, 20000);
        QCOMPARE(codes, (QList<std::string>{"ok", "ok", "ok"}));
        QCOMPARE(kvm.signIns, 3);
    }

    void aWaiterToldAsAnotherHasJustSentWaitsAgain()
    {
        // (The pacing's second reading, L3.) Told at a yes, it finds another's sign-in out by the time it looks (one
        // that went first, before it was told): it waits again for that one, within its own time, and is then let in.
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        const core::SignInPacing::Mark mark =
            core::SignInPacing::what(u"login", kvm.where().address, kvm.where().user, u"secret"_s);
        const core::SignInPacing::Steps steps{
            pace.refusedHoldMs, pace.signInRetryMs,
            core::SignInPacing::outFor(pace.connectWithinMs, pace.quietMs * 5 / 2, pace.transferMs)};
        pace.pacing->sent(mark, steps); // (another driver's, out)
        KvmdDevice wall(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        wall.identify([&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        });
        QTest::qWait(300);
        QVERIFY(codes.isEmpty());
        // Its yes, and at once another's goes out, before the one that waits is told.
        pace.pacing->accepted(mark);
        pace.pacing->sent(mark, steps);
        QTest::qWait(300);
        QVERIFY(codes.isEmpty());
        QCOMPARE(kvm.signIns, 0);
        pace.pacing->accepted(mark);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 1, 10000);
        QCOMPARE(codes, QList<std::string>{"ok"});
        QCOMPARE(kvm.signIns, 1);
    }

    void aPasswordTypedAnewWhileTheSameIsOutWaitsForIt()
    {
        // (The pacing's second reading, M2.) The wall's driver has the wrong password out; a person types the same one
        // in the Edit box and saves (tryAfresh): the box's sign-in waits for the one that is out, and its no is the
        // box's no too. One strike, not two. (Typed as the wall's sign-in reaches the KVM, and so while it is out,
        // whatever holds the test up: typed a moment after it was seen, gate 47 had the test held up past the KVM's no,
        // and the box's sign-in was a password typed after a no, tried as for the first time, as it is to be.)
        MadeUpKvm kvm;
        kvm.password = u"changed on the KVM"_s;
        kvm.signInAfterMs = 1500;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice wall(kvm.where(), u"secret"_s, pace);
        KvmdDevice box(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        const auto keep = [&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        };
        bool typed = false;
        kvm.whenSignedInTo = [&typed, &kvm, &pace, &box, &keep] {
            if (!typed) {
                typed = true;
                KvmdDevice::tryAfresh(kvm.where(), u"secret"_s, pace);
                box.identify(keep);
            }
        };
        wall.identify(keep);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 2, 10000);
        kvm.whenSignedInTo = {};
        QVERIFY(typed);
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(codes, (QList<std::string>{"auth_failed", "auth_failed"}));
    }

    void aSignInThatNothingReachedKeepsNothing()
    {
        // Nothing listens there: the sign-in never went out, and the next one is not held back for it.
        const core::testing::NobodyThere nobody;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice::Where where;
        where.address = QUrl(nobody.address());
        where.user = u"admin"_s;
        KvmdDevice device(where, u"secret"_s, pace);
        QCOMPARE(lookedAt(device).errorCode, u"unreachable"_s);
        QCOMPARE(pace.pacing->waitLeftMs(core::SignInPacing::what(u"login", where.address, where.user, u"secret"_s)),
                 0);
    }

    void withoutAPasswordNothingIsSent()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), QString(), quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorCode, u"no_password"_s);
        QVERIFY(kvm.stand->asked.isEmpty());
    }

    void aSignInThatFailsOtherwiseIsNotHammeredEither()
    {
        MadeUpKvm kvm;
        kvm.signInStatus = 500;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        // It is there, and does not sign this program in: something to look at, and not a KVM that is
        // away, which "offline" would tell an alert (the web's `no_sign_in`).
        core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"no_sign_in"_s);
        QCOMPARE(status.errorMessage,
                 u"The device does not sign qKVM in (Login failed (HTTP 500)). It is asked again shortly."_s);
        QCOMPARE(lookedAt(device).state, u"error"_s);
        QCOMPARE(kvm.signIns, 1);
        kvm.signInStatus = 200;
        QTest::qWait(quick().signInRetryMs + 100);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
    }

    void aSignInThatBringsNoPassIsNone()
    {
        MadeUpKvm kvm;
        kvm.instead.insert("/api/auth/login"_ba, good({{u"token"_s, u"a pass\r\nX-More: 1"_s}}));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.errorCode, u"no_sign_in"_s);
        QCOMPARE(status.errorMessage, u"The device does not sign qKVM in (Login succeeded but the device returned "
                                      "no session token). It is asked again shortly."_s);
        // Nothing was asked with what it handed over. (The question asked first, and the sign-in.)
        QCOMPARE(kvm.stand->asked.size(), 2);
    }

    void aSessionTheKvmForgotIsSignedInToAnew()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.passes.clear(); // kvmd was started anew
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.last("/api/streamer")->headers.value("cookie"), "auth_token=pass2"_ba);
    }

    void aKvmHeardJustNowIsAskedNothingFirstOverHttpsAlone_data()
    {
        QTest::addColumn<bool>("https");
        QTest::newRow("HTTPS") << true;
        QTest::newRow("plain HTTP") << false;
    }

    void aKvmHeardJustNowIsAskedNothingFirstOverHttpsAlone()
    {
        // The question asked first where nothing of the KVM's was heard just now (aPasswordGoesOnlyOnALineShownToBeUp)
        // is not asked over HTTPS where something was: a pass it forgot is signed in for on the line its no came on,
        // held to what the KVM is known by. Over plain HTTP, where nothing shows who answers, it is asked before every
        // sign-in, however lately the KVM was heard (the second security review of 0.3.0, 2-C2).
        //   PASS: asked again over plain HTTP.  FAIL (0.3.0's candidate): the password went unasked.
        QFETCH(const bool, https);
        const auto made = https ? std::make_unique<MadeUpKvm>(tls("first")) : std::make_unique<MadeUpKvm>();
        MadeUpKvm& kvm = *made;
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = https;
        where.certificate = https ? sha256Of("first") : QByteArray();
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 4000; // (a TLS handshake under the address sanitizer on a busy PC; heard "just now")
        KvmdDevice device(where, u"secret"_s, pace);
        const auto askedFirst = [&kvm] {
            int found = 0;
            for (const core::testing::Asked& one : std::as_const(kvm.stand->asked)) {
                found += one.path.startsWith("/api/auth/check") && !one.headers.contains("cookie") ? 1 : 0;
            }
            return found;
        };
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(askedFirst(), 1);
        kvm.passes.clear(); // kvmd was started anew
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(askedFirst(), https ? 1 : 2);
    }

    // The second security review of 0.3.0, 2-C2: over plain HTTP the kept password went, at each later sign-in of a
    // run, to whatever answered at the KVM's address. Before every sign-in there, what answers is asked whether it
    // signs this program in, with nothing to sign in with, and has to answer as kvmd does: 200, 401 or 403, in kvmd's
    // own shape (as the probe asks it). Otherwise no password goes, and the card says what answers there: something
    // that is no KVM, or a gateway alone that says that what is behind it does not answer (as a KVM that is away). At
    // the first sign-in, and at one after the KVM was heard a moment ago.
    //   PASS: no sign-in; said.  FAIL (0.3.0's candidate): the password posted to it.
    void overPlainHttpThePasswordGoesOnlyToWhatAnswersAsKvmd_data()
    {
        QTest::addColumn<bool>("later");
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QString>("state");
        QTest::addColumn<QString>("said");
        const QString notKvmd = u"Something answers at this address, but it is not a KVM that this program speaks to. "
                                "No password was sent to it."_s;
        const QByteArray page = "<html><body>401 Authorization Required</body></html>"_ba;
        QTest::newRow("401 and a page, at the first sign-in") << false << 401 << page << u"error"_s << notKvmd;
        QTest::newRow("401 and a page, at a later one") << true << 401 << page << u"error"_s << notKvmd;
        QTest::newRow("401 and JSON of another shape")
            << true << 401 << R"({"error":"Unauthorized","ok":"no"})"_ba << u"error"_s << notKvmd;
        QTest::newRow("200 and a page") << true << 200 << "<html><body>Welcome</body></html>"_ba << u"error"_s
                                        << notKvmd;
        QTest::newRow("404 in kvmd's own shape")
            << true << 404 << refusal(404, u"NotFoundError"_s).body << u"error"_s << notKvmd;
        QTest::newRow("a gateway's 502")
            << true << 502 << "<html><body>502 Bad Gateway</body></html>"_ba << u"offline"_s
            << u"Only a gateway answers at this address, and it says that what is behind it "
               "does not answer just now. No password was sent."_s;
    }

    void overPlainHttpThePasswordGoesOnlyToWhatAnswersAsKvmd()
    {
        QFETCH(const bool, later);
        QFETCH(const int, status);
        QFETCH(const QByteArray, body);
        QFETCH(const QString, state);
        QFETCH(const QString, said);
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.connectWithinMs = 4000; // (heard "just now" at the later sign-in)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        if (later) {
            QCOMPARE(lookedAt(device).state, u"online"_s);
            kvm.passes.clear(); // (its pass refused from here on: signed in for again)
        }
        const int signIns = kvm.signIns;
        kvm.instead.insert("/api/auth/check"_ba,
                           Answered{status, body, body.startsWith('<') ? "text/html"_ba : "application/json"_ba});
        const core::Status seen = lookedAt(device);
        QCOMPARE(kvm.signIns, signIns);
        QCOMPARE(kvm.asked("/api/auth/login"_ba), signIns);
        QCOMPARE(seen.state, state);
        QCOMPARE(seen.errorMessage, said);
        // (Asked again at the next look, and nothing goes then either.)
        QCOMPARE(lookedAt(device).state, state);
        QCOMPARE(kvm.signIns, signIns);
        // What answers as kvmd again is signed in to.
        kvm.instead.remove("/api/auth/check"_ba);
        QTest::qWait(pace.longestHoldMs + 100);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, signIns + 1);
    }

    // Over plain HTTP the password goes on the very line the question asked first was answered on, as a controller's
    // root and password go (2-C2): where what answered closes that line, it goes nowhere, and that is said.
    //   PASS: on its line, or not at all.  FAIL (0.3.0's candidate): on a line made for it, on which nobody was asked.
    void overPlainHttpThePasswordGoesOnlyOnTheLineItsQuestionWasAnsweredOn_data()
    {
        QTest::addColumn<bool>("kept");
        QTest::newRow("its line kept") << true;
        QTest::newRow("its line closed, saying so") << false;
    }

    void overPlainHttpThePasswordGoesOnlyOnTheLineItsQuestionWasAnsweredOn()
    {
        QFETCH(const bool, kept);
        MadeUpKvm kvm;
        kvm.keepsItsChecksLine = kept;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const auto who = answerTo<KvmdDevice::Identity>([&](auto done) { device.identify(std::move(done)); });
        const QList<Asked>& asked = kvm.stand->asked;
        QVERIFY(!asked.isEmpty());
        QCOMPARE(asked.at(0).path, "/api/auth/check"_ba);
        if (kept) {
            QVERIFY2(who.ok(), who.ok() ? "" : who.error().message.c_str());
            QVERIFY(asked.size() >= 2);
            QCOMPARE(asked.at(1).path, "/api/auth/login"_ba);
            QCOMPARE(asked.at(1).line, asked.at(0).line);
            return;
        }
        QVERIFY(!who.ok());
        QCOMPARE(who.error().code, std::string("no_sign_in"));
        QVERIFY2(QString::fromStdString(who.error().message).contains(u"closes the connection after every answer"_s),
                 who.error().message.c_str());
        QCOMPARE(kvm.signIns, 0);
        QCOMPARE(kvm.asked("/api/auth/login"_ba), 0);
    }

    void aKvmThatRefusesTheSessionItGaveIsNotHammered()
    {
        MadeUpKvm kvm;
        kvm.instead.insert("/api/streamer"_ba, refusal(401, u"UnauthorizedError"_s));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorMessage, u"Device keeps rejecting the session"_s);
        // Signed in, refused, signed in once more, refused: and that is all.
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.asked("/api/streamer"), 2);
    }

    void howAKvmIsIsRead()
    {
        MadeUpKvm kvm;
        kvm.width = 2560;
        kvm.height = 1440;
        kvm.atx = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"online"_s);
        QVERIFY(status.errorCode.isEmpty());
        QCOMPARE(status.signal, std::optional<bool>(true));
        QCOMPARE(status.width, 2560);
        QCOMPARE(status.height, 1440);
        QCOMPARE(status.keyboard, std::optional<bool>(true));
        QVERIFY(status.powerIsKnown);
        QCOMPARE(status.power, std::optional<bool>(true));
        QCOMPARE(status.temperature, std::optional<double>(42.5));
        QCOMPARE(status.model, u"RM10"_s);
        QCOMPARE(status.version, u"V0.98.3 release7"_s);
        QVERIFY(status.ports.isEmpty());
        QVERIFY(status.lastSeenSecondsAgo.has_value());
        QVERIFY(*status.lastSeenSecondsAgo <= 5);
        QVERIFY(!device.isStale());
        QTRY_VERIFY(device.isStale());

        kvm.signal = false;
        QCOMPARE(lookedAt(device).state, u"no_signal"_s);
    }

    void whatAKvmIsAndThatItHasOneComputerIsAskedRarely()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        for (int look = 0; look < 4; ++look) {
            QCOMPARE(lookedAt(device).model, u"RM10"_s);
        }
        QCOMPARE(kvm.asked("/api/streamer"), 4);
        QCOMPARE(kvm.asked("/api/hid"), 4);
        QCOMPARE(kvm.asked("/api/upgrade/version"), 1);
        QCOMPARE(kvm.asked("/api/switch"), 1);
    }

    void aGlinetKvmThatSaysForAMomentThatItHasNoneOfItsRoutesIsOneStill()
    {
        // The program behind that route starts anew, say: 404 at the first look of it, or another answer that is not
        // what it is. Its kvmd says a platform and a version of its own at every look, as any does. Taken for a stock
        // one, it was a PiKVM for ten minutes, told of a PiKVM's holes and to update as one.
        const auto clockMs = std::make_shared<qint64>(1'000);
        KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        const auto routesAsked = [](const MadeUpKvm& kvm) { return kvm.asked("/api/upgrade/version"); };
        const auto isTheComet = [](const core::Status& status) {
            return status.state == u"online"_s && status.model == u"RM10"_s && status.version == u"V0.98.3 release7"_s;
        };
        for (const Answered& amiss : {Answered{404, R"({"ok": false})"_ba}, Answered{200, "[1, 2]"_ba}}) {
            MadeUpKvm kvm;
            KvmdDevice device(kvm.where(), u"secret"_s, pace);
            QVERIFY(isTheComet(lookedAt(device)));
            QCOMPARE(routesAsked(kvm), 1);
            // What it is, is asked every ten minutes; and after one minute where the answer did not say it.
            kvm.instead.insert("/api/upgrade/version"_ba, amiss);
            *clockMs += 600'001;
            QVERIFY(isTheComet(lookedAt(device)));
            QCOMPARE(routesAsked(kvm), 2);
            *clockMs += 59'999;
            QVERIFY(isTheComet(lookedAt(device)));
            QCOMPARE(routesAsked(kvm), 2);
            *clockMs += 2;
            QVERIFY(isTheComet(lookedAt(device)));
            QCOMPARE(routesAsked(kvm), 3);
            // It says it again: asked every ten minutes from then on, and the three minutes count anew.
            kvm.instead.clear();
            *clockMs += 60'001;
            QVERIFY(isTheComet(lookedAt(device)));
            QCOMPARE(routesAsked(kvm), 4);
            *clockMs += 599'999;
            QVERIFY(isTheComet(lookedAt(device)));
            QCOMPARE(routesAsked(kvm), 4);
            kvm.instead.insert("/api/upgrade/version"_ba, amiss);
            *clockMs += 2;
            QVERIFY(isTheComet(lookedAt(device)));
            QCOMPARE(routesAsked(kvm), 5);
        }
        // An error of the moment is no answer: the same, asked again within the minute.
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(isTheComet(lookedAt(device)));
        kvm.instead.insert("/api/upgrade/version"_ba, Answered{500, "oops"_ba});
        *clockMs += 600'001;
        QVERIFY(isTheComet(lookedAt(device)));
        QCOMPARE(routesAsked(kvm), 2);
        *clockMs += 60'001;
        QVERIFY(isTheComet(lookedAt(device)));
        QVERIFY(routesAsked(kvm) >= 3);
    }

    void aStockKvmInAGlinetKvmsPlaceIsTakenForOneInTheEnd()
    {
        const auto clockMs = std::make_shared<qint64>(1'000);
        KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).model, u"RM10"_s);
        kvm.glinet = false;
        *clockMs += 600'001;
        QCOMPARE(lookedAt(device).model, u"RM10"_s);
        // Three minutes from the first time it said so.
        for (int minute = 1; minute < 3; ++minute) {
            *clockMs += 60'001;
            QCOMPARE(lookedAt(device).model, u"RM10"_s);
        }
        *clockMs += 60'001;
        const core::Status status = lookedAt(device);
        QCOMPARE(status.model, u"v4plus"_s);
        QCOMPARE(status.version, u"kvmd 4.108"_s);
        // And one that says what it is itself is asked again in ten minutes.
        const int asked = kvm.asked("/api/upgrade/version");
        *clockMs += 599'999;
        QCOMPARE(lookedAt(device).model, u"v4plus"_s);
        QCOMPARE(kvm.asked("/api/upgrade/version"), asked);
    }

    // A stock kvmd (a PiKVM) has no such thing as the one maker's version: what it is it says in what every look reads
    // anyway, at each of them, and nothing more is asked for it. Without that, its card said nothing of its version,
    // and nothing was told of a hole in it.
    void whatAStockKvmdIsItSaysInWhatEveryLookReads()
    {
        MadeUpKvm kvm;
        kvm.glinet = false;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        for (int look = 0; look < 3; ++look) {
            const core::Status status = lookedAt(device);
            QCOMPARE(status.model, u"v4plus"_s);
            QCOMPARE(status.version, u"kvmd 4.108"_s);
            QCOMPARE(status.temperature, std::optional<double>(42.5));
        }
        QCOMPARE(kvm.asked("/api/upgrade/version"), 1);
        QCOMPARE(kvm.asked("/api/info"), 3);
        // Where it does not say it, nothing is known of it, and the KVM is there all the same.
        kvm.instead.insert("/api/info"_ba, Answered{500, "oops"_ba});
        QCOMPARE(lookedAt(device).version, QString());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        // And one whose answer to what it is does not come just now, or says neither, is no stock one for that.
        for (const Answered& neither : {Answered{500, "oops"_ba}, Answered{200, "[1, 2]"_ba}}) {
            MadeUpKvm other;
            other.instead.insert("/api/upgrade/version"_ba, neither);
            KvmdDevice comet(other.where(), u"secret"_s, quick());
            for (int look = 0; look < 2; ++look) {
                const core::Status status = lookedAt(comet);
                QCOMPARE(status.state, u"online"_s);
                QCOMPARE(status.version, QString());
            }
        }
    }

    void aDetailThatDoesNotComeIsNotKnownAndTheKvmIsStillThere()
    {
        MadeUpKvm kvm;
        kvm.instead.insert("/api/hid"_ba, Answered{500, "oops"_ba});
        kvm.instead.insert("/api/atx"_ba, good({{u"enabled"_s, u"perhaps"_s}}));
        // (One of them breaks off, and after the others have come: nothing that answers after it
        // makes up for it.)
        Answered broken = good({{u"health"_s, QJsonObject{}}});
        broken.shortBy = 50;
        broken.afterMs = 300;
        kvm.instead.insert("/api/info"_ba, broken);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"online"_s);
        QVERIFY(!status.keyboard.has_value());
        QVERIFY(!status.powerIsKnown);
        QVERIFY(!status.temperature.has_value());
        // And a picture of it is to be had: it does not count as away for that.
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s);
    }

    void aKvmThatHangsUpOnItsSignInIsLeftAloneForAWhile_data()
    {
        QTest::addColumn<bool>("unreported");
        QTest::newRow("normal notification") << false;
        QTest::newRow("missing notification") << true;
    }

    void aKvmThatHangsUpOnItsSignInIsLeftAloneForAWhile()
    {
        QFETCH(bool, unreported);
        MadeUpKvm kvm;
        Answered gone;
        gone.hangUp = true;
        kvm.instead.insert("/api/auth/login"_ba, gone);
        KvmdDevice::Pace pace = patient();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.signInRetryMs = 3000; // held well past the pause it is looked at in, on a slow machine too
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        UnreportedSend missing;
        if (unreported) {
            QCoreApplication::instance()->installEventFilter(&missing);
        }
        const core::Status status = lookedAt(device);
        QCoreApplication::instance()->removeEventFilter(&missing);
        if (unreported) {
            qInfo() << "Request-sent observations suppressed:" << missing.forgotten;
        }
        QVERIFY(kvm.asked("/api/auth/login") > 0);
        // It is there (it answers what anybody may ask), and does not sign this program in.
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"no_sign_in"_s);
        QCOMPARE(status.errorMessage,
                 u"The device does not sign qKVM in (The device closed the connection). It is asked again shortly."_s);
        QCOMPARE(kvm.asked("/api/auth/check"), 2); // (asked first, before the sign-in; then whether it is there)
        const qsizetype asked = kvm.stand->asked.size();
        // A card is told at once what is known, and the KVM is not asked meanwhile. (By this thread's turns: a PC that
        // stood still for holdMs is no driver that waited.)
        core::testing::TurnsOfThisThread watch;
        QCOMPARE(pictureOf(device).error().code, std::string("no_sign_in"));
        QCOMPARE(lookedAt(device).state, u"error"_s);
        QVERIFY(watch.ms() < pace.holdMs);
        QCOMPARE(kvm.stand->asked.size(), asked);
        // The sign-in went out and was answered by nothing: the password is not sent again at every look
        // (SignInPacing), and what stands is said meanwhile.
        QTest::qWait(pace.holdMs + 100);
        QCOMPARE(lookedAt(device).errorCode, u"no_sign_in"_s);
        QCOMPARE(kvm.stand->asked.size(), asked);
        QTest::qWait(pace.signInRetryMs - pace.holdMs);
        kvm.instead.clear();
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s);
    }

    void nobodyAtTheAddressIsUnreachable()
    {
        const core::testing::NobodyThere nobody;
        KvmdDevice::Where where;
        where.address = QUrl(nobody.address());
        KvmdDevice device(where, u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"offline"_s);
        QCOMPARE(status.errorCode, u"unreachable"_s);
        QCOMPARE(status.errorMessage, u"Device is unreachable"_s);
        const auto refused = doneBy(device, core::Action::plain(u"atx_power"_s));
        QCOMPARE(refused.error().code, std::string("unreachable"));
        // Nothing went out: that is a refusal, and not "it may have been done".
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
    }

    void aKvmThatLetsNobodyInInTimeIsUnreachable()
    {
        // Something that takes the line and never speaks, where a KVM would agree on how to speak.
        QTcpServer silent;
        QVERIFY(silent.listen(QHostAddress::LocalHost, 0));
        KvmdDevice::Where where;
        where.address = QUrl(u"https://127.0.0.1:%1"_s.arg(silent.serverPort()));
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 500;
        KvmdDevice device(where, u"secret"_s, pace);
        QElapsedTimer watch;
        watch.start();
        const core::Status status = lookedAt(device);
        QCOMPARE(status.errorCode, u"unreachable"_s);
        QVERIFY(watch.elapsed() < pace.connectWithinMs + pace.quietMs);
    }

    void aPictureComesWithWhetherTheComputerSendsOne()
    {
        MadeUpKvm kvm;
        kvm.picture = jpeg(480, 270, 3000);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        // Nothing is known of the KVM yet: the picture waits a moment for the first look.
        auto picture = pictureOf(device, 400);
        QVERIFY2(picture.ok(), picture.ok() ? "" : picture.error().message.c_str());
        QCOMPARE(picture.value().picture, kvm.picture);
        QVERIFY(picture.value().signal);
        // Asked small, as the card is, and never without kvmd's own picture in place of none.
        QCOMPARE(kvm.pictureAsks.size(), 1);
        QCOMPARE(kvm.pictureAsks.constLast().queryItemValue(u"allow_offline"_s), u"1"_s);
        QCOMPARE(kvm.pictureAsks.constLast().queryItemValue(u"preview"_s), u"1"_s);
        QCOMPARE(kvm.pictureAsks.constLast().queryItemValue(u"preview_max_width"_s), u"480"_s);

        kvm.signal = false;
        QTest::qWait(250);
        picture = pictureOf(device, 400);
        QVERIFY2(picture.ok(), picture.ok() ? "" : picture.error().message.c_str());
        QVERIFY(!picture.value().signal);
        QCOMPARE(kvm.pictureAsks.size(), 2);
    }

    void whatAPictureSaysStandsInWhereTheStateSaysNothing()
    {
        // One maker's KVM says nothing of its video while that rests ("streamer": null): the
        // first look finds no size, and whether the computer sends a picture is not known. A
        // picture that comes says so, and as captured it says its size: taken from it there and
        // then, and not left for the next look to find.
        MadeUpKvm kvm;
        kvm.restsUntilWatched = true;
        kvm.saysNothingOfAVideoThatRests = true;
        kvm.width = 1280;
        kvm.height = 720;
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 60'000; // (it stays awake, and what a picture said stays what is known)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"online"_s);
        QVERIFY(!status.signal.has_value());
        QCOMPARE(status.width, 0);
        QCOMPARE(status.height, 0);
        QCOMPARE(kvm.asked("/api/streamer"), 1);
        const FirstPicture first = firstPictureOf(device);
        QCOMPARE(first.said().error().code, std::string("no_stream"));
        QVERIFY2(!first.saidButNone, "It said the video is being woken, and began no line for it.");
        // (Asked again where the line's first try was not let in, until the line is the driver's own: made_up_kvm.h's
        // theDriversOwnLine. Nothing asked meanwhile: what a picture says is what this case reads after it.)
        const Waited woken = theDriversOwnLine(
            kvm.stand->live, [&device] { return device.isKeptAwake(); }, aPictureOf(device), pace.connectWithinMs);
        QVERIFY2(woken, qPrintable(woken.why()));
        QTest::qWait(pace.holdMs / 2 + 50);
        const QSignalSpy changed(&device, &KvmdDevice::statusChanged);

        // A card's small picture is one the KVM made anew, at another size than the computer
        // sends: it says whether the computer sends one, and nothing of how large that is.
        kvm.picture = jpeg(480, 270);
        QCOMPARE(cameTo(pictureOf(device, 400)), u"ok"_s);
        QCOMPARE(device.status().signal, std::optional<bool>(true));
        QCOMPARE(device.status().state, u"online"_s);
        QCOMPARE(device.status().width, 0);
        QCOMPARE(changed.count(), 1);
        // The picture as captured says its size too.
        kvm.picture = jpeg(1280, 720);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QCOMPARE(device.status().width, 1280);
        QCOMPARE(device.status().height, 720);
        QCOMPARE(changed.count(), 2);
        // The same once more says nothing new; and a small one after it takes the size back from nobody.
        QTest::qWait(250);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        kvm.picture = jpeg(480, 270);
        QCOMPARE(cameTo(pictureOf(device, 400)), u"ok"_s);
        QCOMPARE(device.status().width, 1280);
        QCOMPARE(changed.count(), 2);
        // (All of that without another look.)
        QCOMPARE(kvm.asked("/api/streamer"), 1);

        // A picture the KVM sends in the place of one (the computer sends none) says that, and
        // its size is not the computer's.
        kvm.signal = false;
        kvm.picture = jpeg(640, 480);
        QTest::qWait(250);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QCOMPARE(device.status().signal, std::optional<bool>(false));
        QCOMPARE(device.status().state, u"no_signal"_s);
        QCOMPARE(device.status().width, 1280);
        QCOMPARE(changed.count(), 3);
        kvm.signal = true;

        // Never the other way round: where the KVM's state says something, that is how it is.
        // Its video is awake by now, and the state says so; a picture of another size changes
        // nothing of it.
        kvm.width = 1920;
        kvm.height = 1080;
        status = lookedAt(device);
        QCOMPARE(status.signal, std::optional<bool>(true));
        QCOMPARE(status.state, u"online"_s);
        QCOMPARE(status.width, 1920);
        QCOMPARE(status.height, 1080);
        const qsizetype said = changed.count();
        kvm.picture = jpeg(1280, 720);
        kvm.signal = false;
        QTest::qWait(250);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QCOMPARE(device.status().width, 1920);
        QCOMPARE(device.status().signal, std::optional<bool>(true));
        QCOMPARE(changed.count(), said);
    }

    void whatAPictureSaidStandsInOnlyWhileThePictureIsNew()
    {
        // A KVM whose state never says anything of its video: what its last picture said goes on
        // standing in at every look, for as long as pictures are asked for. Once nobody has asked
        // for one for as long as a KVM is kept awake, nothing is known of its video again: the
        // computer may have been switched off since.
        MadeUpKvm kvm;
        kvm.instead.insert("/api/streamer"_ba, good({{u"streamer"_s, QJsonValue::Null}}));
        kvm.picture = jpeg(1280, 720);
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 700;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(!lookedAt(device).signal.has_value());
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QCOMPARE(device.status().width, 1280);
        core::Status status = lookedAt(device);
        QCOMPARE(status.signal, std::optional<bool>(true));
        QCOMPARE(status.width, 1280);
        QCOMPARE(status.height, 720);
        QTest::qWait(pace.restAfterMs + 100);
        status = lookedAt(device);
        QVERIFY(!status.signal.has_value());
        QCOMPARE(status.width, 0);
        QCOMPARE(status.height, 0);

        // A picture that comes without kvmd's word on whether the computer sends one says
        // nothing of that: it is not taken for "it does".
        kvm.instead.insert("/api/streamer/snapshot"_ba, Answered(200, jpeg(1024, 768), "image/jpeg"_ba));
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QVERIFY(!device.status().signal.has_value());
        QCOMPARE(device.status().width, 1024);
        kvm.instead.remove("/api/streamer/snapshot"_ba);

        // Nor does what a picture said of one computer stand in for the next one on its screen.
        kvm.ports = {true, true};
        KvmdDevice::Pace patientPace = quick();
        patientPace.restAfterMs = 60'000;
        KvmdDevice withSeveral(kvm.where(), u"secret"_s, patientPace);
        QCOMPARE(lookedAt(withSeveral).ports.size(), 2);
        QCOMPARE(cameTo(pictureOf(withSeveral, 1600)), u"ok"_s);
        QCOMPARE(lookedAt(withSeveral).width, 1280);
        QCOMPARE(cameTo(doneBy(withSeveral, core::Action::show(1))), u"ok"_s);
        status = lookedAt(withSeveral);
        QCOMPARE(status.shownPort, 1);
        QCOMPARE(status.width, 0);
        QVERIFY(!status.signal.has_value());
    }

    void theSizeAPictureSaidStandsInOnlyWhileAPictureAsCapturedIsNew()
    {
        // A KVM whose state never says anything of its video. One picture as it captured it said
        // how large the computer's picture is; after that only a card's small pictures come,
        // which say whether the computer sends one and nothing of its size. They do not keep
        // that size new: the computer may send another by now.
        MadeUpKvm kvm;
        kvm.instead.insert("/api/streamer"_ba, good({{u"streamer"_s, QJsonValue::Null}}));
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 900;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(!lookedAt(device).signal.has_value());
        kvm.picture = jpeg(1280, 720);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QElapsedTimer sinceCaptured;
        sinceCaptured.start();
        QCOMPARE(device.status().width, 1280);
        QCOMPARE(device.status().signal, std::optional<bool>(true));
        // Small pictures, one every quarter of a second, for longer than a picture's word counts.
        kvm.picture = jpeg(480, 270);
        qsizetype small = 0;
        while (sinceCaptured.elapsed() < pace.restAfterMs + 300) {
            QTest::qWait(250);
            QCOMPARE(cameTo(pictureOf(device, 400)), u"ok"_s);
            ++small;
        }
        QCOMPARE(kvm.pictureAsks.size(), 1 + small);
        QVERIFY(kvm.pictureAsks.constLast().hasQueryItem(u"preview"_s));
        // Whether the computer sends a picture is as new as the last of them. How large that is,
        // nothing has said for too long.
        const core::Status status = lookedAt(device);
        QCOMPARE(status.signal, std::optional<bool>(true));
        QCOMPARE(status.state, u"online"_s);
        QCOMPARE(status.width, 0);
        QCOMPARE(status.height, 0);
        // A picture as captured says it anew.
        kvm.picture = jpeg(1024, 768);
        QTest::qWait(250);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QCOMPARE(device.status().width, 1024);
        QCOMPARE(device.status().height, 768);
    }

    void whatWasSeenIsDroppedWhenTheKvmPutsAnotherComputerOnItsScreenByItself()
    {
        // Somebody presses the button on the KVM: this driver did not switch it, and notices at
        // its next look. What the last picture said, and the picture itself, were the other
        // computer's.
        MadeUpKvm kvm;
        kvm.instead.insert("/api/streamer"_ba, good({{u"streamer"_s, QJsonValue::Null}}));
        kvm.ports = {true, true};
        kvm.picture = jpeg(1280, 720);
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 60'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        core::Status status = lookedAt(device);
        QCOMPARE(status.width, 1280);
        QCOMPARE(status.signal, std::optional<bool>(true));
        const qsizetype pictures = kvm.pictureAsks.size();

        kvm.shown = 1;
        status = lookedAt(device);
        QCOMPARE(status.shownPort, 1);
        QCOMPARE(status.width, 0);
        QCOMPARE(status.height, 0);
        QVERIFY(!status.signal.has_value());
        QCOMPARE(kvm.asked("/api/switch/set_active"), 0);
        // Nor is the picture of before handed out, however soon after it one is asked for.
        kvm.picture = jpeg(1024, 768);
        const auto picture = pictureOf(device, 1600);
        QCOMPARE(cameTo(picture), u"ok"_s);
        QCOMPARE(picture.value().picture, kvm.picture);
        QCOMPARE(kvm.pictureAsks.size(), pictures + 1);
        QCOMPARE(device.status().width, 1024);

        // A switch this driver makes itself drops what was seen there and then, and the look
        // that follows finds the computer it knows of: what a picture has said of that one
        // meanwhile stays.
        QCOMPARE(cameTo(doneBy(device, core::Action::show(0))), u"ok"_s);
        kvm.picture = jpeg(800, 600);
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QCOMPARE(device.status().width, 800);
        status = lookedAt(device);
        QCOMPARE(status.shownPort, 0);
        QCOMPARE(status.width, 800);
        QCOMPARE(status.signal, std::optional<bool>(true));
    }

    // D5 (the web's _signal_said, 0.4.0): stock kvmd says nothing of the signal while its streamer rests (nobody
    // watches). What it said last, in its state or with a picture of the screen, stands then, however long ago: a
    // computer without a signal was said to have a picture each time nobody watched and to have none each time
    // somebody did, an alert and its end in pairs. Of another computer put on its screen nothing said before stands.
    void aSignalTheKvmDoesNotSayKeepsItsLastWord()
    {
        MadeUpKvm kvm;
        kvm.signal = false;
        kvm.picture = jpeg(640, 480);
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 300; // (what a picture said stands in no longer than this)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"no_signal"_s);
        QCOMPARE(status.signal, std::optional<bool>(false));
        // Its streamer rests, and says nothing, look after look.
        const QJsonObject rests{{u"streamer"_s, QJsonValue::Null}};
        kvm.instead.insert("/api/streamer"_ba, good(rests));
        for (int look = 0; look < 3; ++look) {
            QTest::qWait(pace.restAfterMs + 100);
            status = lookedAt(device);
            QCOMPARE(status.state, u"no_signal"_s);
            QVERIFY(!status.signal.has_value());
        }
        // It says a signal: that is the word that stands from then on.
        kvm.instead.remove("/api/streamer"_ba);
        kvm.signal = true;
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.instead.insert("/api/streamer"_ba, good(rests));
        QTest::qWait(pace.restAfterMs + 100);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        // A picture's word of the screen as it is, as a look's.
        kvm.signal = false;
        QCOMPARE(cameTo(pictureOf(device, 1600)), u"ok"_s);
        QCOMPARE(device.status().state, u"no_signal"_s);
        QTest::qWait(pace.restAfterMs + 100);
        QCOMPARE(lookedAt(device).state, u"no_signal"_s);

        // Another computer on its screen, put there at the KVM itself or by this driver: what was said of the one
        // before does not stand for it.
        MadeUpKvm several;
        several.signal = false;
        several.ports = {true, true};
        KvmdDevice withSeveral(several.where(), u"secret"_s, pace);
        // (Its video is known from the look after the one that first saw the input on screen.)
        status = lookedAt(withSeveral);
        status = lookedAt(withSeveral);
        QCOMPARE(status.shownPort, 0);
        QCOMPARE(status.state, u"no_signal"_s);
        several.instead.insert("/api/streamer"_ba, good(rests));
        several.shown = 1;
        status = lookedAt(withSeveral);
        QCOMPARE(status.shownPort, 1);
        QCOMPARE(status.state, u"online"_s);
        several.instead.remove("/api/streamer"_ba);
        QCOMPARE(lookedAt(withSeveral).state, u"no_signal"_s);
        several.instead.insert("/api/streamer"_ba, good(rests));
        QCOMPARE(cameTo(doneBy(withSeveral, core::Action::show(0))), u"ok"_s);
        status = lookedAt(withSeveral);
        QCOMPARE(status.shownPort, 0);
        QCOMPARE(status.state, u"online"_s);
    }

    void aWidePictureIsAskedAsCaptured()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(cameTo(pictureOf(device, 1200)), u"ok"_s);
        QVERIFY(!kvm.pictureAsks.constLast().hasQueryItem(u"preview"_s));
        // And where the computer's own picture is no wider than the small size would be.
        kvm.width = 640;
        kvm.height = 480;
        QCOMPARE(lookedAt(device).width, 640);
        QTest::qWait(250); // (so that it is asked anew, and not the picture of a moment ago)
        QCOMPARE(cameTo(pictureOf(device, 600)), u"ok"_s);
        QCOMPARE(kvm.pictureAsks.size(), 2);
        QVERIFY(!kvm.pictureAsks.constLast().hasQueryItem(u"preview"_s));
        QCOMPARE(cameTo(pictureOf(device, 300)), u"ok"_s);
        QCOMPARE(kvm.pictureAsks.size(), 3);
        QCOMPARE(kvm.pictureAsks.constLast().queryItemValue(u"preview_max_width"_s), u"480"_s);
    }

    void whatIsNoPictureIsNotHandedOn_data()
    {
        QTest::addColumn<QByteArray>("sent");
        QTest::addColumn<QByteArray>("kind");
        QTest::addColumn<QString>("sentence");
        const QString none = u"The device sent something that is not a picture"_s;
        QTest::newRow("a page called a picture") << "<html><body>sign in</body></html>"_ba << "image/jpeg"_ba << none;
        QTest::newRow("a picture called a page") << jpeg(640, 360) << "text/html"_ba << none;
        QTest::newRow("a picture called a drawing") << jpeg(640, 360) << "image/svg+xml"_ba << none;
        QTest::newRow("nothing") << QByteArray(" ") << "image/jpeg"_ba << none;
        QTest::newRow("a few bytes that say they are enormous")
            << jpeg(60000, 60000) << "image/jpeg"_ba
            << u"The device sent a picture of 60000 by 60000 pixels, which is not shown"_s;
    }
    void whatIsNoPictureIsNotHandedOn()
    {
        QFETCH(QByteArray, sent);
        QFETCH(QByteArray, kind);
        QFETCH(QString, sentence);
        MadeUpKvm kvm;
        kvm.picture = sent;
        kvm.pictureKind = kind;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const auto picture = pictureOf(device);
        QVERIFY(!picture.ok());
        QCOMPARE(picture.error().code, std::string("bad_response"));
        QCOMPARE(QString::fromStdString(picture.error().message), sentence);
        // The KVM is there all the same.
        QCOMPARE(device.status().state, u"online"_s);
    }

    void aPictureLargerThanIsTakenIsCutOff()
    {
        MadeUpKvm kvm;
        kvm.picture = jpeg(1920, 1080, core::kvmd::largestPictureBytes + 1000);
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        const auto picture = pictureOf(device);
        QVERIFY(!picture.ok());
        QCOMPARE(picture.error().code, std::string("dropped"));
        QCOMPARE(picture.error().message, std::string("The device sent far more data than this program accepts"));
    }

    void anAnswerLargerThanAKvmHasReasonToSendIsCutOff()
    {
        MadeUpKvm kvm;
        kvm.instead.insert("/api/streamer"_ba, good({{u"x"_s, QString(core::kvmd::largestReplyBytes + 1000, u'x')}}));
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"offline"_s);
        QCOMPARE(status.errorCode, u"dropped"_s);
    }

    void aKvmThatAnswersAByteAtATimeIsGivenUpOn()
    {
        // Something always comes, so nothing is ever quiet for too long: and still a KVM may not
        // keep a question open for as long as it likes.
        MadeUpKvm kvm;
        Answered dripping = good({{u"x"_s, QString(100'000, u'x')}});
        dripping.byteEveryMs = 100;
        kvm.instead.insert("/api/streamer"_ba, dripping);
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 500;
        pace.quietMs = 800;
        pace.transferMs = 800;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QElapsedTimer watch;
        watch.start();
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"offline"_s);
        QCOMPARE(status.errorCode, u"timeout"_s);
        QVERIFY(watch.elapsed() < 6000);
        // And the look after it is a look: nothing is left waiting for the one that was given up.
        kvm.instead.clear();
        QTest::qWait(pace.holdMs + 100);
        QCOMPARE(lookedAt(device).state, u"online"_s);
    }

    void anAnswerThatBreaksOffIsNoAnswer()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        // Half a picture is not handed on as a picture.
        Answered half(200, jpeg(1920, 1080, 20'000), "image/jpeg"_ba);
        half.shortBy = 5000;
        kvm.instead.insert("/api/streamer/snapshot"_ba, half);
        const auto picture = pictureOf(device);
        QVERIFY(!picture.ok());
        QCOMPARE(picture.error().code, std::string("dropped"));
        // And an answer to something done that breaks off says nothing of whether it was done.
        Answered cut = good();
        cut.shortBy = 50;
        kvm.instead.insert("/api/atx/click"_ba, cut);
        const auto unknown = doneBy(device, core::Action::plain(u"atx_power"_s));
        QVERIFY(!unknown.ok());
        QCOMPARE(unknown.error().code, std::string("dropped"));
        QVERIFY(KvmdDevice::mayHaveBeenDone(unknown.error()));
        QCOMPARE(kvm.asked("/api/atx/click"), 1);
    }

    void theLineThatKeepsItAwakeGoesOnlyToTheKvmItself()
    {
        // The pass goes out with the asking for that line. So the asking does not go out to
        // whatever shows another certificate than the KVM is known by, also where Windows
        // would trust that certificate.
        class Open : public KvmdDevice {
        public:
            using KvmdDevice::keepAwake;
            using KvmdDevice::KvmdDevice;
        };
        const VouchedFor vouched(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        auto kvm = std::make_unique<MadeUpKvm>(tls("first"));
        KvmdDevice::Where where = kvm->where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        Open device(where, u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s); // signed in: it has a pass, and somebody is looking
        // To the KVM itself the line is made (and made again where its first try was not let in: askedAgainUntil; what
        // the stand-in saw of the asking is the same on every try).
        const Waited woken = askedAgainUntil([&kvm] { return kvm->stand->live.isConnected(); },
                                             [&device] { return device.isKeptAwake(); },
                                             [&device](const std::function<void(Woke)>& answered) {
                                                 const bool kept = device.isKeptAwake();
                                                 device.keepAwake();
                                                 answered(kept ? Woke::nothing : Woke::maybe);
                                             });
        QVERIFY2(woken, qPrintable(woken.why()));
        QCOMPARE(kvm->stand->live.headers.value("cookie"), "auth_token=pass1"_ba);

        // Something else answers at its address, with a certificate that Windows trusts.
        const quint16 port = kvm->stand->serverPort();
        kvm.reset();
        StandIn other([](const Asked&) { return Answered{200, "{}"_ba}; }, tls("signed"), port);
        QVERIFY(other.isListening());
        Open again(where, u"secret"_s, quick());
        QCOMPARE(lookedAt(again).errorCode, u"cert_mismatch"_s);
        again.keepAwake(); // (it has no pass, and asks for nothing)
        QTest::qWait(500);
        QCOMPARE(other.live.lines, 0);
        // And the one that has a pass: its line had ended with the KVM, and is asked for anew.
        QTRY_VERIFY(!device.isKeptAwake());
        device.keepAwake();
        QTest::qWait(1000);
        QCOMPARE(other.live.lines, 0);
        QVERIFY(other.asked.isEmpty());
        QVERIFY(!device.isKeptAwake());
    }

    void aLineUnderWhichTheKvmRestsAllTheSameIsMadeAnew()
    {
        // The KVM lost its power, or a router forgot the line: nothing said so, the line looks
        // as it did, and the KVM that came back rests. The line is given up and asked for anew.
        MadeUpKvm kvm;
        kvm.restsUntilWatched = true;
        KvmdDevice::Pace pace = quick();
        // (The line counts as one that ended without a word once it was asked for longer ago than this: more than
        // its time to be let in and the moment after, which a line let in late on the loaded build box took up.)
        pace.quietMs = 3000;
        pace.restAfterMs = 20'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const FirstPicture first = firstPictureOf(device);
        QVERIFY(!first.said().ok());
        QVERIFY2(!first.saidButNone, "It said the video is being woken, and began no line for it.");
        // (Asked again where the first picture woke nothing, or the line's first try was not let in: askedAgainUntil.)
        const Waited woken = askedAgainUntil([&kvm] { return kvm.stand->live.isConnected(); },
                                             [&device] { return device.isKeptAwake(); }, aPictureOf(device));
        QVERIFY2(woken, qPrintable(woken.why()));
        kvm.restsThoughWatched = true;
        // Not at once: a KVM takes a moment to wake under a line that is new.
        QTest::qWait(pace.holdMs / 2 + 50);
        QCOMPARE(pictureOf(device).error().code, std::string("no_stream"));
        QTest::qWait(200); // (a second line would have arrived by now)
        // One line for the waking, and none for that picture, which found it resting under a line asked for within
        // quietMs (made_up_kvm.h's oneLineAWaking: one more for each asking again that may have begun one).
        const QString one = oneLineAWaking(kvm.stand->live.lines, woken.wakings);
        QVERIFY2(one.isEmpty(), qPrintable(one));
        const int before = kvm.stand->live.lines;
        QTest::qWait(pace.quietMs);
        QCOMPARE(pictureOf(device).error().code, std::string("no_stream"));
        QTRY_COMPARE(kvm.stand->live.lines, before + 1);
        kvm.restsThoughWatched = false;
        QTest::qWait(pace.holdMs / 2 + 50);
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s);
    }

    void aKvmThatAsksForAWindowsSignOnGetsNone()
    {
        // Asked to sign on in some ways, Qt would answer by itself with the account of whoever
        // is signed in to Windows, and send the question again, what it carries included.
        // (Its answers given time, as the tests of what is asked beside each other are: what is looked at here is
        // what is asked and what is said back, not how soon. On ARM64's debug build beside three other programs one of
        // these three askings, signing in anew between them, read "timeout" at quick()'s second and a half, 2026-12-17.
        // A question of Qt's own would still be counted below, and its sign-on header found, whatever the wait.)
        MadeUpKvm kvm;
        kvm.atx = true;
        KvmdDevice::Pace pace = patient();
        pace.quietMs = 8000;
        pace.transferMs = 8000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        for (const QByteArray& way : {"NTLM"_ba, "Negotiate"_ba, "Basic realm=kvm"_ba}) {
            Answered asks = refusal(401, u"UnauthorizedError"_s);
            asks.more = {"WWW-Authenticate: " + way};
            kvm.instead.insert("/api/atx/click"_ba, asks);
            const int before = kvm.asked("/api/atx/click");
            const auto refused = doneBy(device, core::Action::plain(u"atx_power"_s));
            QCOMPARE(refused.error().code, std::string("auth_failed"));
            QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
            // Asked and refused, signed in anew, asked once more and refused: the driver's own
            // two, and nothing of Qt's after them.
            QCOMPARE(kvm.asked("/api/atx/click"), before + 2);
            QTest::qWait(pace.signInRetryMs + 100);
        }
        // The sign-in itself answered so is a refused password, and is not answered either.
        kvm.instead.clear();
        Answered asks = refusal(401, u"UnauthorizedError"_s);
        asks.more = {"WWW-Authenticate: NTLM"_ba};
        kvm.instead.insert("/api/auth/login"_ba, asks);
        kvm.passes.clear();
        const int signInsAsked = kvm.asked("/api/auth/login");
        QCOMPARE(lookedAt(device).state, u"auth"_s);
        QCOMPARE(kvm.asked("/api/auth/login"), signInsAsked + 1);
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            QVERIFY(!one.headers.contains("authorization"));
        }
    }

    void theLineThatKeepsItAwakeSignsOnToNothingEither()
    {
        MadeUpKvm kvm;
        kvm.restsUntilWatched = true;
        kvm.stand->handsLinesOver = false; // the asking for the line is answered as a question
        kvm.stand->keepsLines = true;      // and the line is kept: a second asking would arrive
        Answered asks = refusal(401, u"UnauthorizedError"_s);
        asks.more = {"WWW-Authenticate: NTLM"_ba};
        kvm.instead.insert("/api/ws"_ba, asks);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const FirstPicture first = firstPictureOf(device);
        QVERIFY(!first.said().ok());
        QVERIFY2(!first.saidButNone, "It said the video is being woken, and began no line for it.");
        // (Asked again where the first picture woke nothing, and no more once the line was asked for: askedAgainUntil.)
        const Waited asked = askedAgainUntil([&kvm] { return kvm.asked("/api/ws") >= 1; },
                                             [&device] { return device.isKeptAwake(); }, aPictureOf(device));
        QVERIFY2(asked, qPrintable(asked.why()));
        QTest::qWait(700);
        // (Left to itself, Qt asks for the line again at once, with the beginning of a Windows
        // sign-on in it, which names this PC, and goes on asking for as long as it is answered so.)
        QCOMPARE(kvm.asked("/api/ws"), 1);
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            QVERIFY(!one.headers.contains("authorization"));
        }
        QTRY_VERIFY(!device.isKeptAwake());
    }

    void anAskingForTheLineThatIsNeverAnsweredIsGivenUp()
    {
        MadeUpKvm kvm;
        kvm.restsUntilWatched = true;
        kvm.stand->handsLinesOver = false;
        Answered silent;
        silent.never = true;
        kvm.instead.insert("/api/ws"_ba, silent);
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 500;
        pace.restAfterMs = 60'000; // (not let go of because nobody looks: given up because nobody answers)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const FirstPicture first = firstPictureOf(device);
        QVERIFY(!first.said().ok());
        QVERIFY2(!first.saidButNone, "It said the video is being woken, and began no line for it.");
        // (Asked again where the first picture woke nothing, and no more once the line was asked for: askedAgainUntil.)
        const Waited asked = askedAgainUntil([&kvm] { return kvm.asked("/api/ws") >= 1; },
                                             [&device] { return device.isKeptAwake(); }, aPictureOf(device));
        QVERIFY2(asked, qPrintable(asked.why()));
        QCOMPARE(kvm.asked("/api/ws"), 1);
        QVERIFY(device.isKeptAwake());
        QTRY_VERIFY_WITH_TIMEOUT(!device.isKeptAwake(), 3000);
    }

    void anErrorInTheMiddleOfItLeavesOpenWhetherItWasDone()
    {
        // An error of the KVM's own, or of what stands before it: a long text may be typed on
        // while the answer to it was given up. That is no "no", and nothing is sent again for it.
        MadeUpKvm kvm;
        kvm.atx = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        for (const int status : {500, 502, 504}) {
            kvm.instead.insert("/api/hid/print"_ba, Answered{status, "<html>gateway</html>"_ba, "text/html"_ba});
            const auto unknown = doneBy(device, core::Action::type(u"a long text"_s, false));
            QVERIFY(!unknown.ok());
            QCOMPARE(unknown.error().code, std::string("action_unknown"));
            QVERIFY(KvmdDevice::mayHaveBeenDone(unknown.error()));
        }
        QCOMPARE(kvm.asked("/api/hid/print"), 3);
        // What the KVM says no to is a no.
        kvm.instead.insert("/api/hid/print"_ba, refusal(409, u"IsBusyError"_s, u"Busy"_s));
        const auto refused = doneBy(device, core::Action::type(u"a long text"_s, false));
        QCOMPARE(refused.error().code, std::string("action_failed"));
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
    }

    void aTypingThatWaitsForASignInGoesNowhereOnceStopped_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QByteArray>("path");
        QTest::addColumn<bool>("afterARefusedSession");
        for (const bool again : {false, true}) {
            const char* const how = again ? ", signed in anew after its session was refused" : "";
            QTest::newRow(qPrintable(u"a text and its Enter"_s + QLatin1StringView(how)))
                << u"text"_s << "/api/hid/print"_ba << again;
            QTest::newRow(qPrintable(u"keys pressed together"_s + QLatin1StringView(how)))
                << u"keys"_s << "/api/hid/events/send_shortcut"_ba << again;
            QTest::newRow(qPrintable(u"Ctrl+Alt+Del"_s + QLatin1StringView(how)))
                << u"ctrl_alt_del"_s << "/api/hid/events/send_shortcut"_ba << again;
        }
    }
    void aTypingThatWaitsForASignInGoesNowhereOnceStopped()
    {
        // Review cx6-2, L3 (6.18 of the outside review of the wave 2 desktop, for a kvmd): a driver with no session
        // when a text is asked for waits for a sign-in, which may take seconds (the first action after a start, or a
        // session the KVM refused, as after its restart). The program is locked, or made a wall screen, meanwhile
        // (stopTyping): whoever asked is told "stopped" there and then, and once the sign-in is let in nothing of
        // what waited goes, nor its Enter, then or later. What is asked after the stop goes, as ever.
        QFETCH(QString, kind);
        QFETCH(QByteArray, path);
        QFETCH(bool, afterARefusedSession);
        const auto typed = [&kind](const QString& text) {
            if (kind == "text"_L1) {
                return core::Action::type(text, true);
            }
            return kind == "keys"_L1 ? core::Action::press(u"ControlLeft,KeyC"_s) : core::Action::plain(kind);
        };
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        if (afterARefusedSession) {
            // Signed in, then the KVM forgets every session it gave: the next question is refused, and signed in anew.
            QCOMPARE(cameTo(doneBy(device, typed(u"before the lock"_s))), u"ok"_s);
            kvm.passes.clear();
        }
        const int before = kvm.asked(path);
        kvm.signInAfterMs = 1500;
        bool signingIn = false;
        kvm.whenSignedInTo = [&signingIn] { signingIn = true; };
        const QSignalSpy given(&device, &KvmdDevice::passGiven);
        std::optional<base::Result<core::Done>> said;
        device.act(typed(u"never after the lock"_s), [&said](base::Result<core::Done> how) { said = std::move(how); });
        QTRY_VERIFY_WITH_TIMEOUT(signingIn, 10000);
        kvm.whenSignedInTo = {};
        QVERIFY(!said.has_value());
        device.stopTyping();
        QTRY_VERIFY_WITH_TIMEOUT(said.has_value(), 500);
        const base::Result<core::Done> answer = said.value_or(base::Error{"never", "It was never answered."});
        QVERIFY(!answer.ok());
        QCOMPARE(answer.error().code, std::string("stopped"));
        QVERIFY(!KvmdDevice::mayHaveBeenDone(answer.error()));
        // The sign-in is let in all the same (whoever waited for it has been handed the pass by then): what waited
        // for it does not go then, nor a while after. (A session refused is met at the read of its switch, which goes
        // right before them, and never at them: KvmdDevice::keysFor.)
        QTRY_COMPARE_WITH_TIMEOUT(given.count(), 1, 10000);
        QTest::qWait(1000);
        QCOMPARE(kvm.asked(path), before);
        QVERIFY(std::ranges::none_of(kvm.did, [](const QByteArray& one) { return one.contains("never after"); }));
        // Nothing of the driver is stopped for good: what is asked after the stop goes.
        kvm.signInAfterMs = 0;
        QCOMPARE(cameTo(doneBy(device, typed(u"after the lock"_s))), u"ok"_s);
        QCOMPARE(kvm.asked(path), before + 1);
        if (kind == "text"_L1) {
            QCOMPARE(kvm.did.constLast(), "type after the lock\n"_ba);
        }
    }

    void aButtonIsNotPressedTwiceOnAKeptLineEither()
    {
        // Over TLS and on a line that was there already, which is how most questions go.
        MadeUpKvm kvm(tls("first"));
        kvm.stand->keepsLines = true;
        kvm.atx = true;
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice device(where, u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"atx_power"_s))), u"ok"_s);
        const int lines = kvm.stand->lines;
        Answered gone;
        gone.hangUp = true;
        kvm.instead.insert("/api/atx/click"_ba, gone);
        kvm.instead.insert("/api/hid/print"_ba, gone);
        auto unknown = doneBy(device, core::Action::plain(u"atx_reset"_s));
        QCOMPARE(unknown.error().code, std::string("dropped"));
        QVERIFY(KvmdDevice::mayHaveBeenDone(unknown.error()));
        QCOMPARE(kvm.asked("/api/atx/click"), 2);
        unknown = doneBy(device, core::Action::type(u"text"_s, true));
        QCOMPARE(unknown.error().code, std::string("dropped"));
        QVERIFY(KvmdDevice::mayHaveBeenDone(unknown.error()));
        QCOMPARE(kvm.asked("/api/hid/print"), 1);
        // (Neither went again on a line of its own. The text's switch is read on a line of its own right before it
        // (KvmdDevice::keysFor): one line more than before 0.2.1, which left room for two; more than two came once, in
        // a whole run on the build box, never in eight runs of this case alone.)
        QStringList since;
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            if (one.line > lines) {
                since.append(u"%1 on %2"_s.arg(QString::fromLatin1(one.path.split('?').value(0))).arg(one.line));
            }
        }
        QVERIFY2(kvm.stand->lines <= lines + 3,
                 qPrintable(u"%1 lines, %2 before: %3"_s.arg(kvm.stand->lines).arg(lines).arg(since.join(u", "_s))));
    }

    void aRestingKvmIsWokenAndLetRestAgain()
    {
        MadeUpKvm kvm;
        kvm.restsUntilWatched = true;
        // (Let rest 3000 ms after the last picture asked, not quick()'s 900. Counted from the first picture, asked
        // before the first look and before the line that wakes it was made, 900 left about 650 ms for those and the
        // wait below: less than a loaded PC took under the sanitizer once, K4.)
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 3000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QElapsedTimer sinceAsked;
        sinceAsked.start();
        const FirstPicture resting = firstPictureOf(device);
        QVERIFY(!resting.said().ok());
        QCOMPARE(resting.said().error().code, std::string("no_stream"));
        QCOMPARE(resting.said().error().message, std::string("Video stream is idle - waking it up"));
        // ...and as it says so, it keeps the line that wakes it.
        QVERIFY2(!resting.saidButNone, "It said the video is being woken, and began no line for it.");
        // It is watched as a browser would watch it, with the pass handed over both ways: it is GL.iNet's (its
        // answer to /api/upgrade/version, at the first look, said so), whose own page does so. (Asked again where the
        // line's first try was not let in, until the line is the driver's own, as a card asks: made_up_kvm.h's
        // theDriversOwnLine. One line for the waking: oneLineAWaking.)
        const Waited woken = theDriversOwnLine(
            kvm.stand->live, [&device] { return device.isKeptAwake(); }, aPictureOf(device), pace.connectWithinMs,
            true);
        QVERIFY2(woken, qPrintable(woken.why()));
        const qint64 inAfterMs = sinceAsked.elapsed();
        const auto saidOf = [&sinceAsked, inAfterMs](const base::Result<core::Snapshot>& picture) {
            return u"%1 (the line in at %2 ms after the first picture was asked, this answered at %3 ms)"_s
                .arg(QString::fromStdString(picture.ok() ? std::string() : picture.error().message))
                .arg(inAfterMs)
                .arg(sinceAsked.elapsed());
        };
        const int first = kvm.stand->live.lines;
        const QString one = oneLineAWaking(first, woken.wakings);
        QVERIFY2(one.isEmpty(), qPrintable(one));
        QCOMPARE(kvm.stand->live.path, "/api/ws?stream=1&auth_token=pass1"_ba);
        QCOMPARE(kvm.stand->live.headers.value("cookie"), "auth_token=pass1"_ba);
        // Within its rest, a picture is one of the line kept: once the refusal kept for holdMs / 2 is past (it came
        // before the line)...
        QTest::qWait(quick().holdMs / 2 + 50);
        const auto kept = pictureOf(device);
        QVERIFY2(kept.ok(), qPrintable(saidOf(kept)));
        // ...and so once the driver has looked at its rest (every sixth of it): half the rest after the first picture
        // was asked, measured from before it (an earlier bound), so half of it is left however late this runs.
        QTest::qWait(static_cast<int>(std::max<qint64>(0, pace.restAfterMs / 2 - sinceAsked.elapsed())));
        const auto keptStill = pictureOf(device);
        QVERIFY2(keptStill.ok(), qPrintable(saidOf(keptStill)));
        QCOMPARE(kvm.stand->live.lines, first);
        // Nobody asks for a picture any more: it is not kept awake for nobody.
        QTRY_VERIFY_WITH_TIMEOUT(!kvm.stand->live.isConnected(), pace.restAfterMs + 5000);
    }

    void aSlowKvmDoesNotHoldACardUp()
    {
        MadeUpKvm kvm;
        // (Its questions' own limits far off: what is looked at is a card's patience, and not a question cut off by its
        // quiet before an answer written in time was read, as a stall of a second on a loaded PC does with quick()'s.)
        KvmdDevice::Pace pace = hasty();
        pace.quietMs = 20'000;
        pace.transferMs = 20'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.pictureAfterMs = pace.patienceMs + 300;
        core::testing::TurnsOfThisThread watch;
        const auto slow = pictureOf(device);
        QVERIFY(!slow.ok());
        QCOMPARE(slow.error().code, std::string("no_stream"));
        QCOMPARE(slow.error().message, std::string("The KVM is slow to answer"));
        QVERIFY(watch.ms() < pace.patienceMs + 250);
        QCOMPARE(KvmdDevice::Pace{}.patienceMs, 1500); // (the program's own)
        // The question to the KVM carried on by itself, and what it brought goes to whoever asks
        // next: the KVM is not asked a second time for it. Asked until it is taken: whoever asks before it has come in
        // finds the question under way with its patience spent, and is told the KVM is slow, as the first was, with
        // nothing asked of the KVM. (A fixed 500 ms before one asking left some 200 ms between the KVM's answer and
        // that asking, which a stall of about a second on a loaded PC took before 0.3.0.)
        kvm.pictureAfterMs = 0;
        QVERIFY2(QTest::qWaitFor([&device] { return pictureOf(device).ok(); }, 10'000),
                 "what the slow question brought was never taken: hung");
        QCOMPARE(kvm.pictureAsks.size(), 1);
        // And is new only once: whoever asks next is not handed it again, and the KVM is asked. (Asked until a picture
        // is taken, as above: one that a loaded PC makes slow carries on in the same way.)
        QTest::qWait(250);
        QVERIFY2(QTest::qWaitFor([&device] { return pictureOf(device).ok(); }, 10'000), "no picture was taken: hung");
        QCOMPARE(kvm.pictureAsks.size(), 2);
    }

    void aNewPictureIsNeverTheOneSomebodyHadBeforeAndJoinsOneThatIsUnderWay()
    {
        MadeUpKvm kvm;
        // (Whoever asks waits long, and the question does: a picture that takes 200 ms came too late for quick()'s 400
        // on a PC that stood still for half a second, and its question ended by its quiet on one that did for 1.5 s.)
        KvmdDevice::Pace pace = quick();
        pace.patienceMs = 5000;
        pace.quietMs = 5000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        // The picture that came, or why none did.
        const auto bytesOf = [](const base::Result<core::Snapshot>& came) {
            return came ? came.value().picture : QByteArray::fromStdString(came.error().code);
        };
        const auto newPictureOf = [&device] {
            return answerTo<core::Snapshot>([&](auto done) { device.askNewSnapshot(1600, std::move(done)); });
        };
        // A card's asking that follows closely on another, within 200 ms, is answered with the picture of that one,
        // and the KVM is not asked. Later than that it is asked, for each: so on a PC that stood still between the two.
        // The two are timed, and asked again until they were that close. (Red before where the PC stood still for 200
        // ms between them. The first two are always too far apart: this KVM takes longer than that over the first.)
        constexpr qint64 closely = 200; // (kvmd_device.cpp's sameLookMs)
        QByteArray first;
        QByteArray second;
        qsizetype asks = 0;
        const auto inARow = [&](const std::function<QByteArray()>& oneOf) {
            QTest::qWait(closely + 50); // (so that the first of them is no asking close behind)
            asks = kvm.pictureAsks.size();
            kvm.picture = jpeg(1920, 1080, 100);
            QElapsedTimer took;
            took.start();
            first = oneOf();
            kvm.pictureAfterMs = 0;
            kvm.picture = jpeg(1920, 1080, 200);
            second = bytesOf(pictureOf(device, 1600));
            return took.elapsed();
        };
        // (A little less, as the driver counts in whole milliseconds.)
        const auto closeInARow = [&](const std::function<QByteArray()>& oneOf) {
            return QTest::qWaitFor(
                [&] {
                    const qint64 took = inARow(oneOf);
                    if (took >= closely - 10) {
                        qInfo("begun anew: the two were asked %lld ms apart", static_cast<long long>(took));
                    }
                    return took < closely - 10;
                },
                20'000);
        };
        const auto cards = [&] { return bytesOf(pictureOf(device, 1600)); };
        kvm.pictureAfterMs = closely + 50;
        QVERIFY(inARow(cards) >= closely);
        QCOMPARE(first, jpeg(1920, 1080, 100));
        QCOMPARE(second, jpeg(1920, 1080, 200));
        QCOMPARE(kvm.pictureAsks.size(), asks + 2);
        QVERIFY2(closeInARow(cards), "The two were never asked closely: the PC is too slow.");
        QCOMPARE(first, jpeg(1920, 1080, 100));
        QCOMPARE(second, jpeg(1920, 1080, 100));
        QCOMPARE(kvm.pictureAsks.size(), asks + 1);
        // Whoever asks for a new one is not handed that: the KVM is asked, each time.
        QCOMPARE(bytesOf(newPictureOf()), jpeg(1920, 1080, 200));
        kvm.picture = jpeg(1920, 1080, 300);
        QCOMPARE(bytesOf(newPictureOf()), jpeg(1920, 1080, 300));
        QCOMPARE(kvm.pictureAsks.size(), asks + 3);
        QVERIFY(!kvm.pictureAsks.constLast().hasQueryItem(u"preview"_s));
        // And a card that asks closely behind is answered with what that brought.
        QVERIFY2(closeInARow([&] { return bytesOf(newPictureOf()); }),
                 "The two were never asked closely: the PC is too slow.");
        QCOMPARE(first, jpeg(1920, 1080, 100));
        QCOMPARE(second, jpeg(1920, 1080, 100));
        QCOMPARE(kvm.pictureAsks.size(), asks + 1);

        // One that is under way is joined: the KVM, which takes a while over each now, is not
        // asked a second time at once, and both are handed what it brings.
        asks = kvm.pictureAsks.size();
        kvm.pictureAfterMs = 200;
        kvm.picture = jpeg(1920, 1080, 400);
        QTest::qWait(250);
        QList<base::Result<core::Snapshot>> card;
        QList<base::Result<core::Snapshot>> live;
        device.askSnapshot(1600, [&card](const base::Result<core::Snapshot>& came) { card.append(came); });
        QTRY_COMPARE(kvm.pictureAsks.size(), asks + 1);
        device.askNewSnapshot(1600, [&live](const base::Result<core::Snapshot>& came) { live.append(came); });
        QTRY_VERIFY(card.size() == 1 && live.size() == 1);
        QCOMPARE(bytesOf(card.constFirst()), jpeg(1920, 1080, 400));
        QCOMPARE(bytesOf(live.constFirst()), jpeg(1920, 1080, 400));
        QTest::qWait(100);
        QCOMPARE(kvm.pictureAsks.size(), asks + 1);
        QCOMPARE(kvm.mostPicturesAtOnce, 1);
        // (The made-up KVM does see two at once where there are two: pictures of two sizes are
        // two questions.)
        card.clear();
        live.clear();
        QTest::qWait(250);
        device.askSnapshot(400, [&card](const base::Result<core::Snapshot>& came) { card.append(came); });
        device.askNewSnapshot(1600, [&live](const base::Result<core::Snapshot>& came) { live.append(came); });
        QTRY_VERIFY(card.size() == 1 && live.size() == 1);
        QCOMPARE(kvm.pictureAsks.size(), asks + 3);
        QCOMPARE(kvm.mostPicturesAtOnce, 2);
    }

    // A picture asked of the screen before another computer came onto it (as a read for keys found) is handed to
    // nobody: whoever waits for it, and whoever came to wait for it since, is handed the picture of the computer on
    // screen now. (Red before: both were handed the picture of the one shown before: the outside review of
    // 0.2.1, 2.15.)
    void aPictureOfTheComputerShownBeforeIsHandedToNobody()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = quick();
        pace.patienceMs = 8000;
        pace.quietMs = 5000; // (the first picture comes after a second and a half: no line's silence before that)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        const QByteArray before = jpeg(1920, 1080, 400);
        const QByteArray onScreen = jpeg(1920, 1080, 800);
        kvm.picture = before;
        kvm.pictureAfterMs = 1500;
        const qsizetype asks = kvm.pictureAsks.size();
        // The picture that came, or why none did.
        const auto bytesOf = [](const base::Result<core::Snapshot>& came) {
            return came ? came.value().picture : QByteArray::fromStdString(came.error().code);
        };
        QList<base::Result<core::Snapshot>> card;
        QList<base::Result<core::Snapshot>> live;
        device.askSnapshot(1600, [&card](const base::Result<core::Snapshot>& came) { card.append(came); });
        QTRY_COMPARE(kvm.pictureAsks.size(), asks + 1);
        kvm.picture = onScreen;
        kvm.pictureAfterMs = 0;
        kvm.shown = 1;
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        const base::Result<core::Done> refused = doneBy(device, keys);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("input_changed"));
        device.askNewSnapshot(1600, [&live](const base::Result<core::Snapshot>& came) { live.append(came); });
        QVERIFY(card.isEmpty() && live.isEmpty()); // (the first is still under way)
        QTRY_VERIFY_WITH_TIMEOUT(card.size() == 1 && live.size() == 1, 10000);
        QCOMPARE(bytesOf(card.constFirst()), onScreen);
        QCOMPARE(bytesOf(live.constFirst()), onScreen);
        QCOMPARE(kvm.pictureAsks.size(), asks + 2);
    }

    // The same where the input on screen was called otherwise since, and no other came: its switch says no more of what
    // was done to it, so that what was seen of its screen is let go of as for another input. (Red before: a picture on
    // its way, asked before the KVM's page renamed the input, was handed on; the outside review of 0.2.1, 2.15.)
    void aPictureAskedBeforeTheInputOnScreenWasRenamedIsHandedToNobody()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.portNames = {u"Build"_s, u"NAS"_s};
        KvmdDevice::Pace pace = quick();
        pace.patienceMs = 8000;
        pace.quietMs = 5000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        const QByteArray before = jpeg(1920, 1080, 400);
        const QByteArray after = jpeg(1920, 1080, 800);
        kvm.picture = before;
        kvm.pictureAfterMs = 3000;
        const qsizetype asks = kvm.pictureAsks.size();
        QList<base::Result<core::Snapshot>> card;
        device.askSnapshot(1600, [&card](const base::Result<core::Snapshot>& came) { card.append(came); });
        QTRY_COMPARE(kvm.pictureAsks.size(), asks + 1);
        // The same input on screen, called otherwise: its page's rename, or another computer put on it.
        kvm.portNames = {u"Other"_s, u"NAS"_s};
        kvm.picture = after;
        kvm.pictureAfterMs = 0;
        const core::Status renamed = lookedAt(device);
        QCOMPARE(renamed.shownPort, 0);
        QCOMPARE(renamed.ports.constFirst().name, u"Other"_s);
        QVERIFY(card.isEmpty()); // (the first is still under way)
        QTRY_VERIFY_WITH_TIMEOUT(card.size() == 1, 10000);
        QCOMPARE(cameTo(card.constFirst()), u"ok"_s);
        QCOMPARE(card.constFirst().value().picture, after);
        QCOMPARE(kvm.pictureAsks.size(), asks + 2);
        // An input that is called as it was is none of this: a picture on its way is handed on, and asked for once.
        kvm.picture = before;
        kvm.pictureAfterMs = 3000;
        const qsizetype settled = kvm.pictureAsks.size();
        QList<base::Result<core::Snapshot>> again;
        device.askNewSnapshot(1600, [&again](const base::Result<core::Snapshot>& came) { again.append(came); });
        QTRY_COMPARE(kvm.pictureAsks.size(), settled + 1);
        kvm.picture = after;
        kvm.pictureAfterMs = 0;
        QCOMPARE(lookedAt(device).ports.constFirst().name, u"Other"_s);
        QTRY_VERIFY_WITH_TIMEOUT(again.size() == 1, 10000);
        QCOMPARE(cameTo(again.constFirst()), u"ok"_s);
        QCOMPARE(again.constFirst().value().picture, before);
        QCOMPARE(kvm.pictureAsks.size(), settled + 1);
    }

    // A picture that is asked anew because the screen changed under its asking has no more patience than the asking it
    // came from: a screen that goes on changing, or a KVM that answers just after each change, does not hold whoever
    // asked beyond the patience it has been given. (Red before: each such asking began its patience over, and was
    // handed a picture after more than twice the patience: the outside re-check of 0.2.1, n2.9.)
    // (With room for a PC that stands still: the first picture comes three seconds and a half before the patience is
    // over. It had one second, and a PC that stood still for that long had the patience over before the picture came:
    // told the KVM is slow, as is right, and the KVM not asked again, which is what this looks at. How long it waited
    // is counted by this thread's turns, not by the PC's clock.)
    void aPictureAskedAnewBecauseTheScreenChangedKeepsThePatienceOfTheAskingBefore()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = quick();
        pace.patienceMs = 6000;
        pace.quietMs = 20'000;
        pace.transferMs = 20'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        kvm.picture = jpeg(1920, 1080, 400);
        kvm.pictureAfterMs = 2500;
        const qsizetype asks = kvm.pictureAsks.size();
        core::testing::TurnsOfThisThread watch;
        std::optional<base::Result<core::Snapshot>> card;
        device.askSnapshot(1600, [&](const base::Result<core::Snapshot>& came) { card = came; });
        QTRY_COMPARE(kvm.pictureAsks.size(), asks + 1);
        kvm.pictureAfterMs = 5000; // (the next one)
        // Another computer comes on screen while it is made (as a read for keys finds).
        kvm.shown = 1;
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        QVERIFY(!doneBy(device, keys).ok());
        // It lands at two seconds and a half, of the computer shown before: asked anew, and that one lands at seven and
        // a half, after the six seconds of patience that the asking had. (Begun over, its patience would last until
        // eight and a half, and be handed that picture.)
        QTRY_VERIFY_WITH_TIMEOUT(card.has_value(), 20'000);
        const qint64 waited = watch.ms();
        const base::Result<core::Snapshot> handed = card.value_or(base::Error{"never", "It was never answered."});
        QVERIFY(!handed.ok());
        QCOMPARE(handed.error().message, std::string("The KVM is slow to answer"));
        QVERIFY2(waited < pace.patienceMs + 700, qPrintable(u"it waited %1 ms"_s.arg(waited)));
        QCOMPARE(kvm.pictureAsks.size(), asks + 2);
        QTest::qWait(2200); // (the second still lands: nothing stands open when this ends)
    }

    // Whichever moment this thread, which is the program's interface, stands still at while another computer comes on
    // screen: once the KVM is known to show another, a picture of the computer before is handed to nobody, and whoever
    // asked is answered, once: with a picture of the computer on screen, or with why there is none. Two ask as the
    // change is known, one has asked before it. (Written to measure it for 0.6.0. Nothing here is held to a clock: on a
    // PC that stands still by itself, the moment is another one.)
    void aPictureOfTheComputerBeforeIsHandedToNobodyWhereverThisStandsStill_data()
    {
        QTest::addColumn<QString>("moment");
        QTest::addColumn<int>("apartMs");
        QTest::addColumn<int>("holdMs");
        QTest::addColumn<bool>("byALook"); // (it finds the change by a look, or else by a read for keys)
        bool byALook = false;
        const auto row = [&byALook](const QString& name, const QString& moment, int apartMs, int holdMs) {
            QTest::newRow(qPrintable(name + (byALook ? u", found by a look"_s : u", found by keys"_s)))
                << moment << apartMs << holdMs << byALook;
            byALook = !byALook;
        };
        // For less than whoever asks waits, and for longer.
        row(u"as the KVM is asked for the picture"_s, u"asked"_s, 0, 400);
        row(u"as its switch has answered"_s, u"switch written"_s, 0, 400);
        row(u"as the change is known"_s, u"known"_s, 0, 400);
        row(u"as the picture is due"_s, u"picture due"_s, 0, 400);
        row(u"as the picture has been sent"_s, u"picture written"_s, 0, 400);
        row(u"as the next picture is asked for"_s, u"second asked"_s, 0, 400);
        row(u"as the next picture has been sent"_s, u"second written"_s, 0, 400);
        row(u"in the turn the picture is handed in"_s, u"turn"_s, 0, 400);
        for (const int apartMs : {-60, -20, 0, 20, 60}) {
            row(u"as both have been sent, the switch's answer %1 ms after the picture's time"_s.arg(apartMs),
                u"both written"_s, apartMs, 400);
        }
        row(u"for long, as the KVM is asked for the picture"_s, u"asked"_s, 0, 1600);
        row(u"for long, as the change is known"_s, u"known"_s, 0, 1600);
        row(u"for long, as the picture has been sent"_s, u"picture written"_s, 0, 1600);
        row(u"for long, as both have been sent"_s, u"both written"_s, 0, 1600);
        row(u"for long, in the turn the picture is handed in"_s, u"turn"_s, 0, 1600);
    }
    void aPictureOfTheComputerBeforeIsHandedToNobodyWhereverThisStandsStill()
    {
        QFETCH(const QString, moment);
        QFETCH(const int, apartMs);
        QFETCH(const int, holdMs);
        QFETCH(const bool, byALook);
        const bool bothWritten = moment == u"both written"_s;
        const bool inTheTurn = moment == u"turn"_s;
        constexpr int makesMs = 300; // (how long the KVM takes over each picture)
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = quick();
        pace.patienceMs = 1200;
        pace.quietMs = 20'000;
        pace.transferMs = 20'000;
        std::function<void()> handsIt;
        bool holdsTheTurn = inTheTurn;
        if (inTheTurn) {
            pace.handBy = [&](std::function<void()> hand) {
                if (holdsTheTurn) {
                    handsIt = std::move(hand);
                } else {
                    QTimer::singleShot(0, QCoreApplication::instance(), std::move(hand));
                }
            };
        }
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);

        QElapsedTimer watch;
        watch.start();
        const auto standsStill = [&, stood = std::make_shared<bool>(false)] {
            if (!std::exchange(*stood, true)) {
                QThread::msleep(static_cast<unsigned long>(holdMs));
            }
        };
        // What each was handed, and which input the driver said was on screen as it was. (Its card says that one.)
        const QByteArray before = jpeg(1920, 1080, 400);
        const QByteArray onScreen = jpeg(1920, 1080, 800);
        QMap<QString, QStringList> handed{{u"card"_s, {}}, {u"card asked after"_s, {}}, {u"new asked after"_s, {}}};
        int ofTheComputerBefore = 0;
        const auto to = [&](const QString& who) {
            return [&, who](const base::Result<core::Snapshot>& came) {
                const int shown = device.status().shownPort;
                const QString what = !came                              ? cameTo(came)
                                     : came.value().picture == onScreen ? u"the computer on screen"_s
                                                                        : u"the computer before"_s;
                ofTheComputerBefore += came && came.value().picture == before && shown != 0 ? 1 : 0;
                handed[who].append(u"%1, input %2 on screen, at %3 ms"_s.arg(what).arg(shown + 1).arg(watch.elapsed()));
            };
        };
        // Its pictures, and what its switch says from the change on. How many of each have been written is told by the
        // stand-in before its hook is called; where both are to be, the switch's answer is held until its time.
        const auto pictures = std::make_shared<int>(0);
        const auto switches = std::make_shared<int>(0);
        const auto pictureOfIt = [pictures](const QByteArray& bytes) {
            Answered picture(200, bytes, "image/jpeg"_ba);
            picture.more = {"X-UStreamer-Online: true"_ba};
            picture.afterMs = makesMs;
            picture.whenOver = [pictures] { ++*pictures; };
            return picture;
        };
        Answered other = good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}, QJsonObject{}}}}},
                               {u"summary"_s, QJsonObject{{u"active_port"_s, 1}}},
                               {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{true, true}}}}});
        other.whenOver = [switches] { ++*switches; };
        const auto held = other.hold();
        held->store(bothWritten);
        kvm.stand->afterAnswer = [&, standsStill, pictures, switches] {
            if ((moment == u"switch written"_s && *switches > 0) ||
                (moment == u"picture written"_s && *pictures == 1) ||
                (moment == u"second written"_s && *pictures == 2) || (bothWritten && *switches > 0 && *pictures == 1)) {
                standsStill();
            }
        };
        QTimer looks; // (what it knows, and is asked, looked at as often as this thread has turns)
        bool known = false;
        const auto look = [&, standsStill] {
            if (!known && device.status().shownPort == 1) {
                known = true;
                if (moment == u"known"_s) {
                    standsStill();
                }
                QTimer::singleShot(0, &looks, [&] {
                    device.askNewSnapshot(1600, to(u"new asked after"_s));
                    device.askSnapshot(1600, to(u"card asked after"_s));
                });
            }
            if (moment == u"second asked"_s && kvm.asked("/api/streamer/snapshot") >= 2) {
                standsStill();
            }
        };
        connect(&device, &KvmdDevice::statusChanged, &looks, look);
        connect(&looks, &QTimer::timeout, &looks, look);
        looks.start(1);

        kvm.instead.insert("/api/streamer/snapshot"_ba, pictureOfIt(before));
        device.askSnapshot(1600, to(u"card"_s));
        QTRY_COMPARE(kvm.asked("/api/streamer/snapshot"), 1);
        const auto anotherComesOnScreen = [&] {
            kvm.shown = 1;
            kvm.instead.insert("/api/streamer/snapshot"_ba, pictureOfIt(onScreen));
            kvm.instead.insert("/api/switch"_ba, other);
            if (byALook) {
                device.look();
                return;
            }
            core::Action keys = core::Action::press(u"ShiftLeft"_s);
            keys.input = 0;
            device.act(keys, [](const base::Result<core::Done>&) {});
        };
        if (moment == u"picture due"_s) {
            QTimer::singleShot(makesMs - 50, Qt::PreciseTimer, &looks, standsStill);
        }
        if (bothWritten) {
            QTimer::singleShot(makesMs + apartMs, Qt::PreciseTimer, &looks, [held] { held->store(false); });
        }
        if (inTheTurn) {
            QTRY_VERIFY_WITH_TIMEOUT(handsIt != nullptr, 20'000);
            anotherComesOnScreen();
            QTRY_VERIFY_WITH_TIMEOUT(known, 20'000);
            standsStill();
            holdsTheTurn = false;
            std::exchange(handsIt, nullptr)();
        } else {
            if (moment == u"asked"_s) {
                standsStill();
            }
            anotherComesOnScreen();
        }
        const auto everybody = [&] { return std::ranges::none_of(handed, &QStringList::isEmpty); };
        const bool answered = QTest::qWaitFor(everybody, 25'000);
        QTest::qWait(makesMs + 100); // (and nobody a second time, as the last picture lands)
        looks.stop();
        kvm.stand->afterAnswer = {};
        QStringList all;
        for (auto who = handed.constBegin(); who != handed.constEnd(); ++who) {
            all.append(who.key() + u": "_s + who->join(u" and "_s));
        }
        const QByteArray said = all.join(u"; "_s).toUtf8();
        QVERIFY2(answered, said.constData());
        QVERIFY2(std::ranges::all_of(handed, [](const QStringList& to) { return to.size() == 1; }), said.constData());
        QVERIFY2(ofTheComputerBefore == 0, said.constData());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
    }

    void aPictureWhoseAskerLeftIsWithTheKvmUntilItsAnswerWouldHaveBeenWritten()
    {
        // (The made-up KVM's books, review arm 1, L6.) A real kvmd makes the picture it was asked for whether or not
        // its asker still waits: one that lets go of the line at its patience and asks again at once has two pictures
        // out with it. The made-up KVM counts the first until its answer would have been written, so that a driver
        // that did so would be seen asking two at once (test_kvmd_live's whoever case reads it).
        MadeUpKvm kvm;
        kvm.pictureAfterMs = 400;
        kvm.passes.insert("pass-by-hand");
        const QByteArray asking =
            "GET /api/streamer/snapshot HTTP/1.1\r\nHost: 127.0.0.1\r\nCookie: auth_token=pass-by-hand\r\n\r\n";
        auto first = std::make_unique<QTcpSocket>();
        first->connectToHost(QHostAddress::LocalHost, kvm.stand->serverPort());
        QVERIFY(first->waitForConnected(5000));
        first->write(asking);
        QTRY_COMPARE(kvm.pictureAsks.size(), 1);
        first->abort();
        first.reset();
        QTest::qWait(50); // (its end heard by the stand-in)
        QTcpSocket second;
        second.connectToHost(QHostAddress::LocalHost, kvm.stand->serverPort());
        QVERIFY(second.waitForConnected(5000));
        second.write(asking);
        QTRY_COMPARE(kvm.pictureAsks.size(), 2);
        QCOMPARE(kvm.mostPicturesAtOnce, 2);
        // (And the second is answered as ever.)
        QTRY_VERIFY_WITH_TIMEOUT(second.bytesAvailable() > 0, 5000);
        QVERIFY(second.readAll().startsWith("HTTP/1.1 200"));
    }
    void whoeverAsksForANewPictureIsHandedOneNobodyHadOnlyWhileItHasJustCome()
    {
        // A KVM that takes longer over a picture as captured than whoever asks waits for it.
        MadeUpKvm kvm;
        KvmdDevice::Pace pace = hasty();
        pace.freshMs = 3000; // (well past the moment later in which it lands, also on a PC that stands still meanwhile)
        pace.quietMs = 5000; // (its question goes on then: 1.5 s of standing still ended it by its quiet)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const auto bytesOf = [](const base::Result<core::Snapshot>& came) {
            return came ? came.value().picture : QByteArray::fromStdString(came.error().code);
        };
        const auto newPictureOf = [&device] {
            return answerTo<core::Snapshot>([&](auto done) { device.askNewSnapshot(1600, std::move(done)); });
        };
        const int late = pace.patienceMs + 200;
        kvm.picture = jpeg(1920, 1080, 100);
        kvm.pictureAfterMs = late;
        QCOMPARE(bytesOf(newPictureOf()), "no_stream"_ba);
        // It lands a moment later. Asked for anew then, it is what is handed over: the newest
        // there is of a KVM that is slow, and the KVM is not asked a second time for it. (Asked until it is there:
        // whoever asks before finds the question under way with its patience spent, and is told so at once.)
        kvm.picture = jpeg(1920, 1080, 200);
        kvm.pictureAfterMs = 0;
        QByteArray landed = "no_stream"_ba;
        QVERIFY2(QTest::qWaitFor(
                     [&] {
                         landed = bytesOf(newPictureOf());
                         return landed != "no_stream"_ba;
                     },
                     10'000),
                 "it never landed: hung");
        QCOMPARE(landed, jpeg(1920, 1080, 100));
        QCOMPARE(kvm.pictureAsks.size(), 1);
        // Again one that lands after whoever asked had given up, and nobody asks for a while:
        // longer than a picture that came says how the KVM is.
        kvm.picture = jpeg(1920, 1080, 300);
        kvm.pictureAfterMs = late;
        QCOMPARE(bytesOf(newPictureOf()), "no_stream"_ba);
        QCOMPARE(kvm.pictureAsks.size(), 2);
        QTest::qWait(late - pace.patienceMs + pace.freshMs + 3000); // (it lands 1.5 s later where the PC stood still)
        // Whoever asks for a new one now is not handed that as new: it is thrown away, and the
        // KVM is asked.
        kvm.picture = jpeg(1920, 1080, 400);
        kvm.pictureAfterMs = 0;
        QCOMPARE(bytesOf(newPictureOf()), jpeg(1920, 1080, 400));
        QCOMPARE(kvm.pictureAsks.size(), 3);
    }

    void aPictureWaitsOnlyAMomentForAKvmNothingIsKnownOf()
    {
        MadeUpKvm kvm;
        Answered late = good();
        late.afterMs = hasty().firstContactMs + 400;
        kvm.first["/api/auth/login"_ba].append(late);
        KvmdDevice device(kvm.where(), u"secret"_s, hasty());
        core::testing::TurnsOfThisThread watch;
        const auto picture = pictureOf(device);
        QVERIFY(!picture.ok());
        QCOMPARE(picture.error().code, std::string("no_stream"));
        QCOMPARE(picture.error().message, std::string("Connecting to the KVM"));
        QVERIFY(watch.ms() < hasty().firstContactMs + 300);
    }

    void somethingIsDoneToTheComputer()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"atx_power"_s))), u"ok"_s);
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"atx_reset"_s))), u"ok"_s);
        QCOMPARE(cameTo(doneBy(device, core::Action::press(u"ControlLeft,AltLeft,Delete"_s))), u"ok"_s);
        QCOMPARE(cameTo(doneBy(device, core::Action::wake(u"AA:BB:CC:DD:EE:FF"_s))), u"ok"_s);
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"jiggler_on"_s))), u"ok"_s);
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"reboot"_s))), u"ok"_s);
        const QList<QByteArray> all{
            "atx power"_ba, "atx reset"_ba, "keys ControlLeft,AltLeft,Delete"_ba, "wake AA:BB:CC:DD:EE:FF"_ba,
            "jiggler 1"_ba, "reboot"_ba};
        QCOMPARE(kvm.did, all);
        QCOMPARE(kvm.last("/api/atx/click")->method, "POST"_ba);
        QCOMPARE(kvm.last("/api/atx/click")->headers.value("cookie"), "auth_token=pass1"_ba);
    }

    void aTextIsTypedOnceAndAsItIs()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const QString text = u"ls -l | grep 'a&b=c+d' "_s + sign(0xE4) + sign(0x1F600);
        QCOMPARE(cameTo(doneBy(device, core::Action::type(text, true))), u"ok"_s);
        QCOMPARE(kvm.did.size(), 1);
        QCOMPARE(kvm.did.constFirst(), "type " + text.toUtf8() + "\n");
        QCOMPARE(kvm.last("/api/hid/print")->path, "/api/hid/print?limit=0"_ba);
    }

    void whatAKvmWillNotDoIsSaidInItsWords()
    {
        MadeUpKvm kvm; // without a power board
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const auto refused = doneBy(device, core::Action::plain(u"atx_power"_s));
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("action_failed"));
        QCOMPARE(refused.error().message, std::string("ATX is not available"));
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        // And what is none of a KVM's is not sent at all.
        const qsizetype asked = kvm.stand->asked.size();
        QCOMPARE(doneBy(device, core::Action::plain(u"power_off"_s)).error().code, std::string("invalid"));
        QCOMPARE(doneBy(device, core::Action::show(0)).error().code, std::string("invalid"));
        QCOMPARE(kvm.stand->asked.size(), asked);
    }

    void whatGotNoAnswerMayHaveBeenDoneAndIsNotSentAgain()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        const KvmdDevice::Pace pace = quick();
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        // The line falls away under it.
        Answered gone;
        gone.hangUp = true;
        kvm.instead.insert("/api/atx/click"_ba, gone);
        auto unknown = doneBy(device, core::Action::plain(u"atx_power"_s));
        QElapsedTimer since;
        since.start();
        QVERIFY(!unknown.ok());
        QCOMPARE(unknown.error().code, std::string("dropped"));
        QVERIFY(KvmdDevice::mayHaveBeenDone(unknown.error()));
        QCOMPARE(kvm.asked("/api/atx/click"), 1);
        // A power button pressed twice undoes the first press, and the board may take that one as late as now: a
        // press straight after it is refused, and the KVM is not asked (the web's BOARD_ANSWER, rule 23; this test
        // pressed again at once before). Also by a driver made anew for the same KVM.
        Answered silent;
        silent.never = true;
        kvm.instead.insert("/api/atx/click"_ba, silent);
        unknown = doneBy(device, core::Action::plain(u"atx_power"_s));
        QCOMPARE(unknown.error().code, std::string("busy"));
        QVERIFY(!KvmdDevice::mayHaveBeenDone(unknown.error()));
        KvmdDevice anew(kvm.where(), u"secret"_s, pace);
        QCOMPARE(doneBy(anew, core::Action::plain(u"atx_reset"_s)).error().code, std::string("busy"));
        QCOMPARE(kvm.asked("/api/atx/click"), 1);

        // After the hold, the KVM takes it and never answers.
        QTest::qWait(
            static_cast<int>(std::max<qint64>(0, pace.boardAnswerMs + pace.pressHeldMs + 100 - since.elapsed())));
        unknown = doneBy(device, core::Action::plain(u"atx_power"_s));
        QCOMPARE(unknown.error().code, std::string("timeout"));
        QCOMPARE(
            unknown.error().message,
            std::string("The KVM did not say whether its board pressed the button. It may have: look at the machine "
                        "before pressing again."));
        QVERIFY(KvmdDevice::mayHaveBeenDone(unknown.error()));
        QCOMPARE(kvm.asked("/api/atx/click"), 2);
        QCOMPARE(doneBy(device, core::Action::plain(u"atx_power"_s)).error().code, std::string("busy"));
        QCOMPARE(kvm.asked("/api/atx/click"), 2);
    }

    void anActionRefusedForItsSessionIsSentOnceMoreSignedIn()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.passes.clear();
        // Refused is not done: it is safe to send again, and is sent once.
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"atx_power"_s))), u"ok"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"atx power"_ba});
        QCOMPARE(kvm.signIns, 2);
    }

    void aQuestionThatChangesNothingIsAskedAgainWhenTheLineFell()
    {
        // Usually a line the KVM closed while it sat unused. Qt asks again by itself, a few
        // times, and only what changes nothing: the driver adds no asking of its own to that.
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        Answered gone;
        gone.hangUp = true;
        kvm.first["/api/streamer"_ba].append(gone);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.asked("/api/streamer"), 3);
        // And not for ever.
        for (int times = 0; times < 20; ++times) {
            kvm.first["/api/streamer"_ba].append(gone);
        }
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"offline"_s);
        QCOMPARE(status.errorCode, u"dropped"_s);
        QVERIFY(kvm.asked("/api/streamer") <= 3 + 6);
        // A KVM that failed a look is left alone for a while, whatever asks: a card is told at once.
        const qsizetype asked = kvm.stand->asked.size();
        QCOMPARE(pictureOf(device).error().code, std::string("dropped"));
        QCOMPARE(lookedAt(device).state, u"offline"_s);
        QCOMPARE(kvm.stand->asked.size(), asked);
    }

    void aKvmThatNeverAnswersItsOwnRestartHasRestarted()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        Answered gone;
        gone.hangUp = true;
        kvm.instead.insert("/api/upgrade/reboot"_ba, gone);
        QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"reboot"_s))), u"ok"_s);
    }

    void anotherComputerIsPutOnItsScreen()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true, false};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        core::Status status = lookedAt(device);
        QCOMPARE(status.ports.size(), 3);
        QCOMPARE(status.shownPort, 0);
        QVERIFY(status.ports.at(2).empty);
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s);
        const qsizetype pictures = kvm.pictureAsks.size();

        QCOMPARE(cameTo(doneBy(device, core::Action::show(1))), u"ok"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"port 1"_ba});
        // Said at once, and looked at anew.
        QCOMPARE(device.status().shownPort, 1);
        QVERIFY(device.isStale());
        // What was on its screen belongs to the other computer: no picture of before is handed out.
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s);
        QCOMPARE(kvm.pictureAsks.size(), pictures + 1);
        // One it has not is not asked of it.
        QCOMPARE(doneBy(device, core::Action::show(3)).error().code, std::string("invalid"));
        QCOMPARE(kvm.asked("/api/switch/set_active"), 1);
    }

    void afterAnotherComputerTheKeyboardIsNotKnownUntilItIsFound()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).keyboard, std::optional<bool>(true));
        // As a real one: after the switch it says "no keyboard" until a key has been sent.
        QCOMPARE(cameTo(doneBy(device, core::Action::show(1))), u"ok"_s);
        kvm.keyboard = false;
        QVERIFY(!lookedAt(device).keyboard.has_value());
        kvm.keyboard = true;
        QCOMPARE(lookedAt(device).keyboard, std::optional<bool>(true));
        // And a cable that is out later is that.
        kvm.keyboard = false;
        QCOMPARE(lookedAt(device).keyboard, std::optional<bool>(false));
    }

    // Keys, a text or Ctrl+Alt+Del for one computer of several (Action::input) go only where its switch, asked right
    // before them, after the sign-in, shows that one; otherwise nothing is sent and it is said in the web's words
    // (kvm.py _input_still, input_refused), and what the switch said is how the KVM is from then on.
    void keysForOneComputerOfSeveralGoOnlyWhereItsSwitchShowsItRightBefore()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true, true};
        kvm.stand->keepsLines =
            true; // (as a real kvmd's web server keeps them: they go on the line their read came on)
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        // (Never looked at, nor signed in: signed in first, then its switch, then the keys, one right after the other.)
        core::Action keys = core::Action::press(u"ControlLeft,AltLeft,Delete"_s);
        keys.input = 0;
        QCOMPARE(cameTo(doneBy(device, keys)), u"ok"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ControlLeft,AltLeft,Delete"_ba});
        QStringList order;
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            order.append(QString::fromLatin1(one.path).section(u'?', 0, 0));
        }
        QCOMPARE(order.mid(order.size() - 3),
                 (QStringList{u"/api/auth/login"_s, u"/api/switch"_s, u"/api/hid/events/send_shortcut"_s}));
        // A text and Ctrl+Alt+Del the same.
        core::Action text = core::Action::type(u"uptime"_s, false);
        text.input = 0;
        core::Action cad = core::Action::plain(u"ctrl_alt_del"_s);
        cad.input = 0;
        QCOMPARE(cameTo(doneBy(device, text)), u"ok"_s);
        QCOMPARE(cameTo(doneBy(device, cad)), u"ok"_s);
        QCOMPARE(kvm.did.size(), 3);
        QCOMPARE(kvm.asked("/api/switch"), 3);
        QCOMPARE(lookedAt(device).shownPort, 0);

        // Switched at the KVM's own buttons since: nothing goes, and the third is on screen from then on.
        kvm.shown = 2;
        for (const core::Action& one : {keys, text, cad}) {
            const auto refused = doneBy(device, one);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("input_changed"));
            QCOMPARE(QString::fromStdString(refused.error().message),
                     u"It shows another computer than the one you saw (input 1): input 3 is on screen now. Nothing "
                     "was sent: look at it again."_s);
            QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        }
        QCOMPARE(kvm.did.size(), 3);
        QCOMPARE(device.status().shownPort, 2);
        QVERIFY(device.isStale());

        // Where it does not say which (out of step), says it has none, or does not answer: nothing goes either.
        keys.input = 2;
        const auto saidWhy = [&](const Answered& answered) {
            kvm.instead.insert("/api/switch"_ba, answered);
            const auto refused = doneBy(device, keys);
            kvm.instead.remove("/api/switch"_ba);
            return refused.ok() ? QString() : QString::fromStdString(refused.error().message);
        };
        const QString unsure = u"qKVM could not tell which computer it shows now (%1), and keys and text go to the one "
                               "on screen. Nothing was sent: look at it again."_s;
        QJsonArray three{QJsonObject{}, QJsonObject{}, QJsonObject{}};
        QCOMPARE(saidWhy(good({{u"model"_s, QJsonObject{{u"ports"_s, three}}},
                               {u"summary"_s, QJsonObject{{u"active_port"_s, 2}, {u"synced"_s, false}}}})),
                 unsure.arg(u"it does not say which of its inputs is on screen"_s));
        QCOMPARE(device.status().shownPort, -1);
        QVERIFY(device.status().severalInputs);
        QCOMPARE(saidWhy(refusal(503, u"UnavailableError"_s)),
                 unsure.arg(u"it says it has no inputs to choose from"_s));
        QCOMPARE(saidWhy(Answered{502, "502 Bad Gateway"_ba}),
                 unsure.arg(u"its switch did not answer: /api/switch failed (HTTP 502)"_s));
        Answered never;
        never.hangUp = true;
        QVERIFY(saidWhy(never).startsWith(u"qKVM could not tell which computer it shows now (its switch did not "
                                          "answer: "_s));
        QCOMPARE(kvm.did.size(), 3);
        // And on screen again: it goes.
        QCOMPARE(cameTo(doneBy(device, keys)), u"ok"_s);
        QCOMPARE(kvm.did.size(), 4);
        QCOMPARE(device.status().shownPort, 2);
    }

    // Keys for the input on screen, as a box names them (core::aimed), go only where its switch still calls that input
    // as it did then: another computer put on it meanwhile, its port named anew, has nothing of them. Named as it is
    // called now, they go. (Red before: its number alone was looked at: the outside review of 0.2.1, 2.5. Another
    // computer put on it under the same name is not told, by this or by anything kvmd says.)
    void keysGoOnlyWhereTheirInputIsStillCalledAsItWas()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.portNames = {u"NAS"_s, u"Build"_s};
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const core::Status seen = lookedAt(device);
        QCOMPARE(seen.shownPort, 0);
        QCOMPARE(seen.ports.size(), 2);
        QCOMPARE(seen.ports.at(0).name, u"NAS"_s);
        core::Machine machine;
        machine.own = true;
        QVERIFY(core::aimed(core::Action::press(u"ShiftLeft"_s), machine, &seen).has_value());
        const core::Action keys =
            core::aimed(core::Action::press(u"ShiftLeft"_s), machine, &seen).value_or(core::Action{});
        QCOMPARE(keys.input, std::optional<int>(0));
        kvm.portNames = {u"Build"_s, u"NAS"_s};
        const base::Result<core::Done> refused = doneBy(device, keys);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("input_changed"));
        QCOMPARE(QString::fromStdString(refused.error().message),
                 u"It may show another computer than the one you saw: input 1 was called \"NAS\" then, and is called "
                 "\"Build\" now. Nothing was sent: look at it again."_s);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        QVERIFY(kvm.did.isEmpty());
        // As it is called now (the status says it since the read).
        const core::Status now = device.status();
        QCOMPARE(now.ports.at(0).name, u"Build"_s);
        QVERIFY(core::aimed(core::Action::press(u"ShiftLeft"_s), machine, &now).has_value());
        const core::Action again =
            core::aimed(core::Action::press(u"ShiftLeft"_s), machine, &now).value_or(core::Action{});
        QCOMPARE(cameTo(doneBy(device, again)), u"ok"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
        // (A port it calls nothing, and one it calls something now, the same.)
        kvm.portNames = {};
        const base::Result<core::Done> unnamed = doneBy(device, again);
        QVERIFY(!unnamed.ok());
        QCOMPARE(QString::fromStdString(unnamed.error().message),
                 u"It may show another computer than the one you saw: input 1 was called \"Build\" then, and is "
                 "called nothing now. Nothing was sent: look at it again."_s);
        QCOMPARE(kvm.did.size(), 1);
    }

    // Keys for one computer of several that wait for their switch's answer are answered "stopped" where whoever had
    // them typed says to stop meanwhile, and never go (OwnDevice::stopTyping), as keys that wait for a sign-in.
    void keysWhoseSwitchIsBeingAskedAreStoppedAndNeverSent()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).ports.size(), 2);
        Answered slow = good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}, QJsonObject{}}}}},
                              {u"summary"_s, QJsonObject{{u"active_port"_s, 0}}}});
        slow.afterMs = 600;
        kvm.first["/api/switch"_ba].append(slow);
        core::Action text = core::Action::type(u"rm -rf build"_s, true);
        text.input = 0;
        std::optional<base::Result<core::Done>> answer;
        device.act(text, [&](base::Result<core::Done> said) { answer = std::move(said); });
        QTRY_COMPARE(kvm.asked("/api/switch"), 2);
        device.stopTyping();
        QTRY_VERIFY(answer.has_value());
        const base::Result<core::Done> said = answer.value_or(core::Done{});
        QCOMPARE(said.ok() ? std::string("(done)") : said.error().code, std::string("stopped"));
        QTest::qWait(1000);
        QVERIFY(kvm.did.isEmpty());
    }

    // A look whose read of its switch came before a read for keys does not put back what it read as it ends: what the
    // newer read said stands, which computer is on screen among it, and it is still to be looked at again. (Red before:
    // a look that a slow detail held put back the computer shown before, as fresh: the outside review of 0.2.1, 2.10.)
    void anOlderLookDoesNotPutBackWhatANewerReadOfItsSwitchSaid()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).shownPort, 0);
        Answered slowInfo = good({{u"health"_s, QJsonObject{}}});
        slowInfo.afterMs = 2500;
        kvm.first["/api/info"_ba].append(slowInfo);
        const int reads = kvm.asked("/api/switch");
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        // Its switch read (the first input on screen), the look held by the other detail.
        QTRY_COMPARE(kvm.asked("/api/switch"), reads + 1);
        QTest::qWait(300);
        QVERIFY(over.isEmpty());
        kvm.shown = 1;
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        const auto refused = doneBy(device, keys);
        QVERIFY(!refused.ok());
        QCOMPARE(QString::fromStdString(refused.error().message),
                 u"It shows another computer than the one you saw (input 1): input 2 is on screen now. Nothing was "
                 "sent: look at it again."_s);
        QCOMPARE(device.status().shownPort, 1);
        QVERIFY(over.isEmpty());
        QVERIFY(over.wait(10000));
        QCOMPARE(device.status().shownPort, 1);
        QVERIFY(device.isStale());
        QVERIFY(kvm.did.isEmpty());
        // (The next look reads it afresh.)
        QCOMPARE(lookedAt(device).shownPort, 1);
    }

    // What its switch says to a read for keys that were stopped meanwhile is taken all the same: where it lists several
    // inputs, the KVM has shown them, and what names no input is refused after it, also where its switch says the same
    // as none then (one that starts). (Red before: the read was let go of with the keys, and keys that named no input
    // went at the next read that said none: the outside review of 0.2.1, 2.12.)
    void whatASwitchSaysToAReadForStoppedKeysIsTakenAllTheSame()
    {
        MadeUpKvm kvm; // (its switch says it has none: kvmd's 503)
        kvm.stand->keepsLines = true;
        KvmdDevice::Pace pace = quick();
        pace.quietMs = 5000; // (its slow answer is to come, also on a PC that stands still meanwhile)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QVERIFY(!device.status().severalInputs);
        Answered slow = good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}, QJsonObject{}}}}},
                              {u"summary"_s, QJsonObject{{u"active_port"_s, 0}}},
                              {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{true, true}}}}});
        slow.afterMs = 600;
        kvm.first["/api/switch"_ba].append(slow);
        const int reads = kvm.asked("/api/switch");
        std::optional<base::Result<core::Done>> answer;
        device.act(core::Action::press(u"ShiftLeft"_s),
                   [&](base::Result<core::Done> said) { answer = std::move(said); });
        QTRY_COMPARE(kvm.asked("/api/switch"), reads + 1);
        device.stopTyping();
        QTRY_VERIFY(answer.has_value());
        const base::Result<core::Done> said = answer.value_or(core::Done{});
        QCOMPARE(said.ok() ? std::string("(done)") : said.error().code, std::string("stopped"));
        // (Its answer, which comes after the stop.)
        QVERIFY(!device.status().severalInputs);
        QTRY_VERIFY_WITH_TIMEOUT(device.status().severalInputs, 30'000);
        const int readsBefore = kvm.asked("/api/switch");
        const base::Result<core::Done> refused = doneBy(device, core::Action::press(u"ShiftLeft"_s));
        QCOMPARE(refused.ok() ? std::string("(done)") : refused.error().message,
                 std::string("It has several inputs, and keys and text go to the computer on screen: this was sent as "
                             "for a KVM of one input. Nothing was sent: look at it again."));
        QCOMPARE(kvm.asked("/api/switch"), readsBefore); // (nothing asked)
        QVERIFY(kvm.did.isEmpty());
    }

    void whatAReadForStoppedKeysSaysThatIsNoWordOfKvmdEndsItsWordOfNoSwitch_data()
    {
        QTest::addColumn<bool>("breaksOff");
        QTest::newRow("an answer that is no word of kvmd's (a 502)") << false;
        QTest::newRow("an answer that breaks off") << true;
    }

    // ...and so is what it says that is no word of kvmd's, or no answer: it ends kvmd's word that the KVM has no
    // switch, and what was watched of it (a KVM that has shown several and says none for ten minutes is let go of), as
    // it does for a read of a look and for one of keys that were not stopped. (Red before: only an answer that was one
    // of its words was taken, and a read for stopped keys that failed left what was watched of the word: the outside
    // review of 0.2.1, 2.12.)
    void whatAReadForStoppedKeysSaysThatIsNoWordOfKvmdEndsItsWordOfNoSwitch()
    {
        QFETCH(bool, breaksOff);
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const auto kept = std::make_shared<core::KvmdKept>();
        kept->shownSeveralBy = device.keptKey();
        kept->noSwitchWatched = 5000;
        device.keepWith(kept);
        Answered unsaid{502, "502 Bad Gateway"_ba};
        unsaid.afterMs = 600;
        if (breaksOff) {
            unsaid = Answered{200, "{}"_ba};
            unsaid.afterMs = 600;
            unsaid.shortBy = 10;
        }
        kvm.first["/api/switch"_ba].append(unsaid);
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        std::optional<base::Result<core::Done>> answer;
        device.act(keys, [&](base::Result<core::Done> said) { answer = std::move(said); });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/switch"), 1, 10000);
        device.stopTyping();
        QTRY_VERIFY(answer.has_value());
        const base::Result<core::Done> said = answer.value_or(core::Done{});
        QCOMPARE(said.ok() ? std::string("(done)") : said.error().code, std::string("stopped"));
        // (Its answer, which comes after the stop.)
        QTRY_COMPARE_WITH_TIMEOUT(kept->noSwitchWatched, qint64{0}, 5000);
        QVERIFY(!kept->noSwitchStretch);
        QVERIFY(kvm.did.isEmpty());
    }

    // A read of its switch for keys, answered after another read, asked after it, was shown (a look's, or another
    // typing's) that says another computer is on screen: its answer is superseded, and the keys, which it says go to
    // the computer they were for, go nowhere. (Red before: only a look's end was kept from putting back an older read;
    // the keys went on what the older read said, to the computer that is on screen now: the outside re-check of
    // 0.2.1, n2.2.)
    void keysWhoseReadOfTheSwitchWasOvertakenByANewerOneSayingOtherwiseAreNotSent()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = quick();
        pace.inputReadWithinMs = 4000;
        pace.quietMs = 8000;
        pace.transferMs = 8000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).shownPort, 0);
        // Its answer to the read for keys comes late, and says what was true before: the first computer on screen.
        Answered late = good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}, QJsonObject{}}}}},
                              {u"summary"_s, QJsonObject{{u"active_port"_s, 0}}},
                              {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{true, true}}}}});
        late.afterMs = 2500;
        kvm.first["/api/switch"_ba].append(late);
        const int reads = kvm.asked("/api/switch");
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        std::optional<base::Result<core::Done>> answer;
        device.act(keys, [&](base::Result<core::Done> said) { answer = std::move(said); });
        QTRY_COMPARE(kvm.asked("/api/switch"), reads + 1);
        // The other computer is put on screen, and a look finds it, its read asked after the keys' and answered first.
        kvm.shown = 1;
        device.look();
        QTRY_COMPARE_WITH_TIMEOUT(device.status().shownPort, 1, 2000);
        QVERIFY(!answer.has_value());
        QTRY_VERIFY_WITH_TIMEOUT(answer.has_value(), 10000);
        const base::Result<core::Done> said = answer.value_or(core::Done{});
        QVERIFY(!said.ok());
        QCOMPARE(QString::fromStdString(said.error().message),
                 u"It shows another computer than the one you saw (input 1): input 2 is on screen now. Nothing was "
                 "sent: look at it again."_s);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(said.error()));
        QTest::qWait(300);
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
        QCOMPARE(device.status().shownPort, 1); // (what the newer read said stands)
    }

    // ...and where that newer read says the same computer is on screen and calls its input otherwise than it was called
    // when the keys were named for it, the answer to the read for keys (which names it as it was) is as superseded: the
    // keys go nowhere, and it is said that the input is called otherwise. (Red before: only the input's number was
    // compared, and the keys went on the older answer's name to a computer that may be another: the seventh re-check
    // of the outside review of 0.2.1, x2.1.)
    void keysWhoseReadOfTheSwitchWasOvertakenByANewerOneNamingTheSameInputOtherwiseAreNotSent()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.portNames = {u"NAS"_s, u"Build"_s};
        KvmdDevice::Pace pace = quick();
        pace.inputReadWithinMs = 4000;
        pace.quietMs = 8000;
        pace.transferMs = 8000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const core::Status seen = lookedAt(device);
        QCOMPARE(seen.shownPort, 0);
        core::Machine machine;
        machine.own = true;
        const core::Action keys =
            core::aimed(core::Action::press(u"ShiftLeft"_s), machine, &seen).value_or(core::Action{});
        QCOMPARE(keys.input, std::optional<int>(0));
        // Its answer to the read for keys comes late, and says what was true before: the input is called "NAS".
        Answered late = good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{{u"name"_s, u"NAS"_s}},
                                                                               QJsonObject{{u"name"_s, u"Build"_s}}}}}},
                              {u"summary"_s, QJsonObject{{u"active_port"_s, 0}}},
                              {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{true, true}}}}});
        late.afterMs = 2500;
        kvm.first["/api/switch"_ba].append(late);
        const int reads = kvm.asked("/api/switch");
        std::optional<base::Result<core::Done>> answer;
        device.act(keys, [&](base::Result<core::Done> said) { answer = std::move(said); });
        QTRY_COMPARE(kvm.asked("/api/switch"), reads + 1);
        // Its input is renamed, and a look finds it, its read asked after the keys' and answered first.
        kvm.portNames = {u"Other"_s, u"Build"_s};
        device.look();
        QTRY_COMPARE_WITH_TIMEOUT(device.status().ports.value(0).name, u"Other"_s, 2000);
        QVERIFY(!answer.has_value());
        QTRY_VERIFY_WITH_TIMEOUT(answer.has_value(), 10000);
        const base::Result<core::Done> said = answer.value_or(core::Done{});
        QVERIFY(!said.ok());
        QCOMPARE(QString::fromStdString(said.error().message),
                 u"It may show another computer than the one you saw: input 1 was called \"NAS\" then, and is called "
                 "\"Other\" now. Nothing was sent: look at it again."_s);
        QVERIFY(!KvmdDevice::mayHaveBeenDone(said.error()));
        QTest::qWait(300);
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
    }

    // A first look that a slow detail holds is no fresh word of its switch against a read for keys that was asked after
    // its own and answered before it ended: what that read said stands as the look ends (which computer is on screen
    // among it), and it is still to be looked at again. (Red before: no read was taken before a first look was over,
    // and the look put its older read back as fresh: the outside review of 0.2.1, 2.10, which the case of a look after
    // the first, anOlderLookDoesNotPutBackWhatANewerReadOfItsSwitchSaid, did not reach.)
    void aFirstLookDoesNotPutBackWhatANewerReadOfItsSwitchSaid()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        Answered slowInfo = good({{u"health"_s, QJsonObject{}}});
        slowInfo.afterMs = 2500;
        kvm.first["/api/info"_ba].append(slowInfo);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        // Its switch read (the first input on screen), the look held by the other detail.
        QTRY_COMPARE(kvm.asked("/api/switch"), 1);
        QTest::qWait(300);
        QVERIFY(over.isEmpty());
        kvm.shown = 1;
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.input = 0;
        const auto refused = doneBy(device, keys);
        QVERIFY(!refused.ok());
        QCOMPARE(QString::fromStdString(refused.error().message),
                 u"It shows another computer than the one you saw (input 1): input 2 is on screen now. Nothing was "
                 "sent: look at it again."_s);
        QVERIFY(over.isEmpty());
        QVERIFY(over.wait(10000));
        QCOMPARE(device.status().shownPort, 1);
        QVERIFY(device.isStale());
        QVERIFY(kvm.did.isEmpty());
        QCOMPARE(lookedAt(device).shownPort, 1);
    }

    // Keys handed to their line already, which the KVM refuses for their session (401) once whoever had them typed said
    // to stop: not signed in anew for, nor sent again, then or later; answered "stopped" (nothing of them was done).
    // What is asked after the stop goes. (Red before: a stop did not reach them once handed, and the refusal had them
    // signed in anew and sent: the outside review of 0.2.1, 2.4.)
    void keysRefusedForTheirSessionAfterAStopAreNotSentAgain()
    {
        MadeUpKvm kvm;
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const QByteArray path = "/api/hid/events/send_shortcut"_ba;
        Answered refused = refusal(401, u"UnauthorizedError"_s);
        const auto refusedHeld = refused.hold();
        kvm.first[path].append(refused);
        const int signIns = kvm.asked("/api/auth/login");
        std::optional<base::Result<core::Done>> answer;
        device.act(core::Action::press(u"ControlLeft,KeyC"_s),
                   [&answer](base::Result<core::Done> said) { answer = std::move(said); });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked(path), 1, 10000);
        QVERIFY(!answer.has_value());
        device.stopTyping();
        QVERIFY(!answer.has_value()); // (handed: a stop answers them only once the KVM did)
        refusedHeld->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(answer.has_value(), 10000);
        const base::Result<core::Done> said = answer.value_or(core::Done{});
        QCOMPARE(said.ok() ? std::string("(done)") : said.error().code, std::string("stopped"));
        QVERIFY(!KvmdDevice::mayHaveBeenDone(said.error()));
        QTest::qWait(1000);
        QCOMPARE(kvm.asked(path), 1);
        QCOMPARE(kvm.asked("/api/auth/login"), signIns);
        QVERIFY(kvm.did.isEmpty());
        QCOMPARE(cameTo(doneBy(device, core::Action::press(u"ControlLeft,KeyC"_s))), u"ok"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ControlLeft,KeyC"_ba});
    }

    // What a KVM says as it refuses keys or a text is not handed on: it may hold what was to be typed (a password, said
    // back by a check of the text), and whoever asked is told of the refusal in this program's own words. (Red before:
    // its words were the refusal's, the text among them: the outside review of 0.2.1, 2.9.)
    void whatAKvmSaysAsItRefusesKeysOrATextIsNotHandedOn()
    {
        MadeUpKvm kvm;
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const QString typed = u"correct horse battery"_s;
        for (const int status : {400, 500}) {
            kvm.first["/api/hid/print"_ba].append(refusal(status, u"ValidatorError"_s, u"Invalid text: "_s + typed));
            const base::Result<core::Done> refused = doneBy(device, core::Action::type(typed, false));
            QVERIFY(!refused.ok());
            QCOMPARE(QString::fromStdString(refused.error().message), u"The device refused (HTTP %1)"_s.arg(status));
        }
        kvm.first["/api/hid/events/send_shortcut"_ba].append(
            refusal(400, u"ValidatorError"_s, u"Invalid keys: ControlLeft,KeyC"_s));
        const base::Result<core::Done> refused = doneBy(device, core::Action::press(u"ControlLeft,KeyC"_s));
        QVERIFY(!refused.ok());
        QCOMPARE(QString::fromStdString(refused.error().message), u"The device refused (HTTP 400)"_s);
        QVERIFY(kvm.did.isEmpty());
        // (What it says of anything else is handed on as before: a restart it refuses, in its words.)
        kvm.first["/api/upgrade/reboot"_ba].append(refusal(400, u"OperationError"_s, u"Busy with an update"_s));
        const base::Result<core::Done> reboot = doneBy(device, core::Action::plain(u"reboot"_s));
        QVERIFY(!reboot.ok());
        QCOMPARE(QString::fromStdString(reboot.error().message), u"Busy with an update"_s);
    }

    // A KVM that has listed several inputs says so (Status::severalInputs) also while its switch does not say which is
    // on screen, or does not answer, and its switch is asked at every look then; it is taken for one of a single input
    // again only once kvmd's own word that it has no switch has held at every read for a while (the web's
    // _shown_several, _read_ports, NO_SWITCH_LETS_GO).
    void aKvmThatListedSeveralInputsSaysSoUntilItsSwitchIsGoneForAWhile()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        KvmdDevice::Pace pace = quick();
        pace.noSwitchLetsGoMs = 3000;
        pace.noSwitchGapMs = 60'000;
        pace.letGoWatchedMs = 2500;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        core::Status status = lookedAt(device);
        QCOMPARE(status.ports.size(), 2);
        QVERIFY(status.severalInputs);
        // Its web server's 502 while kvmd restarts: no word of kvmd's, nothing listed, several still, asked again at
        // once.
        kvm.instead.insert("/api/switch"_ba, Answered{502, "502 Bad Gateway"_ba});
        for (int look = 0; look < 3; ++look) {
            status = lookedAt(device);
            QVERIFY(status.ports.isEmpty());
            QVERIFY(status.severalInputs);
        }
        QCOMPARE(kvm.asked("/api/switch"), 4);
        // kvmd's word that it has none: still several until that has held for the while, asked at every look meanwhile.
        kvm.instead.insert("/api/switch"_ba, refusal(503, u"UnavailableError"_s));
        QElapsedTimer since;
        since.start();
        QVERIFY(lookedAt(device).severalInputs);
        while (since.elapsed() < pace.noSwitchLetsGoMs - 300) {
            // (One that a busy PC held up until the while was over says what is so from then on.)
            const bool several = lookedAt(device).severalInputs;
            QVERIFY(several || since.elapsed() >= pace.noSwitchLetsGoMs);
            QTest::qWait(100);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!lookedAt(device).severalInputs, 5000);
        // A KVM of one input from then on: its switch asked at every look for a while all the same (the web's
        // LET_GO_WATCHED: one plugged in again showed as a KVM of one input), and after that while not at every look.
        int asked = kvm.asked("/api/switch");
        QVERIFY(!lookedAt(device).severalInputs);
        QVERIFY(!lookedAt(device).severalInputs);
        QCOMPARE(kvm.asked("/api/switch"), asked + 2);
        QTest::qWait(pace.letGoWatchedMs + 200);
        asked = kvm.asked("/api/switch");
        QVERIFY(!lookedAt(device).severalInputs);
        QVERIFY(!lookedAt(device).severalInputs);
        QCOMPARE(kvm.asked("/api/switch"), asked);
        // A break in its word (one 502 between) begins the while anew.
        MadeUpKvm other;
        other.ports = {true, true};
        KvmdDevice again(other.where(), u"secret"_s, pace);
        QVERIFY(lookedAt(again).severalInputs);
        other.instead.insert("/api/switch"_ba, refusal(503, u"UnavailableError"_s));
        QVERIFY(lookedAt(again).severalInputs);
        QTest::qWait(pace.noSwitchLetsGoMs / 2 + 200);
        other.instead.insert("/api/switch"_ba, Answered{502, "502 Bad Gateway"_ba});
        QVERIFY(lookedAt(again).severalInputs);
        other.instead.insert("/api/switch"_ba, refusal(503, u"UnavailableError"_s));
        QVERIFY(lookedAt(again).severalInputs);
        QTest::qWait(pace.noSwitchLetsGoMs / 2 + 200);
        QVERIFY(lookedAt(again).severalInputs);
        // So does a read further apart than the gap from the one before.
        MadeUpKvm apart;
        apart.ports = {true, true};
        KvmdDevice::Pace gapped = pace;
        gapped.noSwitchGapMs = 400;
        gapped.noSwitchStretchMs = 400;
        gapped.noSwitchLetsGoMs = 2000;
        KvmdDevice once(apart.where(), u"secret"_s, gapped);
        QVERIFY(lookedAt(once).severalInputs);
        apart.instead.insert("/api/switch"_ba, refusal(503, u"UnavailableError"_s));
        QVERIFY(lookedAt(once).severalInputs);
        QTest::qWait(1500);
        QVERIFY(lookedAt(once).severalInputs);
        QTest::qWait(900);
        QVERIFY(lookedAt(once).severalInputs);
        // Its inputs listed with none said on screen (out of step), at its first look: several all the same.
        MadeUpKvm unsure;
        unsure.instead.insert("/api/switch"_ba,
                              good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}, QJsonObject{}}}}},
                                    {u"summary"_s, QJsonObject{{u"active_port"_s, 0}, {u"synced"_s, false}}}}));
        KvmdDevice fresh(unsure.where(), u"secret"_s, pace);
        status = lookedAt(fresh);
        QVERIFY(status.ports.isEmpty());
        QVERIFY(status.severalInputs);
    }

    // Keys, a text or Ctrl+Alt+Del that name no input (as for a KVM of one input: the web's ONE_INPUT, an action's
    // `one_input`) go only on kvmd's own word that it has no switch (its 503 UnavailableError, a 404, the empty state
    // of one without), asked right before them, after any sign-in, on a line of their own, and on that line right after
    // its answer (kvm.py `_input_still`). (The outside review of 0.2.1: they went unread, to the computer on screen.)
    void keysThatNameNoInputGoOnlyOnItsSwitchsWordRightBeforeThemThatItHasNone()
    {
        MadeUpKvm kvm; // (with no switch: kvmd answers 503 UnavailableError there)
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        // (Never looked at, nor signed in: signed in first, then its switch, then the keys, on the switch's line.)
        QCOMPARE(cameTo(doneBy(device, core::Action::press(u"ControlLeft,AltLeft,Delete"_s))), u"ok"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ControlLeft,AltLeft,Delete"_ba});
        QStringList order;
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            order.append(QString::fromLatin1(one.path).section(u'?', 0, 0));
        }
        QCOMPARE(order.mid(order.size() - 3),
                 (QStringList{u"/api/auth/login"_s, u"/api/switch"_s, u"/api/hid/events/send_shortcut"_s}));
        QCOMPARE(kvm.stand->asked.constLast().line, kvm.last("/api/switch")->line);
        // A text and Ctrl+Alt+Del the same, each after a read of its own; on each of kvmd's words that it has none.
        const QJsonObject empty{{u"model"_s, QJsonObject{{u"units"_s, QJsonArray{}}, {u"ports"_s, QJsonArray{}}}},
                                {u"summary"_s, QJsonObject{{u"active_port"_s, -1}, {u"synced"_s, true}}},
                                {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{}}}}};
        const QList<Answered> none{refusal(503, u"UnavailableError"_s),
                                   Answered{404, "404: Not Found"_ba, "text/plain"_ba},
                                   refusal(404, u"NotFoundError"_s), good(empty)};
        qsizetype sent = 1;
        for (const Answered& said : none) {
            kvm.instead.insert("/api/switch"_ba, said);
            QCOMPARE(cameTo(doneBy(device, core::Action::type(u"uptime"_s, false))), u"ok"_s);
            QCOMPARE(cameTo(doneBy(device, core::Action::plain(u"ctrl_alt_del"_s))), u"ok"_s);
            sent += 2;
            QCOMPARE(kvm.did.size(), sent);
            QCOMPARE(kvm.asked("/api/switch"), sent);
        }
        QCOMPARE(kvm.did.constLast(), "keys ControlLeft,AltLeft,Delete"_ba);
        QVERIFY(!device.status().severalInputs);
    }

    // ...and not where it has several: before its first look (after every start of the program, until its switch was
    // read), nothing reaches the computer on screen, and it is said in the web's words (`one_input_refused`). It has
    // several from then on, and what names no input is refused at once, nothing asked; named for the one on screen, it
    // goes (the outside review of 0.2.1).
    void keysThatNameNoInputAreNotSentToAKvmThatListsSeveralBeforeItsFirstLook()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        for (const core::Action& one :
             {core::Action::press(u"ControlLeft,AltLeft,Delete"_s), core::Action::type(u"shutdown now"_s, true),
              core::Action::plain(u"ctrl_alt_del"_s)}) {
            const auto refused = doneBy(device, one);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("input_changed"));
            QCOMPARE(QString::fromStdString(refused.error().message), sentAsForOne());
            QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        }
        QVERIFY(kvm.did.isEmpty());
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut") + kvm.asked("/api/hid/print"), 0);
        QCOMPARE(kvm.asked("/api/switch"), 1);
        QVERIFY(device.status().severalInputs);
        core::Action named = core::Action::press(u"ShiftLeft"_s);
        named.input = 0;
        // (Asked until they are gone: a PC that stood still past their time after the read of its switch has them
        // refused, with nothing sent.)
        QVERIFY(QTest::qWaitFor(
            [&] {
                const base::Result<core::Done> went = doneBy(device, named);
                if (!went.ok()) {
                    qInfo().noquote() << "begun anew: refused," << QString::fromStdString(went.error().message);
                }
                return went.ok();
            },
            20'000));
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
    }

    // ...nor where it is found to have shown several while they wait for their sign-in (a driver of the same KVM saw
    // them: KvmdKept), whatever the read then says (here kvmd's word that it has none, as a switch that restarts says
    // it): as the web's `_input_still` refuses keys as for one input of a KVM that has shown several.
    void keysThatNameNoInputAreNotSentToAKvmFoundToHaveSeveralWhileTheyWait()
    {
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.signInAfterMs = 800;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const auto kept = std::make_shared<core::KvmdKept>();
        kept->shownSeveralBy = device.keptKey();
        bool signingIn = false;
        kvm.whenSignedInTo = [&signingIn] { signingIn = true; };
        std::optional<base::Result<core::Done>> said;
        device.act(core::Action::type(u"shutdown now"_s, true),
                   [&said](base::Result<core::Done> how) { said = std::move(how); });
        QTRY_VERIFY_WITH_TIMEOUT(signingIn, 10'000);
        kvm.whenSignedInTo = {};
        device.keepWith(kept);
        QTRY_VERIFY_WITH_TIMEOUT(said.has_value(), 10'000);
        const base::Result<core::Done> answer = said.value_or(core::Done{});
        QVERIFY(!answer.ok());
        QCOMPARE(QString::fromStdString(answer.error().message), sentAsForOne());
        QCOMPARE(kvm.asked("/api/switch"), 1);
        QVERIFY(kvm.did.isEmpty());
    }

    // ...nor once a switch is there that was not: one put in since, or one that was starting up and said the same as
    // none at its look, as stock kvmd does then. Its looks ask it rarely then, and what named no input went to the
    // computer on screen for up to ten minutes (the outside review of 0.2.1). It is asked right before them.
    void keysThatNameNoInputAreNotSentOnceASwitchIsThereThatWasNot()
    {
        const QJsonObject empty{{u"model"_s, QJsonObject{{u"units"_s, QJsonArray{}}, {u"ports"_s, QJsonArray{}}}},
                                {u"summary"_s, QJsonObject{{u"active_port"_s, -1}, {u"synced"_s, true}}},
                                {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{}}}}};
        for (const Answered& before : {refusal(503, u"UnavailableError"_s), good(empty)}) {
            MadeUpKvm kvm;
            kvm.stand->keepsLines = true;
            kvm.instead.insert("/api/switch"_ba, before);
            KvmdDevice device(kvm.where(), u"secret"_s, quick());
            QVERIFY(lookedAt(device).ports.isEmpty());
            QCOMPARE(cameTo(doneBy(device, core::Action::press(u"ShiftLeft"_s))), u"ok"_s);
            QCOMPARE(kvm.did.size(), 1);
            // A switch of two now: a look does not ask it for a while...
            kvm.instead.remove("/api/switch"_ba);
            kvm.ports = {true, true};
            const int read = kvm.asked("/api/switch");
            QTest::qWait(quick().freshMs + 50);
            QVERIFY(lookedAt(device).ports.isEmpty());
            QCOMPARE(kvm.asked("/api/switch"), read);
            // ...and what names no input is not sent: its switch is asked right before.
            for (const core::Action& one : {core::Action::press(u"ShiftLeft"_s), core::Action::type(u"ls"_s, true),
                                            core::Action::plain(u"ctrl_alt_del"_s)}) {
                const auto refused = doneBy(device, one);
                QVERIFY(!refused.ok());
                QCOMPARE(QString::fromStdString(refused.error().message), sentAsForOne());
            }
            QCOMPARE(kvm.did.size(), 1);
            QCOMPARE(kvm.asked("/api/switch"), read + 1);
            QVERIFY(device.status().severalInputs);
            QCOMPARE(device.status().ports.size(), 2);
        }
    }

    // ...nor while its switch gives no word of kvmd's (its web server's 502 while kvmd restarts, no answer, a page in
    // front of it, kvmd's error object at a 200), nor where it answers as a switch that is there (one input listed, one
    // starting that lists no ports yet, out of step): none of them is its word that it has none (the web's
    // `_input_still`). Nothing goes, and it is said why; on its word that it has none, they go.
    void keysThatNameNoInputAreNotSentWhereItsSwitchDoesNotSayItHasNone()
    {
        MadeUpKvm kvm;
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QVERIFY(lookedAt(device).ports.isEmpty());
        const auto saidWhy = [&](const Answered& answered) {
            kvm.instead.insert("/api/switch"_ba, answered);
            const auto refused = doneBy(device, core::Action::press(u"ShiftLeft"_s));
            kvm.instead.remove("/api/switch"_ba);
            return refused.ok() ? QString() : QString::fromStdString(refused.error().message);
        };
        const QString unsure = u"qKVM could not tell which computer it shows now (%1), and keys and text go to the one "
                               "on screen. Nothing was sent: look at it again."_s;
        QCOMPARE(saidWhy(Answered{502, "502 Bad Gateway"_ba}),
                 unsure.arg(u"its switch did not answer: /api/switch failed (HTTP 502)"_s));
        QCOMPARE(saidWhy(Answered{200, "<html>Sign in</html>"_ba, "text/html"_ba}),
                 unsure.arg(u"its switch did not answer: /api/switch failed (HTTP 200)"_s));
        QCOMPARE(saidWhy(refusal(200, u"UnavailableError"_s)),
                 unsure.arg(u"its switch did not answer: /api/switch failed (HTTP 200)"_s));
        Answered never;
        never.hangUp = true;
        QVERIFY(saidWhy(never).startsWith(u"qKVM could not tell which computer it shows now (its switch did not "
                                          "answer: "_s));
        const QString there = unsure.arg(u"its switch answered, and not as one that is not there"_s);
        QCOMPARE(saidWhy(good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}}}}},
                               {u"summary"_s, QJsonObject{{u"active_port"_s, 0}}},
                               {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{true}}}}})),
                 there);
        QCOMPARE(saidWhy(good(
                     {{u"model"_s, QJsonObject{{u"units"_s, QJsonArray{QJsonObject{}}}, {u"ports"_s, QJsonArray{}}}},
                      {u"summary"_s, QJsonObject{{u"active_port"_s, -1}}}})),
                 there);
        QCOMPARE(saidWhy(good({{u"model"_s, QJsonObject{{u"units"_s, QJsonArray{}}, {u"ports"_s, QJsonArray{}}}},
                               {u"summary"_s, QJsonObject{{u"active_port"_s, -1}, {u"synced"_s, false}}}})),
                 there);
        QVERIFY(kvm.did.isEmpty());
        QVERIFY(!device.status().severalInputs);
        QCOMPARE(cameTo(doneBy(device, core::Action::press(u"ShiftLeft"_s))), u"ok"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
    }

    // ...nor after a KVM that showed several was let go of (its switch said for a while that it has none), once its
    // switch is back: what named no input went unread then (the outside review of 0.2.1). And for a while after the
    // let-go its switch is asked at every look, also by a driver made anew for it (KvmdKept), so that a switch plugged
    // in again shows its inputs at the next look (the web's LET_GO_WATCHED); after that while, rarely.
    void keysThatNameNoInputAreNotSentAfterALetGoOnceItsSwitchIsBack()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        KvmdDevice::Pace pace = quick();
        pace.noSwitchLetsGoMs = 1000;
        pace.letGoWatchedMs = 60'000;
        const auto kept = std::make_shared<core::KvmdKept>();
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        device.keepWith(kept);
        QVERIFY(lookedAt(device).severalInputs);
        // Its switch taken off: kvmd's word that it has none, at every look, until it is let go of.
        kvm.instead.insert("/api/switch"_ba, refusal(503, u"UnavailableError"_s));
        QTRY_VERIFY_WITH_TIMEOUT(!lookedAt(device).severalInputs, 10'000);
        QCOMPARE(cameTo(doneBy(device, core::Action::press(u"ShiftLeft"_s))), u"ok"_s);
        QCOMPARE(kvm.did.size(), 1);
        // Plugged in again: what names no input is not sent.
        kvm.instead.remove("/api/switch"_ba);
        const auto refused = doneBy(device, core::Action::type(u"shutdown now"_s, true));
        QVERIFY(!refused.ok());
        QCOMPARE(QString::fromStdString(refused.error().message), sentAsForOne());
        QCOMPARE(kvm.did.size(), 1);
        QVERIFY(device.status().severalInputs);
        // Let go of again, and plugged in again: the next look lists its inputs.
        kvm.instead.insert("/api/switch"_ba, refusal(503, u"UnavailableError"_s));
        QTRY_VERIFY_WITH_TIMEOUT(!lookedAt(device).severalInputs, 10'000);
        int read = kvm.asked("/api/switch");
        QTest::qWait(pace.freshMs + 50);
        QVERIFY(!lookedAt(device).severalInputs);
        QCOMPARE(kvm.asked("/api/switch"), read + 1);
        kvm.instead.remove("/api/switch"_ba);
        QTest::qWait(pace.freshMs + 50);
        QCOMPARE(lookedAt(device).ports.size(), 2);
        // So does a driver made anew for it within that while, after its own look that found none.
        kvm.instead.insert("/api/switch"_ba, refusal(503, u"UnavailableError"_s));
        QTRY_VERIFY_WITH_TIMEOUT(!lookedAt(device).severalInputs, 10'000);
        KvmdDevice anew(kvm.where(), u"secret"_s, pace);
        anew.keepWith(kept);
        QVERIFY(lookedAt(anew).ports.isEmpty());
        read = kvm.asked("/api/switch");
        kvm.instead.remove("/api/switch"_ba);
        QTest::qWait(pace.freshMs + 50);
        QCOMPARE(lookedAt(anew).ports.size(), 2);
        QCOMPARE(kvm.asked("/api/switch"), read + 1);
    }

    void theComputersAKvmCanWake()
    {
        MadeUpKvm kvm;
        kvm.toWake = {QJsonObject{{u"mac"_s, u"AA:BB:CC:DD:EE:01"_s}, {u"name"_s, u"build server"_s}}};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        auto targets = answerTo<QList<core::WakeTarget>>([&](auto done) { device.askWakeTargets(std::move(done)); });
        QCOMPARE(cameTo(targets), u"ok"_s);
        QCOMPARE(targets.value().size(), 1);
        QCOMPARE(targets.value().constFirst().name, u"build server"_s);
        // A KVM of the maker that keeps no such list has none.
        kvm.instead.insert("/api/wol/list"_ba, refusal(404, u"NotFoundError"_s));
        targets = answerTo<QList<core::WakeTarget>>([&](auto done) { device.askWakeTargets(std::move(done)); });
        QCOMPARE(cameTo(targets), u"ok"_s);
        QVERIFY(targets.value().isEmpty());
    }

    void whoAKvmSaysItIs()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const auto who = answerTo<KvmdDevice::Identity>([&](auto done) { device.identify(std::move(done)); });
        QCOMPARE(cameTo(who), u"ok"_s);
        QCOMPARE(who.value().model, u"RM10"_s);
        QCOMPARE(who.value().version, u"V0.98.3 release7"_s);
        QCOMPARE(who.value().hostname, u"glkvm"_s);

        // The other maker's has neither of the two answers, and is still a KVM.
        kvm.instead.insert("/api/upgrade/version"_ba, refusal(404, u"NotFoundError"_s));
        kvm.instead.insert("/api/system/get_hostname"_ba, refusal(404, u"NotFoundError"_s));
        const auto other = answerTo<KvmdDevice::Identity>([&](auto done) { device.identify(std::move(done)); });
        QCOMPARE(cameTo(other), u"ok"_s);
        QVERIFY(other.value().model.isEmpty());
        QVERIFY(other.value().hostname.isEmpty());

        KvmdDevice wrong(kvm.where(), u"not it"_s, quick());
        const auto refused = answerTo<KvmdDevice::Identity>([&](auto done) { wrong.identify(std::move(done)); });
        QCOMPARE(refused.error().code, std::string("auth_failed"));
    }

    void aKvmThatSendsTheProgramElsewhereIsNotFollowed()
    {
        MadeUpKvm elsewhere;
        MadeUpKvm kvm;
        Answered moved(302, QByteArray());
        moved.more = {"Location: " + elsewhere.stand->address().toUtf8() + "/api/auth/login"};
        kvm.instead.insert("/api/auth/login"_ba, moved);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorMessage,
                 u"The device does not sign qKVM in (Login failed (HTTP 302)). It is asked again shortly."_s);
        // The password went to the KVM it was typed for, and to nothing else.
        QVERIFY(elsewhere.stand->asked.isEmpty());
    }

    void anAnswerThatIsPackedAllTheSameIsNotUnpacked()
    {
        MadeUpKvm kvm;
        Answered packed = good();
        packed.more = {"Content-Encoding: gzip"_ba};
        kvm.instead.insert("/api/streamer"_ba, packed);
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.errorCode, u"dropped"_s);
        QCOMPARE(status.errorMessage, u"The device packed its answer in a way this program does not unpack"_s);
    }

    void aKvmIsKnownByItsCertificate()
    {
        MadeUpKvm kvm(tls("first"));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice device(where, u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(cameTo(pictureOf(device)), u"ok"_s);
        QVERIFY(device.shownCertificate().isEmpty());
    }

    void aKvmsOwnWronglyDatedCertificateIsTaken()
    {
        // As these KVMs make them: named "localhost", and good from 1970 to 1979.
        MadeUpKvm kvm(tls("comet"));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("comet");
        KvmdDevice device(where, u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
    }

    void whatShowsAnotherCertificateHearsNothing()
    {
        MadeUpKvm kvm(tls("second"));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice device(where, u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"cert_mismatch"_s);
        QCOMPARE(status.errorMessage, u"Certificate does not match the one saved for this device"_s);
        QCOMPARE(device.shownCertificate(), sha256Of("second"));
        // No password, no session, not one question: and nothing done to it either.
        const auto refused = doneBy(device, core::Action::plain(u"atx_power"_s));
        QCOMPARE(refused.error().code, std::string("cert_mismatch"));
        QVERIFY(!KvmdDevice::mayHaveBeenDone(refused.error()));
        QVERIFY(kvm.stand->asked.isEmpty());
        QCOMPARE(kvm.signIns, 0);
    }

    void aCertificateNobodyVouchesForHearsNothing()
    {
        // Known by none: then Windows has to trust it, and Windows does not.
        MadeUpKvm kvm(tls("first"));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"cert_invalid"_s);
        QCOMPARE(status.errorMessage, u"The device's certificate is not trusted"_s);
        QCOMPARE(device.shownCertificate(), sha256Of("first"));
        QVERIFY(kvm.stand->asked.isEmpty());
    }

    void anotherCertificateOfTheSameSignerIsNotTheKvm()
    {
        // A certificate that somebody else signed, whom Windows does not know. What Windows
        // objects to in it names the certificate itself (its signer is not sent along): so it is
        // one to be known by, and what is passed over for it holds for no other.
        auto kvm = std::make_unique<MadeUpKvm>(tls("twin-one"));
        KvmdDevice::Where where = kvm->where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("twin-one");
        KvmdDevice device(where, u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);

        // Something else at its address, with another certificate of the same signer's, good for
        // the same name: that is not the KVM, and hears nothing.
        const quint16 port = kvm->stand->serverPort();
        kvm.reset();
        StandIn other([](const Asked&) { return Answered{200, "{}"_ba}; }, tls("twin-two"), port);
        QVERIFY(other.isListening());
        QTest::qWait(quick().freshMs + 50);
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"cert_mismatch"_s);
        QCOMPARE(device.shownCertificate(), sha256Of("twin-two"));
        QVERIFY(other.asked.isEmpty());
        // (Where a signer's own certificate is sent along, Windows' objection names the signer,
        // and such a certificate is not one to be known by at all: the driver says so and lets
        // nothing through. The tests' own server sends none along, so that is not tried here.)
    }

    void aKvmThatWindowsVouchesForNeedsNoCertificateOfItsOwn()
    {
        const VouchedFor vouched(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        MadeUpKvm kvm(tls("signed"));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
    }

    void aSavedCertificateThatIsNoneIsSaidAndNothingIsTrustedInItsPlace()
    {
        MadeUpKvm kvm(tls("first"));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = "cut short"_ba;
        KvmdDevice device(where, u"secret"_s, quick());
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"cert_invalid"_s);
        QVERIFY(status.errorMessage.startsWith(u"The certificate saved for this device cannot be read."_s));
        QVERIFY(kvm.stand->asked.isEmpty());
        QCOMPARE(kvm.stand->notHttp, 0);
    }

    void whereWindowsVouchesForNobodyItObjectsToEveryCertificate()
    {
        // What the driver leans on for a KVM that is known by a certificate: its lines are set
        // up so that Windows has nobody to vouch for anybody, and so objects to every
        // certificate, also to one it would trust, which is the one this is tried with. The
        // driver's own look is then made for every line Qt makes, and not only for those a
        // question is waiting for.
        const VouchedFor vouched(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        MadeUpKvm kvm(tls("signed"));
        QUrl line = kvm.address();
        line.setScheme(u"wss"_s);
        line.setPath(u"/api/ws"_s);
        {
            // As Windows would have it: let in.
            QWebSocket trusting;
            QSignalSpy objections(&trusting, &QWebSocket::sslErrors);
            QSignalSpy in(&trusting, &QWebSocket::connected);
            trusting.open(line);
            QVERIFY(in.wait(10000));
            QVERIFY(objections.isEmpty());
        }
        const int linesBefore = kvm.stand->live.lines;
        QWebSocket careful;
        careful.setSslConfiguration(KvmdDevice::knownByItsCertificateAlone(careful.sslConfiguration()));
        QSignalSpy objections(&careful, &QWebSocket::sslErrors);
        QSignalSpy over(&careful, &QWebSocket::errorOccurred);
        careful.open(line);
        QVERIFY(over.wait(10000));
        QVERIFY(!objections.isEmpty());
        // Nobody said yes to it, and the asking never went out.
        QCOMPARE(kvm.stand->live.lines, linesBefore);
    }

    // The line for keyboard and mouse, as the driver hands it out.

private:
    using Console = std::unique_ptr<core::KvmdConsoleLine>;

    // Asks the driver for the line, lets the program's loop run until it has answered, and gives
    // what it handed out.
    static base::Result<Console> consoleOf(KvmdDevice& device)
    {
        std::optional<base::Result<Console>> made;
        device.openConsole([&made](base::Result<Console> line) { made.emplace(std::move(line)); });
        if (!QTest::qWaitFor([&made] { return made.has_value(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return std::move(*made);
    }

private slots:
    void theLineForKeyboardAndMouseIsHandedOutSignedInAndGoesOnlyToTheKvmItself()
    {
        const VouchedFor vouched(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        auto kvm = std::make_unique<MadeUpKvm>(tls("first"));
        KvmdDevice::Where where = kvm->where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice device(where, u"secret"_s, quick());
        // Nothing has been asked of the KVM yet: the driver signs in for the line, and asks
        // nothing else.
        base::Result<Console> made = consoleOf(device);
        QVERIFY2(made.ok(), made.ok() ? "" : made.error().message.c_str());
        const Console line = std::move(made).value();
        QVERIFY(line != nullptr);
        QCOMPARE(kvm->signIns, 1);
        QCOMPARE(kvm->stand->asked.size(), 2); // (the question asked first, and the sign-in)
        // Handed over as it is made: it opens by itself a turn later, and says when it is in.
        QVERIFY(!line->isOpen());
        const QSignalSpy opened(line.get(), &core::KvmdConsoleLine::opened);
        const QSignalSpy closed(line.get(), &core::KvmdConsoleLine::closed);
        QTRY_COMPARE(opened.count(), 1);
        QVERIFY(line->isOpen());
        QCOMPARE(kvm->stand->live.lines, 1);
        // Who asks is said as a cookie, and not in the address of the asking: nothing has said yet that the KVM is
        // GL.iNet's (theSessionGoesInTheAddressOnlyToAGlinetKvm). And this line watches nothing.
        QCOMPARE(kvm->stand->live.path, "/api/ws?stream=0"_ba);
        QCOMPARE(kvm->stand->live.headers.value("cookie"), "auth_token=pass1"_ba);
        QVERIFY(!kvm->stand->live.headers.contains("authorization"));
        QCOMPARE(line->pass(), "pass1"_ba);
        // It keeps no video awake, and nothing more was asked of the KVM for it.
        QVERIFY(!device.isKeptAwake());
        QCOMPARE(kvm->stand->asked.size(), 2);
        // The next one is made with the pass the driver has: it does not sign in for each.
        base::Result<Console> second = consoleOf(device);
        QCOMPARE(cameTo(second), u"ok"_s);
        const QSignalSpy secondOpened(second.value().get(), &core::KvmdConsoleLine::opened);
        QTRY_COMPARE(secondOpened.count(), 1);
        QCOMPARE(kvm->signIns, 1);
        QCOMPARE(kvm->stand->live.lines, 2);
        second.value()->close();

        // Something else answers at the KVM's address, with a certificate that Windows trusts.
        // The line is known by what the driver is known by: the next one hears nothing, not a
        // byte of the asking, and so not the pass.
        const quint16 port = kvm->stand->serverPort();
        kvm.reset();
        QTRY_COMPARE(closed.count(), 1);
        StandIn other([](const Asked&) { return Answered{200, "{}"_ba}; }, tls("signed"), port);
        QVERIFY(other.isListening());
        base::Result<Console> third = consoleOf(device);
        QCOMPARE(cameTo(third), u"ok"_s);
        const QSignalSpy thirdOpened(third.value().get(), &core::KvmdConsoleLine::opened);
        const QSignalSpy thirdClosed(third.value().get(), &core::KvmdConsoleLine::closed);
        QTRY_COMPARE(thirdClosed.count(), 1);
        QCOMPARE(thirdClosed.at(0).at(0).toString(), u"cert_mismatch"_s);
        QTest::qWait(300);
        QCOMPARE(thirdOpened.count(), 0);
        QCOMPARE(other.live.lines, 0);
        QVERIFY(other.asked.isEmpty());
    }

    void theSessionGoesInTheAddressOnlyToAGlinetKvm()
    {
        // GL.iNet's own page sends the session in the address of its lines to /api/ws as well as in the cookie, and
        // so does this to a KVM known to be one. Stock kvmd writes the address of every request into its log, where the
        // session would stand for whoever reads it: to it, and to a KVM not known to be GL.iNet's, the cookie alone
        // (the owner's decision of 2026-11-05 on the outside review's F6: as the web, kvm.py `_line`).
        class Open : public KvmdDevice {
        public:
            using KvmdDevice::keepAwake;
            using KvmdDevice::KvmdDevice;
        };
        MadeUpKvm kvm;
        kvm.glinet = false;
        KvmdDevice::Pace pace = quick();
        pace.aboutFreshMs = 0; // (what it is, asked at every look)
        pace.glinetHeldMs = 1000;
        pace.restAfterMs = 30'000;
        Open device(kvm.where(), u"secret"_s, pace);
        const auto lineFor = [&device, &kvm] {
            base::Result<Console> made = consoleOf(device);
            if (!made.ok()) {
                return QByteArray("no line");
            }
            const QSignalSpy opened(made.value().get(), &core::KvmdConsoleLine::opened);
            if (!QTest::qWaitFor([&opened] { return opened.count() == 1; }, 5000)) {
                return QByteArray("not let in");
            }
            // (In the cookie, whatever the KVM is.)
            const QByteArray path = kvm.stand->live.headers.value("cookie") == "auth_token=pass1"_ba
                                        ? kvm.stand->live.path
                                        : QByteArray("no cookie");
            made.value()->close();
            return path;
        };
        // Nothing said yet: the cookie alone.
        QCOMPARE(lineFor(), "/api/ws?stream=0"_ba);
        // Stock kvmd (it answered 404 where GL.iNet's firmware answers): the cookie alone, on both lines.
        QCOMPARE(lookedAt(device).model, u"v4plus"_s);
        QCOMPARE(lineFor(), "/api/ws?stream=0"_ba);
        // (Made again where its first try was not let in: askedAgainUntil; what the stand-in saw of the asking is the
        // same on every try.)
        const Waited woken = askedAgainUntil(
            [&kvm] { return kvm.stand->live.isConnected() && kvm.stand->live.path.startsWith("/api/ws?stream=1"); },
            [&device] { return device.isKeptAwake(); },
            [&device](const std::function<void(Woke)>& answered) {
                const bool kept = device.isKeptAwake();
                device.keepAwake();
                answered(kept ? Woke::nothing : Woke::maybe);
            });
        QVERIFY2(woken, qPrintable(woken.why()));
        QCOMPARE(kvm.stand->live.path, "/api/ws?stream=1"_ba);
        QCOMPARE(kvm.stand->live.headers.value("cookie"), "auth_token=pass1"_ba);
        // GL.iNet's: in both.
        kvm.glinet = true;
        QCOMPARE(lookedAt(device).model, u"RM10"_s);
        QCOMPARE(lineFor(), "/api/ws?stream=0&auth_token=pass1"_ba);
        // An answer that says neither leaves what was known.
        kvm.instead.insert("/api/upgrade/version"_ba, Answered{500, "oops"_ba});
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(lineFor(), "/api/ws?stream=0&auth_token=pass1"_ba);
        kvm.instead.insert("/api/upgrade/version"_ba, Answered{200, "[1, 2]"_ba});
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(lineFor(), "/api/ws?stream=0&auth_token=pass1"_ba);
        // Nor one that says for a moment that it has no such thing; one that goes on saying it is stock kvmd from then
        // on.
        kvm.instead.remove("/api/upgrade/version"_ba);
        kvm.glinet = false;
        QCOMPARE(lookedAt(device).model, u"RM10"_s);
        QCOMPARE(lineFor(), "/api/ws?stream=0&auth_token=pass1"_ba);
        QTest::qWait(pace.glinetHeldMs);
        QCOMPARE(lookedAt(device).model, u"v4plus"_s);
        QCOMPARE(lineFor(), "/api/ws?stream=0"_ba);
    }

    void noLineForKeyboardAndMouseIsAskedForWhereTheSignInFails()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"not it"_s, quick());
        const base::Result<Console> made = consoleOf(device);
        QVERIFY(!made.ok());
        QCOMPARE(made.error().code, std::string("auth_failed"));
        QCOMPARE(
            made.error().message,
            std::string(
                "Login rejected - check the username and password, and whether this KVM asks for a two-factor code"));
        // No line was made, and none asked for: the sign-in, and nothing after it.
        QTest::qWait(300);
        QCOMPARE(kvm.stand->live.lines, 0);
        QCOMPARE(kvm.asked("/api/ws"), 0);
        QCOMPARE(kvm.stand->asked.size(), 2); // (the question asked first, and the sign-in)
        // Nor is the refused password sent again for the next asking.
        QVERIFY(!consoleOf(device).ok());
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(kvm.stand->asked.size(), 2);
        // And a driver that has no password asks nothing at all.
        KvmdDevice bare(kvm.where(), QString(), quick());
        const base::Result<Console> none = consoleOf(bare);
        QVERIFY(!none.ok());
        QCOMPARE(none.error().code, std::string("no_password"));
        QCOMPARE(kvm.stand->asked.size(), 2);
    }

    void aPassThatWasRefusedOnALineIsForgottenWhereTheDriverIsToldAndItIsStillTheOne()
    {
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        // kvmd was started anew, and knows no pass it gave before. The driver cannot see that
        // while nothing is asked of the KVM: the line is refused, and the line is its holder's.
        kvm.passes.clear();
        kvm.stand->handsLinesOver = false; // (the asking for the line is answered as a question is)
        const auto refusedOn = [](const base::Result<Console>& made) {
            if (!made.ok()) {
                return u"no line was handed out"_s;
            }
            const QSignalSpy closed(made.value().get(), &core::KvmdConsoleLine::closed);
            return QTest::qWaitFor([&closed] { return closed.count() == 1; }, 5000) ? closed.at(0).at(0).toString()
                                                                                    : u"the line did not end"_s;
        };
        const base::Result<Console> first = consoleOf(device);
        QCOMPARE(refusedOn(first), u"auth_failed"_s);
        QCOMPARE(first.value()->pass(), "pass1"_ba);
        // Told of a pass that is not the one it holds, the driver forgets nothing: the next line
        // is asked for with the same pass, and nobody was signed in for it.
        device.passWasRefused("pass0"_ba);
        device.passWasRefused(QByteArray());
        const base::Result<Console> second = consoleOf(device);
        QCOMPARE(refusedOn(second), u"auth_failed"_s);
        QCOMPARE(second.value()->pass(), "pass1"_ba);
        QCOMPARE(kvm.signIns, 1);
        // Told which pass was refused, by whoever holds the line that ended for it: the driver
        // signs in anew for the next line, which is asked for with the new pass and let in.
        device.passWasRefused(second.value()->pass());
        kvm.stand->handsLinesOver = true;
        const base::Result<Console> third = consoleOf(device);
        QCOMPARE(cameTo(third), u"ok"_s);
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(third.value()->pass(), "pass2"_ba);
        const QSignalSpy opened(third.value().get(), &core::KvmdConsoleLine::opened);
        QTRY_COMPARE(opened.count(), 1);
        QCOMPARE(kvm.stand->live.path, "/api/ws?stream=0&auth_token=pass2"_ba);
        QCOMPARE(kvm.stand->live.headers.value("cookie"), "auth_token=pass2"_ba);
        // An older line's word that comes late takes no newer pass away.
        device.passWasRefused("pass1"_ba);
        const base::Result<Console> fourth = consoleOf(device);
        QCOMPARE(cameTo(fourth), u"ok"_s);
        QCOMPARE(fourth.value()->pass(), "pass2"_ba);
        QCOMPARE(kvm.signIns, 2);
    }

    void aPasswordGoesOnlyOnALineShownToBeUp_data()
    {
        QTest::addColumn<int>("line");
        // A line never let in: said not there within the guess, and nothing sent. The sign-in's own line let in only
        // after the guess, the question before it answered: sent once, and waited for. The line closed without a word
        // after that question, over plain HTTP: not sent, as the password goes there only on the line that question was
        // answered on (the second security review of 0.3.0, 2-C2; it went on a line of its own before), and never "not
        // there".
        QTest::newRow("never let in") << 0;
        QTest::newRow("its sign-in's line let in late") << 1;
        QTest::newRow("closed without a word") << 2;
    }

    void aPasswordGoesOnlyOnALineShownToBeUp()
    {
        // Before the sign-in, where nothing of the KVM's was heard just now: whether it signs this program in, asked
        // with nothing to sign in with, under the guess that tells a KVM that is not there (DeviceAsker::whenUp). The
        // sign-in then goes as a question that does something: never "not there" on a guess, as it may have gone out
        // and been counted before Qt says it went.
        QFETCH(const int, line);
        MadeUpKvm kvm(line == 2 ? std::nullopt : std::optional<core::testing::Tls>(tls("first")));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = line != 2;
        where.certificate = line != 2 ? sha256Of("first") : QByteArray();
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 4000; // (a TLS handshake under the address sanitizer on a busy PC)
        pace.quietMs = 3200;         // (the sign-in's own wait, two and a half times this, longer than its line's)
        if (line == 0) {
            QVERIFY(kvm.stand->letInOnlyAfter(60'000));
        } else if (line == 1) {
            // (Only the line after the question asked first: the one the sign-in goes on.)
            kvm.stand->beforeAnswer = [&kvm, slow = pace.connectWithinMs + 500, slowed = false]() mutable {
                const bool signIn = kvm.stand->asked.constLast().method == "POST";
                if (signIn || !std::exchange(slowed, true)) {
                    kvm.stand->letInOnlyAfter(signIn ? 0 : slow);
                }
            };
        } else {
            kvm.stand->closesSilently = true;
        }
        KvmdDevice device(where, u"secret"_s, pace);
        QElapsedTimer watch;
        watch.start();
        const auto who = answerTo<KvmdDevice::Identity>([&](auto done) { device.identify(std::move(done)); });
        kvm.stand->beforeAnswer = nullptr;
        if (line == 0) {
            QVERIFY(!who.ok());
            QCOMPARE(who.error().code, std::string("unreachable"));
            QVERIFY(watch.elapsed() < pace.connectWithinMs + pace.quietMs);
            QCOMPARE(kvm.signIns, 0);
            QVERIFY(!core::SignInPacing::program().standing(
                core::SignInPacing::what(u"login", where.address, where.user, u"secret"_s)));
            return;
        }
        if (line == 2) {
            QVERIFY(!who.ok());
            QCOMPARE(who.error().code, std::string("no_sign_in"));
            QCOMPARE(kvm.signIns, 0);
            QCOMPARE(kvm.stand->count("/api/auth/login"), 0);
            return;
        }
        QVERIFY2(who.ok(), who.ok() ? "" : who.error().message.c_str());
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(kvm.stand->count("/api/auth/login"), 1);
    }

    void aSecondDriverFindsTheHoldTheFirstsSignInLeftBehindItsQuestion()
    {
        // (The first question's reading.) Two drivers of one KVM (the wall's, and the Edit box's with the kept
        // password) ask their first question at once, answered a moment later; the first sends the password, which is
        // refused. The hold is looked at again just before a sign-in is counted: the second sends nothing (one strike,
        // not two).
        MadeUpKvm kvm;
        kvm.password = u"changed on the KVM"_s;
        Answered slowly = refusal(401, u"UnauthorizedError"_s);
        slowly.afterMs = 300;
        kvm.first["/api/auth/check"_ba] = {slowly, slowly};
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.quietMs = 10'000; // (their first answers are late on purpose: not how long one is waited for is looked at)
        KvmdDevice one(kvm.where(), u"secret"_s, pace);
        KvmdDevice other(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        const auto keep = [&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        };
        one.identify(keep);
        other.identify(keep);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 2, 10000);
        QCOMPARE(kvm.signIns, 1);
        // (The one that went is refused; the other waited for that no, and it is its no too.)
        QCOMPARE(codes, (QList<std::string>{"auth_failed", "auth_failed"}));
    }

    void aSecondDriverWaitsForASlowNoAndSendsNothing()
    {
        // (The pacing's reading, M1.) A sign-in can be out longer than the wait after one that came to nothing (a slow
        // controller's no came after twelve seconds; here 1.5 against 0.8): it holds every other as long as it can be
        // out. The other driver of the KVM (the wall's, while the Edit box signs in) sends the wrong password no second
        // time: it waits for that no, which is its no too.
        MadeUpKvm kvm;
        kvm.password = u"changed on the KVM"_s;
        kvm.signInAfterMs = 1500;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice one(kvm.where(), u"secret"_s, pace);
        KvmdDevice other(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        const auto keep = [&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        };
        one.identify(keep);
        QTRY_COMPARE(kvm.signIns, 1);
        QTest::qWait(pace.signInRetryMs + 200);
        QVERIFY(codes.isEmpty());
        other.identify(keep);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 2, 10000);
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(codes, (QList<std::string>{"auth_failed", "auth_failed"}));
    }

    void aSecondDriverWaitsForTheFirstsSignInAndThenSignsInItself()
    {
        // (The pacing's reading, L3.) The right password, a slow yes: the other driver, asking while it is out, is not
        // told the KVM "does not sign qKVM in" (the wall's card in error while the Edit box signs in). It waits for
        // that yes, as the web's second asker waits for the one sign-in, and then signs in itself: one at a time.
        MadeUpKvm kvm;
        kvm.signInAfterMs = 1200;
        KvmdDevice::Pace pace = quick();
        pace.pacing = std::make_shared<core::SignInPacing>();
        KvmdDevice one(kvm.where(), u"secret"_s, pace);
        KvmdDevice other(kvm.where(), u"secret"_s, pace);
        QList<std::string> codes;
        const auto keep = [&codes](const base::Result<KvmdDevice::Identity>& said) {
            codes.append(said.ok() ? std::string("ok") : said.error().code);
        };
        one.identify(keep);
        QTRY_COMPARE(kvm.signIns, 1);
        other.identify(keep);
        QTest::qWait(600);
        QVERIFY(codes.isEmpty());
        QCOMPARE(kvm.signIns, 1);
        QTRY_COMPARE_WITH_TIMEOUT(codes.size(), 2, 10000);
        QCOMPARE(codes, (QList<std::string>{"ok", "ok"}));
        QCOMPARE(kvm.signIns, 2);
    }

    void theQuestionAskedFirstAndTheSignInGoOnOneLine()
    {
        // Where the KVM keeps its lines, the sign-in goes on the very line the question before it was answered on.
        MadeUpKvm kvm;
        kvm.stand->keepsLines = true;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(cameTo(answerTo<KvmdDevice::Identity>([&](auto done) { device.identify(std::move(done)); })), u"ok"_s);
        const QList<core::testing::Asked>& asked = kvm.stand->asked;
        QVERIFY(asked.size() >= 2);
        QCOMPARE(asked.at(0).path, "/api/auth/check"_ba);
        QCOMPARE(asked.at(1).path, "/api/auth/login"_ba);
        QCOMPARE(asked.at(1).line, asked.at(0).line);
        // (The sign-in's line is its own, which can outlive the driver; what is asked after it goes on the driver's.)
        QCOMPARE(kvm.stand->lines, 2);
        for (qsizetype after = 2; after < asked.size(); ++after) {
            QVERIFY(asked.at(after).line != asked.at(0).line);
        }
    }

    void aDriverHeldToOneAddressOfItsNameAsksEverythingThere()
    {
        // T30: a driver made for an addition's one sign-in is held to the address of its name where the KVM answered
        // the probe (Where::at): the question before its sign-in, its sign-in, and every question after it go there,
        // and to no other address of the name, as to the name in every other way. "localhost" here (::1 and 127.0.0.1),
        // held to 127.0.0.2, where the KVM answers as well.
        MadeUpKvm kvm;
        const QHostAddress held(u"127.0.0.2"_s);
        QVERIFY(kvm.stand->alsoAt(held));
        const quint16 port = kvm.stand->serverPort();
        KvmdDevice::Where where = kvm.where();
        where.address.setHost(u"localhost"_s);
        where.at = held;
        KvmdDevice device(where, u"secret"_s, quick());
        QCOMPARE(cameTo(answerTo<KvmdDevice::Identity>([&](auto done) { device.identify(std::move(done)); })), u"ok"_s);
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(kvm.asked("/api/system/get_hostname"), 1);
        QStringList elsewhere;
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            if (one.at != held || one.headers.value("host") != "localhost:" + QByteArray::number(port)) {
                elsewhere.append(QString::fromLatin1(one.method + ' ' + one.path + " at ") + one.at.toString());
            }
        }
        QVERIFY2(elsewhere.isEmpty(), qPrintable(elsewhere.join(u", "_s)));
    }
};

QTEST_GUILESS_MAIN(TestKvmdDevice)
#include "test_kvmd_device.moc"
