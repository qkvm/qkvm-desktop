#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QTime>

#include <qkvm/core/quiet_hours.h>

using namespace Qt::StringLiterals;
using qkvm::core::QuietHours;

// The hours in which Windows shows no message of the alerts, and how often one reminds of what is still wrong
// (quiet_hours.h): beside the web's own answers, and as the settings' file keeps them.
class TestQuietHours : public QObject {
    Q_OBJECT

private slots:
    void theyAreOnWhereTheWebsAre_data()
    {
        QTest::addColumn<QJsonObject>("row");
        QFile file(QStringLiteral(QKVM_QUIET_HOURS_WEB));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonArray rows = QJsonDocument::fromJson(file.readAll()).array();
        QCOMPARE(rows.size(), 56);
        for (const auto& row : rows) {
            QTest::addRow("%lld to %lld, %lld days, %s", row["from"_L1].toInteger(), row["to"_L1].toInteger(),
                          static_cast<long long>(row["days"_L1].toArray().size()),
                          qPrintable(row["date"_L1].toString()))
                << row.toObject();
        }
    }

    void theyAreOnWhereTheWebsAre()
    {
        QFETCH(QJsonObject, row);
        QuietHours hours;
        hours.from = row["from"_L1].toInt();
        hours.to = row["to"_L1].toInt();
        for (const auto& day : row["days"_L1].toArray()) {
            hours.days.append(day.toString());
        }
        const QDate date = QDate::fromString(row["date"_L1].toString(), Qt::ISODate);
        QVERIFY(date.isValid());
        QJsonArray on;
        for (const auto& minute : row["looked"_L1].toArray()) {
            // (The last second of the minute: a minute is quiet whole.)
            if (hours.areOnAt(QDateTime(date, QTime(minute.toInt() / 60, minute.toInt() % 60, 59)))) {
                on.append(minute);
            }
        }
        QCOMPARE(on, row["on"_L1].toArray());
    }

    void theDaysAreKeptInTheWeeksOrderOnceEach()
    {
        QuietHours hours;
        hours = hours.withDay(u"sun"_s, true).withDay(u"tue"_s, true).withDay(u"tue"_s, true);
        QCOMPARE(hours.days, (QStringList{u"tue"_s, u"sun"_s}));
        hours = hours.withDay(u"someday"_s, true).withDay(u"mon"_s, false);
        QCOMPARE(hours.days, (QStringList{u"tue"_s, u"sun"_s}));
        QCOMPARE(hours.withDay(u"tue"_s, false).days, QStringList{u"sun"_s});
    }

    void theyAreReadAsTheyWereWritten()
    {
        for (const QuietHours& hours : {QuietHours{1320, 420, {u"mon"_s, u"fri"_s}}, QuietHours{0, 1439, {}},
                                        QuietHours{-1, -1, {u"sat"_s}}, QuietHours{}}) {
            QCOMPARE(QuietHours::readFrom(hours.written()), hours);
        }
    }

    // What cannot be read whole keeps nothing back.
    void whatIsNoneIsNoQuietHours_data()
    {
        QTest::addColumn<QByteArray>("said");
        QTest::newRow("nothing") << QByteArray(R"({})");
        QTest::newRow("a list") << QByteArray(R"([1320, 420])");
        QTest::newRow("no days") << QByteArray(R"({"from": 1320, "to": 420})");
        QTest::newRow("days that are a text") << QByteArray(R"({"from": 1320, "to": 420, "days": "mon"})");
        QTest::newRow("a day that is none") << QByteArray(R"({"from": 1320, "to": 420, "days": ["mon", "someday"]})");
        QTest::newRow("a time as a text") << QByteArray(R"({"from": "22:00", "to": 420, "days": []})");
        QTest::newRow("no whole minute") << QByteArray(R"({"from": 1320.5, "to": 420, "days": []})");
        QTest::newRow("past the day") << QByteArray(R"({"from": 1440, "to": 420, "days": []})");
        QTest::newRow("before the day") << QByteArray(R"({"from": -7, "to": 420, "days": []})");
        QTest::newRow("a start alone") << QByteArray(R"({"from": 1320, "to": -1, "days": []})");
        QTest::newRow("one minute twice") << QByteArray(R"({"from": 1320, "to": 1320, "days": []})");
    }

    void whatIsNoneIsNoQuietHours()
    {
        QFETCH(QByteArray, said);
        const QJsonDocument document = QJsonDocument::fromJson(said);
        QVERIFY(!document.isNull());
        const QuietHours hours =
            QuietHours::readFrom(document.isArray() ? QJsonValue(document.array()) : QJsonValue(document.object()));
        QCOMPARE(hours, QuietHours{});
        QVERIFY(!hours.areOnAt(QDateTime(QDate(2026, 12, 21), QTime(23, 0))));
    }

    void aReminderComesAfterOneOfTheWebsTimesOrNever()
    {
        for (const int minutes : qkvm::core::reminderMinutes) {
            QCOMPARE(qkvm::core::reminderFrom(minutes), minutes);
        }
        for (const qint64 minutes : {qint64{-30}, qint64{1}, qint64{31}, qint64{1441}, (qint64{1} << 32) + 30}) {
            QCOMPARE(qkvm::core::reminderFrom(minutes), 0);
        }
    }
};

QTEST_GUILESS_MAIN(TestQuietHours)
#include "test_quiet_hours.moc"
