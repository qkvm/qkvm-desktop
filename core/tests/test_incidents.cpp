#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/core/incidents.h>

using namespace Qt::StringLiterals;
using qkvm::core::Incidents;

class TestIncidents : public QObject {
    Q_OBJECT
private slots:
    void malformedStoredFieldsArePreservedInsteadOfBecomingActiveIncidents_data()
    {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("invalid-close") << u"closed"_s << QJsonValue(u"not a date"_s);
        QTest::newRow("wrong-name-type") << u"name"_s << QJsonValue(123);
    }
    void malformedStoredFieldsArePreservedInsteadOfBecomingActiveIncidents()
    {
        QFETCH(QString, field);
        QFETCH(QJsonValue, value);
        QTemporaryDir dir;
        const QString path = dir.filePath(u"history"_s);
        {
            Incidents history(path);
            history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, u"offline"_s}});
            history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, u"offline"_s}});
            QVERIFY(history.flush());
        }
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        QJsonArray entries = root[u"entries"_s].toArray();
        QJsonObject entry = entries[0].toObject();
        entry[field] = value;
        entries[0] = entry;
        root[u"entries"_s] = entries;
        const QByteArray malformed = QJsonDocument(root).toJson();
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(malformed), malformed.size());
        file.close();
        Incidents restored(path);
        QVERIFY(restored.damaged());
        QVERIFY(restored.entries(u"pc"_s).isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), malformed);
    }

    void settledEpisodesAreAcknowledgedAndRecoveredAcrossRestarts()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(u"incidents.json"_s);
        QDateTime now = QDateTime::fromString(u"2026-01-01T12:00:00Z"_s, Qt::ISODate);
        QString id;
        {
            Incidents history(file, [&] { return now; });
            history.begin(u"pc"_s);
            const auto see = [&](const QString& state) {
                return history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, state}});
            };
            QVERIFY(see(u"online"_s).isEmpty());
            QVERIFY(see(u"online"_s).isEmpty());
            QVERIFY(see(u"offline"_s).isEmpty());
            QVERIFY(see(u"connecting"_s).isEmpty());
            QVERIFY(see(u"offline"_s).isEmpty());
            QCOMPARE(see(u"offline"_s).size(), 1);
            QCOMPARE(history.entries(u"pc"_s).size(), 1);
            id = history.entries(u"pc"_s).front().id;
            QVERIFY(history.acknowledge(u"pc"_s, id));
            QVERIFY(!history.acknowledge(u"other"_s, id));
            QVERIFY(history.flush());
        }
        Incidents history(file, [&] { return now; });
        history.begin(u"pc"_s);
        QCOMPARE(history.entries(u"pc"_s).front().id, id);
        QVERIFY(history.entries(u"pc"_s).front().acknowledged);
        QCOMPARE(history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, u"offline"_s}}).size(), 0);
        now = now.addSecs(5);
        history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, u"auth"_s}});
        QCOMPARE(history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, u"auth"_s}}).size(), 1);
        QVERIFY(!history.entries(u"pc"_s).front().acknowledged);
        QCOMPARE(history.entries(u"pc"_s).front().id, id);
        history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, u"online"_s}});
        QCOMPARE(history.observe(u"pc"_s, {{u"one"_s, u"Test machine"_s, u"online"_s}}).size(), 1);
        QVERIFY(history.entries(u"pc"_s).front().closed.isValid());
        QVERIFY(!history.entries(u"pc"_s).front().removed);
        QVERIFY(history.flush());
        Incidents restored(file, [&] { return now; });
        QVERIFY(restored.entries(u"pc"_s).front().closed.isValid());
    }

    // (0.6.0) A KVM that is signed out and needs a two-factor code is in the state of a refused login, and is told
    // apart from one by a word beside it: in what is told, reminded of and listed, and in the file, where it stands
    // only where it is so (a program before 0.6.0 reads its history whole, and a refused login there). The same trouble
    // with the other reason is listed anew and told to nobody a second time.
    void aLoginThatNeedsACodeIsToldApartFromARefusedOneAndKept()
    {
        const QTemporaryDir dir;
        const QString path = dir.filePath(u"history"_s);
        QDateTime now = QDateTime::fromString(u"2026-12-22T12:00:00Z"_s, Qt::ISODate);
        const auto inTheFile = [&path] {
            QFile file(path);
            return file.open(QIODevice::ReadOnly)
                       ? QJsonDocument::fromJson(file.readAll()).object()[u"entries"_s].toArray()[0].toObject()
                       : QJsonObject();
        };
        {
            Incidents history(path, [&now] { return now; });
            history.begin(u"pc"_s);
            const auto see = [&history](const QString& state, bool needsACode = false) {
                return history.observe(u"pc"_s, {{u"one"_s, u"Rack KVM"_s, state, needsACode}});
            };
            see(u"online"_s);
            see(u"online"_s);
            QVERIFY(see(u"auth"_s, true).isEmpty());
            const QList<Incidents::Change> told = see(u"auth"_s, true);
            QCOMPARE(told.size(), 1);
            QCOMPARE(told.front().state, u"auth"_s);
            QVERIFY(told.front().needsACode);
            QCOMPARE(history.entries(u"pc"_s).size(), 1);
            QVERIFY(history.entries(u"pc"_s).front().needsACode);
            QVERIFY(history.flush());
            QCOMPARE(inTheFile()[u"state"_s].toString(), u"auth"_s);
            QCOMPARE(inTheFile()[u"code"_s].toString(), u"code_needed"_s);
            // Reminded of as what it is.
            now = now.addSecs(7200);
            QVERIFY(see(u"auth"_s, true).isEmpty());
            const QList<Incidents::Reminder> due = history.remindersDue(u"pc"_s, {.quiet = false, .remindAfter = 60});
            QCOMPARE(due.size(), 1);
            QVERIFY(due.front().needsACode);
            // Its password is refused now, with the switch off: the same trouble, listed as what it is, told to nobody.
            QVERIFY(see(u"auth"_s).isEmpty());
            QVERIFY(see(u"auth"_s).isEmpty());
            QCOMPARE(history.entries(u"pc"_s).size(), 1);
            QVERIFY(!history.entries(u"pc"_s).front().needsACode);
            QVERIFY(history.flush());
            QVERIFY(!inTheFile().contains(u"code"_s));
            // And back.
            QVERIFY(see(u"auth"_s, true).isEmpty());
            QVERIFY(history.flush());
        }
        Incidents history(path, [&now] { return now; });
        QVERIFY(!history.damaged());
        QCOMPARE(history.entries(u"pc"_s).size(), 1);
        QVERIFY(history.entries(u"pc"_s).front().needsACode);
        // Over: the entry that closed says what it was, and the end of it is no such thing.
        history.begin(u"pc"_s);
        now = now.addSecs(300);
        history.observe(u"pc"_s, {{u"one"_s, u"Rack KVM"_s, u"online"_s}});
        const QList<Incidents::Change> over = history.observe(u"pc"_s, {{u"one"_s, u"Rack KVM"_s, u"online"_s}});
        QCOMPARE(over.size(), 1);
        QVERIFY(!over.front().needsACode);
        QVERIFY(history.entries(u"pc"_s).front().closed.isValid());
    }

    // The word for it is of a refused login alone, and one this program does not know (a later one's) leaves the entry
    // as its state says: the history is read whole either way.
    void aReasonThatIsNotKnownLeavesTheHistoryAsItIs_data()
    {
        QTest::addColumn<QString>("state");
        QTest::addColumn<QJsonValue>("code");
        QTest::newRow("a word of a later program") << u"auth"_s << QJsonValue(u"a_later_word"_s);
        QTest::newRow("no word at all") << u"auth"_s << QJsonValue(7);
        QTest::newRow("on another state") << u"offline"_s << QJsonValue(u"code_needed"_s);
    }
    void aReasonThatIsNotKnownLeavesTheHistoryAsItIs()
    {
        QFETCH(const QString, state);
        QFETCH(const QJsonValue, code);
        const QTemporaryDir dir;
        const QString path = dir.filePath(u"history"_s);
        {
            Incidents history(path);
            history.observe(u"pc"_s, {{u"one"_s, u"Rack KVM"_s, state}});
            history.observe(u"pc"_s, {{u"one"_s, u"Rack KVM"_s, state}});
            QVERIFY(history.flush());
        }
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        QJsonArray entries = root[u"entries"_s].toArray();
        QCOMPARE(entries.size(), 1);
        QJsonObject entry = entries[0].toObject();
        entry[u"code"_s] = code;
        entries[0] = entry;
        root[u"entries"_s] = entries;
        const QByteArray written = QJsonDocument(root).toJson();
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(written), written.size());
        file.close();
        const Incidents restored(path);
        QVERIFY(!restored.damaged());
        QCOMPARE(restored.entries(u"pc"_s).size(), 1);
        QCOMPARE(restored.entries(u"pc"_s).front().state, state);
        QVERIFY(!restored.entries(u"pc"_s).front().needsACode);
    }

    void restartGraceAndFirstObservationsDoNotFloodNotifications()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        const QString file = dir.filePath(u"history"_s);
        {
            Incidents history(file, [&] { return now; });
            for (int i = 0; i < 2; ++i)
                history.observe(u"pc"_s, {{u"a"_s, u"A"_s, u"online"_s}});
            QVERIFY(history.flush());
        }
        Incidents history(file, [&] { return now; });
        history.begin(u"pc"_s);
        for (int i = 0; i < 4; ++i)
            QVERIFY(history.observe(u"pc"_s, {{u"a"_s, u"A"_s, u"offline"_s}}).isEmpty());
        QVERIFY(history.entries(u"pc"_s).isEmpty());
        now = now.addSecs(121);
        QVERIFY(history.observe(u"pc"_s, {{u"a"_s, u"A"_s, u"offline"_s}}).isEmpty());
        QCOMPARE(history.observe(u"pc"_s, {{u"a"_s, u"A"_s, u"offline"_s}}).size(), 1);
        for (int i = 0; i < 2; ++i)
            QVERIFY(history.observe(u"server"_s, {{u"a"_s, u"A"_s, u"auth"_s}}).isEmpty());
        QCOMPARE(history.entries(u"server"_s).size(), 1);
        QCOMPARE(history.entries(u"pc"_s).size(), 1);
    }

    void maintenanceRecordsHistoryAndReportsOnlyTheNetChange()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        const auto settled = [&](const QString& state) {
            history.observe(u"pc"_s, {{u"one"_s, u"One"_s, state}});
            return history.observe(u"pc"_s, {{u"one"_s, u"One"_s, state}});
        };
        settled(u"online"_s);
        history.pause(u"pc"_s, {}, true);
        QVERIFY(settled(u"offline"_s).isEmpty());
        QVERIFY(settled(u"online"_s).isEmpty());
        history.pause(u"pc"_s, {}, false);
        QVERIFY(settled(u"online"_s).isEmpty());
        QCOMPARE(history.entries(u"pc"_s).size(), 1);
        history.pause(u"pc"_s, u"one"_s, true);
        QVERIFY(settled(u"error"_s).isEmpty());
        QVERIFY(history.flush());
        Incidents restored(dir.filePath(u"history"_s), [&] { return now; });
        restored.begin(u"pc"_s);
        QVERIFY(restored.pausedUntil(u"pc"_s, u"one"_s) > now);
        now = now.addSecs(3601);
        QCOMPARE(restored.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"error"_s}}).size(), 1);
        QVERIFY(restored.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"error"_s}}).isEmpty());
    }

    // Within quiet hours nothing is told, and everything recorded; when they end, what is not as it was before them is
    // told, once, also by the program started again meanwhile.
    void quietHoursRecordHistoryAndTellOnlyTheNetChangeWhenTheyEnd()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        const Incidents::Telling quiet{.quiet = true, .remindAfter = 0};
        const auto look = [](Incidents& history, const QString& one, const QString& two,
                             const Incidents::Telling& how) {
            const QList<Incidents::Observation> seen{{u"one"_s, u"One"_s, one}, {u"two"_s, u"Two"_s, two}};
            const auto first = history.observe(u"pc"_s, seen, how);
            return first + history.observe(u"pc"_s, seen, how);
        };
        {
            Incidents history(dir.filePath(u"history"_s), [&] { return now; });
            QVERIFY(look(history, u"online"_s, u"online"_s, {}).isEmpty());
            QVERIFY(look(history, u"offline"_s, u"offline"_s, quiet).isEmpty());
            QCOMPARE(history.entries(u"pc"_s).size(), 2);
            // One put right within them is nobody's news.
            QVERIFY(look(history, u"error"_s, u"online"_s, quiet).isEmpty());
            QVERIFY(history.flush());
        }
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        QVERIFY(look(history, u"error"_s, u"online"_s, quiet).isEmpty());
        const auto told = look(history, u"error"_s, u"online"_s, {});
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.front().key, u"one"_s);
        QCOMPARE(told.front().state, u"error"_s);
        QVERIFY(look(history, u"error"_s, u"online"_s, {}).isEmpty());
        // Held by a pause as well: told once neither holds it.
        QVERIFY(look(history, u"online"_s, u"online"_s, quiet).isEmpty());
        history.pause(u"pc"_s, {}, true);
        QVERIFY(look(history, u"online"_s, u"online"_s, {}).isEmpty());
        now = now.addSecs(3601);
        QVERIFY(look(history, u"online"_s, u"online"_s, quiet).isEmpty());
        QCOMPARE(look(history, u"online"_s, u"online"_s, {}).size(), 1);
    }

    // A trouble that was told is reminded of while it lasts, each time after as long as was chosen; not while it is
    // paused or within quiet hours, and not what no look sees.
    void aTroubleThatWasToldIsRemindedOfWhileItLasts()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        const Incidents::Telling hourly{.quiet = false, .remindAfter = 60};
        const Incidents::Telling quiet{.quiet = true, .remindAfter = 60};
        const auto look = [&history](const QString& state, const Incidents::Telling& how) {
            const QList<Incidents::Observation> seen{{u"one"_s, u"One"_s, state}, {u"two"_s, u"Two"_s, u"online"_s}};
            const auto first = history.observe(u"pc"_s, seen, how);
            return (first + history.observe(u"pc"_s, seen, how)).size();
        };
        const auto due = [&history](const Incidents::Telling& how) { return history.remindersDue(u"pc"_s, how); };
        QCOMPARE(look(u"online"_s, hourly), 0);
        QCOMPARE(look(u"offline"_s, hourly), 1);
        const QDateTime wentOff = now;
        now = now.addSecs(3599);
        QVERIFY(due(hourly).isEmpty());
        now = now.addSecs(1);
        // (Never, where none is chosen; and another scope's are its own.)
        QVERIFY(due({}).isEmpty());
        QVERIFY(history.remindersDue(u"server"_s, hourly).isEmpty());
        QVERIFY(due(quiet).isEmpty());
        const auto first = due(hourly);
        QCOMPARE(first.size(), 1);
        QCOMPARE(first.front().key, u"one"_s);
        QCOMPARE(first.front().name, u"One"_s);
        QCOMPARE(first.front().state, u"offline"_s);
        QCOMPARE(first.front().opened, wentOff);
        QVERIFY(due(hourly).isEmpty());
        // Another trouble of it, told: from then on, and since the first.
        now = now.addSecs(1800);
        QCOMPARE(look(u"auth"_s, hourly), 1);
        now = now.addSecs(1800);
        QVERIFY(due(hourly).isEmpty());
        now = now.addSecs(1800);
        QCOMPARE(due(hourly).value(0).opened, wentOff);
        // Paused, all of them or it alone: none, and one as soon as that is over.
        now = now.addSecs(3600);
        history.pause(u"pc"_s, {}, true);
        QVERIFY(due(hourly).isEmpty());
        history.pause(u"pc"_s, {}, false);
        history.pause(u"pc"_s, u"one"_s, true);
        QVERIFY(due(hourly).isEmpty());
        history.pause(u"pc"_s, u"one"_s, false);
        QCOMPARE(due(hourly).size(), 1);
        // Not seen by the last look (its server does not answer): none until it is seen so again.
        now = now.addSecs(3600);
        history.observe(u"pc"_s, {{u"two"_s, u"Two"_s, u"online"_s}}, hourly);
        QVERIFY(due(hourly).isEmpty());
        QCOMPARE(look(u"auth"_s, hourly), 0);
        QCOMPARE(due(hourly).size(), 1);
        // Over: none any more, and none of what is no trouble a reminder is of.
        QCOMPARE(look(u"online"_s, hourly), 1);
        now = now.addSecs(7200);
        QVERIFY(due(hourly).isEmpty());
        QCOMPARE(look(u"health-warning"_s, hourly), 1);
        now = now.addSecs(7200);
        QVERIFY(due(hourly).isEmpty());
    }

    // What was never told is not reminded of: a trouble that was there as the program first looked, and one within
    // quiet hours until they end, when it is told.
    void onlyWhatWasToldIsRemindedOf()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        const Incidents::Telling open{.quiet = false, .remindAfter = 30};
        const Incidents::Telling quiet{.quiet = true, .remindAfter = 30};
        const auto look = [&history](const QString& one, const QString& two, const Incidents::Telling& how) {
            const QList<Incidents::Observation> seen{{u"one"_s, u"One"_s, one}, {u"two"_s, u"Two"_s, two}};
            const auto first = history.observe(u"pc"_s, seen, how);
            return (first + history.observe(u"pc"_s, seen, how)).size();
        };
        QCOMPARE(look(u"offline"_s, u"online"_s, open), 0);
        now = now.addSecs(7200);
        QVERIFY(history.remindersDue(u"pc"_s, open).isEmpty());
        QCOMPARE(look(u"offline"_s, u"offline"_s, quiet), 0);
        now = now.addSecs(7200);
        QVERIFY(history.remindersDue(u"pc"_s, open).isEmpty());
        QCOMPARE(look(u"offline"_s, u"offline"_s, open), 1);
        QVERIFY(history.remindersDue(u"pc"_s, open).isEmpty());
        now = now.addSecs(1800);
        const auto due = history.remindersDue(u"pc"_s, open);
        QCOMPARE(due.size(), 1);
        QCOMPARE(due.front().key, u"two"_s);
    }

    void aScreenWatchKeepsToQuietHoursAndPauses_data()
    {
        QTest::addColumn<bool>("paused");
        QTest::addColumn<bool>("itsKvm");
        QTest::newRow("quiet hours") << false << false;
        QTest::newRow("all paused") << true << false;
        QTest::newRow("its KVM paused") << true << true;
    }

    // A screen watch that goes off while nothing is told is not told, nor is its end; the end of one told before is
    // told when that is over, where the screen is back still; and one that is dark again by then is known to be.
    void aScreenWatchKeepsToQuietHoursAndPauses()
    {
        QFETCH(bool, paused);
        QFETCH(bool, itsKvm);
        QTemporaryDir dir;
        Incidents history(dir.filePath(u"history"_s));
        for (int looks = 0; looks < 2; ++looks) {
            history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"online"_s}});
        }
        Incidents::Telling how;
        const auto hold = [&](bool on) {
            if (paused) {
                history.pause(u"pc"_s, itsKvm ? u"one"_s : QString(), on);
            } else {
                how.quiet = on;
            }
        };
        const auto alert = [&](bool back) {
            return history.screenAlert(u"pc"_s, u"one"_s, u"One"_s, u"no_signal"_s, back, 5, how);
        };
        const auto ends = [&] { return history.endsToTell(u"pc"_s, how); };
        // Off and over within them; and off within them, over after.
        hold(true);
        QVERIFY(!alert(false));
        QCOMPARE(history.entries(u"pc"_s).size(), 1);
        QVERIFY(!alert(true));
        QVERIFY(!alert(false));
        hold(false);
        QVERIFY(ends().isEmpty());
        QVERIFY(!alert(true));
        QVERIFY(ends().isEmpty());
        // Told before them, over within them: told once, after.
        QVERIFY(alert(false));
        hold(true);
        QVERIFY(!alert(true));
        QVERIFY(ends().isEmpty());
        hold(false);
        const auto told = ends();
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.front().key, u"one"_s);
        QCOMPARE(told.front().name, u"One"_s);
        QCOMPARE(told.front().state, u"screen-no_signal"_s);
        QVERIFY(ends().isEmpty());
        // Over within them and off again: it is known to be dark, and its end is told as it comes.
        QVERIFY(alert(false));
        hold(true);
        QVERIFY(!alert(true));
        QVERIFY(!alert(false));
        hold(false);
        QVERIFY(ends().isEmpty());
        QVERIFY(alert(true));
        QVERIFY(ends().isEmpty());
    }

    void aScreenDarkPastAHoldIsSurfaced_data()
    {
        QTest::addColumn<bool>("paused");
        QTest::addColumn<bool>("itsKvm");
        QTest::newRow("quiet hours") << false << false;
        QTest::newRow("all paused") << true << false;
        QTest::newRow("its KVM paused") << true << true;
    }

    // A screen that goes dark within a pause or the quiet hours and is dark still when they end is told then, once, as
    // its start would have been, and reminded of after as a dark screen is. (The 0.5.0 review found that only its end
    // had been kept and replayed, not its start: the device path does both in observe.)
    void aScreenDarkPastAHoldIsSurfaced()
    {
        QFETCH(bool, paused);
        QFETCH(bool, itsKvm);
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        for (int looks = 0; looks < 2; ++looks) {
            history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"online"_s}});
        }
        Incidents::Telling how{.quiet = false, .remindAfter = 30};
        const auto hold = [&](bool on) {
            if (paused) {
                history.pause(u"pc"_s, itsKvm ? u"one"_s : QString(), on);
            } else {
                how.quiet = on;
            }
        };
        const auto starts = [&] { return history.startsToTell(u"pc"_s, how); };
        // Dark within the hold: not told, and not surfaced while the hold stands.
        hold(true);
        QVERIFY(!history.screenAlert(u"pc"_s, u"one"_s, u"One"_s, u"no_signal"_s, false, 5, how));
        QVERIFY(starts().isEmpty());
        // The hold ends with the screen dark still: the start is surfaced once, under the KVM's key, with its wait.
        hold(false);
        const auto told = starts();
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.front().key, u"one"_s);
        QCOMPARE(told.front().name, u"One"_s);
        QCOMPARE(told.front().state, u"screen-no_signal"_s);
        QCOMPARE(told.front().minutes, 5);
        QVERIFY(starts().isEmpty());
        // Having been told, it is reminded of as a dark screen is.
        now = now.addSecs(1800);
        const auto due = history.remindersDue(u"pc"_s, how);
        QCOMPARE(due.size(), 1);
        QCOMPARE(due.front().state, u"screen-no_signal"_s);
    }

    // An "unchanged" dark-past-quiet is surfaced once but, like a told one, not reminded of; a screen back before the
    // quiet ended is never surfaced.
    void anUnchangedScreenIsSurfacedButNotRemindedAndARecoveredOneIsNot()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        for (int looks = 0; looks < 2; ++looks) {
            history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"online"_s}, {u"two"_s, u"Two"_s, u"online"_s}});
        }
        Incidents::Telling quiet{.quiet = true, .remindAfter = 30};
        Incidents::Telling open{.quiet = false, .remindAfter = 30};
        // "one" goes unchanged within quiet; "two" goes dark within quiet and comes back within it.
        QVERIFY(!history.screenAlert(u"pc"_s, u"one"_s, u"One"_s, u"unchanged"_s, false, 15, quiet));
        QVERIFY(!history.screenAlert(u"pc"_s, u"two"_s, u"Two"_s, u"no_signal"_s, false, 5, quiet));
        QVERIFY(!history.screenAlert(u"pc"_s, u"two"_s, u"Two"_s, u"no_signal"_s, true, 5, quiet));
        // Quiet ends: only "one" is still dark, surfaced once; "two" recovered within quiet, never surfaced.
        const auto told = history.startsToTell(u"pc"_s, open);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.front().key, u"one"_s);
        QCOMPARE(told.front().state, u"screen-unchanged"_s);
        QVERIFY(history.startsToTell(u"pc"_s, open).isEmpty());
        // An "unchanged" is not reminded of, told or not.
        now = now.addSecs(1800);
        QVERIFY(history.remindersDue(u"pc"_s, open).isEmpty());
    }

    // A screen dark for its minutes is reminded of as a KVM without a picture is; one that does not change is not; and
    // of a KVM that is offline by then, that is said and no more.
    void aDarkScreenIsRemindedOfAndAStillOneIsNot()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        const Incidents::Telling how{.quiet = false, .remindAfter = 30};
        const auto look = [&](const QString& state) {
            const QList<Incidents::Observation> seen{{u"one"_s, u"One"_s, state}};
            history.observe(u"pc"_s, seen, how);
            history.observe(u"pc"_s, seen, how);
        };
        look(u"online"_s);
        QVERIFY(history.screenAlert(u"pc"_s, u"one"_s, u"One"_s, u"no_signal"_s, false, 5, how));
        QVERIFY(history.screenAlert(u"pc"_s, u"one"_s, u"One"_s, u"unchanged"_s, false, 15, how));
        now = now.addSecs(1800);
        const auto due = history.remindersDue(u"pc"_s, how);
        QCOMPARE(due.size(), 1);
        QCOMPARE(due.front().key, u"one"_s);
        QCOMPARE(due.front().state, u"screen-no_signal"_s);
        QCOMPARE(due.front().minutes, 5);
        look(u"offline"_s);
        now = now.addSecs(1800);
        const auto offline = history.remindersDue(u"pc"_s, how);
        QCOMPARE(offline.size(), 1);
        QCOMPARE(offline.front().state, u"offline"_s);
        look(u"online"_s);
        QVERIFY(history.screenAlert(u"pc"_s, u"one"_s, u"One"_s, u"no_signal"_s, true, 5, how));
        now = now.addSecs(7200);
        QVERIFY(history.remindersDue(u"pc"_s, how).isEmpty());
    }

    void duplicateAndMissingSamplesDoNotCountAsConsecutiveLooks()
    {
        QTemporaryDir dir;
        Incidents history(dir.filePath(u"history"_s));
        const Incidents::Observation bad{u"one"_s, u"One"_s, u"offline"_s};
        history.observe(u"pc"_s, {bad, bad});
        QVERIFY(history.entries(u"pc"_s).isEmpty());
        history.observe(u"pc"_s, {});
        history.observe(u"pc"_s, {bad});
        QVERIFY(history.entries(u"pc"_s).isEmpty());
        history.observe(u"pc"_s, {bad});
        QCOMPARE(history.entries(u"pc"_s).size(), 1);
        history.reconcile(u"pc"_s, {});
        QVERIFY(history.entries(u"pc"_s).front().removed);
        QVERIFY(history.entries(u"pc"_s).front().closed.isValid());
    }

    void corruptHistoryIsPreservedUntilAnExplicitBackupAndRestart()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(u"history"_s);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not json");
        file.close();
        Incidents history(path);
        QVERIFY(history.damaged());
        history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"offline"_s}});
        history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"offline"_s}});
        QVERIFY(!history.flush());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("not json"));
        file.close();
        QVERIFY(history.repair());
        QCOMPARE(QDir(dir.path()).entryList({u"history.damaged-*"_s}, QDir::Files).size(), 1);
        Incidents restored(path);
        QVERIFY(!restored.damaged());
        QCOMPARE(restored.entries(u"pc"_s).size(), 1);
    }

    void failedSavingIsVisibleAndCanBeRetriedWithoutLosingEpisodes()
    {
        QTemporaryDir dir;
        QFile blocking(dir.filePath(u"folder"_s));
        QVERIFY(blocking.open(QIODevice::WriteOnly));
        blocking.close();
        Incidents history(dir.filePath(u"folder/history"_s));
        history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"offline"_s}});
        history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"offline"_s}});
        QVERIFY(!history.flush());
        QVERIFY(!history.problem().isEmpty());
        QVERIFY(blocking.remove());
        QVERIFY(history.flush());
        QVERIFY(history.problem().isEmpty());
        Incidents restored(dir.filePath(u"folder/history"_s));
        QCOMPARE(restored.entries(u"pc"_s).size(), 1);
    }

    void closedHistoryIsBoundedWithoutEvictingAnActiveIncident()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        Incidents history(dir.filePath(u"history"_s), [&] { return now; });
        for (int i = 0; i < Incidents::mostClosed + 3; ++i) {
            now = now.addSecs(1);
            for (int j = 0; j < 2; ++j)
                history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"offline"_s}, {u"active"_s, u"Active"_s, u"error"_s}});
            for (int j = 0; j < 2; ++j)
                history.observe(u"pc"_s, {{u"one"_s, u"One"_s, u"online"_s}, {u"active"_s, u"Active"_s, u"error"_s}});
        }
        QCOMPARE(history.entries(u"pc"_s).size(), Incidents::mostClosed + 1);
        QVERIFY(!history.entries(u"pc"_s).front().closed.isValid());
        QVERIFY(history.flush());
    }
};
QTEST_GUILESS_MAIN(TestIncidents)
#include "test_incidents.moc"
