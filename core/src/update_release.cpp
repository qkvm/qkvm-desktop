#include <qkvm/core/update_release.h>

#include <cstring>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <windows.h>

#include <qkvm/core/auto_start.h>
#include <qkvm/core/data_folder.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/strict_json.h>

#include "cng.h"
#include "update_channel.h"

using namespace Qt::StringLiterals;

namespace qkvm::core {
namespace {

base::Error invalid()
{
    return {"update:release", "The update information is invalid, expired or not signed by qKVM."};
}

bool uniqueObject(const json::Value& value)
{
    if (!value.isObject()) {
        return false;
    }
    QSet<QString> names;
    for (const auto& member : value.members) {
        if (names.contains(member.name)) {
            return false;
        }
        names.insert(member.name);
    }
    return true;
}

QString text(const json::Value& object, QStringView key)
{
    const auto* value = object.find(key);
    return value != nullptr && value->isText() ? value->text : QString();
}

QByteArray base64(const QString& value)
{
    const auto encoded = value.toLatin1();
    const auto decoded = QByteArray::fromBase64Encoding(encoded, QByteArray::AbortOnBase64DecodingErrors);
    return decoded && decoded.decoded.toBase64() == encoded ? decoded.decoded : QByteArray();
}

bool signedBy(const QByteArray& payload, QByteArray signature, const QByteArray& publicKey)
{
    if (publicKey.size() != 64 || signature.size() != 64) {
        return false;
    }
    const cng::Algorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM, 0);
    if (!algorithm) {
        return false;
    }
    const BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
    QByteArray blob(static_cast<qsizetype>(sizeof(header)), '\0');
    std::memcpy(blob.data(), &header, sizeof(header));
    blob.append(publicKey);
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!cng::worked(BCryptImportKeyPair(algorithm.get(), nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                                         reinterpret_cast<PUCHAR>(blob.data()), static_cast<ULONG>(blob.size()), 0))) {
        return false;
    }
    QByteArray digest = QCryptographicHash::hash(payload, QCryptographicHash::Sha256);
    const bool valid = cng::worked(
        BCryptVerifySignature(key, nullptr, reinterpret_cast<PUCHAR>(digest.data()), static_cast<ULONG>(digest.size()),
                              reinterpret_cast<PUCHAR>(signature.data()), static_cast<ULONG>(signature.size()), 0));
    BCryptDestroyKey(key);
    return valid;
}

QDateTime utcDate(const QString& value)
{
    // A single unambiguous spelling, no local time and no ignored suffix.
    const auto date = QDateTime::fromString(value, Qt::ISODate);
    return value.endsWith(u'Z') && date.isValid() && date.toUTC().toString(Qt::ISODate) == value ? date.toUTC()
                                                                                                 : QDateTime();
}

// What the signed payload calls each kind of release for each kind of Windows ("windows-arm64-setup"), and what its
// package's name ends in.
QString platformOf(UpdateKind kind, base::Architecture machine)
{
    const QString windows = u"windows-"_s + QString::fromLatin1(base::architectureName(machine)) + u'-';
    switch (kind) {
    case UpdateKind::Msix:
        return windows + u"msix"_s;
    case UpdateKind::Setup:
        return windows + u"setup"_s;
    case UpdateKind::Portable:
        break;
    }
    return windows + u"portable"_s;
}

QString endingOf(UpdateKind kind)
{
    switch (kind) {
    case UpdateKind::Msix:
        return u".msix"_s;
    case UpdateKind::Setup:
        return u"-setup.exe"_s;
    case UpdateKind::Portable:
        break;
    }
    return u".zip"_s;
}

} // namespace

std::optional<UpdateKind> updateKindOf(const QString& programFolder, bool packaged)
{
    // Setup's marker, read whole: one byte more or less, or another byte, and this is no copy of Setup's.
    QFile marker(QDir(programFolder).filePath(QString::fromLatin1(setupMarkerName)));
    const QByteArray expected(setupMarkerContent);
    if (marker.open(QIODevice::ReadOnly)) {
        const QByteArray said = marker.read(expected.size() + 1);
        if (marker.error() != QFileDevice::NoError) {
            return std::nullopt;
        }
        if (said == expected) {
            return UpdateKind::Setup;
        }
    } else {
        // Not opened: none only where Windows says nothing is there, or a folder of that name is (it does not open as
        // a file). Anything else, held by another program or refused to this account, is there and cannot be read.
        const std::wstring path = QDir::toNativeSeparators(marker.fileName()).toStdWString();
        const DWORD attributes = GetFileAttributesW(path.c_str());
        const DWORD why = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
        const bool none = attributes == INVALID_FILE_ATTRIBUTES
                              ? why == ERROR_FILE_NOT_FOUND || why == ERROR_PATH_NOT_FOUND
                              : (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!none) {
            return std::nullopt;
        }
    }
    // A copy that Windows installed from a package has the package's identity; a portable copy has none.
    return packaged ? UpdateKind::Msix : UpdateKind::Portable;
}

QUrl feedFor(const QUrl& builtInFeed, UpdateKind kind, base::Architecture machine)
{
    if (!updateAddress(builtInFeed)) {
        return {};
    }
    if (machine == base::Architecture::Arm64) {
        return builtInFeed.resolved(
            QUrl(kind == UpdateKind::Setup ? u"stable-arm64-setup.json"_s : u"stable-arm64.json"_s));
    }
    return kind == UpdateKind::Setup ? builtInFeed.resolved(QUrl(u"stable-setup.json"_s)) : builtInFeed;
}

UpdateChannel updateChannelFor(const QUrl& builtInFeed, const QByteArray& publicKey, const QString& currentVersion,
                               const QString& programFolder, bool packaged, const QString& dataFolder,
                               base::Architecture machine)
{
    const std::optional<UpdateKind> kind = updateKindOf(programFolder, packaged);
    if (!kind) {
        // (A marker there and not read: no feed, and nothing of Setup's; Settings > Updates says why. 10-F5.)
        UpdateChannel unread;
        unread.publicKey = publicKey;
        unread.currentVersion = currentVersion;
        unread.programFolder = programFolder;
        unread.dataFolder = dataFolder;
        unread.machine = machine;
        unread.kindUnread = true;
        return unread;
    }
    return {feedFor(builtInFeed, *kind, machine), publicKey, currentVersion, *kind, programFolder, dataFolder, machine,
            base::programArchitecture()};
}

UpdateChannel desktopUpdateChannel()
{
    return updateChannelFor(QUrl(QString::fromLatin1(updateFeed)), QByteArray::fromHex(updatePublicKey),
                            QString::fromLatin1(updateCurrentVersion), QCoreApplication::applicationDirPath(),
                            !windowsPackageFamily().isEmpty(), QFileInfo(Settings::usualFile()).absolutePath(),
                            base::machineArchitecture());
}

bool updateAddress(const QUrl& address)
{
    return address.isValid() && address.scheme() == u"https"_s && !address.host().isEmpty() &&
           address.userInfo().isEmpty() && !address.hasFragment() && !address.hasQuery() &&
           address.toEncoded().size() <= 2048;
}

bool updatePackageRedirect(const QUrl& from, const QUrl& to)
{
    static const QRegularExpression release(u"\\A/[A-Za-z0-9._-]+/[A-Za-z0-9._-]+/releases/download/[^/]+/[^/]+\\z"_s);
    static const QStringList fileHosts{u"release-assets.githubusercontent.com"_s, u"objects.githubusercontent.com"_s};
    const auto plain = [](const QUrl& address) {
        return address.isValid() && address.scheme() == u"https"_s && address.userInfo().isEmpty() &&
               (address.port() == -1 || address.port() == 443) && !address.hasFragment() &&
               address.toEncoded().size() <= 4096;
    };
    // (A path that climbs, ".." or ".", is not the release's, whatever it would come to.)
    return plain(from) && from.host() == u"github.com"_s && !from.hasQuery() &&
           from.adjusted(QUrl::NormalizePathSegments) == from &&
           release.match(from.path(QUrl::FullyEncoded)).hasMatch() && plain(to) && fileHosts.contains(to.host());
}

QVersionNumber updateVersion(const QString& text)
{
    static const QRegularExpression shape(u"\\A(0|[1-9][0-9]{0,4})\\.(0|[1-9][0-9]{0,4})\\.(0|[1-9][0-9]{0,4})\\z"_s);
    if (!shape.match(text).hasMatch()) {
        return {};
    }
    auto version = QVersionNumber::fromString(text);
    for (int segment : version.segments()) {
        if (segment > 65535) {
            return {};
        }
    }
    return version;
}

QString updateChannelName(UpdateKind kind, base::Architecture machine)
{
    return platformOf(kind, machine);
}

QString highestOfferedFile(const QString& settingsFile)
{
    return settingsFile + u".updates-seen"_s;
}

namespace {

// The file's channels, as this program writes them: a version of the feed's shape by a channel's name, no more than a
// few dozen, in a few kilobytes, each named once. A file with anything else in it is not one this version reads.
constexpr qint64 mostSeenBytes = qint64{64} * 1024;
constexpr qsizetype mostChannels = 64;

bool isAChannel(const QString& name)
{
    static const QRegularExpression shape(u"\\Awindows-[a-z0-9]{1,16}-[a-z]{1,16}\\z"_s);
    return shape.match(name).hasMatch();
}

// What stands in the file, by channel; nothing where there is no file. An error where there is one and it cannot be
// read ("unreadable": Windows cannot tell of it, it does not open, its bytes do not come whole), or it is not as this
// version writes it ("unread": too large, not of this shape, of another version, something in it that is not a
// channel and a version, a channel named twice). Never taken for none (F5 of the second outside code review of 0.4.0,
// F2 of its security pass: it was, and the next keeping wrote a file of its own over it, and a later version's higher
// mark was lost).
base::Result<QJsonObject> seenIn(const QString& file)
{
    switch (whatStandsAt(file)) {
    case StandsAt::Nothing:
    case StandsAt::Folder:
        return QJsonObject{};
    case StandsAt::Untold:
        return base::Error{"unreadable", "Windows could not tell of the file."};
    case StandsAt::File:
        break;
    }
    QFile kept(file);
    if (!kept.open(QIODevice::ReadOnly)) {
        return base::Error{"unreadable", "The file could not be opened."};
    }
    const qint64 holds = kept.size();
    if (holds > mostSeenBytes) {
        return base::Error{"unread", "The file is larger than this version writes it."};
    }
    const QByteArray bytes = kept.read(mostSeenBytes + 1);
    if (kept.error() != QFileDevice::NoError || bytes.size() != holds) {
        return base::Error{"unreadable", "The file could not be read whole."};
    }
    const base::Result<json::Value> read = json::parse(bytes);
    const base::Error unread{"unread", "The file is not as this version writes it."};
    if (!read || !uniqueObject(read.value()) || read.value().members.size() != 2) {
        return unread;
    }
    const json::Value* const version = read.value().find(u"version");
    const json::Value* const said = read.value().find(u"seen");
    if (version == nullptr || !version->isNumber() || !version->whole || version->number != 1 || said == nullptr ||
        !uniqueObject(*said) || std::ssize(said->members) > mostChannels) {
        return unread;
    }
    QJsonObject seen;
    for (const json::Member& one : said->members) {
        if (!isAChannel(one.name) || !one.value.isText() || updateVersion(one.value.text).isNull()) {
            return unread;
        }
        seen.insert(one.name, one.value.text);
    }
    return seen;
}

} // namespace

base::Result<QString> highestOffered(const QString& file, const QString& channel)
{
    const base::Result<QJsonObject> seen = seenIn(file);
    if (!seen) {
        return seen.error();
    }
    return seen.value().value(channel).toString();
}

base::Result<void> keepHighestOffered(const QString& file, const QString& channel, const QString& version)
{
    base::Result<QJsonObject> seen = seenIn(file);
    if (!seen) {
        return seen.error();
    }
    if (!isAChannel(channel) || updateVersion(version).isNull() ||
        (!seen.value().contains(channel) && seen.value().size() >= mostChannels)) {
        return base::Error{"invalid", "Not a channel and a version this keeps."};
    }
    // Looked at again as it is kept: a higher one kept since it was read (by another copy on the same profile) stays,
    // and this one is not kept (F5 of the second outside code review of 0.4.0). The same one again is kept as it is.
    const QString standing = seen.value().value(channel).toString();
    if (updateVersion(version) < updateVersion(standing)) {
        return base::Error{"older", "A higher version is kept for the channel."};
    }
    if (standing == version) {
        return {};
    }
    QJsonObject kept = seen.value();
    kept.insert(channel, version);
    const QByteArray bytes =
        QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"seen"_s, kept}}).toJson(QJsonDocument::Compact);
    QSaveFile written(file);
    if (!written.open(QIODevice::WriteOnly) || written.write(bytes) != bytes.size() || !written.commit()) {
        return base::Error{"storage", "The file could not be written."};
    }
    return {};
}

base::Result<UpdateRelease> verifiedUpdate(QByteArrayView envelope, const QByteArray& publicKey, const QDateTime& now,
                                           UpdateKind kind, base::Architecture machine)
{
    if (envelope.size() > mostUpdateMetadata || !now.isValid()) {
        return invalid();
    }
    const auto outer = json::parse(envelope);
    if (!outer || !uniqueObject(outer.value()) || outer.value().members.size() != 2) {
        return invalid();
    }
    const QByteArray payload = base64(text(outer.value(), u"payload"));
    if (payload.isEmpty() || !signedBy(payload, base64(text(outer.value(), u"signature")), publicKey)) {
        return invalid();
    }
    const auto parsed = json::parse(payload);
    if (!parsed || !uniqueObject(parsed.value())) {
        return invalid();
    }
    const auto& value = parsed.value();
    const auto* schema = value.find(u"schema");
    const auto* bytes = value.find(u"bytes");
    if (schema == nullptr || !schema->isNumber() || !schema->whole || schema->number != 1 || bytes == nullptr ||
        !bytes->isNumber() || !bytes->whole || bytes->number < 1 || bytes->number > mostUpdatePackage ||
        text(value, u"product") != u"qkvm-desktop"_s || text(value, u"platform") != platformOf(kind, machine) ||
        text(value, u"channel") != u"stable"_s) {
        return invalid();
    }
    UpdateRelease release;
    release.version = text(value, u"version");
    release.notes = text(value, u"notes");
    release.published = utcDate(text(value, u"published"));
    release.expires = utcDate(text(value, u"expires"));
    release.package = QUrl(text(value, u"package"), QUrl::StrictMode);
    release.bytes = static_cast<qint64>(bytes->number);
    const auto hash = text(value, u"sha256").toLatin1();
    release.sha256 = QByteArray::fromHex(hash);
    if (updateVersion(release.version).isNull() || release.notes.size() > 16000 || !release.published.isValid() ||
        !release.expires.isValid() || release.published > now.addSecs(300) || release.expires <= now ||
        release.expires <= release.published || release.expires > release.published.addDays(31) ||
        !updateAddress(release.package) || !release.package.path().endsWith(endingOf(kind), Qt::CaseInsensitive) ||
        hash.size() != 64 || release.sha256.size() != 32 || release.sha256.toHex() != hash) {
        return invalid();
    }
    return release;
}

} // namespace qkvm::core
