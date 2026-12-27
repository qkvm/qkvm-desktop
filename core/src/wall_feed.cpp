#include <qkvm/core/wall_feed.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

#include <QPointer>

#include <qkvm/core/server_client.h>

namespace qkvm::core {

namespace {

// A picture that is a little older than the pace is as good as a new one: another screen that looks
// at the same machine has just had one taken.
constexpr double mayBeOlderByHalf = 0.5;

// The pace of pictures of a machine that is looked at closely, where the wall's own is slower.
constexpr double closelySeconds = 0.25;

// As many pictures are on their way at once, and no more.
constexpr qsizetype picturesAtATime = 4;
// A machine whose picture could not be had is asked again after this long at the earliest; one
// whose stream is only being woken, after this long at the latest.
constexpr int failedAgainAfterMs = 3000;
constexpr int wakingAgainAfterMs = 1000;

// After something was done to a machine: milliseconds from one look to the next. About 1, 3, 6 and
// 10 seconds after, as the page has it.
constexpr std::array looksAfterMs{900, 2200, 3300, 3600};

} // namespace

WallFeed::WallFeed(WallSource& source, int statusEveryMs, QObject* parent) : QObject(parent), m_source(&source)
{
    m_statusTimer.setInterval(statusEveryMs);
    connect(&m_statusTimer, &QTimer::timeout, this, &WallFeed::askStatus);
    connect(&m_pictureTimer, &QTimer::timeout, this, &WallFeed::askPictures);
    m_lookTimer.setSingleShot(true);
    connect(&m_lookTimer, &QTimer::timeout, this, &WallFeed::lookAgain);
    m_clock.start();
}

void WallFeed::start()
{
    ++m_run;
    m_running = true;
    // Whoever starts it has just been answered by the server.
    m_inContact = true;
    m_wallAsked = false;
    m_wallAskedAnew = false;
    m_hasTheWall = false;
    m_statusAsked = false;
    m_statusAskedAnew = false;
    m_statusAskedAnewAt.clear();
    m_pictureAsked.clear();
    m_pictureMoved.clear();
    m_pictureWaiting.clear();
    m_pictureDue.clear();
    m_pictured.clear();
    m_stills.clear();
    askWall();
    askStatus();
    m_statusTimer.start();
}

void WallFeed::stop()
{
    ++m_run;
    m_running = false;
    m_hasTheWall = false;
    m_statusTimer.stop();
    m_pictureTimer.stop();
    m_lookTimer.stop();
    m_looksLeft = 0;
}

void WallFeed::setSource(WallSource& source)
{
    // Not under a feed that is asking: its answers would be half one wall's and half the other's.
    if (m_running) {
        return;
    }
    m_source = &source;
    // (What the place before still answers is of a run that has ended, and is ignored as such.)
    m_wallAsked = false;
    m_statusAsked = false;
    m_statusAskedAnew = false;
    m_statusAskedAnewAt.clear();
    m_pictureAsked.clear();
    m_pictureMoved.clear();
    m_pictureWaiting.clear();
    m_pictureDue.clear();
    m_pictured.clear();
    m_stills.clear();
    // What the place before named is not this one's word.
    m_everySeconds = 1;
    m_liveForm = 0;
    const bool hadMachines = !m_machines.isEmpty();
    const bool hadStatus = !m_status.isEmpty();
    m_machines.clear();
    m_targets.clear();
    m_pictureOf.clear();
    m_status.clear();
    if (hadMachines) {
        emit wallChanged();
    }
    if (hadStatus) {
        emit statusChanged();
    }
}

void WallFeed::takeOrder(const QStringList& machines)
{
    QHash<QString, qsizetype> place;
    for (qsizetype at = 0; at < machines.size(); ++at) {
        place.insert(machines.at(at), at);
    }
    const QList<Machine> before = m_machines;
    std::ranges::stable_sort(m_machines, {},
                             [&](const Machine& machine) { return place.value(machine.id, machines.size()); });
    const bool same = std::ranges::equal(m_machines, before, {}, &Machine::id, &Machine::id);
    if (!same) {
        emit wallChanged();
    }
}

void WallFeed::lookAgainSoon()
{
    if (!m_running) {
        return;
    }
    const bool underWay = m_looksLeft > 0;
    m_looksLeft = static_cast<int>(looksAfterMs.size());
    if (!underWay) {
        m_lookTimer.start(looksAfterMs.front());
    }
}

void WallFeed::askAnew()
{
    // (What is asked here asks nothing while the feed is stopped; what is noted is forgotten
    // where it starts.) How the machines are, where that is being asked this moment, is asked once
    // more when that answer has come, as the list is: it may have been made before the change, and
    // say of a tile's machine what was so of the one before (the fresh review of the 0.4.0 manners,
    // L4; the page drops a status asked under another target).
    m_wallAskedAnew = m_wallAsked;
    m_statusAskedAnew = m_statusAsked;
    askWall();
    askStatus();
}

void WallFeed::lookNow()
{
    // (Stopped, nothing is asked, and nothing is noted for later: a start asks everything.)
    if (!m_running) {
        return;
    }
    m_statusAskedAnew = m_statusAsked;
    askStatus();
}

void WallFeed::lookNowAt(const QString& machine)
{
    // (As lookNow: stopped, nothing is asked, and nothing is noted for later.)
    if (!m_running) {
        return;
    }
    if (m_statusAsked) {
        if (!m_statusAskedAnewAt.contains(machine)) {
            m_statusAskedAnewAt.append(machine);
        }
        return;
    }
    askStatusOf({machine});
}

void WallFeed::lookAgain()
{
    if (!m_running || m_looksLeft <= 0) {
        m_looksLeft = 0;
        return;
    }
    --m_looksLeft;
    askStatus();
    if (m_looksLeft > 0) {
        m_lookTimer.start(looksAfterMs.at(looksAfterMs.size() - static_cast<std::size_t>(m_looksLeft)));
    }
}

void WallFeed::setShown(const QHash<QString, int>& widths)
{
    m_shown = widths;
    // A card that has just come into sight does not wait for the next look.
    if (m_pictureTimer.isActive()) {
        askPictures();
    }
}

int WallFeed::paceMs(const QString& machine) const
{
    return std::max(1, static_cast<int>(std::lround(paceSeconds(machine) * 1000)));
}

int WallFeed::tickMs() const
{
    const double fastest = m_closely.isEmpty() ? wallSeconds() : std::min(wallSeconds(), closelySeconds);
    return std::min(std::max(1, static_cast<int>(std::lround(fastest * 1000))), wakingAgainAfterMs);
}

void WallFeed::turnsBeginAnew()
{
    m_pictureWaiting.clear();
    m_pictureDue.clear();
    if (m_pictureTimer.isActive()) {
        m_pictureTimer.start(tickMs());
        askPictures();
    }
}

double WallFeed::wallSeconds() const
{
    return m_ownEveryMs.value_or(0) > 0 ? *m_ownEveryMs / 1000.0 : m_everySeconds;
}

double WallFeed::paceSeconds(const QString& machine) const
{
    return m_closely.contains(machine) ? std::min(wallSeconds(), closelySeconds) : wallSeconds();
}

int WallFeed::serverPaceMs() const
{
    return static_cast<int>(std::lround(m_everySeconds * 1000));
}

void WallFeed::setPictureEvery(std::optional<int> everyMs)
{
    if (everyMs == m_ownEveryMs) {
        return;
    }
    m_ownEveryMs = everyMs;
    // Whoever ends a pause, or chooses another pace, is looking at the wall now.
    turnsBeginAnew();
}

void WallFeed::setLookedAtClosely(const QSet<QString>& machines)
{
    if (machines == m_closely) {
        return;
    }
    m_closely = machines;
    // And one at once: whoever has just enlarged a machine is looking at it now.
    turnsBeginAnew();
}

std::optional<int> WallFeed::stillAgeOf(const QString& machine) const
{
    const auto still = m_stills.constFind(machine);
    if (still == m_stills.constEnd() || !still->ageSeconds) {
        return std::nullopt;
    }
    // As old as it was when it came, and older by the time since.
    const qint64 since = std::max<qint64>(0, m_clock.elapsed() - still->cameAtMs) / 1000;
    return static_cast<int>(std::min<qint64>(*still->ageSeconds + since, std::numeric_limits<int>::max()));
}

void WallFeed::showAnew()
{
    m_pictured.clear();
    turnsBeginAnew();
}

// An answer is taken only while the feed is still there and still in the run that asked: the source
// may outlive the feed, and a stop or a new start makes what was asked before nobody's business.
template <typename Answer, typename Then>
std::function<void(base::Result<Answer>)> WallFeed::whileAsking(Then then)
{
    return [self = QPointer<WallFeed>(this), run = m_run, then = std::move(then)](base::Result<Answer> answer) mutable {
        if (self != nullptr && run == self->m_run) {
            then(std::move(answer));
        }
    };
}

bool WallFeed::isGone(const base::Error& error)
{
    if (error.code == ServerClient::signedOut) {
        stop();
        emit signedOut();
        return true;
    }
    if (error.code == ServerClient::certificateChanged || error.code == ServerClient::certificateUnknown) {
        stop();
        emit certificateRefused();
        return true;
    }
    if (error.code == ServerClient::certificateRevoked) {
        // Nothing to say yes to: said, and not asked about.
        stop();
        emit certificateRevoked(QString::fromStdString(error.message));
        return true;
    }
    if (error.code == ServerClient::otherVersion) {
        // A QKVM came back that speaks another version of its API: no wall of "contact lost"
        // for as long as it is left standing, since one of the two has to be updated first.
        stop();
        emit otherVersion(QString::fromStdString(error.message));
        return true;
    }
    return false;
}

void WallFeed::noteContact(bool inContact)
{
    if (inContact != m_inContact) {
        m_inContact = inContact;
        emit contactChanged();
    }
}

void WallFeed::askWall()
{
    if (!m_running || m_wallAsked) {
        return;
    }
    m_wallAsked = true;
    m_source->askWall(whileAsking<Wall>([this](base::Result<Wall> answer) {
        m_wallAsked = false;
        if (!answer) {
            if (!isGone(answer.error())) {
                noteContact(false);
            }
            return;
        }
        // A tile the wall names another machine at now (its `target`, what this PC's own wall knows its KVM by, or its
        // address: pictureOf): the picture it had, and when its next was due, are the other's. Forgotten, so that its
        // first is asked at once, also while the wall's pictures are paused, as for a tile that has none (the page's
        // buildTiles makes such a tile anew, with no picture: the outside review of 0.2.1, and 3.4 for a server before
        // 0.4.0, whose tile only its address tells). Whoever shows the tile draws it afresh (MergedWall). So for a
        // tile the wall names no more: one put there again later, by the same id, has its first at once as any new
        // tile has, and nothing is kept of tiles that went (3.9).
        QHash<QString, QString> pictures;
        for (const Machine& machine : answer.value().machines) {
            pictures.insert(machine.id, pictureOf(machine));
        }
        for (auto before = m_pictureOf.cbegin(); before != m_pictureOf.cend(); ++before) {
            if (pictures.value(before.key()) != before.value()) {
                m_pictured.remove(before.key());
                m_stills.remove(before.key());
                m_pictureDue.remove(before.key());
                // (A picture on its way from before, of this tile, is not its next one's even where the tile shows the
                // same screen again by then: A to B to A, or taken from the wall and put there again, 3.4 and 3.9.
                // Marked only while one is out: r3.3.)
                if (m_pictureAsked.contains(before.key())) {
                    m_pictureMoved.insert(before.key());
                }
            }
        }
        m_pictureOf = std::move(pictures);
        m_machines = answer.value().machines;
        m_hasTheWall = true;
        m_targets.clear();
        for (const Machine& machine : std::as_const(m_machines)) {
            m_targets.insert(machine.id, machine.target);
        }
        m_everySeconds = answer.value().everySeconds;
        m_liveForm = answer.value().liveForm;
        // (0.4.0) How a machine was is of the machine its row says it was found at: where the wall names another at its
        // tile now, the row is that one's, and goes before anybody is told of the wall (its ports, its inputs, what it
        // can do), until a row of the machine there now comes. So does a row that says none where the wall names one
        // now (a tile that gains a mark: the row was of a server before 0.4.0, made before the machine there now was
        // known; the outside review of 0.2.1, 3.1), and one that says a machine where the wall names none.
        const bool another =
            m_status.removeIf([this](const auto& row) { return row.value().target != targetOf(row.key()); }) > 0;
        m_pictureTimer.start(tickMs());
        emit wallChanged();
        if (another) {
            emit statusChanged();
            // (And how the machine there now is, asked at once rather than at the feed's next turn; once more where it
            // is being asked this moment, as that answer may be of the wall before.)
            m_statusAskedAnew = m_statusAsked;
            askStatus();
        }
        askPictures();
        if (std::exchange(m_wallAskedAnew, false)) {
            askWall();
        }
    }));
}

void WallFeed::askStatus()
{
    askStatusOf({});
}

void WallFeed::askStatusOf(const QStringList& only)
{
    if (!m_running || m_statusAsked) {
        return;
    }
    m_statusAsked = true;
    const auto answered = whileAsking<QHash<QString, Status>>([this](base::Result<QHash<QString, Status>> answer) {
        m_statusAsked = false;
        // The place said meanwhile that a machine has come to something: this answer may have
        // been made before that, so it is asked once more, whatever this one says. (Not of a
        // place that does not answer: that one is asked again at the feed's own pace.) Once more of those machines
        // alone where that was said of them alone (lookNowAt), unless it is said of the whole wall as well.
        const bool anew = std::exchange(m_statusAskedAnew, false);
        const QStringList anewAt = std::exchange(m_statusAskedAnewAt, {});
        if (!answer) {
            if (!isGone(answer.error())) {
                noteContact(false);
                emit statusObserved(false);
            }
            return;
        }
        noteContact(true);
        QHash<QString, Status> rows = std::move(answer).value();
        // Somebody added or removed a machine elsewhere: this wall follows.
        const bool sameMachines =
            rows.size() == m_machines.size() &&
            std::ranges::all_of(m_machines, [&](const Machine& machine) { return rows.contains(machine.id); });
        // (0.4.0) A row that says it was found at another machine than the one this wall names at its tile is not
        // taken: its ports, its inputs and what it can do are that one's, the tile pointed at it since the wall was
        // fetched. The row taken before stays where it is of the machine there (another went with the wall that named
        // it: askWall), and the wall is asked for again, as the page does (applyStatuses). A row that says none (a
        // server before 0.4.0) is taken only where the wall names none at its tile either: where it names one, the row
        // may be of the machine there before (a server put to 0.4.0, and the tile pointed elsewhere, between the two
        // answers), or the wall the server's before it was put back (the outside review of 0.2.1, 3.1); so it is not
        // taken either, and the wall is asked for again. One whose mark is in a shape this program does not know is
        // taken where the wall names its tile so too (core::unknownMark, which nothing is sent to: only how it is is
        // shown).
        bool elsewhere = false;
        for (const Machine& machine : std::as_const(m_machines)) {
            const auto row = rows.find(machine.id);
            if (row == rows.end() || row->target == machine.target) {
                continue;
            }
            elsewhere = true;
            if (const auto kept = m_status.constFind(machine.id);
                kept != m_status.constEnd() && kept->target == machine.target) {
                *row = *kept;
                // (What it says of the input on screen is of an earlier answer: no word of it to keyboard and mouse
                // held on that machine, which this answer did not say anything of (Status::inputNotRead; the third
                // re-check of the outside review of 0.2.1, t3.6).)
                row->inputNotRead = true;
            } else {
                rows.erase(row);
            }
        }
        m_status = std::move(rows);
        emit statusChanged();
        emit statusObserved(true);
        if (elsewhere) {
            // (Where the wall is being asked for this moment, its answer may have been made before the edit: once
            // more.)
            m_wallAskedAnew = m_wallAsked;
        }
        if (!sameMachines || elsewhere) {
            askWall();
        }
        if (anew) {
            askStatus();
        } else if (!anewAt.isEmpty()) {
            askStatusOf(anewAt);
        }
    });
    if (only.isEmpty()) {
        m_source->askStatus(answered);
    } else {
        m_source->askStatusAt(only, answered);
    }
}

void WallFeed::askPictures()
{
    if (!m_running) {
        return;
    }
    // Paused: nothing new for the wall. A card that has no picture yet gets its first; and a
    // machine that is looked at closely is another matter.
    const bool paused = m_ownEveryMs == 0;
    // (A turn that comes before the next look is taken now: a moment early is not a look missed.)
    const qint64 by = m_clock.elapsed() + tickMs() / 2;
    for (const Machine& machine : std::as_const(m_machines)) {
        const QString& id = machine.id;
        // Not looked at, or without a picture to give; the last one asked for is still out, or it
        // waits for a question that is free already; or its turn has not come.
        // (Never of a PC with Intel AMT in health only: hasAScreenToShow.)
        const auto said = m_status.constFind(id);
        const bool hasOne = hasAScreenToShow(machine, said == m_status.constEnd() ? nullptr : &*said);
        if (!m_shown.contains(id) || !hasOne || m_pictureAsked.contains(id) || m_pictureWaiting.contains(id) ||
            (paused && !m_closely.contains(id) && m_pictured.contains(id)) || m_pictureDue.value(id) > by) {
            continue;
        }
        m_pictureWaiting.append(id);
    }
    sendPictures();
}

void WallFeed::sendPictures()
{
    while (m_running && m_pictureAsked.size() < picturesAtATime && !m_pictureWaiting.isEmpty()) {
        const QString id = m_pictureWaiting.takeFirst();
        const auto shown = m_shown.constFind(id);
        // Its card went out of sight while it waited.
        if (shown == m_shown.constEnd()) {
            continue;
        }
        m_pictureAsked.insert(id);
        const qint64 sent = m_clock.elapsed();
        // (0.4.0) Of the machine this wall names at its tile, as the page asks for the picture of the tile it has.
        // (Its answer is held to whose screen the tile's picture was of then, its address too: pictureOf.)
        m_source->askSnapshot(id, *shown, paceSeconds(id) * mayBeOlderByHalf, targetOf(id),
                              [self = QPointer<WallFeed>(this), run = m_run, id, sent,
                               of = m_pictureOf.value(id)](const base::Result<Snapshot>& answer) {
                                  // (As whileAsking has it: only while the feed is there, and in this run.)
                                  if (self != nullptr && run == self->m_run) {
                                      self->pictureAnswered(id, sent, of, answer);
                                  }
                              });
    }
}

QString WallFeed::targetOf(const QString& machine) const
{
    // (By a table made once for each wall: asked for every row at every status, at every picture; the outside review of
    // 0.2.1.)
    return m_targets.value(machine);
}

void WallFeed::pictureAnswered(const QString& machine, qint64 sent, const QString& asked,
                               const base::Result<Snapshot>& answer)
{
    m_pictureAsked.remove(machine);
    const bool moved = m_pictureMoved.remove(machine);
    if (!answer && isGone(answer.error())) {
        return;
    }
    // A picture of the machine the tile was at when it was asked for, which the wall names another at now (fetched
    // again meanwhile): that one's, and not shown on the tile; and a picture the server gave none of for the machine at
    // the tile is no error of the machine's (409 machine_changed: the wall is asked for again, ServerClient). Either
    // way the next is asked at the pace, of the machine there now; but the first of one the tile has no picture of yet
    // (the wall named it while this was on its way) at once, as askWall has it, not a pace later (the outside review of
    // 0.2.1: the server's pace while the wall's own is paused, an hour in a test). (0.4.0; and of a wall that names
    // none, a tile at another address now, or none: 3.4, 3.9.)
    const bool stale = moved || asked != m_pictureOf.value(machine);
    if (stale || (!answer && answer.error().code == "machine_changed")) {
        if (stale && !m_pictured.contains(machine)) {
            askPictures();
            return;
        }
        m_pictureDue.insert(machine, sent + paceMs(machine));
        sendPictures();
        return;
    }
    // At the pace of now: another may have been chosen while this one was on its way.
    const int pace = paceMs(machine);
    // When its next turn comes, counted from when the question went out, as the page counts it. A
    // stream that is only being woken has pictures within a second; anything else that fails is
    // asked less often than a machine that delivers. Written down before anybody is told of the
    // answer: whoever is told may say there and then what is shown, and that is not this
    // machine's next turn.
    const bool waking = !answer && answer.error().code == "no_stream";
    const int again = answer ? pace : waking ? std::min(pace, wakingAgainAfterMs) : std::max(pace, failedAgainAfterMs);
    m_pictureDue.insert(machine, sent + again);
    if (answer) {
        m_pictured.insert(machine);
        // A still kept between sessions, and how old it was when it came (stillAgeOf); a picture
        // that is none takes its place.
        if (answer.value().still) {
            m_stills.insert(machine, Still{answer.value().ageSeconds, m_clock.elapsed()});
        } else {
            m_stills.remove(machine);
        }
        emit pictureCame(machine, answer.value().picture, answer.value().signal);
    } else {
        emit pictureFailed(machine, QString::fromStdString(answer.error().code),
                           QString::fromStdString(answer.error().message));
    }
    sendPictures();
}

} // namespace qkvm::core
