#include <qkvm/core/screen_watch.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <tuple>
#include <utility>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>

#include <qkvm/core/kvmd_answers.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

const QString noSignalWatch = u"no_signal"_s;
const QString unchangedWatch = u"unchanged"_s;
const QString stateFile = u"screens.json"_s;
constexpr int mostMachinesKept = 10'000;
// The most a stamp may be to be one a start reads back (sixteen digits) with room for the next to be: a restored one
// above it (a clock gives 13 digits) is no reason for the next to be one that cannot be read (x5.3).
constexpr qint64 mostStamp = 999'999'999'999'999;

// A thing of a file thread under way, counted from the moment it is given until it is done (ScreenWatch::isFiling).
class Counted {
public:
    explicit Counted(std::atomic<int>& count) : m_count(count) {}
    ~Counted() { --m_count; }
    Counted(const Counted&) = delete;
    Counted& operator=(const Counted&) = delete;
    Counted(Counted&&) = delete;
    Counted& operator=(Counted&&) = delete;

private:
    std::atomic<int>& m_count;
};

bool isAnId(const QString& id)
{
    static const QRegularExpression shape(u"\\A[A-Za-z0-9_-]{1,64}\\z"_s);
    return shape.match(id).hasMatch();
}

bool isAStamp(const QString& stamp)
{
    static const QRegularExpression shape(u"\\A[0-9]{1,16}\\z"_s);
    return shape.match(stamp).hasMatch();
}

bool isAWatch(const QString& watch)
{
    return watch == noSignalWatch || watch == unchangedWatch;
}

// The pictures kept of a KVM in `folder`: "<id>-<stamp>.jpg".
QStringList keptOf(const QString& folder, const QString& machine)
{
    QStringList found;
    const QStringList names = QDir(folder).entryList({machine + u"-*.jpg"_s}, QDir::Files);
    for (const QString& name : names) {
        if (isAStamp(name.mid(machine.size() + 1).chopped(4))) {
            found.append(name);
        }
    }
    return found;
}

// The stamp a kept picture's name says.
qint64 stampOfName(const QString& name, const QString& machine)
{
    return name.mid(machine.size() + 1).chopped(4).toLongLong();
}

QJsonObject written(const ScreenWatch::Event& event)
{
    return {
        {u"watch"_s, event.watch},
        {u"back"_s, event.back},
        {u"minutes"_s, event.minutes},
        {u"lasted"_s, static_cast<double>(event.lastedMs)},
        {u"at"_s, event.at.toUTC().toString(Qt::ISODateWithMs)},
        {u"stamp"_s, event.stamp},
        {u"pictureAt"_s, event.pictureAt.isValid() ? event.pictureAt.toUTC().toString(Qt::ISODateWithMs) : QString()}};
}

std::optional<ScreenWatch::Event> eventFrom(const QString& machine, const QJsonValue& value)
{
    const QJsonObject said = value.toObject();
    ScreenWatch::Event event;
    event.machine = machine;
    event.watch = said.value("watch"_L1).toString();
    event.back = said.value("back"_L1).toBool();
    event.minutes = ScreenWatch::minutesFrom(said.value("minutes"_L1).toInteger());
    event.lastedMs = std::max<qint64>(0, said.value("lasted"_L1).toInteger());
    event.at = QDateTime::fromString(said.value("at"_L1).toString(), Qt::ISODateWithMs);
    event.stamp = said.value("stamp"_L1).toString();
    event.pictureAt = QDateTime::fromString(said.value("pictureAt"_L1).toString(), Qt::ISODateWithMs);
    if (!isAWatch(event.watch) || !event.at.isValid() || (!event.stamp.isEmpty() && !isAStamp(event.stamp))) {
        return std::nullopt;
    }
    return event;
}

} // namespace

ScreenWatch::ScreenWatch(QObject* parent) : ScreenWatch(Times{}, parent) {}

ScreenWatch::ScreenWatch(Times times, QObject* parent) : QObject(parent), m_times(std::move(times))
{
    m_files->setMaxThreadCount(1);
    m_state->setMaxThreadCount(1);
    m_rounds.setInterval(std::max(50, m_times.roundMs));
    connect(&m_rounds, &QTimer::timeout, this, &ScreenWatch::round);
    m_writeTimer.setSingleShot(true);
    connect(&m_writeTimer, &QTimer::timeout, this, [this] {
        if (std::exchange(m_writeSoon, false)) {
            write();
        }
    });
}

ScreenWatch::~ScreenWatch()
{
    // A round's comparing in the pool stops after the picture in hand: the program's end does not wait for the rest of
    // it (review 4's LOW 5).
    m_stop->store(true);
    if (std::exchange(m_writeSoon, false)) {
        write(); // (what was to be written at the next turn of the event loop is written now, v5.2)
    }
    // What its threads still have to do is a file or two of a few kilobytes and one picture: waited for, so long at the
    // most in all, on this thread (a disk that hangs holds it no longer). What is left then is the program's
    // application object's to see to the end of, after everything else of it is gone; its answers find nobody here.
    QList<QThreadPool*> pools{m_files.get(), m_state.get()};
    for (QThreadPool* const lane : std::as_const(m_lanes)) {
        pools.append(lane);
    }
    QElapsedTimer waited;
    waited.start();
    bool done = true;
    for (QThreadPool* const pool : std::as_const(pools)) {
        const qint64 left = std::max<qint64>(0, m_times.filesWithinMs - waited.elapsed());
        done = pool->waitForDone(static_cast<int>(left)) && done;
    }
    if (done) {
        return;
    }
    qWarning(
        "qKVM: the screen watches' files were still being read or written as they went: left to end by themselves");
    QCoreApplication* const program = QCoreApplication::instance();
    const auto leave = [program](std::unique_ptr<QThreadPool>& pool) {
        if (program != nullptr && !pool->waitForDone(0)) {
            pool.release()->setParent(program);
        } else {
            pool->waitForDone(); // (no program to hand them to)
        }
    };
    leave(m_files);
    leave(m_state);
    for (QThreadPool* const lane : std::as_const(m_lanes)) {
        if (program != nullptr && !lane->waitForDone(0)) {
            lane->setParent(program);
        } else {
            lane->waitForDone();
        }
    }
}

void ScreenWatch::filing(std::function<void()> task, QThreadPool* where)
{
    ++*m_outstanding;
    (where != nullptr ? where : m_files.get())
        ->start([told = m_times.whileFiling, outstanding = m_outstanding, task = std::move(task)] {
            const Counted counted(*outstanding);
            if (told) {
                told();
            }
            task();
        });
}

QThreadPool* ScreenWatch::laneOf(const QString& machine)
{
    QThreadPool*& lane = m_lanes[{machine, m_epoch.value(machine)}];
    if (lane == nullptr) {
        lane = new QThreadPool(this); // NOLINT(cppcoreguidelines-owning-memory): this watch's child
        lane->setMaxThreadCount(1);
    }
    return lane;
}

QThreadPool* ScreenWatch::laneIfAny(const QString& machine) const
{
    return m_lanes.value({machine, m_epoch.value(machine)}, nullptr);
}

void ScreenWatch::dropLane(const QString& machine, quint64 epoch)
{
    if (QThreadPool* const lane = m_lanes.take({machine, epoch}); lane != nullptr) {
        lane->deleteLater(); // (it ends what it has been given, and nothing is waited for here)
    }
}

qint64 ScreenWatch::now() const
{
    if (m_times.clockMs) {
        return m_times.clockMs();
    }
    static const QElapsedTimer clock = [] {
        QElapsedTimer started;
        started.start();
        return started;
    }();
    return clock.elapsed();
}

QDateTime ScreenWatch::wallNow() const
{
    return m_times.wallClock ? m_times.wallClock() : QDateTime::currentDateTimeUtc();
}

int ScreenWatch::minutesFrom(qint64 value)
{
    return value <= 0 ? 0 : static_cast<int>(std::min<qint64>(value, mostMinutes));
}

QByteArray ScreenWatch::fingerprint(const uchar* rgb, int width, int height, qsizetype bytesPerLine)
{
    QByteArray squaresOf(qsizetype{across} * down, '\0');
    if (rgb == nullptr || width <= 0 || height <= 0 || bytesPerLine < qsizetype{width} * 3) {
        return squaresOf;
    }
    std::array<int, across + 1> edges{};
    for (int x = 0; x <= across; ++x) {
        edges.at(static_cast<std::size_t>(x)) = (x * width / across) * 3;
    }
    for (int row = 0; row < down; ++row) {
        const int top = row * height / down;
        const int bottom = std::max((row + 1) * height / down, top + 1);
        const int step = std::max(1, (bottom - top) / linesRead);
        std::array<qint64, across> sums{};
        int read = 0;
        for (int y = top; y < std::min(bottom, height); y += step) {
            ++read;
            const std::span<const uchar> line(rgb + (qsizetype{y} * bytesPerLine), static_cast<std::size_t>(width) * 3);
            for (int x = 0; x < across; ++x) {
                qint64 sum = 0;
                for (int at = edges.at(static_cast<std::size_t>(x)); at < edges.at(static_cast<std::size_t>(x) + 1);
                     ++at) {
                    sum += line[static_cast<std::size_t>(at)];
                }
                sums.at(static_cast<std::size_t>(x)) += sum;
            }
        }
        for (int x = 0; x < across; ++x) {
            const qint64 values =
                qint64{read} * (edges.at(static_cast<std::size_t>(x) + 1) - edges.at(static_cast<std::size_t>(x)));
            squaresOf[(row * across) + x] =
                static_cast<char>(values > 0 ? sums.at(static_cast<std::size_t>(x)) / values : 0);
        }
    }
    return squaresOf;
}

bool ScreenWatch::differs(const QByteArray& one, const QByteArray& other)
{
    if (one.size() != other.size()) {
        return true;
    }
    int moved = 0;
    for (qsizetype at = 0; at < one.size(); ++at) {
        if (std::abs(static_cast<uchar>(one.at(at)) - static_cast<uchar>(other.at(at))) > levels &&
            ++moved >= squares) {
            return true;
        }
    }
    return false;
}

void ScreenWatch::shrinkWith(std::function<std::optional<QByteArray>(const QByteArray& jpeg)> shrink)
{
    m_times.shrink = std::move(shrink);
}

void ScreenWatch::keepIn(const QString& folder)
{
    m_folder = folder;
    m_snapshot = std::make_shared<Snapshot>(); // (what is queued for the folder before goes on as it is)
    m_reading = !folder.isEmpty();
    if (folder.isEmpty()) {
        return;
    }
    // Read in its thread, and taken in on this one (review 4's LOW 5: up to a megabyte of JSON at a start). In the
    // thread the state is written in, behind what is queued for it: a KVM taken off the wall just before is not read
    // back from the file as it stood before (the seventh re-check of the outside review of 0.2.1, x5.5).
    const QPointer<ScreenWatch> self(this);
    filing(
        [self, folder, mostBytes = m_times.mostReadBytes] {
            QHash<QString, Machine> machines = stateIn(folder, mostBytes);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, folder, machines = std::move(machines)]() mutable {
                    if (self != nullptr) {
                        self->takeIn(folder, std::move(machines));
                    }
                },
                Qt::QueuedConnection);
        },
        m_state.get());
}

void ScreenWatch::takeIn(const QString& folder, QHash<QString, Machine> machines)
{
    if (!m_reading || folder != m_folder) {
        return; // (kept elsewhere since)
    }
    m_reading = false;
    for (const QString& gone : std::exchange(m_forgottenWhileReading, {})) {
        machines.remove(gone);
    }
    QList<std::pair<QString, QString>> newest; // each KVM's newest stamp, whose picture is to be there
    for (auto one = machines.begin(); one != machines.end(); ++one) {
        // The next stamp is above every one in the history it comes back to, whatever the clock says now: the same one
        // given twice would take a picture's name from an older alert (the sixth re-check of the outside review of
        // 0.2.1, w5.4); but not above what a file can hold that a start reads back (a hand-edited one of sixteen nines
        // would make every later stamp one too long to be read; the seventh, x5.3).
        for (const Event& event : std::as_const(one->said)) {
            if (const qint64 stamp = event.stamp.toLongLong(); stamp <= mostStamp) {
                m_stamped = std::max(m_stamped, stamp);
            }
        }
        for (const Event& event : std::as_const(one->said)) {
            if (!event.stamp.isEmpty()) {
                newest.append({one.key(), event.stamp});
                break;
            }
        }
        if (!m_machines.contains(one.key())) {
            m_machines.insert(one.key(), std::move(one.value()));
        }
    }
    if (std::exchange(m_writeOnceRead, false)) {
        write();
    }
    emit readBack();
    // The pictures are looked for after the start's reading is told, in the file thread, and not before it: a folder
    // that is slow to list does not hold back the watches meanwhile (the seventh re-check, x5.6).
    if (!newest.isEmpty()) {
        const QPointer<ScreenWatch> self(this);
        filing([self, folder, newest] {
            // A folder that cannot be looked into is not taken for one that is empty; one that is looked into and holds
            // no picture names none (the seventh, w5.3).
            const QDir dir(folder);
            if (!QFileInfo(folder).isDir() || !dir.isReadable()) {
                return;
            }
            const QStringList names = dir.entryList({u"*.jpg"_s}, QDir::Files);
            const QSet<QString> have(names.cbegin(), names.cend());
            QList<std::pair<QString, QString>> missing;
            for (const auto& [machine, stamp] : newest) {
                if (!have.contains(machine + u'-' + stamp + u".jpg"_s)) {
                    missing.append({machine, stamp});
                }
            }
            if (missing.isEmpty()) {
                return;
            }
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, folder, missing] {
                    if (self != nullptr) {
                        self->dropMissing(folder, missing);
                    }
                },
                Qt::QueuedConnection);
        });
    }
}

void ScreenWatch::dropMissing(const QString& folder, const QList<std::pair<QString, QString>>& missing)
{
    if (folder != m_folder) {
        return;
    }
    bool changed = false;
    for (const auto& [machine, stamp] : missing) {
        const auto found = m_machines.find(machine);
        if (found == m_machines.end()) {
            continue;
        }
        for (Event& event : found->said) {
            if (event.stamp == stamp) {
                event.stamp.clear();
                event.pictureAt = QDateTime();
                changed = true;
            }
        }
    }
    if (changed) {
        writeSoon();
    }
}

void ScreenWatch::watch(std::function<QList<Watched>()> watched)
{
    m_who = std::move(watched);
    m_rounds.start();
}

void ScreenWatch::saw(const QString& machine, const QByteArray& picture, bool signal)
{
    if (!m_watched.contains(machine)) {
        return;
    }
    Machine& one = m_machines[machine];
    if (!signal) {
        one.darkSeen = true;
        return;
    }
    const std::optional<QSize> size = kvmd::pictureSize(picture);
    const qint64 pixels = size ? qint64{size->width()} * size->height() : 0;
    if (pixels <= 0 || !picture.startsWith("\xff\xd8")) {
        return;
    }
    const quint64 number = ++one.pictures;
    // (The smallest of those since the last round: the quickest to compare.)
    if (!one.pending || pixels <= one.pending->pixels) {
        one.pending = Seen{picture, wallNow(), pixels, number};
    }
}

void ScreenWatch::forget(const QString& machine)
{
    m_machines.remove(machine);
    const bool telling = isTellingOf(machine);
    const quint64 left = m_epoch.value(machine);
    // Its pictures go: in its own thread where one of them may be being kept (the seventh re-check of the outside
    // review of 0.2.1, x5.2), those up to now, so that one of a KVM put back under its id is not taken with them.
    if (!m_folder.isEmpty() && isAnId(machine)) {
        m_stamped = std::max(m_stamped, wallNow().toMSecsSinceEpoch());
        removeKept(machine, m_stamped, telling ? laneIfAny(machine) : nullptr);
    }
    // (What is on its way for it is of nobody now, whoever comes under its id: counted only where something is on its
    // way, and no longer than it is; the fifth re-check of the outside review of 0.2.1, v5.8.)
    if (telling) {
        ++m_epoch[machine];
    } else {
        m_epoch.remove(machine);
        dropLane(machine, left);
    }
    m_watched.remove(machine);
    if (m_reading) {
        m_forgottenWhileReading.insert(machine); // (what is read back of it goes too)
    }
    write();
}

void ScreenWatch::removeKept(const QString& machine, qint64 upTo, QThreadPool* where)
{
    filing(
        [folder = m_folder, machine, upTo] {
            for (const QString& name : keptOf(folder, machine)) {
                const qint64 stamp = stampOfName(name, machine);
                if (stamp <= upTo || stamp > mostStamp) {
                    QFile::remove(QDir(folder).filePath(name));
                }
            }
        },
        where);
}

QStringList ScreenWatch::standing(const QString& machine) const
{
    QStringList all = m_machines.value(machine).told.values();
    all.sort();
    return all;
}

QList<ScreenWatch::Event> ScreenWatch::told(const QString& machine) const
{
    return m_machines.value(machine).said;
}

void ScreenWatch::round()
{
    // (Not before what stands is read back: what is told then is told of what was, and written over it.)
    if (m_comparing || !m_who || m_reading) {
        return;
    }
    const qint64 at = now();
    QList<Watched> machines = m_who();
    machines.removeIf([](const Watched& each) { return each.noSignal <= 0 && each.unchanged <= 0; });
    m_watched.clear();
    for (const Watched& each : std::as_const(machines)) {
        m_watched.insert(each.machine);
    }
    // Not watched any more (its watches switched off, or off the wall): nothing of it stands, but what was told.
    for (auto one = m_machines.begin(); one != m_machines.end(); ++one) {
        if (!m_watched.contains(one.key())) {
            QList<Event> said = std::move(one->said);
            *one = Machine{};
            one->said = std::move(said);
        }
    }
    QHash<QString, Seen> todo;
    for (const Watched& each : std::as_const(machines)) {
        Machine& machine = m_machines[each.machine];
        if (each.unchanged <= 0) {
            // (Watched for no signal alone: the last picture with a signal is kept in mind, for its alert.)
            if (machine.pending) {
                machine.lastLit = machine.pending;
            }
            machine.pending.reset();
            machine.reference.clear();
            machine.sameSince.reset();
            machine.lastNew.reset();
            machine.darkSeen = false;
            machine.told.remove(unchangedWatch);
        } else if (machine.pending && machine.pending->number > machine.lastCompared) {
            todo.insert(each.machine, *machine.pending);
        }
        if (each.noSignal <= 0) {
            machine.darkSince.reset();
            machine.told.remove(noSignalWatch);
        }
    }
    // At the first round and every so often from then: the pictures kept too long deleted. (At the first round too: a
    // program that never runs for an hour kept them for ever, review 4's LOW 4. Those of a KVM that left the wall go
    // as it leaves, forget.)
    const bool sweep = !m_sweptAt || at - *m_sweptAt >= m_times.sweepEveryMs;
    if (!m_folder.isEmpty() && sweep) {
        m_sweptAt = at;
        filing([folder = m_folder, oldest = wallNow().addMSecs(-m_times.keepDays * m_times.dayMs)] {
            const QStringList names = QDir(folder).entryList({u"*.jpg"_s}, QDir::Files);
            for (const QString& name : names) {
                const QFileInfo file(QDir(folder).filePath(name));
                if (file.lastModified().toUTC() < oldest) {
                    QFile::remove(file.filePath());
                }
            }
        });
    }
    if (todo.isEmpty()) {
        finishRound(machines, {}, {}, at);
        return;
    }
    // Decoded and shrunk beside the interface, which goes on meanwhile; told back on it.
    m_comparing = true;
    const QPointer<ScreenWatch> self(this);
    QThreadPool::globalInstance()->start([self, todo, machines, at, most = m_times.roundMostMs,
                                          told = m_times.whileComparing, shrink = m_times.shrink, stop = m_stop] {
        if (told) {
            told();
        }
        QHash<QString, std::optional<QByteArray>> compared;
        QElapsedTimer took;
        took.start();
        for (auto one = todo.cbegin(); one != todo.cend(); ++one) {
            if (took.elapsed() > most) {
                break; // (what is left waits for the next round)
            }
            if (stop->load()) {
                break; // (this is gone: nobody waits for the rest, and the program's end does not either)
            }
            compared.insert(one.key(), shrink ? shrink(one->picture) : std::nullopt);
        }
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, machines, compared, todo, at] {
                if (self != nullptr) {
                    self->m_comparing = false;
                    self->finishRound(machines, compared, todo, at);
                }
            },
            Qt::QueuedConnection);
    });
}

void ScreenWatch::finishRound(const QList<Watched>& machines, const QHash<QString, std::optional<QByteArray>>& compared,
                              const QHash<QString, Seen>& todo, qint64 at)
{
    QList<Event> events;
    QHash<QString, Seen> pictures;
    for (const Watched& each : machines) {
        const auto found = m_machines.find(each.machine);
        if (found == m_machines.end() || !m_watched.contains(each.machine)) {
            continue; // (taken off the wall while the pictures were compared)
        }
        if (each.noSignal > 0) {
            const QList<Event> darkOnes = dark(each, *found, at);
            for (const Event& one : darkOnes) {
                if (!one.back && found->lastLit) {
                    pictures.insert(each.machine + u'\n' + one.watch, *found->lastLit);
                }
            }
            events.append(darkOnes);
        }
        if (each.unchanged > 0) {
            const auto seen = todo.constFind(each.machine);
            const auto shrunkOne = compared.constFind(each.machine);
            const bool wasCompared = seen != todo.constEnd() && shrunkOne != compared.constEnd();
            const QList<Event> sameOnes = same(each, *found, wasCompared ? std::optional<Seen>(*seen) : std::nullopt,
                                               wasCompared ? *shrunkOne : std::nullopt, at);
            for (const Event& one : sameOnes) {
                if (!one.back && wasCompared) {
                    pictures.insert(each.machine + u'\n' + one.watch, *seen);
                }
            }
            events.append(sameOnes);
        }
    }
    if (!events.isEmpty()) {
        tell(std::move(events), pictures);
    }
}

QList<ScreenWatch::Event> ScreenWatch::dark(const Watched& each, Machine& machine, qint64 at)
{
    const auto event = [&](bool back, qint64 lasted) {
        return Event{each.machine, noSignalWatch, back, each.noSignal, lasted, wallNow(), {}, {}};
    };
    if (each.state == "no_signal"_L1) {
        if (!machine.darkSince) {
            machine.darkSince = at;
        }
        const qint64 lasted = at - *machine.darkSince;
        if (!machine.told.contains(noSignalWatch) && lasted >= each.noSignal * m_times.minuteMs) {
            machine.told.insert(noSignalWatch);
            return {event(false, lasted)};
        }
        return {};
    }
    if (each.state.isEmpty() || each.state == "offline"_L1 || each.state == "auth"_L1 || each.state == "error"_L1 ||
        each.state == "connecting"_L1) {
        // Not known to have a signal or none (it does not answer): the run of no signal is over, and what went off
        // stands.
        machine.darkSince.reset();
        return {};
    }
    const qint64 lasted = machine.darkSince ? at - *machine.darkSince : 0;
    machine.darkSince.reset();
    if (each.state == "online"_L1 && machine.told.remove(noSignalWatch)) {
        return {event(true, lasted)};
    }
    return {};
}

QList<ScreenWatch::Event> ScreenWatch::same(const Watched& each, Machine& machine, const std::optional<Seen>& seen,
                                            const std::optional<QByteArray>& found, qint64 at)
{
    const auto event = [&](bool back, qint64 lasted) {
        return Event{each.machine, unchangedWatch, back, each.unchanged, lasted, wallNow(), {}, {}};
    };
    const qint64 gap = m_times.gapMinutes * m_times.minuteMs;
    if (std::exchange(machine.darkSeen, false)) {
        // A picture without a signal: no picture of the screen. The run starts again with the next one that has it.
        machine.reference.clear();
        machine.sameSince.reset();
        machine.lastNew.reset();
    }
    if (!seen) {
        if (machine.lastNew && at - *machine.lastNew > gap) {
            // Nobody looked for a long while.
            machine.reference.clear();
            machine.sameSince.reset();
            machine.lastNew.reset();
        }
        return {};
    }
    if (machine.pending && machine.pending->number == seen->number) {
        machine.pending.reset();
    }
    machine.lastCompared = std::max(machine.lastCompared, seen->number);
    if (!found) {
        return {}; // (no JPEG, or one that could not be decoded: not compared)
    }
    machine.lastLit = seen;
    if (machine.reference.isEmpty() || !machine.sameSince || (machine.lastNew && at - *machine.lastNew > gap)) {
        machine.reference = *found;
        machine.sameSince = at;
        machine.lastNew = at;
        return {};
    }
    if (differs(machine.reference, *found)) {
        const qint64 lasted = at - *machine.sameSince;
        machine.reference = *found;
        machine.sameSince = at;
        machine.lastNew = at;
        if (machine.told.remove(unchangedWatch)) {
            return {event(true, lasted)};
        }
        return {};
    }
    machine.lastNew = at;
    const qint64 lasted = at - *machine.sameSince;
    if (!machine.told.contains(unchangedWatch) && lasted >= each.unchanged * m_times.minuteMs) {
        machine.told.insert(unchangedWatch);
        return {event(false, lasted)};
    }
    return {};
}

void ScreenWatch::tell(QList<Event> events, const QHash<QString, Seen>& pictures)
{
    // All of them are in the history, and in the file, as they are found, in the order found (the fifth re-check of the
    // outside review of 0.2.1): a round's alerts are no longer on their way in pieces, each filed when its own picture
    // is kept. So that nothing found is lost with a program that ended meanwhile (u5.1: a recovery found while the
    // outage's picture was being kept), none is left unfiled where a handler of the first ends the program (v5.1), and
    // the history is written once for the round and not once for each picture (v5.2). An alert that has a picture to
    // keep has its stamp from the start; where it is not kept after all, the history is told so (say).
    for (Event& event : events) {
        if (!event.back && !m_folder.isEmpty() && isAnId(event.machine)) {
            if (const auto picture = pictures.constFind(event.machine + u'\n' + event.watch);
                picture != pictures.cend()) {
                // Stamps given here, each never one given before: milliseconds since 1970.
                m_stamped = std::max(wallNow().toMSecsSinceEpoch(), m_stamped + 1);
                event.stamp = QString::number(m_stamped);
                event.pictureAt = picture->at;
            }
        }
        Machine& machine = m_machines[event.machine];
        // Not said yet, so the file does not say that it stands (or is over) until it is (w5.2).
        std::pair<int, bool>& unsaid = machine.unsaid[event.watch];
        if (unsaid.first++ == 0) {
            unsaid.second = event.back;
        }
        machine.said.prepend(event);
        while (machine.said.size() > mostTold) {
            machine.said.removeLast();
        }
    }
    write();
    // Said at once: an alert that has no picture to keep and no earlier alert of its own KVM on its way. The others are
    // said once their pictures are kept, each KVM's by the same thread in the order they were found in: an alert with
    // no picture (a screen that came back) is said behind the alert of the same KVM whose picture is being kept (the
    // third re-check of the outside review of 0.2.1, t5.3: the later one was said first), also where the folder was
    // taken away meanwhile (the fifth, t5.3), and behind nobody else's (the fourth, u5.2: one count held back every
    // KVM's alerts for the picture of one that was slow to keep).
    QList<Event> now;
    QStringList order;
    QHash<QString, QList<Event>> later;
    for (const Event& event : std::as_const(events)) {
        const bool waits = m_tellingOf.contains({event.machine, m_epoch.value(event.machine)});
        if (event.stamp.isEmpty() && !waits && !later.contains(event.machine)) {
            now.append(event);
            continue;
        }
        if (!later.contains(event.machine)) {
            order.append(event.machine);
        }
        later[event.machine].append(event);
    }
    for (const QString& machine : std::as_const(order)) {
        queueTelling(machine, later.value(machine), pictures);
    }
    if (!now.isEmpty()) {
        sayNow(now);
    }
}

quint64 ScreenWatch::beginTelling(const QString& machine)
{
    const quint64 epoch = m_epoch.value(machine);
    ++m_telling;
    ++m_tellingOf[{machine, epoch}];
    return epoch;
}

void ScreenWatch::endTelling(const QString& machine, quint64 epoch)
{
    --m_telling;
    const std::pair<QString, quint64> key{machine, epoch};
    if (--m_tellingOf[key] <= 0) {
        m_tellingOf.remove(key);
    }
    // (Nothing is kept of a KVM that is not on the wall and has nothing more on its way: whoever comes under its id
    // begins again.)
    if (!m_machines.contains(machine) && !isTellingOf(machine)) {
        const quint64 current = m_epoch.value(machine);
        m_epoch.remove(machine);
        dropLane(machine, epoch);
        if (current != epoch) {
            dropLane(machine, current);
        }
    } else if (!m_tellingOf.contains(key) && epoch != m_epoch.value(machine)) {
        dropLane(machine, epoch); // (the thread of one that left: nothing more is kept in it)
    }
}

bool ScreenWatch::isTellingOf(const QString& machine) const
{
    for (auto one = m_tellingOf.cbegin(); one != m_tellingOf.cend(); ++one) {
        if (one.key().first == machine) {
            return true;
        }
    }
    return false;
}

void ScreenWatch::queueTelling(const QString& machine, QList<Event> events, const QHash<QString, Seen>& found)
{
    // The pictures to keep, by the stamps they were given.
    QHash<QString, QByteArray> pictures;
    for (const Event& event : std::as_const(events)) {
        if (!event.stamp.isEmpty()) {
            pictures.insert(event.stamp, found.value(event.machine + u'\n' + event.watch).picture);
        }
    }
    const QPointer<ScreenWatch> self(this);
    const quint64 epoch = beginTelling(machine);
    auto task = [self, epoch, machine, folder = m_folder, events = std::move(events), pictures = std::move(pictures)] {
        QStringList notKept;
        if (!pictures.isEmpty()) {
            QDir().mkpath(folder);
        }
        for (const Event& event : events) {
            const auto picture = pictures.constFind(event.stamp);
            if (picture == pictures.cend()) {
                continue;
            }
            const QString name = event.machine + u'-' + event.stamp + u".jpg"_s;
            QSaveFile file(QDir(folder).filePath(name));
            if (!file.open(QIODevice::WriteOnly) || file.write(*picture) != picture->size() || !file.commit()) {
                notKept.append(event.stamp); // (not kept: the alert is told without it)
                continue;
            }
            // In place of the older ones: not of one kept since, by a KVM put back under its id (the thread of the one
            // that left was slow, and keeps this one's picture after that one's; the seventh re-check of the outside
            // review of 0.2.1, x5.2).
            const qint64 mine = event.stamp.toLongLong();
            for (const QString& other : keptOf(folder, event.machine)) {
                if (const qint64 stamp = stampOfName(other, event.machine);
                    other != name && (stamp < mine || stamp > mostStamp)) {
                    QFile::remove(QDir(folder).filePath(other));
                }
            }
        }
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, epoch, machine, events, notKept] {
                if (self == nullptr) {
                    return;
                }
                const auto work = [self, epoch, machine, events, notKept] {
                    if (self != nullptr) {
                        self->deliver(machine, epoch, events, notKept);
                    }
                };
                // Held back while alerts of this KVM that were found together with these are being said, a handler of
                // one of them running an event loop of its own: said after them (the sixth re-check of the outside
                // review of 0.2.1, t5.3).
                if (self->m_sayingNow.contains(machine)) {
                    self->m_held[machine].append(work);
                    return;
                }
                work();
            },
            Qt::QueuedConnection);
    };
    filing(std::move(task), laneOf(machine));
}

void ScreenWatch::deliver(const QString& machine, quint64 epoch, const QList<Event>& events, const QStringList& notKept)
{
    const QPointer<ScreenWatch> self(this);
    // (Held while they are said, as the alerts found at once are: where a handler of one runs an event loop of its own,
    // what comes for the same KVM meanwhile, a recovery whose picture is kept, is said after them and not before; the
    // seventh re-check of the outside review of 0.2.1, t5.3.)
    ++m_sayingNow[machine];
    say(events, notKept, {{machine, epoch}});
    // (A handler of the alert may have destroyed the watch: the third re-check of the outside review of 0.2.1, t5.1.)
    if (self == nullptr) {
        return;
    }
    endTelling(machine, epoch);
    runHeld(self, stopSaying(machine));
}

QList<std::function<void()>> ScreenWatch::stopSaying(const QString& machine)
{
    if (--m_sayingNow[machine] <= 0) {
        m_sayingNow.remove(machine);
        return m_held.take(machine);
    }
    return {};
}

void ScreenWatch::runHeld(const QPointer<ScreenWatch>& self, const QList<std::function<void()>>& held)
{
    for (const std::function<void()>& work : held) {
        if (self == nullptr) {
            return;
        }
        work();
    }
}

void ScreenWatch::sayNow(const QList<Event>& events)
{
    // (Held while they are said, as what is on its way is: where a handler of one takes its KVM off the wall and one is
    // put back under its id, the alerts left are of the one that went; the fifth re-check of the outside review of
    // 0.2.1, u5.3.)
    const QPointer<ScreenWatch> self(this);
    QHash<QString, quint64> epochs;
    for (const Event& event : events) {
        if (!epochs.contains(event.machine)) {
            epochs.insert(event.machine, beginTelling(event.machine));
            ++m_sayingNow[event.machine];
        }
    }
    say(events, {}, epochs);
    if (self == nullptr) {
        return;
    }
    QList<std::function<void()>> held;
    for (auto one = epochs.cbegin(); one != epochs.cend(); ++one) {
        endTelling(one.key(), one.value());
        held.append(stopSaying(one.key()));
    }
    runHeld(self, held);
}

void ScreenWatch::say(QList<Event> events, const QStringList& notKept, const QHash<QString, quint64>& epochs)
{
    // (A handler of an alert may destroy the watch: none is said after that, and nothing of it is touched.)
    const QPointer<ScreenWatch> self(this);
    // (Taken off the wall meanwhile: nobody's. Nor is it the next one's, where one was put back under its id; looked at
    // before each alert, as a handler of the one before may have taken it off.)
    const auto ofTheOneFound = [this, &epochs](const QString& machine) {
        return m_machines.contains(machine) && epochs.value(machine) == m_epoch.value(machine);
    };
    bool changed = false;
    for (Event& event : events) {
        if (event.stamp.isEmpty() || !notKept.contains(event.stamp) || !ofTheOneFound(event.machine)) {
            continue;
        }
        for (Event& filed : m_machines[event.machine].said) {
            if (filed.stamp == event.stamp) {
                filed.stamp.clear();
                filed.pictureAt = QDateTime();
                changed = true;
            }
        }
        event.stamp.clear();
        event.pictureAt = QDateTime();
    }
    if (changed) {
        // (Once for what many callers of this found: the sixth re-check of the outside review of 0.2.1, v5.2.)
        writeSoon();
    }
    for (const Event& event : std::as_const(events)) {
        if (self == nullptr) {
            return;
        }
        if (ofTheOneFound(event.machine)) {
            // From here on the file says that it stands, or is over (w5.2).
            QHash<QString, std::pair<int, bool>>& unsaid = m_machines[event.machine].unsaid;
            if (const auto one = unsaid.find(event.watch); one != unsaid.end()) {
                if (--one->first <= 0) {
                    unsaid.erase(one);
                } else {
                    // What the file says stands is what the last said left: where the next one is not said yet, it
                    // stands after an outage and not after a recovery (the seventh re-check, w5.2, u5.1).
                    one->second = !event.back;
                }
                writeSoon();
            }
            emit alerted(event);
        }
    }
}

void ScreenWatch::writeSoon()
{
    // A short wait for what else is found, and not the next turn of the event loop: pictures kept one by one, each told
    // as it is, would put the whole history together for each (the seventh re-check of the outside review of 0.2.1,
    // v5.2).
    m_writeSoon = true;
    if (!m_writeTimer.isActive()) {
        m_writeTimer.start(std::max(0, m_times.writeWithinMs));
    }
}

QByteArray ScreenWatch::snapshotBytes(qsizetype dropOldest) const
{
    // The oldest entries of the history of all KVMs together that are left out (the seventh re-check of the outside
    // review of 0.2.1, x5.1): by when they were told, and from the end of their own KVM's list.
    QHash<QString, qsizetype> drop;
    if (dropOldest > 0) {
        // (Of those told at the same time, the one furthest back in its KVM's list goes first: every KVM loses one
        // before any loses two.)
        QList<std::tuple<QDateTime, qsizetype, QString>> all;
        for (auto one = m_machines.cbegin(); one != m_machines.cend(); ++one) {
            qsizetype index = 0;
            for (const Event& event : one->said) {
                all.append({event.at, -index++, one.key()});
            }
        }
        std::ranges::sort(all);
        for (qsizetype at = 0; at < std::min<qsizetype>(dropOldest, all.size()); ++at) {
            ++drop[std::get<2>(all.at(at))];
        }
    }
    QJsonObject machines;
    for (auto one = m_machines.cbegin(); one != m_machines.cend(); ++one) {
        // What stands, and the history, are written as one: every alert found is in the history as it is found, tell.
        // What stands is what was said: an outage found and not said yet does not stand in the file, and a recovery
        // found and not said does (w5.2: the next start tells what was not).
        QSet<QString> standing = one->told;
        for (auto unsaid = one->unsaid.cbegin(); unsaid != one->unsaid.cend(); ++unsaid) {
            if (unsaid->first > 0) {
                if (unsaid->second) {
                    standing.insert(unsaid.key());
                } else {
                    standing.remove(unsaid.key());
                }
            }
        }
        QJsonArray said;
        const qsizetype kept = std::max<qsizetype>(0, one->said.size() - drop.value(one.key()));
        for (qsizetype at = 0; at < kept; ++at) {
            said.append(written(one->said.at(at)));
        }
        if (standing.isEmpty() && said.isEmpty()) {
            continue;
        }
        QJsonArray told;
        QStringList marks = standing.values();
        marks.sort();
        for (const QString& watch : std::as_const(marks)) {
            told.append(watch);
        }
        QJsonObject card{{u"told"_s, told}, {u"said"_s, said}};
        // How many of the newest entries of each watch were found and not said: they are told again at the next start
        // (found again, as the file does not say they stand), and are no entry of the history then, so that one
        // outage is not entered twice (the seventh, x5.4).
        QJsonObject notSaid;
        for (auto unsaid = one->unsaid.cbegin(); unsaid != one->unsaid.cend(); ++unsaid) {
            if (unsaid->first > 0) {
                notSaid.insert(unsaid.key(), unsaid->first);
            }
        }
        if (!notSaid.isEmpty()) {
            card.insert(u"unsaid"_s, notSaid);
        }
        machines.insert(one.key(), card);
    }
    return QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"machines"_s, machines}}).toJson(QJsonDocument::Compact);
}

void ScreenWatch::write()
{
    m_writeTimer.stop(); // (what was to be written soon is written now)
    m_writeSoon = false;
    if (m_folder.isEmpty()) {
        return;
    }
    if (m_reading) {
        // (Written now, it would put what is known so far over what is still being read.)
        m_writeOnceRead = true;
        return;
    }
    // Not more than is written at the most (Times::mostWriteBytes). The history is written as far as it fits, the
    // newest of each KVM, and what stands always (the sixth re-check of the outside review of 0.2.1, w5.1): where it
    // does not, the oldest entries of all go, as many as the excess is worth by what an entry costs on average and not
    // more than that to begin with, and not half of every KVM's (the seventh, x5.1).
    QByteArray bytes = snapshotBytes(0);
    const qint64 mostBytes = m_times.mostWriteBytes;
    if (bytes.size() > mostBytes) {
        qsizetype entries = 0;
        for (auto one = m_machines.cbegin(); one != m_machines.cend(); ++one) {
            entries += one->said.size();
        }
        for (qsizetype dropped = 0; bytes.size() > mostBytes && dropped < entries;) {
            const qsizetype each = std::max<qsizetype>(1, bytes.size() / (entries - dropped));
            dropped = std::min(entries, dropped + ((bytes.size() - mostBytes) / each) + 1);
            bytes = snapshotBytes(dropped);
        }
    }
    ++m_made;
    if (bytes.size() > mostBytes) {
        if (!std::exchange(m_tooBigSaid, true)) {
            qWarning("qKVM: what the screen watches keep is more than can be read back: the file is left as it is");
        }
        return;
    }
    // One thing waiting at a time for the file's own thread, the newest content (the sixth, w5.5): a write that hangs
    // holds one, and not one for every round that tells something meanwhile.
    {
        const std::lock_guard hold(m_snapshot->lock);
        m_snapshot->bytes = std::move(bytes);
        m_snapshot->path = QDir(m_folder).filePath(stateFile);
        m_snapshot->folder = m_folder;
        if (std::exchange(m_snapshot->queued, true)) {
            return;
        }
    }
    ++*m_outstanding;
    m_state->start([snapshot = m_snapshot, saving = m_times.whileSaving, outstanding = m_outstanding] {
        const Counted counted(*outstanding);
        QByteArray content;
        QString path;
        QString folder;
        {
            const std::lock_guard hold(snapshot->lock);
            content = std::move(snapshot->bytes);
            path = snapshot->path;
            folder = snapshot->folder;
            snapshot->queued = false;
        }
        // (Told with the content in hand: what is held here is a write under way, and the next content waits behind it,
        // the newest; the seventh re-check of the outside review of 0.2.1, x5.9.)
        if (saving) {
            saving();
        }
        QDir().mkpath(folder);
        QSaveFile file(path);
        if (file.open(QIODevice::WriteOnly) && file.write(content) == content.size()) {
            file.commit();
        }
    });
}

QHash<QString, ScreenWatch::Machine> ScreenWatch::stateIn(const QString& folder, qint64 mostBytes)
{
    QHash<QString, Machine> machines;
    const QString path = QDir(folder).filePath(stateFile);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return machines;
    }
    if (file.size() > mostBytes) {
        // More than this reads: put aside as it is, and not taken for none for the next write to put a file of its own
        // over it (the seventh re-check of the outside review of 0.2.1, w5.1).
        file.close();
        const QString aside = path + u".too-big"_s;
        QFile::remove(aside);
        QFile::rename(path, aside);
        qWarning("qKVM: the file of what the screen watches kept is too big to read: put aside");
        return machines;
    }
    const QJsonObject root = QJsonDocument::fromJson(file.read(mostBytes)).object();
    if (root.value("version"_L1) != QJsonValue(1)) {
        return machines;
    }
    const QJsonObject kept = root.value("machines"_L1).toObject();
    int taken = 0;
    for (auto one = kept.begin(); one != kept.end() && taken < mostMachinesKept; ++one) {
        if (!isAnId(one.key())) {
            continue;
        }
        ++taken;
        Machine machine;
        const QJsonObject card = one.value().toObject();
        for (const QJsonValue watch : one.value().toObject().value("told"_L1).toArray()) {
            if (isAWatch(watch.toString())) {
                machine.told.insert(watch.toString());
            }
        }
        for (const QJsonValue said : one.value().toObject().value("said"_L1).toArray()) {
            if (machine.said.size() >= mostTold) {
                break;
            }
            if (const std::optional<Event> event = eventFrom(one.key(), said)) {
                machine.said.append(*event);
            }
        }
        // Found and not said when it was written (the newest of each watch): left out, as the file does not say it
        // stands, and the next round finds it again (the seventh, x5.4).
        const QJsonObject notSaid = card.value("unsaid"_L1).toObject();
        for (auto watch = notSaid.cbegin(); watch != notSaid.cend(); ++watch) {
            qint64 left = std::min<qint64>(watch.value().toInteger(), mostTold);
            for (qsizetype at = 0; at < machine.said.size() && left > 0;) {
                if (machine.said.at(at).watch == watch.key()) {
                    machine.said.removeAt(at);
                    --left;
                } else {
                    ++at;
                }
            }
        }
        machines.insert(one.key(), machine);
    }
    // (That the newest picture a history names is in the folder is looked at after this is taken in: takeIn, x5.6.)
    return machines;
}

void ScreenWatch::askPicture(const QString& machine, const QString& stamp,
                             std::function<void(std::optional<QByteArray>)> done)
{
    if (m_folder.isEmpty() || !isAnId(machine) || !isAStamp(stamp)) {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(), [done = std::move(done)] { done(std::nullopt); }, Qt::QueuedConnection);
        return;
    }
    const QPointer<ScreenWatch> self(this);
    // Behind the pictures of that KVM being kept, in its own thread, where it has one: a picture asked for while it is
    // being saved is not answered as none (the seventh re-check of the outside review of 0.2.1, x5.7).
    filing(
        [self, path = QDir(m_folder).filePath(machine + u'-' + stamp + u".jpg"_s), done = std::move(done)] {
            std::optional<QByteArray> read;
            QFile file(path);
            if (file.open(QIODevice::ReadOnly) && file.size() > 0 && file.size() <= mostPictureBytes) {
                read = file.readAll();
            }
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, done, read] {
                    if (self != nullptr) {
                        done(read);
                    }
                },
                Qt::QueuedConnection);
        },
        laneIfAny(machine));
}

} // namespace qkvm::core
