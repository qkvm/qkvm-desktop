#include <qkvm/core/several_inputs_seen.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <utility>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

constexpr int thisVersion = 1;
// The most a whole number in JSON is held to (2^53 - 1): a time beyond it, or a version, is no whole number read so.
constexpr double mostWhole = 9007199254740991.0;

bool isAnId(const QString& id)
{
    static const QRegularExpression shape(u"\\A[0-9a-f]{8}\\z"_s);
    return shape.match(id).hasMatch();
}

bool isAMark(const QString& mark)
{
    static const QRegularExpression shape(u"\\A[0-9a-f]{64}\\z"_s);
    return shape.match(mark).hasMatch();
}

// A whole number of none or more, as JSON says one; none where it says no such number.
std::optional<qint64> wholeIn(const QJsonValue& value)
{
    if (!value.isDouble()) {
        return std::nullopt;
    }
    const double number = value.toDouble();
    if (!(number >= 0 && number <= mostWhole) || std::trunc(number) != number) {
        return std::nullopt;
    }
    return static_cast<qint64>(number);
}

} // namespace

SeveralInputsSeen::SeveralInputsSeen(QString file, Settings::Patience patience, int writeGrownEveryMs)
    : m_file(std::move(file)), m_writeGrownEveryMs(writeGrownEveryMs)
{
    if (m_file.isEmpty()) {
        m_writes = false;
        return;
    }
    read(patience);
    m_written = m_kept;
}

SeveralInputsSeen::~SeveralInputsSeen()
{
    if (m_kept != m_written) {
        write();
    }
}

void SeveralInputsSeen::read(const Settings::Patience& patience)
{
    const QFileInfo there(m_file);
    if (!there.exists()) {
        // None, but one put aside (`.unreadable`, `.unreadable-N`: putItAside) with none written in its place (the
        // disk full, or the power gone, between the two): as unread as the one put aside was, never one that keeps
        // nothing (the outside review of 0.2.1, 2.2). What this run keeps is written in its place.
        for (int number = 1; number <= mostPutAside; ++number) {
            if (QFileInfo::exists(m_file + (number == 1 ? u".unreadable"_s : u".unreadable-%1"_s.arg(number)))) {
                m_unread = true;
                qWarning("qKVM: which KVMs showed several inputs was put aside and not written anew");
                return;
            }
        }
        return;
    }
    QFile kept(m_file);
    // Tried as the settings are (another program, one that looks for viruses or one that makes copies, holds a file for
    // a moment, and rarely for longer); never for what is no file (a folder of its name), which no try opens.
    bool open = there.isFile() && kept.open(QIODevice::ReadOnly);
    for (int tried = 1; there.isFile() && tried < patience.tries && !open; ++tried) {
        QThread::msleep(static_cast<unsigned long>(std::max(0, patience.betweenMs)));
        open = kept.open(QIODevice::ReadOnly);
    }
    if (!open) {
        // (There, and held by something, or no file: never written over in this run, and not taken for none.)
        m_writes = false;
        m_unread = true;
        qWarning("qKVM: which KVMs showed several inputs could not be opened, and is left as it is");
        return;
    }
    const QByteArray bytes = kept.read(mostBytes + 1);
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    const QJsonObject is = document.object();
    // A version is a whole number: this one's, or one above it, a later version's. Anything else is no version.
    const std::optional<qint64> version = wholeIn(is["version"_L1]);
    if (bytes.size() > mostBytes || error.error != QJsonParseError::NoError || !document.isObject() || !version ||
        *version < thisVersion) {
        m_inTheWay = true;
        m_unread = true;
        qWarning("qKVM: which KVMs showed several inputs could not be read whole");
        return;
    }
    if (*version != thisVersion) {
        // A later version's: never written over.
        m_writes = false;
        m_unread = true;
        qWarning("qKVM: which KVMs showed several inputs is a later version's, and is left as it is");
        return;
    }
    if (std::optional<QHash<QString, Entry>> entries = entriesIn(is)) {
        m_kept = std::move(*entries);
        return;
    }
    // (Not this program's: none of it is taken, and the whole is put aside before anything is written.)
    m_inTheWay = true;
    m_unread = true;
    qWarning("qKVM: which KVMs showed several inputs could not be read whole");
}

std::optional<QHash<QString, SeveralInputsSeen::Entry>> SeveralInputsSeen::entriesIn(const QJsonObject& is)
{
    const QJsonValue shown = is["shown"_L1];
    if (!shown.isObject() || shown.toObject().size() > mostKvms) {
        return std::nullopt;
    }
    QHash<QString, Entry> entries;
    const QJsonObject marks = shown.toObject();
    for (auto one = marks.begin(); one != marks.end(); ++one) {
        if (!isAnId(one.key()) || !one.value().isString() || !isAMark(one.value().toString())) {
            return std::nullopt;
        }
        entries.insert(one.key(), Entry{one.value().toString().toLatin1(), 0});
    }
    // How long its switch was watched saying it has none: only of a KVM kept, a whole number of milliseconds.
    const QJsonValue counted = is["noSwitch"_L1];
    if (counted.isUndefined()) {
        return entries;
    }
    if (!counted.isObject()) {
        return std::nullopt;
    }
    const QJsonObject times = counted.toObject();
    for (auto one = times.begin(); one != times.end(); ++one) {
        const std::optional<qint64> watched = wholeIn(one.value());
        if (!entries.contains(one.key()) || !watched) {
            return std::nullopt;
        }
        entries[one.key()].watchedMs = *watched;
    }
    return entries;
}

QByteArray SeveralInputsSeen::markOf(const QByteArray& key)
{
    return QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex();
}

bool SeveralInputsSeen::shown(const QString& id, const QByteArray& key) const
{
    return !key.isEmpty() && m_kept.value(id).mark == markOf(key);
}

qint64 SeveralInputsSeen::watchedNoSwitch(const QString& id, const QByteArray& key) const
{
    return shown(id, key) ? m_kept.value(id).watchedMs : 0;
}

QHash<QString, QByteArray> SeveralInputsSeen::kept() const
{
    QHash<QString, QByteArray> marks;
    for (auto one = m_kept.cbegin(); one != m_kept.cend(); ++one) {
        marks.insert(one.key(), one.value().mark);
    }
    return marks;
}

void SeveralInputsSeen::note(const QString& id, const QByteArray& key, qint64 watchedMs)
{
    // (Written wherever what the file holds of it, as far as this knows, is not what is kept: also at a word that
    // changes nothing kept, where the change before it could not be written, the file held by another program then. A
    // run that has no end, the power gone, so leaves it on disk once it could be written: the outside review of 0.2.1,
    // 2.13.)
    if (key.isEmpty()) {
        if (m_kept.remove(id) || m_written.contains(id)) {
            write();
        }
        return;
    }
    const Entry entry{markOf(key), std::max<qint64>(0, watchedMs)};
    if (!m_kept.contains(id) && m_kept.size() >= mostKvms) {
        qWarning("qKVM: which KVMs showed several inputs holds as many as it may: one more is not kept");
        return;
    }
    // Only the time watched has grown, by less than writeGrownEveryMs since it was written: kept, and written with the
    // next change, or at the end. (What is written is so never longer than it was: a time that is shorter, a count
    // begun anew, is written at once.)
    const auto was = m_written.constFind(id);
    const bool grownAlone = was != m_written.cend() && was->mark == entry.mark && entry.watchedMs >= was->watchedMs &&
                            entry.watchedMs - was->watchedMs < m_writeGrownEveryMs;
    m_kept.insert(id, entry);
    if ((was == m_written.cend() || *was != entry) && !grownAlone) {
        write();
    }
}

void SeveralInputsSeen::keepOnly(const QSet<QString>& ids)
{
    bool letGo = false;
    for (auto one = m_kept.begin(); one != m_kept.end();) {
        if (ids.contains(one.key())) {
            ++one;
        } else {
            one = m_kept.erase(one);
            letGo = true;
        }
    }
    if (letGo) {
        write();
    }
}

void SeveralInputsSeen::writeNothing()
{
    m_writes = false;
}

void SeveralInputsSeen::keepAsShown(const QHash<QString, QByteArray>& keys)
{
    bool added = false;
    for (auto one = keys.cbegin(); one != keys.cend(); ++one) {
        if (!one.value().isEmpty() && !m_kept.contains(one.key()) && m_kept.size() < mostKvms) {
            m_kept.insert(one.key(), Entry{markOf(one.value()), 0});
            added = true;
        }
    }
    if (added) {
        write();
    }
}

bool SeveralInputsSeen::putItAside()
{
    const QFileInfo was(m_file);
    if (!was.exists()) {
        m_inTheWay = false;
        return true;
    }
    for (int number = 1; number <= mostPutAside; ++number) {
        const QString aside = was.dir().filePath(number == 1 ? was.fileName() + u".unreadable"_s
                                                             : was.fileName() + u".unreadable-%1"_s.arg(number));
        if (QFile::exists(aside)) {
            continue;
        }
        // A plain move, which Windows refuses for a file that something holds (Qt's own would copy it then).
        std::error_code refused;
        std::filesystem::rename(std::filesystem::path(m_file.toStdU16String()),
                                std::filesystem::path(aside.toStdU16String()), refused);
        if (refused) {
            break;
        }
        m_putAside = aside;
        m_inTheWay = false;
        qWarning("qKVM: which KVMs showed several inputs could not be read: put aside as %s",
                 qPrintable(QDir::toNativeSeparators(aside)));
        return true;
    }
    return false;
}

void SeveralInputsSeen::writeAgain()
{
    if (m_writeFailed) {
        write();
    }
}

void SeveralInputsSeen::write()
{
    if (!m_writes) {
        return;
    }
    if (m_inTheWay && !putItAside()) {
        m_writeFailed = true;
        return;
    }
    QJsonObject shown;
    QJsonObject counted;
    for (auto one = m_kept.cbegin(); one != m_kept.cend(); ++one) {
        shown.insert(one.key(), QString::fromLatin1(one.value().mark));
        if (one.value().watchedMs > 0) {
            counted.insert(one.key(), one.value().watchedMs);
        }
    }
    QJsonObject whole{{u"version"_s, thisVersion}, {u"shown"_s, shown}};
    if (!counted.isEmpty()) {
        whole.insert(u"noSwitch"_s, counted);
    }
    QSaveFile out(m_file);
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(whole).toJson(QJsonDocument::Compact)) < 0 ||
        !out.commit()) {
        // (Kept in memory all the same, and written with the next change, again and again (writeAgain), or at the
        // end. Said once for as long as it fails.)
        if (!m_writeFailed) {
            qWarning("qKVM: which KVMs showed several inputs could not be written down");
        }
        m_writeFailed = true;
        return;
    }
    m_writeFailed = false;
    m_written = m_kept;
}

} // namespace qkvm::core
