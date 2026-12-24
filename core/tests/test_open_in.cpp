#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/open_in.h>
#include <qkvm/core/settings.h>

#include "memory_secrets.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::LocalWall;
using core::OpenIn;

namespace {

// This PC's own wall of two KVMs, at addresses where nobody is and nothing is asked: its settings in a folder that goes
// with the test, as a version before 0.5.0 left them (no `open_in` in them).
struct TwoKvms {
    TwoKvms() : file(written(folder.filePath(u"kept"_s))), settings(file), wall(settings, secrets) {}

    static QString written(const QString& folder)
    {
        const auto kvm = [](const char* id, const char* name, const char* address) {
            return QJsonObject{{u"id"_s, QLatin1StringView(id)},
                               {u"kind"_s, u"kvmd"_s},
                               {u"name"_s, QLatin1StringView(name)},
                               {u"address"_s, QLatin1StringView(address)},
                               {u"user"_s, u"admin"_s}};
        };
        QDir().mkpath(folder);
        QFile out(QDir(folder).filePath(u"settings.json"_s));
        if (out.open(QIODevice::WriteOnly)) {
            out.write(QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{kvm("0a0a0001", "Build", "http://127.0.0.1:1"),
                                                                       kvm("0a0a0002", "Lab", "http://127.0.0.1:2")}}})
                          .toJson());
        }
        return out.fileName();
    }

    // What the settings' file holds of a KVM's links; undefined: it has no `open_in`.
    QJsonValue inTheFile(qsizetype place) const
    {
        QFile in(file);
        const QJsonObject kvm = in.open(QIODevice::ReadOnly)
                                    ? QJsonDocument::fromJson(in.readAll())["kvms"_L1][place].toObject()
                                    : QJsonObject();
        return kvm["open_in"_L1];
    }

    // From here on the settings cannot be written: where their folder was, a file is.
    bool settingsNoLongerWritable() const
    {
        QFile inTheWay(folder.filePath(u"kept"_s));
        return QDir(folder.filePath(u"kept"_s)).removeRecursively() && inTheWay.open(QIODevice::WriteOnly);
    }

    QTemporaryDir folder;
    QString file;
    core::Settings settings;
    core::testing::MemorySecrets secrets;
    LocalWall wall;
};

// What was asked, answered once the loop has turned; an answer that came before the call was back, or never, is told
// as that.
template <typename Answer>
base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
{
    QList<base::Result<Answer>> told;
    ask([&told](const base::Result<Answer>& answer) { told.append(answer); });
    if (!told.isEmpty()) {
        return base::Error{"at_once", "The answer was handed over before the call had come back."};
    }
    if (!QTest::qWaitFor([&told] { return !told.isEmpty(); }, 20'000)) {
        return base::Error{"never", "The answer never came."};
    }
    return told.constFirst();
}

base::Result<OpenIn> setBy(LocalWall& wall, const QString& id, const OpenIn& typed, const QString& mark)
{
    return answerTo<OpenIn>([&](auto done) { wall.setOpenIn(id, typed, mark, std::move(done)); });
}

QString codeOf(const base::Result<OpenIn>& answer)
{
    return answer ? u"ok"_s : QString::fromStdString(answer.error().code);
}

} // namespace

// Where else a machine is opened ("Open in"): the one rule each link is held to, whether somebody typed it, a server
// listed it, or a file has it.
class TestOpenIn : public QObject {
    Q_OBJECT

private slots:
    // What the web keeps of what is typed, and what it says of what it does not take, word for word: the rows are its
    // own answers (open_in.checked, run over them), so that a link set here is one a server takes, and the other way.
    void whatIsTypedIsKeptOrRefusedAsTheWebDoes_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("said");
        QTest::addColumn<QString>("kept");
        QTest::addColumn<QString>("refused");
        QFile file(QStringLiteral(QKVM_OPEN_IN_WEB));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonArray rows = QJsonDocument::fromJson(file.readAll()).array();
        QVERIFY(rows.size() > 80);
        for (qsizetype index = 0; index < rows.size(); ++index) {
            const QJsonObject row = rows.at(index).toObject();
            const QString said = row["said"_L1].toString();
            QTest::addRow("%lld %s", static_cast<long long>(index), qPrintable(said.left(40)))
                << row["kind"_L1].toString() << said << row["kept"_L1].toString() << row["refused"_L1].toString();
        }
    }

    void whatIsTypedIsKeptOrRefusedAsTheWebDoes()
    {
        QFETCH(QString, kind);
        QFETCH(QString, said);
        QFETCH(QString, kept);
        QFETCH(QString, refused);
        const auto of = std::ranges::find_if(core::openInKinds, [&](const auto& one) { return one.name == kind; });
        QVERIFY(of != core::openInKinds.end());
        const base::Result<QString> link = core::openInChecked(*of, said);
        QCOMPARE(link ? QString() : QString::fromStdString(link.error().message), refused);
        QCOMPARE(link.ok(), refused.isEmpty());
        // Read from the server's answer or from the settings, what is refused is left out, and nothing else changes.
        const core::OpenIn read = core::openInFrom(QJsonObject{{kind, said}});
        QCOMPARE(read.*of->link, kept);
        if (link) {
            QCOMPARE(link.value(), kept);
            // What is kept is kept as it is from then on, however often it is read and written.
            QCOMPARE(core::openInChecked(*of, kept).value(), kept);
        }
    }

    // Stricter than the web in one thing (the outside security review of 0.4.0's Open in, F1): a host whose last label
    // is a number in hexadecimal, which a browser takes for an IPv4 address, is said to be no host.
    void aHostThatABrowserReadsAsANumberIsNone()
    {
        for (const QString& said :
             {u"https://0xc0a8010a:4430/"_s, u"https://192.168.1.0xa/"_s, u"https://mesh.0x/"_s}) {
            const base::Result<QString> link = core::openInChecked(core::openInKinds[0], said);
            QVERIFY(!link);
            QCOMPARE(QString::fromStdString(link.error().message),
                     u"the MeshCentral link's host is not a host name or an address"_s);
        }
        QVERIFY(!core::openInChecked(core::openInKinds[2], u"0xc0a8010a"_s));
    }

    // A box's three at once: all of them as they are kept, or the first that is not one, and nothing of the others.
    void aBoxsThreeAreTakenTogetherOrNotAtAll()
    {
        const core::OpenIn typed{u" https://Mesh.example.org:443/?gotonode=a "_s, u"123 456 789"_s, u"PC-7:3389"_s};
        const base::Result<core::OpenIn> kept = core::openInChecked(typed);
        QVERIFY(kept.ok());
        QCOMPARE(kept.value(), (core::OpenIn{u"https://mesh.example.org/?gotonode=a"_s, u"123456789"_s, u"pc-7"_s}));
        QVERIFY(core::openInChecked(core::OpenIn{}).value().isEmpty());
        const base::Result<core::OpenIn> no = core::openInChecked(core::OpenIn{QString(), u"12345"_s, u"pc-7:0"_s});
        QVERIFY(!no);
        QCOMPARE(QString::fromLatin1(no.error().code.data()), u"invalid"_s);
        QVERIFY(QString::fromStdString(no.error().message).startsWith(u"a RustDesk ID has 6 to 32"_s));
    }

    // Set for a KVM of this PC's own wall, all three at once: kept with its card as they are kept (openInChecked), in
    // the settings' file only where there is any, shown by the wall for its menu, and there at the next start.
    void whatIsSetForAKvmIsKeptWithItsCard()
    {
        TwoKvms own;
        const auto machines = [&own] {
            const auto told = answerTo<core::Wall>([&](auto done) { own.wall.askWall(std::move(done)); });
            return told ? told.value().machines : QList<core::Machine>();
        };
        QVERIFY(machines().size() == 2 && machines().at(0).openIn.isEmpty());
        const QString id = u"0a0a0001"_s;
        const QString mark = machines().at(0).ownMark;
        const QSignalSpy changed(&own.wall, &LocalWall::changed);
        const OpenIn kept{u"https://mesh.example.org/?gotonode=a"_s, u"123456789"_s, u"pc-7:3390"_s};
        const base::Result<OpenIn> set = setBy(
            own.wall, id, {u" https://Mesh.example.org:443/?gotonode=a"_s, u"123 456 789"_s, u"PC-7:3390"_s}, mark);
        QCOMPARE(codeOf(set), u"ok"_s);
        QCOMPARE(set.value(), kept);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(own.wall.kvms().at(0).openIn, kept);
        QVERIFY(own.wall.kvms().at(1).openIn.isEmpty());
        QCOMPARE(own.inTheFile(0),
                 QJsonValue(QJsonObject{
                     {u"meshcentral"_s, kept.meshCentral}, {u"rustdesk"_s, kept.rustDesk}, {u"rdp"_s, kept.rdp}}));
        QVERIFY(own.inTheFile(1).isUndefined());
        QCOMPARE(machines().at(0).openIn, kept);
        QVERIFY(machines().at(1).openIn.isEmpty());
        QCOMPARE(core::Settings(own.file).remembered().kvms, own.wall.kvms());
        // Where it is reached, and as whom, is not changed by it: what was opened for the KVM goes on.
        QCOMPARE(machines().at(0).ownMark, mark);
        // The same once more changes nothing, and nothing hears of it.
        QCOMPARE(codeOf(setBy(own.wall, id, kept, mark)), u"ok"_s);
        QCOMPARE(changed.count(), 1);
        // One alone: the others go. None: nothing of it is left in the file.
        QCOMPARE(codeOf(setBy(own.wall, id, {QString(), QString(), u"pc-7"_s}, mark)), u"ok"_s);
        QCOMPARE(own.inTheFile(0), QJsonValue(QJsonObject{{u"rdp"_s, u"pc-7"_s}}));
        QCOMPARE(codeOf(setBy(own.wall, id, {}, mark)), u"ok"_s);
        QVERIFY(own.inTheFile(0).isUndefined());
        QVERIFY(own.wall.kvms().at(0).openIn.isEmpty());
    }

    // What is not one changes nothing, and is said as the web says it, a sentence of its own. So is what was typed for
    // a KVM the wall knows otherwise by now, or has no more, and what cannot be written down.
    void whatIsNotTakenChangesNothing()
    {
        TwoKvms own;
        const QString id = u"0a0a0001"_s;
        const QString mark = own.wall.markOf(own.wall.kvms().at(0));
        const OpenIn before{QString(), u"123456789"_s, QString()};
        QCOMPARE(codeOf(setBy(own.wall, id, before, mark)), u"ok"_s);
        const QSignalSpy changed(&own.wall, &LocalWall::changed);
        const base::Result<OpenIn> bad = setBy(own.wall, id, {QString(), u"12345"_s, u"pc-7"_s}, mark);
        QCOMPARE(codeOf(bad), u"invalid"_s);
        QCOMPARE(QString::fromStdString(bad.error().message),
                 u"A RustDesk ID has 6 to 32 letters, digits, hyphens and underscores (the ID the RustDesk app shows), "
                 "and no password."_s);
        const base::Result<OpenIn> moved = setBy(own.wall, id, {QString(), QString(), u"pc-7"_s}, u"another"_s);
        QCOMPARE(codeOf(moved), QString::fromLatin1(core::notWhereItWas));
        QCOMPARE(codeOf(setBy(own.wall, u"0a0a00ff"_s, {}, mark)), u"not_found"_s);
        QVERIFY(own.settingsNoLongerWritable());
        QCOMPARE(codeOf(setBy(own.wall, id, {QString(), QString(), u"pc-7"_s}, mark)), u"not_saved"_s);
        QCOMPARE(own.wall.kvms().at(0).openIn, before);
        QCOMPARE(changed.count(), 0);
    }

    // An edit of the KVM keeps them (its box shows none of them), and one saved over the KVM as it was before they were
    // set is told that it is another by now, and takes nothing of them away.
    void anEditOfTheKvmKeepsThem()
    {
        TwoKvms own;
        const QString id = u"0a0a0001"_s;
        const core::KvmEditing::Seen seen{own.wall.kvms().at(0), own.wall.secretWrites(id)};
        const OpenIn links{QString(), u"123456789"_s, u"pc-7"_s};
        QCOMPARE(codeOf(setBy(own.wall, id, links, own.wall.markOf(own.wall.kvms().at(0)))), u"ok"_s);
        core::KvmEditing editing(own.wall);
        const auto renamed = [&](const std::optional<core::KvmEditing::Seen>& over) {
            core::KvmEditing::Typed typed;
            typed.name = u"Database"_s;
            typed.address = own.wall.kvms().at(0).address;
            typed.user = own.wall.kvms().at(0).user;
            typed.seen = over;
            std::optional<core::KvmEditing::Outcome> came;
            editing.change(id, typed, [&came](const core::KvmEditing::Outcome& outcome) { came = outcome; });
            if (!QTest::qWaitFor([&came] { return came.has_value(); }, 20'000)) {
                return u"never"_s;
            }
            return came->result ? u"ok"_s : QString::fromStdString(came->result.error().code);
        };
        QCOMPARE(renamed(seen), u"conflict"_s);
        QCOMPARE(own.wall.kvms().at(0).name, u"Build"_s);
        QCOMPARE(renamed(std::nullopt), u"ok"_s);
        QCOMPARE(own.wall.kvms().at(0).name, u"Database"_s);
        QCOMPARE(own.wall.kvms().at(0).openIn, links);
    }

    // Of the settings' file, each link that is one is read, as it is kept; what is none, or of a kind this version does
    // not know, is left out, and the KVM is there all the same (nothing of it is reached or guarded by them).
    void ofTheSettingsFileOnlyWhatIsALinkIsRead()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const auto read = [&file](const QJsonValue& said) {
            QFile out(file);
            if (out.open(QIODevice::WriteOnly)) {
                out.write(
                    QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{QJsonObject{{u"id"_s, u"0a0a0001"_s},
                                                                                 {u"kind"_s, u"kvmd"_s},
                                                                                 {u"address"_s, u"http://192.0.2.7"_s},
                                                                                 {u"open_in"_s, said}}}}})
                        .toJson());
            }
            out.close();
            const core::Settings settings(file);
            // (A KVM that is not there at all is told as one whose links are no such ones.)
            return settings.remembered().kvms.size() == 1 ? settings.remembered().kvms.at(0).openIn
                                                          : OpenIn{u"no KVM"_s, QString(), QString()};
        };
        QCOMPARE(read(QJsonObject{{u"meshcentral"_s, u"https://mesh.example.org/"_s},
                                  {u"rustdesk"_s, u"123 456 789"_s},
                                  {u"rdp"_s, u"pc-7"_s},
                                  {u"a later kind"_s, u"x"_s}}),
                 (OpenIn{u"https://mesh.example.org/"_s, u"123456789"_s, u"pc-7"_s}));
        QCOMPARE(read(QJsonObject{{u"meshcentral"_s, u"file:///C:/Windows/notepad.exe"_s},
                                  {u"rustdesk"_s, 123456789},
                                  {u"rdp"_s, u"pc-7\r\nusername:s:admin"_s}}),
                 OpenIn{});
        for (const QJsonValue& odd :
             {QJsonValue(), QJsonValue(u"pc-7"_s), QJsonValue(QJsonArray{u"pc-7"_s}), QJsonValue(7)}) {
            QCOMPARE(read(odd), OpenIn{});
        }
    }

    // What is said of a link that is refused never shows what was typed: a password may stand in it.
    void aRefusalNeverShowsWhatWasTyped()
    {
        for (const QString& said :
             {u"https://anna:geheim1@mesh.example.org/"_s, u"https://mesh.example.org/?pass=geheim1"_s,
              u"https://mesh.example.org:geheim1/"_s, u"geheim1:geheim1"_s, u"geheim1!"_s}) {
            for (const core::OpenInKind& kind : core::openInKinds) {
                const base::Result<QString> link = core::openInChecked(kind, said);
                QVERIFY(!link);
                QVERIFY(!QString::fromStdString(link.error().message).contains("geheim1"_L1));
            }
        }
    }
};

QTEST_GUILESS_MAIN(TestOpenIn)
#include "test_open_in.moc"
