#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

namespace qkvm::core {

// The screen watches of this PC's own wall (the web's screens.py, and its guide for clients, 0.3.0): an alert where
// a KVM's computer has shown no picture for some minutes, or its screen has not changed, set per KVM (minutes, 0 to
// 1440; 0: not watched), each with the picture that set it off kept beside it, and a "back to normal" when it is over.
//
// * No signal for N minutes: by the card's state as the wall sees it ("no_signal"). Where a KVM has this watch, the
//   plain "no video signal" of the alerts is left to the watch (told after N minutes, not after two looks).
// * Unchanged for N minutes: by the pictures the wall gets anyway, as its cards and views ask for them (saw). Nothing
//   is asked of a KVM for it: where nobody has its card on a screen, nothing is compared, and nothing is said. Each
//   picture compared is shrunk to 64 by 36 squares, each the average brightness (0 to 255) of its part of the screen;
//   it counts as changed where at least two squares differ by more than ten from the first picture of the run. So the
//   noise of a capture and of JPEG does not count, and a moving pointer, a ticking clock or a line of text does.
//   "Unchanged" is not "hung": a screen nobody uses looks the same.
//
// What it costs: nothing for a KVM without the watch. With it, one picture every round (Times::roundMs, fifteen
// seconds) at the most, only where a new one came, decoded and shrunk in a thread of the pool, never on this one. The
// decoding is its owner's to hand it (shrinkWith: the program's is ui's, which has Qt's pictures; core has none):
// without one, nothing is compared, and "unchanged" is never told.
//
// What is kept (keepIn: the settings folder's "alert-pictures", the owner's alone): the last alert's picture of each
// KVM, replaced by the next alert's, deleted after Times::keepDays days (looked for at the first round, and every hour
// from then) and when the KVM leaves the wall; and which watches went off and are not over, with the last of what was
// told of each KVM, so that "back to normal" is told after a restart too, and its Details can say it. Read and written
// in threads of their own, never on this one (review 4's LOW 5): what stands is written in one (one content waiting at
// a time, the newest) and each KVM's pictures kept in a second of its own, one thing at a time in each (the sixth
// re-check of the outside review of 0.2.1, u5.1, u5.2, w5.5); and everything that is only read (what stands, a picture
// for Details, whether the newest pictures are there) in a thread of the reads alone, behind what was queued for the
// file it reads, so that no change waits behind a read that stalls (F3 of the second outside code review of 0.4.0).
// Until what stands is read back, no round is made and nothing is written, and it is said (readBack) once it is in. As
// this goes, a round's comparing stops after the picture in hand, and its file threads are waited for
// Times::filesWithinMs at the most in all; what is left there then is the program's application object's to see to the
// end of, where a file is written or deleted there, and the process's own end's where it is read (a quit while one was
// read from a stalled disk or share left the program running unseen until the read ended: z5.4; F1 of the second
// outside security pass of 0.4.0).
//
// On the interface thread.
class ScreenWatch : public QObject {
    Q_OBJECT

public:
    static constexpr int mostMinutes = 1440;
    static constexpr int across = 64;
    static constexpr int down = 36;
    static constexpr int levels = 10;    // how far of 255 a square may move and still be the same
    static constexpr int squares = 2;    // how many squares that moved further make a picture another one
    static constexpr int linesRead = 10; // lines of a row of squares read at the most, spread over it
    static constexpr qint64 mostPixels = qint64{3840} * 2160;
    static constexpr int mostTold = 20;             // of what was told, the last of each KVM is kept
    static constexpr int mostMachinesKept = 10'000; // KVMs a history holds at the most
    static constexpr qint64 mostPictureBytes = qint64{32} * 1024 * 1024;

    struct Times {
        int roundMs = 15'000;
        qint64 minuteMs = 60'000; // (a test makes it shorter)
        // Where no new picture came for longer than this, the run of "unchanged" starts again with the next one.
        int gapMinutes = 11;
        int keepDays = 30;
        qint64 dayMs = 86'400'000;
        qint64 sweepEveryMs = 3'600'000;
        // Comparing in one round, at the most: what is left waits for the next.
        qint64 roundMostMs = 10'000;
        std::function<qint64()> clockMs;      // steady; none: the program's
        std::function<QDateTime()> wallClock; // none: now, in UTC
        // Told in the thread a round's pictures are compared in, as they are (a test's: which thread that is).
        std::function<void()> whileComparing;
        // Told in its file thread as each thing done there begins (a test's: which thread, or one that takes long).
        std::function<void()> whileFiling;
        // The same where the state file is written (it has a thread of its own, and a picture that is slow to keep
        // holds it up no longer: the sixth re-check of the outside review of 0.2.1, u5.1; a test's): told once the
        // write has taken the content it is to write, so that what is held there is a write in hand, and the next
        // content waits behind it (the seventh re-check of the outside review of 0.2.1, x5.9).
        std::function<void()> whileSaving;
        // And once that write is done, whether the file was put in place or not (a test's: what is read of the file
        // from then until the next write begins is what it wrote).
        std::function<void()> whenSaved;
        // What is to be written "soon" (the state of alerts said, pictures that were not kept) waits this long for what
        // else is found, so that the whole history is put together once for many pictures kept one by one, and not once
        // for each (the seventh re-check, v5.2).
        int writeWithinMs = 250;
        // What the state file is at the most as it is written, and what a start reads of it at the most: more than is
        // written, since a file of an earlier build had no bound, and one over what is written is read all the same and
        // written shorter at the next write (the seventh re-check of the outside review of 0.2.1, w5.1). The kept KVMs
        // and their histories make some 50 MB at the very most. (A test's: a file as big as these is minutes in Debug.)
        qint64 mostWriteBytes = 1'000'000;
        qint64 mostReadBytes = qint64{64} * 1024 * 1024;
        // What its file thread still does is waited for this long at the most as this goes.
        int filesWithinMs = 2000;
        // A JPEG as fingerprint gives it; nothing where it is none, or larger than mostPixels (shrinkWith).
        std::function<std::optional<QByteArray>(const QByteArray& jpeg)> shrink;
    };
    // A KVM to watch in a round, as the wall has it.
    struct Watched {
        QString machine;
        QString state; // its card's ("online", "no_signal", "offline", ...); empty before it is known
        int noSignal = 0;
        int unchanged = 0;
    };
    // A watch that went off, or is over (`back`).
    struct Event {
        QString machine;
        QString watch; // "no_signal" | "unchanged"
        bool back = false;
        int minutes = 0;     // what the watch is set to
        qint64 lastedMs = 0; // how long the screen was dark or the same, as far as the wall saw
        QDateTime at;        // when it was told
        QString stamp;       // the picture kept with it, by its number; empty: none
        QDateTime pictureAt; // when the wall was handed that picture
        bool operator==(const Event&) const = default;
    };

    explicit ScreenWatch(QObject* parent = nullptr);
    explicit ScreenWatch(Times times, QObject* parent = nullptr);
    ~ScreenWatch() override;
    ScreenWatch(const ScreenWatch&) = delete;
    ScreenWatch& operator=(const ScreenWatch&) = delete;
    ScreenWatch(ScreenWatch&&) = delete;
    ScreenWatch& operator=(ScreenWatch&&) = delete;

    // Where its pictures, and what stands, are kept; what stands there is read from now, in its thread (readBack once
    // it is in). Empty: nothing kept.
    void keepIn(const QString& folder);
    // Whether what stands in its folder is still being read.
    bool isReading() const { return m_reading; }
    QString folder() const { return m_folder; }
    // How a JPEG is decoded and shrunk (Times::shrink), from now on. Called in a thread of the pool.
    void shrinkWith(std::function<std::optional<QByteArray>(const QByteArray& jpeg)> shrink);
    // ...as it is now: for a kvmd driver's reset judged by the screen (KvmdDevice::Pace::shrinkBy, C9l).
    std::function<std::optional<QByteArray>(const QByteArray& jpeg)> shrinker() const { return m_times.shrink; }
    // Who is watched, asked at the start of each round; and the rounds begin.
    void watch(std::function<QList<Watched>()> watched);
    // A picture of a KVM the wall has just handed out: kept (a reference) where the KVM is watched, for the next
    // round, the smallest of those with a signal since the last.
    void saw(const QString& machine, const QByteArray& picture, bool signal);
    // A KVM left the wall: what is known of it goes, and its picture.
    void forget(const QString& machine);
    // The watches of a KVM that went off and are not over.
    QStringList standing(const QString& machine) const;
    // What was told of a KVM, newest first (the last mostTold).
    QList<Event> told(const QString& machine) const;
    // The picture of a KVM kept under that stamp, read in its thread and handed back on this one; nothing where it
    // is not kept (any more). Not at all where this is gone by then.
    void askPicture(const QString& machine, const QString& stamp, std::function<void(std::optional<QByteArray>)> done);
    // A round now, beside the timer's (a test's).
    void roundNow() { round(); }
    // Whether a round's comparing is under way (a test waits for it).
    bool isComparing() const { return m_comparing; }
    // Whether what a round went to tell is still on its way: its pictures are being kept before it is said (`alerted`).
    // A round is over, and nothing more of it will be told, once neither this nor isComparing says yes: a test that
    // takes what a round told does so then, and not after a time that a slow machine can outrun (the second re-check
    // of the outside review of 0.2.1, r5.2).
    bool isTelling() const { return m_telling > 0 || m_writeSoon; }
    // Whether a thing of any of its file threads (a read, a write, a picture kept) is still to be done or being done.
    bool isFiling() const { return m_outstanding->load() > 0; }
    // How many times the whole history was put together to be written (a test's: a burst of alerts does it once, and
    // not once for each; the sixth re-check of the outside review of 0.2.1, v5.2, and pictures kept one by one, the
    // seventh, v5.2).
    quint64 historiesMade() const { return m_made; }
    // How many KVMs it keeps a count of leaving the wall for (a test's: it does not grow with every KVM that left).
    qsizetype epochsKept() const { return m_epoch.size(); }

    // How long a watch waits, from what a card keeps: 0 (off) for what is no whole number above 0, mostMinutes at
    // the most (the web's `minutes`).
    static int minutesFrom(qint64 value);
    // A picture as across by down squares, each the average brightness of its part of the screen (R, G and B alike).
    // Of a screen's pixels, three bytes each (red, green, blue), `bytesPerLine` apart from row to row.
    static QByteArray fingerprint(const uchar* rgb, int width, int height, qsizetype bytesPerLine);
    // Whether two pictures (as fingerprint gives them) are of screens that look different.
    static bool differs(const QByteArray& one, const QByteArray& other);

signals:
    // A watch went off, or is over. (`told` has it from then on.)
    void alerted(const qkvm::core::ScreenWatch::Event& event);
    // What stands in its folder was read back (keepIn), or a file there that was left as it is was read later
    // (readAgain): `standing` and `told` have it from now on.
    void readBack();

private:
    struct Seen {
        QByteArray picture;
        QDateTime at; // when the wall handed it out
        qint64 pixels = 0;
        quint64 number = 0; // which of its KVM's pictures it is
    };
    struct Machine {
        std::optional<Seen> pending; // to compare at the next round
        bool darkSeen = false;       // a picture without a signal came since the last round
        std::optional<Seen> lastLit; // the last picture with a signal that was compared (or seen)
        quint64 lastCompared = 0;    // the number of the last picture compared
        quint64 pictures = 0;        // its pictures counted
        QByteArray reference;        // the first picture of the run of "unchanged", shrunk
        std::optional<qint64> sameSince;
        std::optional<qint64> lastNew;
        std::optional<qint64> darkSince;
        QSet<QString> told;
        QList<Event> said; // newest first
        // Alerts found and not yet said, by watch: how many, and whether the watch stands in the file: before the first
        // of them, and after each of them said (the sixth re-check of the outside review of 0.2.1, w5.2: the file holds
        // what was said, so that what was found and not said is told again at the next start; the seventh, w5.2, u5.1).
        QHash<QString, std::pair<int, bool>> unsaid;
        // The newest entry of a watch that the run before found and did not say, kept in the history with its time and
        // picture, by watch: whether it is a recovery. Found again, it is that entry and not a second one; seen to be
        // over (the screen back where it was an outage, dark or still for its minutes again where it was a recovery),
        // it stays as it is, and what is found after that is an entry of its own (the eighth re-check of the outside
        // review of 0.2.1, y5.3: it was taken out at the start, and one that was over by then, a screen that came back
        // while the program was closed, was lost).
        QHash<QString, bool> fromBefore;
    };
    // The entry `fromBefore` keeps of `watch`, where it is of `back`, seen to be over: it stays as it is.
    static void overBefore(Machine& machine, const QString& watch, bool back);
    // The state file's next content, one for the folder at a time: what is written is the newest at the moment its
    // thread gets to it (w5.5).
    struct Snapshot {
        std::mutex lock;
        QByteArray bytes;
        QString path;
        QString folder;
        bool queued = false;
        // The last write of it failed (another program held the file, the disk): written again at the next round, or
        // as the watch ends (the outside review of 0.3.0, part B, z5.1).
        bool unwritten = false;
    };

    void round();
    void finishRound(const QList<Watched>& machines, const QHash<QString, std::optional<QByteArray>>& compared,
                     const QHash<QString, Seen>& todo, qint64 now);
    QList<Event> dark(const Watched& each, Machine& machine, qint64 now);
    QList<Event> same(const Watched& each, Machine& machine, const std::optional<Seen>& seen,
                      const std::optional<QByteArray>& found, qint64 now);
    // The events of a round: all of them in the history and in the file at once, in the order found, with the stamp of
    // the picture that is to be kept for each (once for the round: the fifth re-check of the outside review of 0.2.1,
    // v5.2; and nothing found is left out of the history or the file by a handler of an alert that ends the program,
    // v5.1, nor is a recovery found while an outage's picture is being kept lost with the program, u5.1); then said,
    // each after its picture is kept, in its KVM's order.
    void tell(QList<Event> events, const QHash<QString, Seen>& pictures);
    // `events` said, each where its KVM is still the one they were found for (`epochs`: how often it had left the wall
    // when they were found, by KVM), looked at before each one. `notKept`: stamps of pictures that could not be kept:
    // told without them, and the history says so.
    void say(QList<Event> events, const QStringList& notKept, const QHash<QString, quint64>& epochs);
    // Those that have no picture to keep and no earlier alert of their KVM on its way.
    void sayNow(const QList<Event>& events);
    // The alerts of one KVM that have a picture to keep, or follow one that has, kept in its file thread and said then
    // (`found`: the pictures of the round, by KVM and watch).
    void queueTelling(const QString& machine, QList<Event> events, const QHash<QString, Seen>& found);
    // Something of a KVM is on its way (a picture being kept, an alert being said): what is taken off the wall
    // meanwhile is of nobody when it comes (the epoch it was begun in).
    quint64 beginTelling(const QString& machine);
    void endTelling(const QString& machine, quint64 epoch);
    bool isTellingOf(const QString& machine) const;
    // `events` found for `machine` and kept, said now or held back while an alert of its own is being said (t5.3).
    void deliver(const QString& machine, quint64 epoch, const QList<Event>& events, const QStringList& notKept);
    // One KVM's alerts being said are over (`key`: the KVM and how often it had left the wall): where none of its own
    // is said any more, what was found for it meanwhile is said now, in the order found (t5.3). Each is taken off the
    // watch's own list as it is said, so that what comes while one of them is said waits behind the rest of the list
    // (the eighth re-check of the outside review of 0.2.1, t5.3: the list was taken whole, and what came while the
    // first of it was said went before the second).
    void stopSaying(const std::pair<QString, quint64>& key);
    void write();
    // The same, once the event loop is next at hand: one writing for many callers (v5.2).
    void writeSoon();
    // The file's content: the history of each KVM but its oldest `dropOldest` entries, of all KVMs together, and what
    // stands as it was said (the seventh re-check of the outside review of 0.2.1, x5.1).
    QByteArray snapshotBytes(qsizetype dropOldest) const;
    // What stands in `folder`, read in its thread; and taken in on this one. `machines` none: a file is there that
    // could not be read, nor put aside, and it is not written over (the eighth re-check of the outside review of 0.2.1,
    // w5.1's rest); `tryAgain`: where it was not read at all (held, or too big), so that a look again costs an opening
    // and no reading. A look again says nothing where it comes to the same (`quietly`).
    struct Read {
        std::optional<QHash<QString, Machine>> machines;
        bool tryAgain = false;
        bool putAside = false; // (what stood there was put aside by this read: nothing stands there now)
    };
    static Read stateIn(const QString& folder, qint64 mostBytes, bool quietly);
    // The reading of the folder's file in its thread: at the start (`again` false), or again where it was left as it is
    // and that costs an opening (readAgain).
    void readIn(bool again);
    void takeIn(const QString& folder, Read read, bool again);
    // A file left as it is that a look again could read (Read::tryAgain) is looked at again at each round, until it is
    // read or this run has something of its own to write, after which it stays as it is this run (the review of the
    // eighth re-check's fixes, w5.1 and N1: it was never read again).
    void readAgain();
    // The newest picture a KVM's history names is kept in its folder: where the folder is looked into and it is not
    // there, the history names none (looked at after the start's reading, and not before it: x5.6).
    void dropMissing(const QString& folder, const QList<std::pair<QString, QString>>& missing);
    // The pictures of a KVM that left the wall, up to the stamp `upTo`, removed in `where` (its own thread where one of
    // its pictures may be being kept: x5.2).
    void removeKept(const QString& machine, qint64 upTo, QThreadPool* where);
    // A change of its files, `task`, in a file thread (`where`: the KVM's own for its pictures; none: the common one),
    // after Times::whileFiling: counted (m_changing), and waited for at the end.
    void filing(std::function<void()> task, QThreadPool* where = nullptr);
    // A read of its files, `task` (a picture for Details, the history, whether the newest pictures are there): in the
    // reads' own thread, after Times::whileFiling, behind what is queued in `after` as it is asked for, where given (it
    // is handed on from there at once, and holds nothing there). Never in a thread that changes need, and never waited
    // for at the end (F3 of the second outside code review of 0.4.0, F1 of its security pass: a read that stalled held
    // the changes queued behind it, and the program's end waited for them for as long as the disk did not answer).
    void reading(std::function<void()> task, QThreadPool* after = nullptr);
    // The thread that keeps one KVM's pictures, in the order they were found: a picture slow to keep holds up that
    // KVM's alerts and no other's (u5.2), and not those of one put back under its id (the seventh, u5.2: it is the
    // thread of the KVM and of how often it had left the wall).
    QThreadPool* laneOf(const QString& machine);
    // That thread where there is one, none where there is not.
    QThreadPool* laneIfAny(const QString& machine) const;
    // A KVM's thread is let go of once it has nothing more to keep (it is made again where it has): deleted once what
    // it was given is done (a picture's read that stalls on its disk is not waited for on this thread; the eighth
    // re-check of the outside review of 0.2.1, y5.1), looked at again as threads are let go of and at each round.
    void dropLane(const QString& machine, quint64 epoch);
    void deleteRetiredLanes();
    qint64 now() const;
    QDateTime wallNow() const;

    Times m_times;
    QString m_folder;
    std::function<QList<Watched>()> m_who;
    QHash<QString, Machine> m_machines;
    QSet<QString> m_watched;
    QTimer m_rounds;
    QTimer m_writeTimer; // (what is written "soon": writeSoon)
    bool m_comparing = false;
    int m_telling = 0; // alerts being kept, to be said (tell, say)
    // The same by KVM and by how often it had left the wall when they began: what waits for its own picture holds back
    // only the later alerts of its own KVM (the fourth re-check of the outside review of 0.2.1, u5.2), and not those of
    // one put back under its id (the fifth, u5.2). And how often each left the wall, so that an alert on its way is not
    // said of one put back under its id (the fourth, u5.3): kept only of a KVM on the wall or with something on its
    // way, and not of every one that left (the fifth, v5.8).
    QHash<std::pair<QString, quint64>, int> m_tellingOf;
    QHash<QString, quint64> m_epoch;
    std::optional<qint64> m_sweptAt; // none: not yet in this run (the first round sweeps)
    qint64 m_stamped = 0;
    // Alerts being said that were found together, by KVM and by how often it had left the wall (how many): what is
    // found for such a KVM meanwhile is said after them, in the order it was found (t5.3), and what is found for one
    // put back under its id is not held back by them (the eighth re-check of the outside review of 0.2.1, u5.2).
    QHash<std::pair<QString, quint64>, int> m_sayingNow;
    QHash<std::pair<QString, quint64>, QList<std::function<void()>>> m_held;
    // Those whose held alerts are being said, one after another, by stopSaying: what one of them leaves held is said by
    // that same loop, and not one call deeper (the outside review of 0.3.0, part B, z5.7).
    QSet<std::pair<QString, quint64>> m_draining;
    bool m_writeSoon = false;
    bool m_tooBigSaid = false;
    bool m_unwrittenSaid = false;
    // The file in the folder could not be read, nor put aside: nothing is written over it, nor is a picture that it
    // may name taken away for a newer one (stateIn). Whether it is looked at again, and is being (readAgain).
    bool m_leftAsItIs = false;
    bool m_readAgain = false;
    bool m_readingAgain = false;
    quint64 m_made = 0;
    // While what stands is read: what is to be written once it is in, and the KVMs that left the wall meanwhile.
    bool m_reading = false;
    bool m_writeOnceRead = false;
    QSet<QString> m_forgottenWhileReading;
    // Its files, one thing at a time (its own: handed to the program's application object where it is not done as
    // this goes); and the comparing, in the program's pool, told to stop as this goes.
    std::unique_ptr<QThreadPool> m_files = std::make_unique<QThreadPool>();
    // The state file's own thread and each KVM's picture thread (u5.1, u5.2), and what is left to do in all three.
    std::unique_ptr<QThreadPool> m_state = std::make_unique<QThreadPool>();
    QHash<std::pair<QString, quint64>, QThreadPool*> m_lanes; // (this watch's children: ended with it, or handed over)
    QList<QThreadPool*> m_retired; // (the same, let go of, until what they were given is done: dropLane)
    std::shared_ptr<Snapshot> m_snapshot = std::make_shared<Snapshot>();
    // The reads' own thread (reading), shared with what hands it a read from another thread for as long as this is
    // there.
    struct Reads;
    std::shared_ptr<Reads> m_reads;
    std::shared_ptr<std::atomic<int>> m_outstanding = std::make_shared<std::atomic<int>>(0);
    // Of those, the ones that write or delete a file (all but the reads): what the end hands on (z5.4).
    std::shared_ptr<std::atomic<int>> m_changing = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<std::atomic<bool>> m_stop = std::make_shared<std::atomic<bool>>(false);
};

} // namespace qkvm::core

Q_DECLARE_METATYPE(qkvm::core::ScreenWatch::Event)
