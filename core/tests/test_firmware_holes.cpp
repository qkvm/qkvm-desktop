#include <algorithm>
#include <set>
#include <utility>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/core/firmware_holes.h>
#include <qkvm/core/server_types.h>

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::FirmwareHoles;
using core::FirmwareWarning;

namespace {

// A file of one family and one hole, as small as one can be, for what is changed in it. (An address is put in by
// itself: moc takes two slashes in a raw text for a comment, and an odd number of quotes in one for an open text.)
const QByteArray address = "https://example.com/one";
const QByteArray small = QByteArray(R"({
  "format": 1,
  "read": "2026-12-22",
  "families": {
    "acme": {
      "name": "Acme", "kind": "kvmd", "model_starts": ["Box "],
      "version": {"start": "V", "numbers": 3, "builds": [" release"], "early": [" beta"]},
      "update": "Update it."
    }
  },
  "holes": [
    {
      "id": "acme-1",
      "says": "It could be opened.",
      "first": "Look at it first.",
      "known_as": ["CVE-2026-1"],
      "sources": ["ADDRESS"],
      "affected": [
        {"family": "acme", "models": ["Box 1"], "from": "1.2.0", "before": "1.4.0", "fixed": "1.4.1", "fixed_says": "1.4.1 or so"}
      ]
    }
  ]
})")
                             .replace("ADDRESS", address);

QByteArray with(const QByteArray& what, const QByteArray& instead)
{
    Q_ASSERT(small.count(what) == 1);
    QByteArray changed = small;
    return changed.replace(what, instead);
}

QByteArray bytesOf(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// The same with other holes: one for each of these rows, a, b and so on, all of the one family.
FirmwareHoles holesWith(const QByteArrayList& rows, const QByteArray& file = small)
{
    QByteArrayList holes;
    for (const QByteArray& row : rows) {
        holes.append(QByteArray(R"({"id": "ID", "says": "One.", "known_as": [], "sources": ["ADDRESS"],
            "affected": [{"family": "acme", "models": ["Box 1"], ROW}]})")
                         .replace("ID", QByteArray(1, static_cast<char>('a' + holes.size())))
                         .replace("ADDRESS", address)
                         .replace("ROW", row));
    }
    const base::Result<FirmwareHoles> read =
        FirmwareHoles::read(file.left(file.indexOf("\"holes\": [")) + "\"holes\": [" + holes.join(',') + "]}");
    return read ? read.value() : FirmwareHoles();
}

QStringList idsOf(const std::optional<FirmwareWarning>& told)
{
    QStringList ids;
    if (told) {
        for (const core::FirmwareHole& hole : told->holes) {
            ids.append(hole.id);
        }
    }
    return ids;
}

// What was told; where nothing was, a warning none is, so that nothing is taken for one of empty words.
FirmwareWarning toldOf(const std::optional<FirmwareWarning>& told)
{
    const QString nothing = u"(nothing was told)"_s;
    return told.value_or(FirmwareWarning{nothing, nothing, {{nothing, nothing, nothing, {nothing}, QUrl(nothing)}}});
}

core::FirmwareHole firstOf(const std::optional<FirmwareWarning>& told)
{
    return toldOf(told).holes.value(0);
}

// What a server says of a machine's firmware, with one member of it changed; or, without a value, left out.
QJsonObject saidWith(const QString& member, const std::optional<QJsonValue>& value)
{
    QJsonObject said{{u"update_to"_s, u"1.10.3"_s},
                     {u"how"_s, u"Install it."_s},
                     {u"holes"_s, QJsonArray{QJsonObject{{u"id"_s, u"one"_s},
                                                         {u"says"_s, u"It could be opened."_s},
                                                         {u"first"_s, u"Look at it first."_s},
                                                         {u"known_as"_s, QJsonArray{u"CVE-2026-1"_s}},
                                                         {u"source"_s, u"https://example.com/one"_s}}}}};
    if (value) {
        said[member] = *value;
    } else {
        said.remove(member);
    }
    return said;
}

QJsonObject holeWith(const QString& member, const QJsonValue& value)
{
    QJsonObject hole = saidWith({}, QJsonValue())[u"holes"_s][0].toObject();
    hole[member] = value;
    return saidWith(u"holes"_s, QJsonArray{hole});
}

} // namespace

// What is told of a device that runs firmware with publicly known holes (firmware_holes.h): the web's own file, its own
// rows of devices and what is told of each, and what neither may bring about.
class TestFirmwareHoles : public QObject {
    Q_OBJECT

private slots:
    // The file in the program is the web's, byte for byte as it lies in data/, and nothing in it is refused.
    void theProgramShipsTheWebsFile()
    {
        const QByteArray shipped = bytesOf(u":/qkvm/firmware_holes.json"_s);
        QVERIFY(!shipped.isEmpty());
        QCOMPARE(shipped, bytesOf(QStringLiteral(QKVM_FIRMWARE_HOLES)));
        const base::Result<FirmwareHoles> read = FirmwareHoles::read(shipped);
        QVERIFY2(read.ok(), read ? "" : read.error().message.c_str());
        QVERIFY(!read.value().isEmpty());
        QCOMPARE(FirmwareHoles::shipped().day(), read.value().day());
        QVERIFY(!FirmwareHoles::shipped().isEmpty());
        // The rows below are of this very file.
        const QJsonObject rows = QJsonDocument::fromJson(bytesOf(QStringLiteral(QKVM_FIRMWARE_VECTORS))).object();
        QCOMPARE(rows["for_file"_L1]["format"_L1].toInt(), 1);
        QCOMPARE(rows["for_file"_L1]["read"_L1].toString(), read.value().day());
    }

    // The hole that says what comes before an update is known by the number it was given since.
    void theHoleOfNovemberIsKnownByItsNumber()
    {
        const std::optional<FirmwareWarning> told =
            FirmwareHoles::shipped().of(u"kvmd"_s, u"RM1"_s, u"V1.8.2 release1"_s);
        QVERIFY(told.has_value());
        const FirmwareWarning warning = told.value_or(FirmwareWarning{});
        int found = 0;
        for (const auto& hole : warning.holes) {
            if (!hole.first.isEmpty()) {
                QCOMPARE(hole.knownAs, QStringList{u"CVE-2026-156900"_s});
                ++found;
            }
        }
        QCOMPARE(found, 1);
    }

    // The web's rows, every one: which holes are told of a device, in which order, and what it is to be updated to.
    void eachDeviceIsToldWhatTheWebTells_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("model");
        QTest::addColumn<QString>("version");
        QTest::addColumn<QStringList>("holes");
        QTest::addColumn<QString>("updateTo");
        const QJsonArray rows =
            QJsonDocument::fromJson(bytesOf(QStringLiteral(QKVM_FIRMWARE_VECTORS)))["vectors"_L1].toArray();
        QCOMPARE(rows.size(), 147);
        int number = 0;
        for (const auto& row : rows) {
            QStringList holes;
            for (const auto& id : row["holes"_L1].toArray()) {
                holes.append(id.toString());
            }
            QTest::addRow("%d: %s %s %s (%s)", ++number, qPrintable(row["kind"_L1].toString()),
                          qPrintable(row["model"_L1].toString()), qPrintable(row["version"_L1].toString()),
                          qPrintable(row["why"_L1].toString()))
                << row["kind"_L1].toString() << row["model"_L1].toString() << row["version"_L1].toString() << holes
                << row["update_to"_L1].toString();
        }
    }

    void eachDeviceIsToldWhatTheWebTells()
    {
        QFETCH(QString, kind);
        QFETCH(QString, model);
        QFETCH(QString, version);
        QFETCH(QStringList, holes);
        QFETCH(QString, updateTo);
        const std::optional<FirmwareWarning> told = FirmwareHoles::shipped().of(kind, model, version);
        QCOMPARE(idsOf(told), holes);
        QCOMPARE(told.has_value(), !holes.isEmpty());
        QCOMPARE(told ? told->updateTo : QString(), updateTo);
        if (told) {
            QVERIFY(!told->how.isEmpty());
            for (const core::FirmwareHole& hole : told->holes) {
                QVERIFY(!hole.says.isEmpty());
                QCOMPARE(hole.source.scheme(), u"https"_s);
            }
        }
    }

    // What the rows of the web's file do not come by: the edges of a line of versions with an early build at each, and
    // words that only a server could say.
    void theEdgesOfALineOfVersions_data()
    {
        QTest::addColumn<QString>("model");
        QTest::addColumn<QString>("version");
        QTest::addColumn<bool>("told");
        QTest::newRow("the first with the hole") << u"Box 1"_s << u"V1.2.0"_s << true;
        QTest::newRow("an early build of it is not known to have it") << u"Box 1"_s << u"V1.2.0 beta1"_s << false;
        QTest::newRow("an early build of the next one has it") << u"Box 1"_s << u"V1.2.1 beta1"_s << true;
        QTest::newRow("from before it") << u"Box 1"_s << u"V1.1.999999999"_s << false;
        QTest::newRow("the last with it") << u"Box 1"_s << u"V1.3.999999999 release1"_s << true;
        QTest::newRow("an early build of the one without") << u"Box 1"_s << u"V1.4.0 beta1"_s << false;
        QTest::newRow("the one without") << u"Box 1"_s << u"V1.4.0"_s << false;
        QTest::newRow("a model by its whole name") << u"Box 10"_s << u"V1.3.0"_s << false;
        QTest::newRow("a model of another maker") << u"1"_s << u"V1.3.0"_s << false;
        QTest::newRow("no model") << QString() << u"V1.3.0"_s << false;
        QTest::newRow("forty characters") << u"Box 1"_s << u"V1.3.0 release"_s + QString(26, u'1') << true;
        QTest::newRow("forty-one") << u"Box 1"_s << u"V1.3.0 release"_s + QString(27, u'1') << false;
        QTest::newRow("nothing but digits behind a build") << u"Box 1"_s << u"V1.3.0 release1x"_s << false;
        QTest::newRow("markup") << u"Box 1"_s << u"V1.3.0<b>"_s << false;
        QTest::newRow("a nought behind it") << u"Box 1"_s << u"V1.3.0"_s + QChar(0) << false;
        QTest::newRow("a model with a sign outside ASCII") << u"Box 1"_s + QChar(0x00e9) << u"V1.3.0"_s << false;
        QTest::newRow("capitals") << u"BOX 1"_s << u"v1.3.0 RELEASE2"_s << true;
    }

    void theEdgesOfALineOfVersions()
    {
        QFETCH(QString, model);
        QFETCH(QString, version);
        QFETCH(bool, told);
        const base::Result<FirmwareHoles> holes = FirmwareHoles::read(small);
        QVERIFY2(holes.ok(), holes ? "" : holes.error().message.c_str());
        QCOMPARE(holes.value().of(u"kvmd"_s, model, version).has_value(), told);
    }

    // Which models a family is of: where it names the beginnings of its own, one that begins so; where it names them
    // whole, one of them or none said; where it names none, any. A model with a sign outside ASCII is another model
    // than any that is named, and not one nobody said.
    void aFamilyIsOfItsOwnModels_data()
    {
        QTest::addColumn<QByteArray>("models"); // of the family, whose hole is one of every model
        QTest::addColumn<QStringList>("told");
        QTest::addColumn<QStringList>("notTold");
        const QString accented = u"Box 77"_s + QChar(0x00e9);
        QTest::newRow("by their beginnings")
            << QByteArray(R"("model_starts": ["Box "], )") << QStringList{u"Box 77"_s, u"BOX 1"_s}
            << QStringList{QString(), accented, u"Crate 1"_s, u"Box"_s};
        QTest::newRow("by their whole names")
            << QByteArray(R"("own_models": ["Box 1", "Box 2"], )") << QStringList{u"Box 1"_s, u"box 2"_s, QString()}
            << QStringList{accented, u"Box 10"_s, u"Box"_s, u"Crate 1"_s, u" "_s};
        QTest::newRow("by both") << QByteArray(R"("model_starts": ["Box "], "own_models": ["Box 1", "Crate 1"], )")
                                 << QStringList{u"Box 1"_s} << QStringList{QString(), u"Box 2"_s, u"Crate 1"_s};
        QTest::newRow("any") << QByteArray() << QStringList{u"Box 1"_s, u"Crate 1"_s, accented, QString()}
                             << QStringList();
    }

    void aFamilyIsOfItsOwnModels()
    {
        QFETCH(QByteArray, models);
        QFETCH(QStringList, told);
        QFETCH(QStringList, notTold);
        QByteArray file = with(R"("models": ["Box 1"], )", "");
        const base::Result<FirmwareHoles> holes =
            FirmwareHoles::read(file.replace(R"("model_starts": ["Box "],)", models));
        QVERIFY2(holes.ok(), holes ? "" : holes.error().message.c_str());
        for (const QString& model : told) {
            QVERIFY2(holes.value().of(u"kvmd"_s, model, u"V1.3.0"_s).has_value(), qPrintable(model));
        }
        for (const QString& model : notTold) {
            QVERIFY2(!holes.value().of(u"kvmd"_s, model, u"V1.3.0"_s).has_value(), qPrintable(model));
        }
    }

    // What is told of a hole is what the file says of it, the first of its sources with it.
    void whatIsToldIsWhatTheFileSays()
    {
        const base::Result<FirmwareHoles> holes =
            FirmwareHoles::read(with(address + "\"", address + "\", \"https://example.com/two\""));
        const std::optional<FirmwareWarning> told = holes.value().of(u"kvmd"_s, u"Box 1"_s, u"V1.3.0"_s);
        QCOMPARE(toldOf(told), (FirmwareWarning{u"1.4.1 or so"_s,
                                                u"Update it."_s,
                                                {{u"acme-1"_s,
                                                  u"It could be opened."_s,
                                                  u"Look at it first."_s,
                                                  {u"CVE-2026-1"_s},
                                                  QUrl(u"https://example.com/one"_s)}}}));
        // (One hole says nothing of what comes first.)
        const base::Result<FirmwareHoles> without = FirmwareHoles::read(with(R"("first": "Look at it first.",)", ""));
        QVERIFY(without.ok());
        QCOMPARE(firstOf(without.value().of(u"kvmd"_s, u"Box 1"_s, u"V1.3.0"_s)).first, QString());
    }

    // The version to update to is the highest of those told, in its own words; of equals, the first's; and how it is
    // done is said by the same row's family.
    void theHighestOfTheFixedVersionsIsTheOneToUpdateTo()
    {
        const auto updateTo = [](const QByteArray& first, const QByteArray& second) {
            const QByteArray row = R"("before": "1.4.0", "fixed": )";
            const std::optional<FirmwareWarning> told =
                holesWith({row + first, row + second}).of(u"kvmd"_s, u"Box 1"_s, u"V1.0.0"_s);
            return told && told->holes.size() == 2 && told->how == u"Update it."_s ? told->updateTo : u"?"_s;
        };
        QCOMPARE(updateTo(R"("1.10.0")", R"("1.9.0")"), u"1.10.0"_s);
        QCOMPARE(updateTo(R"("1.9.0")", R"("1.10.0", "fixed_says": "the second")"), u"the second"_s);
        QCOMPARE(updateTo(R"("1.9.0", "fixed_says": "the first")", R"("1.9.0", "fixed_says": "the second")"),
                 u"the first"_s);
    }

    // The version that mends its holes may have one that it had not: followed on, until one has none. What is told of
    // is what the version it runs has, and no more.
    void theVersionToUpdateToIsFollowedUntilItHasNoHole()
    {
        const FirmwareHoles holes =
            holesWith({R"("before": "1.5.0", "fixed": "1.5.0")",
                       R"("from": "1.5.0", "before": "2.3.0", "fixed": "2.3.0", "fixed_says": "2.3.0 or so")",
                       R"("from": "2.0.0", "before": "4.0.0", "fixed": "4.1.0", "fixed_says": "4.1 at last")"});
        const auto of = [&holes](const QString& version) { return holes.of(u"kvmd"_s, u"Box 1"_s, version); };
        QCOMPARE(idsOf(of(u"V1.0.0"_s)), QStringList{u"a"_s});
        QCOMPARE(toldOf(of(u"V1.0.0"_s)).updateTo, u"4.1 at last"_s);
        QCOMPARE(idsOf(of(u"V2.1.0"_s)), (QStringList{u"b"_s, u"c"_s}));
        QCOMPARE(toldOf(of(u"V2.1.0"_s)).updateTo, u"4.1 at last"_s);
        QVERIFY(!of(u"V4.1.0"_s).has_value());
    }

    // Nor does the search end where a version ends with the day it was made. (The file has numbers alone: judged as
    // they stand there they are no version of such a family, and the first one found would be told unseen. The web's
    // own file cannot show it, for all its rows of such a family are mended by one version.)
    void itIsFollowedTooWhereAVersionEndsWithItsDay()
    {
        QByteArray file = small;
        file.replace(R"("builds": [" release"], "early": [" beta"])", R"("dated": true)");
        const FirmwareHoles holes = holesWith(
            {R"("before": "1.5.0", "fixed": "1.5.0")", R"("from": "1.5.0", "before": "2.3.0", "fixed": "2.4.0")"},
            file);
        const auto of = [&holes](const QString& version) { return holes.of(u"kvmd"_s, u"Box 1"_s, version); };
        QCOMPARE(idsOf(of(u"V1.0.0 May 28 2025"_s)), QStringList{u"a"_s});
        QCOMPARE(toldOf(of(u"V1.0.0 May 28 2025"_s)).updateTo, u"2.4.0"_s);
        QVERIFY(!of(u"V2.4.0 May 28 2025"_s).has_value());
        QVERIFY(!of(u"V1.0.0"_s).has_value());
    }

    // Where no version without a hole is known, none is named, and the search for one ends: its holes are told all the
    // same.
    void whereNoVersionIsFreeOfHolesNoneIsNamed_data()
    {
        QTest::addColumn<QByteArrayList>("rows");
        QTest::newRow("one that is mended by itself") << QByteArrayList{
            R"("before": "1.5.0", "fixed": "1.5.0")", R"("from": "1.5.0", "before": "9.0.0", "fixed": "1.5.0")"};
        QTest::newRow("one that is mended by an older one") << QByteArrayList{
            R"("before": "1.5.0", "fixed": "1.5.0")", R"("from": "1.2.0", "before": "9.0.0", "fixed": "1.2.0")"};
        QTest::newRow("one that has the very hole")
            << QByteArrayList{R"("before": "9.0.0", "fixed": "1.0.0", "fixed_says": "one")"};
    }

    void whereNoVersionIsFreeOfHolesNoneIsNamed()
    {
        QFETCH(QByteArrayList, rows);
        const std::optional<FirmwareWarning> told = holesWith(rows).of(u"kvmd"_s, u"Box 1"_s, u"V1.0.0"_s);
        QCOMPARE(idsOf(told), QStringList{u"a"_s});
        QCOMPARE(toldOf(told).updateTo, QString());
        QCOMPARE(toldOf(told).how, u"Update it."_s);
    }

    // Of the web's own file: the version told is without a hole itself, for every version at the edges of every row of
    // a family and every model it names. (By a reading of the file of this test's own.)
    void theVersionToldIsFreeOfEveryHoleOfTheFile()
    {
        const QJsonObject file = QJsonDocument::fromJson(bytesOf(QStringLiteral(QKVM_FIRMWARE_HOLES))).object();
        const FirmwareHoles& holes = FirmwareHoles::shipped();
        const QRegularExpression numbered(u"^[0-9]+(\\.[0-9]+)*"_s);
        const auto numbersOf = [&numbered](const QString& text, int most) {
            QList<int> numbers;
            for (const QString& number : numbered.match(text).captured().split(u'.').mid(0, most)) {
                numbers.append(number.toInt());
            }
            return numbers;
        };
        const auto textOf = [](const QList<int>& numbers) {
            QStringList texts;
            for (const int number : numbers) {
                texts.append(QString::number(number));
            }
            return texts.join(u'.');
        };
        const QJsonObject families = file[u"families"_s].toObject();
        for (auto family = families.begin(); family != families.end(); ++family) {
            const QString kind = family.value()[u"kind"_s].toString();
            const QString start = family.value()[u"version"_s][u"start"_s].toString();
            const int count = family.value()[u"version"_s][u"numbers"_s].toInt();
            const QString day = family.value()[u"version"_s][u"dated"_s].toBool() ? u" Dec 9 2026"_s : QString();
            QStringList models;
            for (const auto& model : family.value()[u"own_models"_s].toArray()) {
                models.append(model.toString());
            }
            const QJsonArray begins = family.value()[u"model_starts"_s].toArray();
            for (const auto& begin : begins) {
                models.append(begin.toString() + u"R640"_s);
            }
            if (begins.isEmpty()) {
                models.append(QString());
            }
            std::set<QList<int>> versions;
            for (const auto& hole : file[u"holes"_s].toArray()) {
                for (const auto& row : hole[u"affected"_s].toArray()) {
                    if (row[u"family"_s].toString() != family.key()) {
                        continue;
                    }
                    for (const auto& model : row[u"models"_s].toArray()) {
                        models.append(model.toString());
                    }
                    for (const QString& member : {u"from"_s, u"before"_s, u"fixed"_s}) {
                        const QList<int> edge = numbersOf(row[member].toString(), count);
                        for (qsizetype place = 0; row[member].isString() && place < edge.size(); ++place) {
                            for (const int by : {-1, 0, 1, 9}) {
                                QList<int> version = edge;
                                version[place] = std::max(0, version[place] + by);
                                versions.insert(version);
                            }
                        }
                    }
                }
            }
            int told = 0;
            for (const QString& model : std::as_const(models)) {
                for (const QList<int>& version : versions) {
                    const std::optional<FirmwareWarning> found = holes.of(kind, model, start + textOf(version) + day);
                    if (!found) {
                        continue;
                    }
                    ++told;
                    // (What is told may say more than the family's versions do: Intel AMT's its build.)
                    const QList<int> to = numbersOf(found->updateTo, count);
                    const QByteArray of = (model + u' ' + textOf(version) + u": "_s + found->updateTo).toUtf8();
                    QVERIFY2(to > version, of.constData());
                    QVERIFY2(!holes.of(kind, model, start + textOf(to) + day).has_value(), of.constData());
                }
            }
            QVERIFY2(told > 0, qPrintable(family.key()));
        }
    }

    // Read by the book: whatever is not as the format has it is refused whole.
    void aFileThatIsNotAsItIsToBeIsRefusedWhole_data()
    {
        QTest::addColumn<QByteArray>("file");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("no JSON") << small.chopped(1);
        QTest::newRow("more behind it") << small + " {}";
        QTest::newRow("a list") << QByteArray("[]");
        QTest::newRow("another format") << with(R"("format": 1)", R"("format": 2)");
        QTest::newRow("a format as text") << with(R"("format": 1)", R"("format": "1")");
        QTest::newRow("a format written as a fraction") << with(R"("format": 1)", R"("format": 1.0)");
        QTest::newRow("no format") << with(R"("format": 1,)", "");
        QTest::newRow("the same member twice") << with(R"("format": 1,)", R"("format": 1, "format": 1,)");
        QTest::newRow("a member nobody named") << with(R"("format": 1,)", R"("format": 1, "more": true,)");
        QTest::newRow("a day that is none") << with("2026-12-22", "2026-13-22");
        QTest::newRow("a day in other words") << with("2026-12-22", "2026-12-22T00:00");
        QTest::newRow("no families") << with(R"("families": {)", R"("families": {}, "others": {)");
        QTest::newRow("a family with a member nobody named") << with(R"("name": "Acme")", R"("name": "Acme", "x": 1)");
        QTest::newRow("a family without a kind") << with(R"("kind": "kvmd", )", "");
        QTest::newRow("a family of an empty kind") << with(R"("kind": "kvmd")", R"("kind": "")");
        QTest::newRow("model starts that are none") << with(R"(["Box "])", "[]");
        QTest::newRow("a model start that is empty") << with(R"(["Box "])", R"([""])");
        QTest::newRow("a model start that is a number") << with(R"(["Box "])", "[1]");
        QTest::newRow("models of its own that are none") << with(R"("model_starts": ["Box "])", R"("own_models": [])");
        QTest::newRow("a model of its own that is empty")
            << with(R"("model_starts": ["Box "])", R"("own_models": [""])");
        QTest::newRow("one name for its own models") << with(R"("model_starts": ["Box "])", R"("own_models": "Box 1")");
        QTest::newRow("no numbers") << with(R"("numbers": 3)", R"("numbers": 0)");
        QTest::newRow("too many numbers") << with(R"("numbers": 3)", R"("numbers": 9)");
        QTest::newRow("half a number") << with(R"("numbers": 3)", R"("numbers": 2.5)");
        QTest::newRow("a build that is empty") << with(R"([" release"])", R"([""])");
        QTest::newRow("a build that begins with a digit") << with(R"([" release"])", R"(["0 release"])");
        QTest::newRow("a build outside ASCII") << with(R"([" release"])", "[\" r\xc3\xa9lease\"]");
        const QByteArray endings = R"("builds": [" release"], "early": [" beta"])";
        QTest::newRow("a day that is not there after all") << with(endings, R"("dated": false)");
        QTest::newRow("a day as a number") << with(endings, R"("dated": 1)");
        QTest::newRow("a day behind a build") << with(R"("early": [" beta"])", R"("dated": true)");
        QTest::newRow("a day behind an early build") << with(R"("builds": [" release"])", R"("dated": true)");
        QTest::newRow("no way to update") << with(R"("update": "Update it.")", R"("update": "")");
        QTest::newRow("two lines of a sentence") << with("Update it.", R"(Update\nit.)");
        QTest::newRow("holes that are no list") << with(R"("holes": [)", R"("holes": {}, "x": [)");
        QTest::newRow("a hole without its name") << with(R"("id": "acme-1",)", "");
        QTest::newRow("a hole that says nothing") << with("It could be opened.", "");
        QTest::newRow("a hole with an empty word on what comes first") << with("Look at it first.", "");
        QTest::newRow("a hole with none") << with(R"("Look at it first.")", "null");
        QTest::newRow("a hole with a number for a name") << with(R"(["CVE-2026-1"])", "[1]");
        QTest::newRow("a hole without a source") << with("[\"" + address + "\"]", "[]");
        QTest::newRow("a source without encryption") << with(address, "http://example.com/one");
        QTest::newRow("a source with a user") << with(address, "https://me@example.com/one");
        QTest::newRow("a source that is a file") << with(address, "file:///C:/Windows/notepad.exe");
        QTest::newRow("a source that is none") << with(address, "https://");
        QTest::newRow("a hole of no row") << with(R"("affected": [)", R"("affected": [], "x": [)");
        QTest::newRow("a family nobody named") << with(R"("family": "acme")", R"("family": "other")");
        QTest::newRow("models that are none") << with(R"(["Box 1"])", "[]");
        QTest::newRow("a version of two numbers") << with(R"("from": "1.2.0")", R"("from": "1.2")");
        QTest::newRow("a version of four") << with(R"("before": "1.4.0")", R"("before": "1.4.0.0")");
        QTest::newRow("a version with a word") << with(R"("before": "1.4.0")", R"("before": "V1.4.0")");
        QTest::newRow("a version of ten digits") << with(R"("before": "1.4.0")", R"("before": "1.4.1000000000")");
        QTest::newRow("a line that ends where it begins") << with(R"("from": "1.2.0")", R"("from": "1.4.0")");
        QTest::newRow("no line's end") << with(R"("before": "1.4.0", )", "");
        QTest::newRow("no fixed version") << with(R"("fixed": "1.4.1", )", "");
        QTest::newRow("fixed words that are empty") << with("1.4.1 or so", "");
        QByteArray twice = small;
        const qsizetype at = twice.indexOf(R"({
      "id")");
        const QByteArray hole = twice.mid(at, twice.lastIndexOf(']') - at);
        twice.insert(at, hole + ",");
        QTest::newRow("two holes of one name") << twice;
    }

    void aFileThatIsNotAsItIsToBeIsRefusedWhole()
    {
        QFETCH(QByteArray, file);
        const base::Result<FirmwareHoles> read = FirmwareHoles::read(file);
        QVERIFY(!read.ok());
        QCOMPARE(read.error().code, std::string("firmware_holes"));
        QVERIFY(!read.error().message.empty());
        // (And as it is, it is read: what was changed is what is refused.)
        QVERIFY(FirmwareHoles::read(small).ok());
    }

    // No more is read than a file of this program's may hold.
    void whatIsReadIsBounded()
    {
        const auto padded = [](qsizetype size) { return small + QByteArray(size - small.size(), ' '); };
        QVERIFY(FirmwareHoles::read(padded(FirmwareHoles::mostBytes)).ok());
        QVERIFY(!FirmwareHoles::read(padded(FirmwareHoles::mostBytes + 1)).ok());
        // Each list, at the most it may hold and one more.
        const auto list = [](int count) {
            QByteArrayList texts;
            for (int index = 0; index < count; ++index) {
                texts.append("\"n" + QByteArray::number(index) + "\"");
            }
            return "[" + texts.join(',') + "]";
        };
        QVERIFY(FirmwareHoles::read(with(R"(["CVE-2026-1"])", list(16))).ok());
        QVERIFY(!FirmwareHoles::read(with(R"(["CVE-2026-1"])", list(17))).ok());
        QVERIFY(FirmwareHoles::read(with(R"(["Box 1"])", list(64))).ok());
        QVERIFY(!FirmwareHoles::read(with(R"(["Box 1"])", list(65))).ok());
        QVERIFY(FirmwareHoles::read(with(R"("model_starts": ["Box "])", R"("own_models": )" + list(64))).ok());
        QVERIFY(!FirmwareHoles::read(with(R"("model_starts": ["Box "])", R"("own_models": )" + list(65))).ok());
        // And each text.
        QVERIFY(FirmwareHoles::read(with("It could be opened.", QByteArray(400, 'x'))).ok());
        QVERIFY(!FirmwareHoles::read(with("It could be opened.", QByteArray(401, 'x'))).ok());
        const qsizetype at = small.indexOf(R"({"family": )");
        const QByteArray row = small.mid(at, small.indexOf('}', at) + 1 - at);
        const auto rows = [&row](int count) {
            QByteArrayList all;
            for (int index = 0; index < count; ++index) {
                all.append(row);
            }
            return with(row, all.join(','));
        };
        QVERIFY(FirmwareHoles::read(rows(64)).ok());
        QVERIFY(!FirmwareHoles::read(rows(65)).ok());
    }

    // A file that cannot be read tells nothing of any device, and says so in the log, once: the program goes on.
    void aFileThatCannotBeReadWarnsOfNothingAndSaysSoInTheLog()
    {
        const QTemporaryDir folder;
        const auto put = [&folder](const QString& name, const QByteArray& bytes) {
            QFile file(folder.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() ? file.fileName() : QString();
        };
        const QString good = put(u"good.json"_s, small);
        QVERIFY(FirmwareHoles::readFrom(good).of(u"kvmd"_s, u"Box 1"_s, u"V1.3.0"_s).has_value());
        const QStringList bad{folder.filePath(u"missing.json"_s), put(u"cut.json"_s, small.chopped(20)),
                              put(u"other.json"_s, with(R"("format": 1)", R"("format": 2)")),
                              put(u"large.json"_s, small + QByteArray(FirmwareHoles::mostBytes, ' '))};
        for (const QString& path : bad) {
            QVERIFY(!path.isEmpty());
            QTest::ignoreMessage(QtWarningMsg,
                                 QRegularExpression(u"^qKVM: the list of firmware with known holes could not be read "
                                                    "\\(.+\\): no device's firmware is warned of$"_s));
            const FirmwareHoles none = FirmwareHoles::readFrom(path);
            QVERIFY(none.isEmpty());
            QVERIFY(!none.of(u"kvmd"_s, u"Box 1"_s, u"V1.3.0"_s).has_value());
        }
    }

    // A browser is sent to a hole's source only over https, and never with a name or a password in the address.
    void aSourceIsAWebAddressOverHttps()
    {
        QCOMPARE(core::firmwareSource(u"https://example.com/a%20b?c=1#d"_s),
                 QUrl(u"https://example.com/a%20b?c=1#d"_s));
        for (const QString& other :
             {u"http://example.com/"_s, u"https://me@example.com/"_s, u"https://me:secret@example.com/"_s,
              u"file:///C:/Windows/notepad.exe"_s, u"javascript:alert(1)"_s, u"https:"_s, u"//example.com/"_s,
              u"example.com"_s, QString(), u"https://example.com/"_s + QString(core::longestAddress, u'a')}) {
            QVERIFY2(core::firmwareSource(other).isEmpty(), qPrintable(other));
        }
    }

    // What a server says of a machine's firmware is shown as it is, within bounds.
    void aServersWordIsReadWithinBounds()
    {
        QCOMPARE(toldOf(core::firmwareSaid(saidWith({}, QJsonValue()))),
                 (FirmwareWarning{u"1.10.3"_s,
                                  u"Install it."_s,
                                  {{u"one"_s,
                                    u"It could be opened."_s,
                                    u"Look at it first."_s,
                                    {u"CVE-2026-1"_s},
                                    QUrl(u"https://example.com/one"_s)}}}));
        // Null for the version: it knows of none without a hole, and that is told. (Its way is kept: whether it is
        // shown is the menu's.)
        const std::optional<FirmwareWarning> none = core::firmwareSaid(saidWith(u"update_to"_s, QJsonValue()));
        QCOMPARE(idsOf(none), QStringList{u"one"_s});
        QCOMPARE(toldOf(none).updateTo, QString());
        QCOMPARE(toldOf(none).how, u"Install it."_s);
        // Nothing where nothing can be shown of it.
        const QJsonArray empty;
        for (const QJsonValue& other :
             {QJsonValue(), QJsonValue(true), QJsonValue(u"old"_s), QJsonValue(1), QJsonValue(empty),
              QJsonValue(QJsonObject()), QJsonValue(saidWith(u"holes"_s, empty)),
              QJsonValue(saidWith(u"holes"_s, std::nullopt)), QJsonValue(saidWith(u"holes"_s, u"one"_s)),
              QJsonValue(saidWith(u"holes"_s, QJsonArray{1, u"two"_s})),
              QJsonValue(saidWith(u"update_to"_s, std::nullopt)), QJsonValue(saidWith(u"update_to"_s, 1)),
              QJsonValue(saidWith(u"update_to"_s, u""_s)), QJsonValue(holeWith(u"says"_s, u" "_s)),
              QJsonValue(holeWith(u"says"_s, QJsonValue()))}) {
            QVERIFY(!core::firmwareSaid(other).has_value());
        }
        // Without its way, its names or a source that a browser may be sent to: the rest is told.
        QCOMPARE(toldOf(core::firmwareSaid(saidWith(u"how"_s, 1))).how, QString());
        QCOMPARE(firstOf(core::firmwareSaid(holeWith(u"first"_s, QJsonValue()))).first, QString());
        QCOMPARE(firstOf(core::firmwareSaid(holeWith(u"known_as"_s, u"CVE"_s))).knownAs, QStringList());
        QCOMPARE(firstOf(core::firmwareSaid(holeWith(u"known_as"_s, QJsonArray{1, u"CVE"_s}))).knownAs,
                 QStringList{u"CVE"_s});
        for (const QString& source : {u"http://example.com/"_s, u"https://me@example.com/"_s, u"calc.exe"_s}) {
            QVERIFY(firstOf(core::firmwareSaid(holeWith(u"source"_s, source))).source.isEmpty());
        }
        // One line each, and no more than a box can show.
        QCOMPARE(firstOf(core::firmwareSaid(holeWith(u"says"_s, u"One\n two "_s))).says, u"One two"_s);
        QCOMPARE(firstOf(core::firmwareSaid(holeWith(u"says"_s, QString(5000, u'x')))).says.size(), 400);
        QCOMPARE(toldOf(core::firmwareSaid(saidWith(u"update_to"_s, QString(5000, u'x')))).updateTo.size(), 200);
        QJsonArray many;
        for (int index = 0; index < 500; ++index) {
            many.append(saidWith({}, QJsonValue())[u"holes"_s][0]);
        }
        QCOMPARE(toldOf(core::firmwareSaid(saidWith(u"holes"_s, many))).holes.size(), 64);
        QJsonArray names;
        for (int index = 0; index < 500; ++index) {
            names.append(u"CVE-%1"_s.arg(index));
        }
        QCOMPARE(firstOf(core::firmwareSaid(holeWith(u"known_as"_s, names))).knownAs.size(), 16);
    }

    // Whose word it is: a server's, where its row says anything of it, null too; and this program's own list where a
    // server is from before 0.6.0, and for a KVM of this PC's own wall.
    void aServerThatSaysAnythingOfItIsBelieved()
    {
        const FirmwareHoles& holes = FirmwareHoles::shipped();
        const QString kvmd = u"kvmd"_s;
        const auto rowOf = [](const QByteArray& more) {
            const auto read = core::statusFrom(R"({"a": {"state": "online", "about": {"model": "RM10", "version": )"
                                               R"("V1.9.0 release2"})" +
                                               more + "}}");
            return read ? read.value().value(u"a"_s) : core::Status{};
        };
        // The field there: what it says, though this program's list says another thing.
        const core::Status said = rowOf(R"(, "firmware": {"update_to": "9.9.9", "how": "Ask.", "holes": [
            {"id": "new", "says": "One this program does not know.", "known_as": [], "source": null}]})");
        QCOMPARE(toldOf(core::firmwareWarning(kvmd, said, holes)).updateTo, u"9.9.9"_s);
        QCOMPARE(idsOf(core::firmwareWarning(kvmd, said, holes)), QStringList{u"new"_s});
        // Null, or nothing that can be read: nothing is told, and nothing is judged again here.
        QVERIFY(!core::firmwareWarning(kvmd, rowOf(R"(, "firmware": null)"), holes).has_value());
        QVERIFY(!core::firmwareWarning(kvmd, rowOf(R"(, "firmware": "old")"), holes).has_value());
        // No such field: judged here, by the kind the wall has it as.
        QCOMPARE(idsOf(core::firmwareWarning(kvmd, rowOf(""), holes)), QStringList{u"glinet-2026-11"_s});
        QVERIFY(!core::firmwareWarning(u"jetkvm"_s, rowOf(""), holes).has_value());
        // A version longer than any server of qKVM's says is not read, whatever it begins with.
        core::Status longer = rowOf("");
        longer.version += QString(40, u'1');
        QVERIFY(!core::firmwareWarning(kvmd, longer, holes).has_value());
        // This PC's own: judged here, always.
        core::Status own;
        own.model = u"RM10"_s;
        own.version = u"V1.9.0 release2"_s;
        QCOMPARE(idsOf(core::firmwareWarning(kvmd, own, holes)), QStringList{u"glinet-2026-11"_s});
        own.version.clear();
        QVERIFY(!core::firmwareWarning(kvmd, own, holes).has_value());
    }
};

QTEST_GUILESS_MAIN(TestFirmwareHoles)
#include "test_firmware_holes.moc"
