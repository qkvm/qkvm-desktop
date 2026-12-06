#pragma once

#include <optional>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>

#include <qkvm/core/settings.h>

namespace qkvm::core {

// What this PC's own wall keeps across its starts of the KVMs that have shown several inputs (the web's
// DeviceRecord.several_inputs_at, which its store keeps: kvm.py several_mark): of each such KVM of the wall, by its id,
// the mark of where it showed them and what it was known by then (KvmdDevice::keptKey: its address as the settings
// keep it, never as Qt writes one, and its certificate; as its SHA-256), so that one
// whose switch says the same as none at a start, while it is still coming up, is not taken for a KVM of one input, and
// what names no input is refused for it (the outside review of 0.2.1: a power cut that restarts the PC and the KVM
// together). Taken as so only while the KVM is at that address and known by that, as the web's mark. And of such a KVM
// whose switch says it has none, how long this program has watched that word hold (KvmdDevice::heardTheSwitch: its
// reads, summed over this run and the runs before, the time between runs not counted), so that the ten minutes that
// let it go (KvmdDevice::Pace::noSwitchLetsGoMs) add up across starts, and do not begin again at every one (the
// outside review of 0.2.1). In `settings.json.several-inputs` beside the settings (SPEC.md section 11.2):
// `{"version": 1, "shown": {"<id>": "<mark: 64 hex>"}, "noSwitch": {"<id>": <milliseconds watched>}}`, "noSwitch"
// only where some is counted; written whole through a new file where what it keeps changes, of that time grown alone
// once it has grown by writeGrownEveryMs since it was written (a crash loses no more than that, and only ever makes it
// shorter), and at the end (the destructor) where anything is not written yet. A version before 0.2.1 passes the file
// by: it reads nothing of it, and neither writes nor removes it.
//
// A file that is there and cannot be read is never taken for one that keeps nothing (the outside review of 0.2.1):
// one that cannot be opened is tried again as the settings are (Settings::Patience); one that still cannot be, or
// cannot be read whole (no JSON, another shape, larger than it may be, a `version` that is no whole number), or is of
// a later version (a whole `version` above this one's), is one this run could not read (unread): the wall then keeps
// each of its kvmd KVMs as one that may have several inputs (keepAsShown), and says so in the log. One that cannot be
// read whole is put aside beside where it was before anything is written there (`.unreadable`, `.unreadable-N`); where
// that cannot be done, or the file could not be opened, nothing is written over it in this run; a later version's is
// never written over. One put aside with none written in its place (the disk full, or the power gone, between the two)
// is unread at the next start as well, never one that keeps nothing (the outside review of 0.2.1, 2.2). On the
// interface thread.
class SeveralInputsSeen {
public:
    static constexpr qsizetype mostKvms = 4096;
    static constexpr qsizetype mostBytes = qsizetype{512} * 1024;
    static constexpr int mostPutAside = 10;

    // Reads `file`, tried as `patience` says where it is there and cannot be opened; empty: one that keeps nothing and
    // writes nothing. `writeGrownEveryMs`: how far the time watched may grow before it is written for that alone (the
    // wall's: half the gap that ends a stretch of reads).
    explicit SeveralInputsSeen(QString file, Settings::Patience patience = {}, int writeGrownEveryMs = 30'000);
    // (Written down where anything kept is not written yet.)
    ~SeveralInputsSeen();
    SeveralInputsSeen(const SeveralInputsSeen&) = delete;
    SeveralInputsSeen& operator=(const SeveralInputsSeen&) = delete;
    SeveralInputsSeen(SeveralInputsSeen&&) = delete;
    SeveralInputsSeen& operator=(SeveralInputsSeen&&) = delete;

    // Whether the KVM of this id is kept as one that showed several inputs where it is known by `key` now.
    bool shown(const QString& id, const QByteArray& key) const;
    // ...and for how long this program has watched its switch say it has none, in milliseconds (0: not at all).
    qint64 watchedNoSwitch(const QString& id, const QByteArray& key) const;
    // That the KVM of this id showed several where it is known by `key`, its switch watched saying it has none for
    // `watchedMs`; or (empty) that it is let go of, or gone: written down where that changes what is kept (but for that
    // time grown alone: writeGrownEveryMs).
    void note(const QString& id, const QByteArray& key, qint64 watchedMs = 0);
    // The file was there and could not be read in this run: whoever keeps the KVMs by it keeps each as one that may
    // have several inputs (keepAsShown).
    bool unread() const { return m_unread; }
    // Each of these KVMs, by its id, kept as one that showed several inputs where it is known by its key, beside what
    // is kept; written down once.
    void keepAsShown(const QHash<QString, QByteArray>& keys);
    // Of the KVMs it keeps, those of these ids alone (the wall's, where its list was read whole: Settings::
    // listReadWhole); written down once, where any is let go of. So a file of a wall kept before, its KVMs taken off by
    // a version that passes the file by, does not stay full of them (the outside review of 0.2.1, 2.14: a full one kept
    // no KVM of the wall, without a word; one more than it may hold is now said in the log).
    void keepOnly(const QSet<QString>& ids);
    // Nothing is written or put aside in this run, whatever is kept: of a file that could not be read, where the wall's
    // list was not read whole either, so that the next start reads it as unread again (the outside review of 0.2.1,
    // 2.2: a KVM of the wall that this start could not read had no word of it written, and none once read again).
    void writeNothing();
    // Written again where the last writing failed (its file held by another program, or one that could not be put
    // aside), and nothing since has been written: so that a change that could not be written, a KVM let go of among
    // them, is not left until another change or the end of the run, which a run that has no end never reaches (the
    // outside review of 0.2.1, 2.13). The wall calls it from its periodic tidying. Nothing where the last writing held.
    void writeAgain();
    // The mark a KVM's key is kept by: its SHA-256, in small hex.
    static QByteArray markOf(const QByteArray& key);

    const QString& file() const { return m_file; }
    // What is kept, by the KVMs' ids: their marks.
    QHash<QString, QByteArray> kept() const;
    // Where a file that could not be read was put aside; empty where none was.
    const QString& putAside() const { return m_putAside; }

private:
    struct Entry {
        QByteArray mark;
        qint64 watchedMs = 0;
        bool operator==(const Entry&) const = default;
    };

    void read(const Settings::Patience& patience);
    // Read whole: what it keeps; none where it is not one this reads (the whole is then put aside).
    static std::optional<QHash<QString, Entry>> entriesIn(const QJsonObject& is);
    void write();
    bool putItAside();

    QString m_file;
    int m_writeGrownEveryMs = 0;
    QHash<QString, Entry> m_kept;
    QHash<QString, Entry> m_written; // as the file holds it, as far as this knows: what was read, or written last
    bool m_writes = true;            // false: a later version's file, or one that was there and could not be opened
    bool m_inTheWay = false;         // one that could not be read stands where this is written: put aside first
    bool m_unread = false;
    bool m_writeFailed = false; // the last writing failed (writeAgain)
    QString m_putAside;
};

} // namespace qkvm::core
