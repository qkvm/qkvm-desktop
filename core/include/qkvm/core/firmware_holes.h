#pragma once

#include <optional>
#include <vector>

#include <QByteArrayView>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <qkvm/base/result.h>

// Firmware with publicly known holes (0.6.0): what is told, quietly, of a device that runs one. The holes are data, one
// file, the same for the web app and this program (data/firmware_holes.json, a copy byte for byte of the web's),
// renewed only with a release: nothing is asked outside. What a device says of itself anyway, its model and its
// version, is judged by that file, or by its qKVM server. Where it is not certain, nothing is told; and nothing is ever
// refused, delayed or alerted for it.
namespace qkvm::core {

struct Status;

// One known hole of a device's firmware, as it is told: text to show, never markup.
struct FirmwareHole {
    QString id;
    QString says;        // one sentence
    QString first;       // one on what is to be done before an update, said before the word "update"; empty: nothing
    QStringList knownAs; // its public names: CVE, GHSA and others
    QUrl source;         // where it is public, one a browser may be sent to (firmwareSource); empty: none

    bool operator==(const FirmwareHole&) const = default;
};

// What is told of a device's firmware: its known holes, never none, the version to update to, and how.
struct FirmwareWarning {
    QString updateTo; // one without a known hole; empty: none is known, and its maker is to be asked
    QString how;
    QList<FirmwareHole> holes;

    bool operator==(const FirmwareWarning&) const = default;
};

// The address a hole is public at, where a browser may be sent there: https, with a host, and no name or password in
// it. Anything else gives an empty one.
QUrl firmwareSource(const QString& written);

// The numbers of a version, compared as numbers, the first first.
using FirmwareNumbers = std::vector<quint32>;

// The holes this program knows of, and the devices they are told of.
class FirmwareHoles {
public:
    // The most the file may hold: more is no file of this program's, and nothing of it is used.
    static constexpr qsizetype mostBytes = qsizetype{256} * 1024;
    // The longest version that is read, as the wall has it. A longer one, which only a server could say, is not read.
    static constexpr qsizetype longestVersion = 40;

    // The file, read by the book: its `format` is 1, every object has the members it is to have and no others, each
    // once, each of its kind and within bounds. Anything else is refused whole; the error's message says what was
    // found where, for the log.
    static base::Result<FirmwareHoles> read(QByteArrayView file);
    // The same of a file by its name, no more of it than it may hold; one that cannot be read: no holes, so that
    // nothing is told of any device, and a line in the log.
    static FirmwareHoles readFrom(const QString& path);
    // Those this program ships with, read once.
    static const FirmwareHoles& shipped();

    bool isEmpty() const { return m_holes.isEmpty(); }
    // The day its sources were last read ("2026-12-22").
    QString day() const { return m_day; }

    // What is told of a device by the kind the wall has it as ("kvmd", "jetkvm", "redfish", "amt"), its model and its
    // version, exactly as its status has them. Nothing where it is not certain: a version in a shape this program does
    // not know, a fork's or a hand-made build's among them, or a model nobody named. The holes are those of the version
    // it runs; the version to update to is judged as if the device ran it, and followed on until one has none.
    std::optional<FirmwareWarning> of(const QString& kind, const QString& model, const QString& version) const;

private:
    // A maker's product line: which devices are its, how their version is written, and how they are updated.
    struct Family {
        QString key; // what the file calls it
        QString kind;
        QStringList modelStarts; // the model begins with one of them; none: any model, or none said
        QStringList ownModels;   // whole names: a device that names a model names one of them; none: any
        QString start;           // what the version begins with
        int numbers = 0;         // how many numbers follow, with a dot between
        QStringList builds;      // the words that may follow, with a number behind: a build of a release...
        QStringList early;       // ...and one from before the release of its number
        bool dated = false;      // the day it was made ends each version (" May 28 2025"), and has to be there
        QString update;
    };
    struct Row {
        qsizetype family = 0;
        QStringList models; // whole names; none: any
        FirmwareNumbers from;
        FirmwareNumbers before;
        FirmwareNumbers fixed;
        QString fixedSays;
    };
    struct Hole {
        FirmwareHole told;
        QList<Row> affected;
    };
    struct Version {
        FirmwareNumbers numbers;
        bool early = false;
    };
    // A hole of a version, and the first of its rows that says so.
    struct Told {
        const Hole* hole = nullptr;
        const Row* row = nullptr;
    };
    class Reader;

    static std::optional<Version> versionIn(const Family& family, const QString& written);
    // A version of these numbers as a device of the family writes it (of some day, where a version has one).
    static QString writtenAs(const Family& family, const FirmwareNumbers& numbers);
    static bool isOf(const Family& family, const QString& kind, const QString& model);
    static bool holds(const Row& row, const QString& model, const Version& version);
    // The holes of this version of such a device, in the file's order; and of some, the row with the latest fixed
    // version, of equals the first.
    QList<Told> holesOf(const QString& kind, const QString& model, const QString& version) const;
    static const Row* fixedLast(const QList<Told>& told);

    QString m_day;
    QList<Family> m_families;
    QList<Hole> m_holes;
};

// What a qKVM server says of a machine's firmware (0.6.0: `firmware` of its row in the status, for an admin): nothing
// where it is null, or in a shape this program does not read. No more of it than a box can show.
std::optional<FirmwareWarning> firmwareSaid(const QJsonValue& said);

// What is told of the firmware of a machine of this kind, to an admin of its wall (whoever asks sees to that). A server
// that says anything of it (`firmware` in its row, null too) is believed, since it may know more holes than this
// program does; a machine of a server that does not (one before 0.6.0), and a KVM of this PC's own wall, are judged by
// `holes`.
std::optional<FirmwareWarning> firmwareWarning(const QString& kind, const Status& status, const FirmwareHoles& holes);

} // namespace qkvm::core
