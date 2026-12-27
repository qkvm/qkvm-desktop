#include <qkvm/core/screen_watch.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <mutex>
#include <new>
#include <span>
#include <system_error>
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
#include <QThread>

#include <qkvm/base/write_under_way.h>
#include <qkvm/core/data_folder.h>
#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/strict_json.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

const QString noSignalWatch = u"no_signal"_s;
const QString unchangedWatch = u"unchanged"_s;
const QString stateFile = u"screens.json"_s;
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

// What a watch that went with changes of its files still under way leaves to the program's application object
// (~ScreenWatch): those of its threads that are not done. Its end waits for the changes, however long a disk takes
// (and the program's very last, ui::LastEnd, for half a minute: each change is counted there too, base::WriteUnderWay),
// and for nothing else. (F3 of the outside code review of 0.4.0: every thread was handed over, and the application's
// end waited for a stalled read of a picture behind a write that ended a moment after the watch had waited as long as
// it does. The reads have a thread of their own since, which is never handed over, and no change waits behind a read:
// F3 of the second outside code review of 0.4.0.)
class ChangesLeft final : public QObject {
public:
    ChangesLeft(std::shared_ptr<std::atomic<int>> changing, QList<QThreadPool*> threads, QObject* program)
        : QObject(program), m_changing(std::move(changing)), m_threads(std::move(threads))
    {}
    ChangesLeft(const ChangesLeft&) = delete;
    ChangesLeft& operator=(const ChangesLeft&) = delete;
    ChangesLeft(ChangesLeft&&) = delete;
    ChangesLeft& operator=(ChangesLeft&&) = delete;
    ~ChangesLeft() override
    {
        while (m_changing->load() > 0) {
            QThread::msleep(10);
        }
        for (QThreadPool* const threads : std::as_const(m_threads)) {
            // (One not done is never deleted, which would wait for it.)
            if (threads->waitForDone(0)) {
                delete threads; // NOLINT(cppcoreguidelines-owning-memory): handed over by the watch
            }
        }
    }

private:
    std::shared_ptr<std::atomic<int>> m_changing;
    QList<QThreadPool*> m_threads;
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

// That nothing stands at `path`, and not that it could not be looked at: a picture that cannot be looked at for the
// moment (no access, the disk) is not taken for one that is gone (the eighth re-check of the outside review of 0.2.1,
// y5.5).
bool isSurelyAbsent(const QString& path)
{
    std::error_code failed;
    return std::filesystem::status(std::filesystem::path(path.toStdWString()), failed).type() ==
           std::filesystem::file_type::not_found;
}

// `path` renamed to `path` with `suffix`, and -2, -3 and so on after that, under the first such name that is not
// taken: one put aside before is the only copy of what it held, and stays (the eighth re-check of the outside review of
// 0.2.1, y5.2), also one made in the instant before the move (movedAside, 030e-N3). A plain move, which Windows refuses
// for a file that something holds (Qt's own would copy it first, a history too big to read among them): 4-F6. False
// where it is not.
bool putAside(const QString& path, const QString& suffix)
{
    constexpr int mostAside = 100;
    QStringList names;
    for (int number = 1; number <= mostAside; ++number) {
        names.append(path + suffix + (number == 1 ? QString() : u'-' + QString::number(number)));
    }
    return !movedAside(path, names).isEmpty();
}

// The pictures kept of a KVM in `folder`: "<id>-<stamp>.jpg". (Those with the hidden attribute too: askPicture opens
// them by name all the same, y5.5.)
QStringList keptOf(const QString& folder, const QString& machine)
{
    QStringList found;
    const QStringList names = QDir(folder).entryList({machine + u"-*.jpg"_s}, QDir::Files | QDir::Hidden);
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

// No object of a history names a member twice, at any depth (F4 of the second outside code review of 0.4.0: Qt's
// reader keeps the last of two, and a file with a KVM, an entry or a part of one written twice was read as one this
// wrote, and written again without the other). As the strict reader reads it, which keeps each member in the order it
// was written, escapes read: a name written with an escape and the same name written plainly are one. Nested no
// deeper than that reader takes.
bool namesEachOnce(const json::Value& value)
{
    if (value.isObject()) {
        QSet<QString> names;
        for (const json::Member& member : value.members) {
            if (names.contains(member.name) || !namesEachOnce(member.value)) {
                return false;
            }
            names.insert(member.name);
        }
    } else if (value.isList()) {
        return std::ranges::all_of(value.list, namesEachOnce);
    }
    return true;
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

// The reads' own thread: one, as they are all of one folder. Taken away as the watch goes (none from then on: what is
// handed to it after that is of nobody).
struct ScreenWatch::Reads {
    std::mutex lock;
    QThreadPool* pool = nullptr;
};

ScreenWatch::ScreenWatch(Times times, QObject* parent)
    : QObject(parent), m_times(std::move(times)), m_reads(std::make_shared<Reads>())
{
    m_files->setMaxThreadCount(1);
    m_state->setMaxThreadCount(1);
    m_reads->pool = new QThreadPool; // NOLINT(cppcoreguidelines-owning-memory): deleted or let go of as this goes
    m_reads->pool->setMaxThreadCount(1);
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
    bool unwritten = false;
    {
        const std::lock_guard hold(m_snapshot->lock);
        unwritten = m_snapshot->unwritten;
    }
    // (What was to be written at the next turn of the event loop is written now, v5.2; and what a write that failed
    // held, z5.1.)
    if (std::exchange(m_writeSoon, false) || unwritten) {
        write();
    }
    // What its threads still have to do is a file or two of a few kilobytes and one picture: waited for, so long at the
    // most in all, on this thread (a disk that hangs holds it no longer). What is left then is the program's
    // application object's to see to the end of, after everything else of it is gone; its answers find nobody here.
    // (Each KVM's thread, and those let go of whose work is not done yet: the eighth re-check of the outside review of
    // 0.2.1, y5.1.) A read that is left (a picture, the history) loses nothing: it is left to the process's own end,
    // which ends its thread, and never waited for (z5.4: the application object's end waited for it, and the program
    // stayed, unseen, until a stalled disk or share answered).
    const QList<QThreadPool*> lanes = m_lanes.values() + m_retired;
    QList<QThreadPool*> pools{m_files.get(), m_state.get()};
    pools.append(lanes);
    QElapsedTimer waited;
    waited.start();
    bool done = true;
    for (QThreadPool* const pool : std::as_const(pools)) {
        const qint64 left = std::max<qint64>(0, m_times.filesWithinMs - waited.elapsed());
        done = pool->waitForDone(static_cast<int>(left)) && done;
    }
    // The reads: within the same time at the most, and then let go of, with no parent, for the process's end to end
    // (never deleted, which would wait for them). Nothing is handed to them from now on.
    QThreadPool* reads = nullptr;
    {
        const std::lock_guard hold(m_reads->lock);
        reads = std::exchange(m_reads->pool, nullptr);
    }
    const bool readsDone =
        reads->waitForDone(static_cast<int>(std::max<qint64>(0, m_times.filesWithinMs - waited.elapsed())));
    if (readsDone) {
        delete reads; // NOLINT(cppcoreguidelines-owning-memory): made by this watch, with nothing left to do
    }
    if (done && readsDone) {
        return;
    }
    if (m_changing->load() == 0) {
        qWarning("qKVM: the screen watches' files were still being read (a picture or the history, nothing written): "
                 "not waited for");
        // (Never deleted, which would wait for it: let go of, with no parent, for the process's end to end.)
        for (std::unique_ptr<QThreadPool>* const pool : {&m_files, &m_state}) {
            if (!(*pool)->waitForDone(0)) {
                pool->release()->setParent(nullptr);
            }
        }
        for (QThreadPool* const lane : lanes) {
            if (!lane->waitForDone(0)) {
                lane->setParent(nullptr);
            }
        }
        return;
    }
    qWarning(
        "qKVM: the screen watches' files were still being read or written as they went: left to end by themselves");
    // (Its threads that are not done, to the application object, whose end waits for the changes alone: ChangesLeft.)
    QCoreApplication* const program = QCoreApplication::instance();
    QList<QThreadPool*> left;
    for (std::unique_ptr<QThreadPool>* const pool : {&m_files, &m_state}) {
        if (!(*pool)->waitForDone(0)) {
            left.append(pool->release());
        }
    }
    for (QThreadPool* const lane : lanes) {
        if (!lane->waitForDone(0)) {
            lane->setParent(nullptr);
            left.append(lane);
        }
    }
    if (program != nullptr) {
        try {
            new ChangesLeft(m_changing, left, program); // NOLINT(cppcoreguidelines-owning-memory): the program's child
            return;
        } catch (const std::bad_alloc&) {
            // (No memory for it: the changes are waited for here instead, and the threads not done are let go of.)
            while (*m_changing > 0) {
                QThread::msleep(10);
            }
            return;
        }
    }
    // (No program to hand them to: waited for here.)
    for (QThreadPool* const threads : std::as_const(left)) {
        threads->waitForDone();
        delete threads; // NOLINT(cppcoreguidelines-owning-memory): let go of by the watch above
    }
}

void ScreenWatch::filing(std::function<void()> task, QThreadPool* where)
{
    // (Counted as it is queued, and until it is done.)
    ++*m_outstanding;
    ++*m_changing;
    (where != nullptr ? where : m_files.get())
        ->start([told = m_times.whileFiling, outstanding = m_outstanding, changing = m_changing,
                 atTheEnd = std::make_shared<const base::WriteUnderWay>(), task = std::move(task)] {
            const Counted counted(*outstanding);
            const Counted changed(*changing);
            if (told) {
                told();
            }
            task();
        });
}

void ScreenWatch::reading(std::function<void()> task, QThreadPool* after)
{
    ++*m_outstanding;
    auto read = [told = m_times.whileFiling, outstanding = m_outstanding, task = std::move(task)] {
        const Counted counted(*outstanding);
        if (told) {
            told();
        }
        task();
    };
    if (after == nullptr) {
        m_reads->pool->start(std::move(read));
        return;
    }
    // (Behind what is queued there now; handed on from there at once. Where the watch is gone by then, its answer is of
    // nobody, and it is not read.)
    after->start([reads = m_reads, read = std::move(read)]() mutable {
        const std::lock_guard hold(reads->lock);
        if (reads->pool != nullptr) {
            reads->pool->start(std::move(read));
        }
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
    // (It ends what it has been given, and nothing is waited for here: deleted once that is done. Deleted now, or
    // later, its destructor would wait for it, on this thread: a read of its picture for Details, which nothing here
    // counts, that stalls on the disk held the window; the eighth re-check of the outside review of 0.2.1, y5.1.)
    if (QThreadPool* const lane = m_lanes.take({machine, epoch}); lane != nullptr) {
        m_retired.append(lane);
    }
    deleteRetiredLanes();
}

void ScreenWatch::deleteRetiredLanes()
{
    m_retired.removeIf([](QThreadPool* const lane) {
        if (!lane->waitForDone(0)) {
            return false;
        }
        delete lane; // NOLINT(cppcoreguidelines-owning-memory): this watch's child, with nothing left to do
        return true;
    });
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
    m_leftAsItIs = false;
    m_readAgain = false;
    m_readingAgain = false;
    if (folder.isEmpty()) {
        return;
    }
    readIn(false);
}

void ScreenWatch::readIn(bool again)
{
    // Read in its thread, and taken in on this one (review 4's LOW 5: up to a megabyte of JSON at a start). Behind what
    // is queued for the thread the state is written in: a KVM taken off the wall just before is not read back from the
    // file as it stood before (the seventh re-check of the outside review of 0.2.1, x5.5). A read, which nothing that
    // changes a file waits behind, and the program's end does not wait for (F1 of the second outside security pass of
    // 0.4.0). (Nothing writes the file while it is read: write waits for it, m_reading, or this run's file is left as
    // it is, m_leftAsItIs. What stateIn puts aside it moves, at once and whole, or not at all: a program that ends
    // first puts it aside at its next start.)
    const QPointer<ScreenWatch> self(this);
    reading(
        [self, folder = m_folder, mostBytes = m_times.mostReadBytes, again] {
            Read read = stateIn(folder, mostBytes, again);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, folder, read = std::move(read), again]() mutable {
                    if (self != nullptr) {
                        self->takeIn(folder, std::move(read), again);
                    }
                },
                Qt::QueuedConnection);
        },
        m_state.get());
}

void ScreenWatch::readAgain()
{
    if (!m_leftAsItIs || !m_readAgain || m_readingAgain || m_writeSoon || m_reading || m_folder.isEmpty()) {
        return;
    }
    m_readingAgain = true;
    readIn(true);
}

void ScreenWatch::takeIn(const QString& folder, Read read, bool again)
{
    if (again) {
        m_readingAgain = false;
        // (Not where something of this run's own is to be written since the look began: what the rounds found is not
        // put beside a history read under it, and the file stays as it is this run.)
        if (!m_leftAsItIs || !m_readAgain || m_writeSoon || m_reading || folder != m_folder) {
            if (read.putAside && m_leftAsItIs && !m_reading && folder == m_folder) {
                // (That look put the file aside, let go of meanwhile: nothing stands there any more that this run's own
                // would be written over, and it is written from now on. The outside review of 0.3.0, part B, z5.5: it
                // was taken to stand there still, and nothing was written for the rest of the run.)
                m_leftAsItIs = false;
                m_readAgain = false;
                writeSoon();
            }
            return;
        }
    } else {
        if (!m_reading || folder != m_folder) {
            return; // (kept elsewhere since)
        }
        m_reading = false;
    }
    // (A file that is there and could not be read, nor put aside: nothing is written over it in this folder. The eighth
    // re-check of the outside review of 0.2.1, w5.1's rest: an empty history was taken in, and the next alert's write
    // put a file of its own over it once whatever held it let go.)
    m_leftAsItIs = !read.machines.has_value();
    m_readAgain = m_leftAsItIs && read.tryAgain;
    if (m_leftAsItIs && again) {
        return; // (as it was: nothing more is known)
    }
    QHash<QString, Machine> machines = std::move(read.machines).value_or(QHash<QString, Machine>());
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
        if (const auto known = m_machines.find(one.key()); known == m_machines.end()) {
            m_machines.insert(one.key(), std::move(one.value()));
        } else if (again) {
            // (Read once it was let go of, with nothing of this run's own written since: what the rounds know of the
            // KVM stays, and what the file holds of it is taken in beside that.)
            known->said = std::move(one->said);
            known->told = std::move(one->told);
            known->unsaid = std::move(one->unsaid);
            known->fromBefore = std::move(one->fromBefore);
        }
    }
    if (std::exchange(m_writeOnceRead, false)) {
        write();
    }
    // (A handler of it may destroy the watch: nothing of it is touched after that. The eighth re-check of the outside
    // review of 0.2.1, y5.4.)
    const QPointer<ScreenWatch> self(this);
    emit readBack();
    if (self == nullptr) {
        return;
    }
    // The pictures are looked for after the start's reading is told, behind what is queued in the file thread, and not
    // before it: a folder that is slow to list does not hold back the watches meanwhile (the seventh re-check, x5.6). A
    // read (reading).
    if (!newest.isEmpty()) {
        reading(
            [self, folder, newest] {
                // A folder that cannot be looked into is not taken for one that is empty; one that is looked into and
                // holds no picture names none (the seventh, w5.3).
                const QDir dir(folder);
                if (!QFileInfo(folder).isDir() || !dir.isReadable()) {
                    return;
                }
                // Each by its own name, as askPicture opens it, and only one surely not there: a listing of the folder
                // leaves out a picture that has the hidden attribute, which askPicture opens all the same, and one
                // that fails is not told from an empty one (the eighth re-check of the outside review of 0.2.1, y5.5).
                QList<std::pair<QString, QString>> missing;
                for (const auto& [machine, stamp] : newest) {
                    if (isSurelyAbsent(dir.filePath(machine + u'-' + stamp + u".jpg"_s))) {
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
            },
            m_files.get());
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
    deleteRetiredLanes(); // (what a KVM's thread that was let go of was given is done by now, mostly: y5.1)
    // (A file left as it is, as it could not be opened then, or not put aside: looked at again, w5.1 and N1.)
    readAgain();
    // The last write of the file failed (another program held it, the disk): written again, what is known now, and not
    // left in no file until something else is written (the outside review of 0.3.0, part B, z5.1).
    bool unwritten = false;
    {
        const std::lock_guard hold(m_snapshot->lock);
        unwritten = m_snapshot->unwritten && !m_snapshot->queued;
    }
    if (unwritten && !m_writeSoon) {
        if (!std::exchange(m_unwrittenSaid, true)) {
            qWarning("qKVM: the file of what the screen watches kept could not be written: it is written again at the "
                     "next round");
        }
        writeSoon();
    }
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
            // (Those with the hidden attribute too, keptOf. A watch's own alone, "<id>-<stamp>.jpg": another JPEG put
            // in the folder stays, whatever its age; z5.8.)
            const QStringList names = QDir(folder).entryList({u"*.jpg"_s}, QDir::Files | QDir::Hidden);
            for (const QString& name : names) {
                const QString base = name.chopped(4);
                const qsizetype dash = base.lastIndexOf(u'-');
                if (dash <= 0 || !isAnId(base.left(dash)) || !isAStamp(base.mid(dash + 1))) {
                    continue;
                }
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
        if (lasted >= each.noSignal * m_times.minuteMs) {
            // (Dark for its minutes again: a recovery not said before is over.)
            overBefore(machine, noSignalWatch, true);
        }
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
    if (each.state == "online"_L1) {
        overBefore(machine, noSignalWatch, false);
    }
    if (each.state == "online"_L1 && machine.told.remove(noSignalWatch)) {
        return {event(true, lasted)};
    }
    return {};
}

void ScreenWatch::overBefore(Machine& machine, const QString& watch, bool back)
{
    const auto before = machine.fromBefore.constFind(watch);
    if (before != machine.fromBefore.cend() && *before == back) {
        machine.fromBefore.erase(before);
    }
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
        overBefore(machine, unchangedWatch, false);
        if (machine.told.remove(unchangedWatch)) {
            return {event(true, lasted)};
        }
        return {};
    }
    machine.lastNew = at;
    const qint64 lasted = at - *machine.sameSince;
    if (lasted >= each.unchanged * m_times.minuteMs) {
        // (Still for its minutes again: a recovery not said before is over.)
        overBefore(machine, unchangedWatch, true);
    }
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
        // The entry the run before found and did not say, found again: this one takes its place, and is not a second
        // (y5.3). One entry stands, with the time and picture found now: the first sighting's time is not kept
        // (030c-4-F4).
        if (const auto before = machine.fromBefore.constFind(event.watch); before != machine.fromBefore.cend()) {
            const bool again = *before == event.back;
            machine.fromBefore.erase(before);
            for (qsizetype at = 0; again && at < machine.said.size(); ++at) {
                if (machine.said.at(at).watch == event.watch) {
                    machine.said.removeAt(at);
                    break;
                }
            }
        }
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
    // (Not in place of the older ones where the folder's file was left as it is: it may name them, and is read again at
    // a later start. The review of the eighth re-check's fixes, N1.)
    const bool keepOlder = m_leftAsItIs;
    const QString folder = m_folder;
    auto task = [self, epoch, machine, folder, events = std::move(events), pictures = std::move(pictures), keepOlder] {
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
            const QString path = QDir(folder).filePath(name);
            if (!isSurelyAbsent(path)) {
                // (Never in the place of a file of that name that stands there already: an older alert's, which a
                // history this run could not read may name, the clock set back to its millisecond. Told without a
                // picture. The outside review of 0.3.0, part B, z5.6.)
                notKept.append(event.stamp);
                continue;
            }
            QSaveFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(*picture) != picture->size() || !file.commit()) {
                notKept.append(event.stamp); // (not kept: the alert is told without it)
                continue;
            }
            // In place of the older ones: not of one kept since, by a KVM put back under its id (the thread of the one
            // that left was slow, and keeps this one's picture after that one's; the seventh re-check of the outside
            // review of 0.2.1, x5.2).
            if (keepOlder) {
                continue;
            }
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
                // review of 0.2.1, t5.3). Not while those of one that left under its id are (the eighth, u5.2).
                if (self->m_sayingNow.contains({machine, epoch})) {
                    self->m_held[{machine, epoch}].append(work);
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
    ++m_sayingNow[{machine, epoch}];
    say(events, notKept, {{machine, epoch}});
    // (A handler of the alert may have destroyed the watch: the third re-check of the outside review of 0.2.1, t5.1.)
    if (self == nullptr) {
        return;
    }
    endTelling(machine, epoch);
    stopSaying({machine, epoch});
}

void ScreenWatch::stopSaying(const std::pair<QString, quint64>& key)
{
    if (--m_sayingNow[key] > 0) {
        return;
    }
    m_sayingNow.remove(key);
    // (Said by the loop that says them already, where this is the end of one of them: one after another from there, and
    // not each one call deeper than the one before it. The outside review of 0.3.0, part B, z5.7.)
    if (m_draining.contains(key)) {
        return;
    }
    m_draining.insert(key);
    const QPointer<ScreenWatch> self(this);
    while (self != nullptr) {
        const auto held = m_held.find(key);
        if (held == m_held.end()) {
            break;
        }
        const std::function<void()> work = held->takeFirst();
        if (held->isEmpty()) {
            m_held.erase(held);
        }
        work(); // (what comes meanwhile behind the rest of the list is said by this loop too, and not twice)
    }
    if (self != nullptr) {
        m_draining.remove(key);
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
            const quint64 epoch = beginTelling(event.machine);
            epochs.insert(event.machine, epoch);
            ++m_sayingNow[{event.machine, epoch}];
        }
    }
    say(events, {}, epochs);
    if (self == nullptr) {
        return;
    }
    for (auto one = epochs.cbegin(); one != epochs.cend(); ++one) {
        endTelling(one.key(), one.value());
    }
    // (One KVM at a time: what comes for one still to be looked at while what was held for another is said waits behind
    // what was held for it.)
    for (auto one = epochs.cbegin(); one != epochs.cend() && self != nullptr; ++one) {
        stopSaying({one.key(), one.value()});
    }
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
        // (A KVM by its id alone: a file with anything else is not read back, stateIn, 030c-4-F1.)
        if (!isAnId(one.key())) {
            continue;
        }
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
        // (found again, as the file does not say they stand), as those entries, so that one outage is not entered
        // twice (the seventh, x5.4; the eighth, y5.3); and one the run before did not say, as long as it is not found
        // again nor over.
        QJsonObject notSaid;
        for (auto unsaid = one->unsaid.cbegin(); unsaid != one->unsaid.cend(); ++unsaid) {
            if (unsaid->first > 0) {
                notSaid.insert(unsaid.key(), unsaid->first);
            }
        }
        for (auto before = one->fromBefore.cbegin(); before != one->fromBefore.cend(); ++before) {
            if (!notSaid.contains(before.key())) {
                notSaid.insert(before.key(), 1);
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
    if (m_leftAsItIs) {
        // (A file stands there that could not be read nor put aside: stateIn. And this run has something of its own to
        // write now, which is not put beside a history read later: it is not looked at again this run, readAgain.)
        m_readAgain = false;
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
    ++*m_changing;
    const std::function<void()>& saving = m_times.whileSaving;
    const std::function<void()>& saved = m_times.whenSaved;
    m_state->start([snapshot = m_snapshot, saving, saved, outstanding = m_outstanding, changing = m_changing,
                    atTheEnd = std::make_shared<const base::WriteUnderWay>()] {
        const Counted counted(*outstanding);
        const Counted changed(*changing);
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
        bool written = false;
        {
            QSaveFile file(path);
            written = file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.commit();
        }
        {
            // (Where it was not, the next round writes it again: round. The outside review of 0.3.0, part B, z5.1.)
            const std::lock_guard hold(snapshot->lock);
            snapshot->unwritten = !written;
        }
        if (saved) {
            saved();
        }
    });
}

ScreenWatch::Read ScreenWatch::stateIn(const QString& folder, qint64 mostBytes, bool quietly)
{
    QHash<QString, Machine> machines;
    const QString path = QDir(folder).filePath(stateFile);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (isSurelyAbsent(path)) {
            return {machines};
        }
        // There and not to be read (held by another program, no access): not taken for none, for the next write to
        // put a file of its own over it (the eighth re-check of the outside review of 0.2.1, w5.1's rest).
        if (!quietly) {
            qWarning("qKVM: the file of what the screen watches kept could not be read: it is left as it is");
        }
        return {std::nullopt, true};
    }
    if (file.size() > mostBytes) {
        // More than this reads: put aside as it is, and not taken for none for the next write to put a file of its own
        // over it (the seventh re-check of the outside review of 0.2.1, w5.1). Under a name not taken yet: one put
        // aside before is the only copy of what it held, and stays (the eighth, y5.2). Where it cannot be put aside,
        // it is left as it is and nothing is written over it (w5.1's rest).
        file.close();
        if (putAside(path, u".too-big"_s)) {
            qWarning("qKVM: the file of what the screen watches kept is too big to read: put aside");
            return {machines, false, true};
        }
        if (!quietly) {
            qWarning("qKVM: the file of what the screen watches kept is too big to read, and could not be put aside: "
                     "it is left as it is");
        }
        return {std::nullopt, true};
    }
    const QByteArray bytes = file.read(mostBytes);
    const bool whole = file.error() == QFileDevice::NoError && bytes.size() == file.size();
    QJsonParseError parsed{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parsed);
    const QJsonObject root = document.object();
    // Opened, and not what this reads: not read whole (a part of it locked, the disk), not such a file, or one of
    // another version (a later program's), or one whose parts are not as this program writes them (below). Not taken
    // for none either, for the next write to put a file of its own over it: put aside as one that is too big is, or
    // left as it is (the review of the eighth re-check's fixes, w5.1: what is there and cannot be read is never taken
    // for none). A look again would read it all again: none.
    const auto notRead = [&file, &path]() -> Read {
        file.close();
        if (putAside(path, u".not-read"_s)) {
            qWarning("qKVM: the file of what the screen watches kept could not be read: put aside");
            return {QHash<QString, Machine>(), false, true};
        }
        qWarning("qKVM: the file of what the screen watches kept could not be read, nor put aside: it is left as it "
                 "is");
        return {std::nullopt, false};
    };
    if (!whole || parsed.error != QJsonParseError::NoError || !document.isObject() ||
        root.value("version"_L1) != QJsonValue(1) || !root.value("machines"_L1).isObject()) {
        return notRead();
    }
    // Nothing in it named twice (namesEachOnce), as the strict reader reads it. (Which reads every file this program
    // writes: no more than Times::mostWriteBytes, a million bytes, and so no more values than it takes, a quarter of a
    // million, as each value but the whole takes four bytes at the least with its name. One that it refuses is not one
    // this wrote, and is not read either.)
    const base::Result<json::Value> strictly = json::parse(bytes);
    if (!strictly.ok() || !namesEachOnce(strictly.value())) {
        return notRead();
    }
    // Each part as this program writes it, or the file is not read: a part of another shape was passed over, and the
    // file read short, which the next write then replaced (030c-4-F1: w5.1's rule held for the file, not its parts).
    // What it says of a KVM is an object, whose "told" is a list of the watches' names, whose "said" a list of entries
    // each as this writes one, and whose "unsaid" (where there is one) counts by a watch's name.
    // No more KVMs than this keeps, nor of a KVM more entries than it writes: a file past either is not one this wrote,
    // and was read short, and the next write replaced the rest (the outside code review of 0.4.0, F2; the outside
    // security pass of 0.4.0, F4).
    const QJsonObject kept = root.value("machines"_L1).toObject();
    if (kept.size() > mostMachinesKept) {
        return notRead();
    }
    for (auto one = kept.begin(); one != kept.end(); ++one) {
        if (!isAnId(one.key()) || !one.value().isObject()) {
            return notRead();
        }
        Machine machine;
        const QJsonObject card = one.value().toObject();
        const QJsonValue told = card.value("told"_L1);
        const QJsonValue saidOf = card.value("said"_L1);
        const QJsonValue unsaid = card.value("unsaid"_L1);
        if (!told.isArray() || !saidOf.isArray() || !(unsaid.isUndefined() || unsaid.isObject()) ||
            saidOf.toArray().size() > mostTold) {
            return notRead();
        }
        for (const QJsonValue watch : told.toArray()) {
            // (Each once: a watch told twice is not what this writes, F4 of the second outside code review of 0.4.0.)
            if (!isAWatch(watch.toString()) || machine.told.contains(watch.toString())) {
                return notRead();
            }
            machine.told.insert(watch.toString());
        }
        for (const QJsonValue said : saidOf.toArray()) {
            const std::optional<Event> event = eventFrom(one.key(), said);
            if (!event) {
                return notRead();
            }
            machine.said.append(*event);
        }
        // Found and not said when it was written (the newest of each watch): it does not stand, as the file does not
        // say it does, and is told when the next round finds it again, as that entry and not a second one (the
        // seventh, x5.4); and it is kept, its time and picture with it (the eighth, y5.3: it was taken out here, and
        // one that was over by the start was lost).
        const QJsonObject notSaid = unsaid.toObject();
        for (auto watch = notSaid.cbegin(); watch != notSaid.cend(); ++watch) {
            // (A count as this writes one: a whole number, one at the least, that an int holds. One of 1.5 was taken
            // for none, as were none and fewer, and the next write dropped it: F6 of the code review, F4 of the
            // security pass.)
            const qint64 count = watch.value().isDouble() ? watch.value().toInteger(0) : 0;
            if (!isAWatch(watch.key()) || count < 1 || count > std::numeric_limits<int>::max()) {
                return notRead();
            }
            for (const Event& event : std::as_const(machine.said)) {
                if (event.watch == watch.key()) {
                    machine.fromBefore.insert(watch.key(), event.back);
                    break;
                }
            }
        }
        machines.insert(one.key(), machine);
    }
    // (That the newest picture a history names is in the folder is looked at after this is taken in: takeIn, x5.6.)
    return {std::move(machines)};
}

void ScreenWatch::askPicture(const QString& machine, const QString& stamp,
                             std::function<void(std::optional<QByteArray>)> done)
{
    if (m_folder.isEmpty() || !isAnId(machine) || !isAStamp(stamp)) {
        // (On a later turn of the loop, and not at all where this is gone by then: F13 of the outside code review of
        // 0.4.0.)
        QMetaObject::invokeMethod(this, [done = std::move(done)] { done(std::nullopt); }, Qt::QueuedConnection);
        return;
    }
    const QPointer<ScreenWatch> self(this);
    // Behind the pictures of that KVM being kept, in its own thread, where it has one: a picture asked for while it is
    // being saved is not answered as none (the seventh re-check of the outside review of 0.2.1, x5.7). A read
    // (reading): nothing that changes a file waits behind it (F3 of the second outside code review of 0.4.0).
    reading(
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
        laneIfAny(machine) != nullptr ? laneIfAny(machine) : m_files.get());
}

} // namespace qkvm::core
