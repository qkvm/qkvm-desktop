#include <qkvm/core/firmware_holes.h>

#include <algorithm>
#include <initializer_list>
#include <utility>

#include <QDate>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringView>

#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/strict_json.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// The most of each thing the file may have, as the contract between the web app and this program has it (the web's own
// tests hold the file to the same).
constexpr int mostFamilies = 64;
constexpr int mostHoles = 500;
constexpr int mostRows = 64;   // of a hole
constexpr int mostModels = 64; // of a row, and a family's own, and beginnings of one of a family
constexpr int mostWords = 16;  // that may follow a version's numbers
constexpr int mostKnownAs = 16;
constexpr int mostSources = 16;
constexpr int mostNumbers = 8; // of a version
constexpr qsizetype longestSentence = 400;
constexpr qsizetype longestName = 200; // of a family, a hole's public one, and what a fixed version is called
constexpr qsizetype longestWord = 64;  // an id, a version, a model, a word of a version
constexpr qsizetype longestSource = 500;
constexpr qsizetype longestNumber = 9; // digits
// ...and the most that is shown of what a server says.
constexpr int mostSaid = 64;

bool isADigit(QChar sign)
{
    return sign >= u'0' && sign <= u'9';
}

// Printable signs of ASCII and nothing else: what a model and a version are compared by, capitals of A to Z set aside.
bool isPlainAscii(const QString& text)
{
    return std::ranges::all_of(text, [](QChar sign) { return sign >= u' ' && sign <= u'~'; });
}

bool isAscii(const QString& text)
{
    return std::ranges::all_of(text, [](QChar sign) { return sign.unicode() < 0x80; });
}

bool startsAlike(QStringView text, const QString& start)
{
    return text.startsWith(start, Qt::CaseInsensitive);
}

// So many numbers with a dot between, taken from the beginning of this; nothing where it does not begin with them.
std::optional<FirmwareNumbers> takeNumbers(QStringView& text, int count)
{
    FirmwareNumbers numbers;
    for (int index = 0; index < count; ++index) {
        if (index > 0) {
            if (!text.startsWith(u'.')) {
                return std::nullopt;
            }
            text = text.sliced(1);
        }
        const qsizetype digits = std::ranges::find_if_not(text, isADigit) - text.begin();
        if (digits < 1 || digits > longestNumber) {
            return std::nullopt;
        }
        numbers.push_back(text.first(digits).toUInt());
        text = text.sliced(digits);
    }
    return numbers;
}

// Whether this is one of these words with a number behind it, and nothing more.
bool isOneWithANumber(QStringView text, const QStringList& words)
{
    return std::ranges::any_of(words, [text](const QString& word) {
        return startsAlike(text, word) && text.size() > word.size() &&
               std::ranges::all_of(text.sliced(word.size()), isADigit);
    });
}

// Whether this is the day a version was made (" May 28 2025"), and nothing more: its shape, and no calendar.
bool isADay(QStringView text)
{
    static const QRegularExpression day(
        u"\\A (?:Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec) [0-9]{1,2} [0-9]{4}\\z"_s,
        QRegularExpression::CaseInsensitiveOption);
    return day.matchView(text).hasMatch();
}

// One plain line of a server's, no longer than this.
QString lineOf(const QJsonValue& value, qsizetype longest)
{
    return value.isString() ? kvmd::plain(value, longest) : QString();
}

} // namespace

// Reads the file, by the book: the first thing that is not as it is to be is noted, and nothing after it counts.
class FirmwareHoles::Reader {
public:
    base::Result<FirmwareHoles> read(const json::Value& file)
    {
        FirmwareHoles read;
        // (The format before all else: a file of a later one may well have other members.)
        const json::Value* format = file.find(u"format");
        if (!format || !format->isNumber() || !format->whole || format->number != 1) {
            refuse(u"the file"_s, u"is not of format 1"_s);
        } else if (hasMembers(file, u"the file"_s, {"format"_L1, "read"_L1, "families"_L1, "holes"_L1})) {
            read.m_day = textOf(file, "read"_L1, u"the file"_s, longestWord);
            if (QDate::fromString(read.m_day, u"yyyy-MM-dd"_s).toString(u"yyyy-MM-dd"_s) != read.m_day) {
                refuse(u"the file"_s, u"says no day it was read"_s);
            }
            read.m_families = familiesOf(*file.find(u"families"));
            for (const json::Value& hole : listOf(file, "holes"_L1, u"the file"_s, 0, mostHoles)) {
                read.m_holes.append(holeOf(hole, read.m_families));
                if (!m_trouble.isEmpty()) {
                    break;
                }
            }
        }
        if (!m_trouble.isEmpty()) {
            return base::Error{"firmware_holes", m_trouble.toStdString()};
        }
        return read;
    }

private:
    void refuse(const QString& where, const QString& what)
    {
        if (m_trouble.isEmpty()) {
            m_trouble = where + u' ' + what;
        }
    }

    // An object that has these members, perhaps those, and no others, each once.
    bool hasMembers(const json::Value& value, const QString& where, std::initializer_list<QLatin1StringView> needed,
                    std::initializer_list<QLatin1StringView> optional = {})
    {
        if (!value.isObject()) {
            refuse(where, u"is no object"_s);
            return false;
        }
        QSet<QString> seen;
        for (const json::Member& member : value.members) {
            const auto isIt = [&member](QLatin1StringView name) { return member.name == name; };
            if (std::ranges::none_of(needed, isIt) && std::ranges::none_of(optional, isIt)) {
                refuse(where, u"has a member the format does not name"_s);
                return false;
            }
            if (seen.contains(member.name)) {
                refuse(where, u"has \"%1\" twice"_s.arg(member.name));
                return false;
            }
            seen.insert(member.name);
        }
        for (const QLatin1StringView name : needed) {
            if (!seen.contains(name)) {
                refuse(where, u"has no \"%1\""_s.arg(name));
                return false;
            }
        }
        return true;
    }

    // A text of one printable line, never empty.
    QString textOf(const json::Value& object, QLatin1StringView name, const QString& where, qsizetype longest)
    {
        const json::Value* value = object.find(QString(name));
        return value ? textIn(*value, name, where, longest) : QString();
    }
    QString textIn(const json::Value& value, QLatin1StringView name, const QString& where, qsizetype longest)
    {
        if (!value.isText() || value.text.isEmpty() || value.text.size() > longest ||
            kvmd::plain(value.text, longest) != value.text) {
            refuse(where, u"has a \"%1\" that is no line of at most %2 characters"_s.arg(name).arg(longest));
            return {};
        }
        return value.text;
    }

    // A word a model or a version is compared with, a blank at its ends among its signs.
    QString wordIn(const json::Value& value, QLatin1StringView name, const QString& where)
    {
        if (!value.isText() || value.text.isEmpty() || value.text.size() > longestWord || !isPlainAscii(value.text)) {
            refuse(where, u"has a \"%1\" that is no word of ASCII"_s.arg(name));
            return {};
        }
        return value.text;
    }

    // A list of the object's, from the fewest to the most it may have; none where it has no such member.
    std::vector<json::Value> listOf(const json::Value& object, QLatin1StringView name, const QString& where, int least,
                                    int most)
    {
        const json::Value* value = object.find(QString(name));
        if (!value) {
            return {};
        }
        if (!value->isList() || std::cmp_less(value->list.size(), least) ||
            std::cmp_greater(value->list.size(), most)) {
            refuse(where, u"has a \"%1\" that is no list of %2 to %3"_s.arg(name).arg(least).arg(most));
            return {};
        }
        return value->list;
    }
    QStringList wordsOf(const json::Value& object, QLatin1StringView name, const QString& where, int most)
    {
        QStringList words;
        for (const json::Value& word : listOf(object, name, where, 1, most)) {
            words.append(wordIn(word, name, where));
        }
        return words;
    }

    // The words that may follow a version's numbers: none begins with a digit, which would be the number's before it.
    QStringList endingsOf(const json::Value& object, QLatin1StringView name, const QString& where)
    {
        const QStringList words = wordsOf(object, name, where, mostWords);
        if (std::ranges::any_of(words, [](const QString& word) { return !word.isEmpty() && isADigit(word.front()); })) {
            refuse(where, u"has a \"%1\" that begins with a digit"_s.arg(name));
        }
        return words;
    }

    QList<Family> familiesOf(const json::Value& said)
    {
        QList<Family> families;
        if (!said.isObject() || said.members.size() > mostFamilies) {
            refuse(u"the file"_s, u"has \"families\" that are no object of at most %1"_s.arg(mostFamilies));
            return families;
        }
        for (const json::Member& member : said.members) {
            const QString where = u"a family"_s;
            if (member.name.isEmpty() || member.name.size() > longestWord || !isPlainAscii(member.name) ||
                std::ranges::find(families, member.name, &Family::key) != families.end()) {
                refuse(where, u"has a name that is no word of its own"_s);
            } else if (hasMembers(member.value, where, {"name"_L1, "kind"_L1, "version"_L1, "update"_L1},
                                  {"model_starts"_L1, "own_models"_L1})) {
                families.append(familyOf(member));
            }
            if (!m_trouble.isEmpty()) {
                break;
            }
        }
        return families;
    }

    Family familyOf(const json::Member& member)
    {
        const QString where = u"the family \"%1\""_s.arg(member.name);
        Family family;
        family.key = member.name;
        textOf(member.value, "name"_L1, where, longestName); // (for whoever reads the file: it is not shown)
        family.kind = wordIn(*member.value.find(u"kind"), "kind"_L1, where);
        family.modelStarts = wordsOf(member.value, "model_starts"_L1, where, mostModels);
        family.ownModels = wordsOf(member.value, "own_models"_L1, where, mostModels);
        family.update = textOf(member.value, "update"_L1, where, longestSentence);
        const json::Value& version = *member.value.find(u"version");
        if (!hasMembers(version, where, {"start"_L1, "numbers"_L1}, {"builds"_L1, "early"_L1, "dated"_L1})) {
            return family;
        }
        // (A version may begin with its numbers: an empty word here, and only here.)
        const json::Value& start = *version.find(u"start");
        family.start = start.isText() && start.text.isEmpty() ? QString() : wordIn(start, "start"_L1, where);
        const json::Value& numbers = *version.find(u"numbers");
        if (!numbers.isNumber() || !numbers.whole || numbers.number < 1 || numbers.number > mostNumbers) {
            refuse(where, u"has versions of no known count of numbers"_s);
            return family;
        }
        family.numbers = static_cast<int>(numbers.number);
        family.builds = endingsOf(version, "builds"_L1, where);
        family.early = endingsOf(version, "early"_L1, where);
        if (const json::Value* dated = version.find(u"dated")) {
            // (True, or not there; and what ends with a day ends with nothing else.)
            family.dated = dated->isFlag() && dated->flag;
            if (!family.dated || !family.builds.isEmpty() || !family.early.isEmpty()) {
                refuse(where, u"has a \"dated\" that is not true and alone"_s);
            }
        }
        return family;
    }

    Hole holeOf(const json::Value& said, const QList<Family>& families)
    {
        Hole hole;
        if (!hasMembers(said, u"a hole"_s, {"id"_L1, "says"_L1, "known_as"_L1, "sources"_L1, "affected"_L1},
                        {"first"_L1})) {
            return hole;
        }
        hole.told.id = wordIn(*said.find(u"id"), "id"_L1, u"a hole"_s);
        const QString where = u"the hole \"%1\""_s.arg(hole.told.id);
        if (m_ids.contains(hole.told.id)) {
            refuse(where, u"is there twice"_s);
        }
        m_ids.insert(hole.told.id);
        hole.told.says = textOf(said, "says"_L1, where, longestSentence);
        hole.told.first = textOf(said, "first"_L1, where, longestSentence);
        for (const json::Value& name : listOf(said, "known_as"_L1, where, 0, mostKnownAs)) {
            hole.told.knownAs.append(textIn(name, "known_as"_L1, where, longestName));
        }
        for (const json::Value& source : listOf(said, "sources"_L1, where, 1, mostSources)) {
            const QUrl address = firmwareSource(textIn(source, "sources"_L1, where, longestSource));
            if (address.isEmpty()) {
                refuse(where, u"has a source that is no https address"_s);
            }
            // The first is the one that is linked.
            hole.told.source = hole.told.source.isEmpty() ? address : hole.told.source;
        }
        for (const json::Value& row : listOf(said, "affected"_L1, where, 1, mostRows)) {
            hole.affected.append(rowOf(row, where, families));
        }
        return hole;
    }

    Row rowOf(const json::Value& said, const QString& where, const QList<Family>& families)
    {
        Row row;
        if (!hasMembers(said, where, {"family"_L1, "before"_L1, "fixed"_L1},
                        {"models"_L1, "from"_L1, "fixed_says"_L1})) {
            return row;
        }
        const QString family = wordIn(*said.find(u"family"), "family"_L1, where);
        const auto found = std::ranges::find(families, family, &Family::key);
        if (found == families.end()) {
            refuse(where, u"is of a family the file does not have"_s);
            return row;
        }
        row.family = found - families.begin();
        row.models = wordsOf(said, "models"_L1, where, mostModels);
        row.from = versionOf(said, "from"_L1, where, found->numbers);
        row.before = versionOf(said, "before"_L1, where, found->numbers);
        row.fixed = versionOf(said, "fixed"_L1, where, found->numbers);
        // (No first version: from the beginning, below every one there is.)
        if (row.from >= row.before) {
            refuse(where, u"has versions that are not in their order"_s);
        }
        row.fixedSays = said.find(u"fixed_says") ? textOf(said, "fixed_says"_L1, where, longestName)
                                                 : textOf(said, "fixed"_L1, where, longestWord);
        return row;
    }

    // A version in the file: its numbers alone, as many as the family's have. None where the row has no such member.
    FirmwareNumbers versionOf(const json::Value& row, QLatin1StringView name, const QString& where, int count)
    {
        const json::Value* said = row.find(QString(name));
        if (!said) {
            return {};
        }
        const QString written = wordIn(*said, name, where);
        QStringView left = written;
        std::optional<FirmwareNumbers> numbers = takeNumbers(left, count);
        if (!numbers || !left.isEmpty()) {
            refuse(where, u"has a \"%1\" that is no version of its family"_s.arg(name));
            return {};
        }
        return std::move(*numbers);
    }

    QString m_trouble;
    QSet<QString> m_ids;
};

QUrl firmwareSource(const QString& written)
{
    const QUrl address = webAddress(written);
    return address.scheme() == "https"_L1 ? address : QUrl();
}

base::Result<FirmwareHoles> FirmwareHoles::read(QByteArrayView file)
{
    if (file.size() > mostBytes) {
        return base::Error{"firmware_holes", "the file is larger than this program takes"};
    }
    const base::Result<json::Value> said = json::parse(file);
    if (!said) {
        return base::Error{"firmware_holes", "the file is no JSON (" + said.error().code + ")"};
    }
    return Reader().read(said.value());
}

FirmwareHoles FirmwareHoles::readFrom(const QString& path)
{
    QFile file(path);
    // (One more than it may hold, so that a larger one is refused as such.)
    const bool opened = file.open(QIODevice::ReadOnly);
    base::Result<FirmwareHoles> holes =
        opened ? read(file.read(mostBytes + 1)) : base::Error{"firmware_holes", "the file could not be opened"};
    if (!holes) {
        qWarning("qKVM: the list of firmware with known holes could not be read (%s): no device's firmware is "
                 "warned of",
                 holes.error().message.c_str());
        return {};
    }
    return std::move(holes).value();
}

const FirmwareHoles& FirmwareHoles::shipped()
{
    static const FirmwareHoles holes = readFrom(u":/qkvm/firmware_holes.json"_s);
    return holes;
}

std::optional<FirmwareHoles::Version> FirmwareHoles::versionIn(const Family& family, const QString& written)
{
    if (!startsAlike(written, family.start)) {
        return std::nullopt;
    }
    QStringView left = QStringView(written).sliced(family.start.size());
    std::optional<FirmwareNumbers> numbers = takeNumbers(left, family.numbers);
    if (!numbers) {
        return std::nullopt;
    }
    if (family.dated) {
        return isADay(left) ? std::optional(Version{std::move(*numbers), false}) : std::nullopt;
    }
    if (left.isEmpty() || isOneWithANumber(left, family.builds)) {
        return Version{std::move(*numbers), false};
    }
    if (isOneWithANumber(left, family.early)) {
        return Version{std::move(*numbers), true};
    }
    return std::nullopt;
}

QString FirmwareHoles::writtenAs(const Family& family, const FirmwareNumbers& numbers)
{
    QStringList written;
    for (const quint32 number : numbers) {
        written.append(QString::number(number));
    }
    return family.start + written.join(u'.') + (family.dated ? u" Jan 1 2000"_s : QString());
}

bool FirmwareHoles::isOf(const Family& family, const QString& kind, const QString& model)
{
    // (A device that names a model of another maker's runs a system of that maker's own; an older one of the family's
    // own may name none.)
    return family.kind == kind &&
           (family.modelStarts.isEmpty() ||
            std::ranges::any_of(family.modelStarts, [&](const QString& start) { return startsAlike(model, start); })) &&
           (family.ownModels.isEmpty() || model.isEmpty() || family.ownModels.contains(model, Qt::CaseInsensitive));
}

bool FirmwareHoles::holds(const Row& row, const QString& model, const Version& version)
{
    if (!row.models.isEmpty() && !row.models.contains(model, Qt::CaseInsensitive)) {
        return false;
    }
    // (An early build is one from before the release of its number: whether what came with that number is in it, nobody
    // can say.)
    return version.numbers < row.before &&
           (version.numbers > row.from || (version.numbers == row.from && !version.early));
}

std::optional<FirmwareWarning> FirmwareHoles::of(const QString& kind, const QString& model,
                                                 const QString& version) const
{
    if (version.isEmpty() || version.size() > longestVersion || !isAscii(version)) {
        return std::nullopt;
    }
    // (A model with a sign outside ASCII is one, and none of the file's: a sign no word of the file has.)
    const QString named = isAscii(model) ? model : QString(QChar(QChar::ReplacementCharacter));
    const QList<Told> told = holesOf(kind, named, version);
    if (told.isEmpty()) {
        return std::nullopt;
    }
    FirmwareWarning warning;
    for (const Told& one : told) {
        warning.holes.append(one.hole->told);
    }
    // The version to update to is judged as the device's own is: one that mends what this one has may have a hole this
    // one had not. So on to the version that mends those, until one has none. Each step goes to a later version; where
    // one does not, none without a hole is known, and none is named.
    const Row* row = fixedLast(told);
    warning.updateTo = row->fixedSays;
    while (true) {
        const QList<Told> further = holesOf(kind, named, writtenAs(m_families.at(row->family), row->fixed));
        if (further.isEmpty()) {
            break;
        }
        const Row* later = fixedLast(further);
        if (later->fixed <= row->fixed) {
            warning.updateTo.clear();
            break;
        }
        row = later;
        warning.updateTo = row->fixedSays;
    }
    warning.how = m_families.at(row->family).update;
    return warning;
}

QList<FirmwareHoles::Told> FirmwareHoles::holesOf(const QString& kind, const QString& model,
                                                  const QString& version) const
{
    QList<Told> told;
    for (const Hole& hole : m_holes) {
        const auto row = std::ranges::find_if(hole.affected, [&](const Row& one) {
            const Family& family = m_families.at(one.family);
            if (!isOf(family, kind, model)) {
                return false;
            }
            const std::optional<Version> read = versionIn(family, version);
            return read && holds(one, model, *read);
        });
        if (row != hole.affected.end()) {
            told.append({&hole, &*row});
        }
    }
    return told;
}

const FirmwareHoles::Row* FirmwareHoles::fixedLast(const QList<Told>& told)
{
    return std::ranges::max_element(told, {}, [](const Told& one) { return one.row->fixed; })->row;
}

std::optional<FirmwareWarning> firmwareSaid(const QJsonValue& said)
{
    const QJsonObject row = said.toObject();
    const QJsonValue updateTo = row["update_to"_L1];
    FirmwareWarning warning{lineOf(updateTo, longestName), lineOf(row["how"_L1], longestSentence), {}};
    // (Null, plainly said: it knows of no version without a hole. Left out, or no line of text: no word of a server's.)
    if (warning.updateTo.isEmpty() && !updateTo.isNull()) {
        return std::nullopt;
    }
    const QJsonArray holes = row["holes"_L1].toArray();
    for (const auto& one : holes) {
        const QJsonObject told = one.toObject();
        FirmwareHole hole;
        hole.id = lineOf(told["id"_L1], longestWord);
        hole.says = lineOf(told["says"_L1], longestSentence);
        hole.first = lineOf(told["first"_L1], longestSentence);
        const QJsonArray names = told["known_as"_L1].toArray();
        for (const auto& name : names) {
            if (const QString known = lineOf(name, longestName); !known.isEmpty()) {
                hole.knownAs.append(known);
            }
            if (hole.knownAs.size() == mostKnownAs) {
                break;
            }
        }
        hole.source = firmwareSource(told["source"_L1].toString());
        if (!hole.says.isEmpty()) {
            warning.holes.append(hole);
        }
        if (warning.holes.size() == mostSaid) {
            break;
        }
    }
    return warning.holes.isEmpty() ? std::nullopt : std::optional(warning);
}

std::optional<FirmwareWarning> firmwareWarning(const QString& kind, const Status& status, const FirmwareHoles& holes)
{
    return status.saysFirmware ? status.firmware : holes.of(kind, status.model, status.version);
}

} // namespace qkvm::core
