#pragma once

#include <functional>

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>

namespace qkvm::core {

// Local observations, not the server's audit log. No address fields, credentials or server-provided
// error text are retained. Display names can contain a host when no name was given. Only fresh
// completed status observations count toward settling.
class Incidents final : public QObject {
    Q_OBJECT
public:
    struct Observation {
        QString key;
        QString name;
        QString state;
        // Of "auth": nothing was rejected, it needs a two-factor code to be signed in to again (Status::errorCode,
        // "code_needed").
        bool needsACode = false;
    };
    struct Entry {
        QString id;
        QString scope;
        QString key;
        QString name;
        QString state;
        QDateTime opened;
        QDateTime changed;
        QDateTime closed;
        bool acknowledged = false;
        bool removed = false;
        // Of a screen watch's alert (screenAlert): what the watch waits, in minutes.
        int minutes = 0;
        // Of "auth": it needs, or needed, a two-factor code, and nothing was rejected. (In the file `code`, a word of
        // its own beside the state and only where so: a program that does not know it reads a rejected login.)
        bool needsACode = false;
    };
    struct Change {
        QString key;
        QString name;
        QString state;
        bool needsACode = false;
    };
    // How the alerts are told at this moment (0.5.0, quiet_hours.h): not at all within the quiet hours, and again after
    // so many minutes of what is still wrong; 0: never.
    struct Telling {
        bool quiet = false;
        int remindAfter = 0;
    };
    // Something told before that is still wrong: since when, and of a screen watch, what it waits (Entry).
    struct Reminder {
        QString key;
        QString name;
        QString state;
        QDateTime opened;
        int minutes = 0;
        bool needsACode = false;
    };
    static constexpr int mostTracked = 10000;
    static constexpr int mostClosed = 1000;
    static constexpr qint64 mostBytes = 16LL * 1024 * 1024;

    explicit Incidents(QString file, std::function<QDateTime()> clock = QDateTime::currentDateTimeUtc,
                       QObject* parent = nullptr);
    ~Incidents() override;
    // Restored observations get the web watcher's two-minute startup/reconnect grace.
    void begin(const QString& scope);
    // The changes to tell now. One that settles while it is paused, or within quiet hours, is not told: once neither
    // is so any more, what is not as it was before the first of them is.
    QList<Change> observe(const QString& scope, const QList<Observation>& observations, const Telling& how);
    QList<Change> observe(const QString& scope, const QList<Observation>& observations)
    {
        return observe(scope, observations, Telling());
    }
    // The screen watches' ends that are to be told now: each of one whose start was told, and that was over while it
    // was paused or within quiet hours, where neither is so any more and it is over still. Each under its KVM's own
    // key, in the watch's state; once.
    QList<Change> endsToTell(const QString& scope, const Telling& how);
    // The screen watches whose start was kept back by a pause or the quiet hours, and that are dark still once neither
    // is so any more: each is told now as its start would have been, once (noteTold, so a "no signal" is reminded of
    // after and an "unchanged" is not). Under the KVM's own key, in the watch's state, with the entry's wait and start.
    // (The device path replays a kept change in observe; this is the screen path's equal.)
    QList<Reminder> startsToTell(const QString& scope, const Telling& how);
    // What to remind of now: each trouble (offline, no signal, a rejected login, an error; a screen watch's "no
    // signal") that was told, or reminded of, so many minutes ago or more and that the last look saw as it is; not
    // while it is paused or within quiet hours. Each is told by that, and comes again after as long. In memory: a
    // trouble of before a restart is not reminded of until it is told anew, as on the web.
    QList<Reminder> remindersDue(const QString& scope, const Telling& how);
    // A fresh authoritative inventory: missing devices cease monitoring, without pretending recovery.
    void reconcile(const QString& scope, const QSet<QString>& keys);
    QList<Entry> entries(const QString& scope) const;
    bool acknowledge(const QString& scope, const QString& id);
    void pause(const QString& scope, const QString& key, bool paused);
    QDateTime pausedUntil(const QString& scope, const QString& key = {}) const;
    bool flush();
    bool repair();
    bool damaged() const { return m_damaged; }
    QString problem() const { return m_problem; }
    QDateTime now() const { return m_clock().toUTC(); }
    static bool knownState(const QString& state);
    // A screen watch of this PC's own wall went off, or is over (`back`; screen_watch.h): an entry of its own, under
    // the KVM's key, a "#" and the watch ("no_signal", "unchanged"), in the state "screen-" and the watch; told at
    // once, with no settling (the watch waited its minutes). Whether it is to be told now: not while it, its KVM or the
    // scope are paused, nor within quiet hours. One that goes off then is not told, nor is its end; the end of one told
    // before is told later (endsToTell), unless it goes off again before that: it is known then.
    bool screenAlert(const QString& scope, const QString& key, const QString& name, const QString& watch, bool back,
                     int minutes, const Telling& how);
    bool screenAlert(const QString& scope, const QString& key, const QString& name, const QString& watch, bool back,
                     int minutes)
    {
        return screenAlert(scope, key, name, watch, back, minutes, Telling());
    }
    // The key of a screen watch's entries, and whether an entry's state is a screen watch's.
    static QString screenKey(const QString& key, const QString& watch) { return key + u'#' + watch; }
    static bool isScreenState(const QString& state);

signals:
    void changed();

private:
    struct Watch {
        QString scope;
        QString key;
        QString name;
        QString stable;
        QString pending;
        QString held;
        int count = 0;
        bool restored = true;
        QDateTime muted;
        // (Of this run alone, none of it written down.) The last look saw it.
        bool looked = false;
        // Of a screen watch: its start was not told, so that its end is not either; and its end is to be told yet.
        bool untold = false;
        bool endOwed = false;
        // When the trouble it is in was last told, or reminded of; none: it is in none that was.
        QDateTime told;
        // Of "auth", as the last look saw it: it needs a code (Observation::needsACode).
        bool needsACode = false;
    };
    void load();
    void dirty();
    void transition(const Watch& watch);
    // Whether nothing of it is told at the moment. (A screen watch is paused with its KVM too.)
    bool isHeld(const Watch& watch, const Telling& how) const;
    void noteTold(Watch& watch) const;
    void trim();
    QString m_file;
    std::function<QDateTime()> m_clock;
    QHash<QString, Watch> m_watches;
    QHash<QString, QDateTime> m_pauses;
    QHash<QString, QDateTime> m_grace;
    QList<Entry> m_entries;
    QTimer m_write;
    QString m_problem;
    bool m_dirty = false;
    bool m_damaged = false;
};

} // namespace qkvm::core
