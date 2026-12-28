#include <algorithm>
#include <functional>
#include <memory>
#include <optional>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHostAddress>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextLayout>
#include <QTextOption>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/discovery.h>
#include <qkvm/core/exchange.h>
#include <qkvm/core/kvm_adding.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/setup_overrides.h>

#include "about_model.h"
#include "actions_view.h"
#include "add_kvm_view.h"
#include "alone_on_ports.h"
#include "amt_by_hand.h"
#include "discovery_view.h"
#include "edit_kvm_view.h"
#include "keys_by_hand.h"
#include "look.h"
#include "memory_secrets.h"
#include "notices.h"
#include "own_files_view.h"
#include "own_kvms_view.h"
#include "own_wall.h"
#include "pretend_start.h"
#include "pretend_tray.h"
#include "screens_test.h"
#include "server_session.h"
#include "session_view.h"
#include "settings_view.h"
#include "stand_in.h"
#include "tray_keeper.h"
#include "wall_files_by_hand.h"
#include "wall_model.h"
#include "wall_pace.h"
#include "wall_view.h"
#include "wall_windows.h"
#include "workspaces_view.h"

// The screens of a PC with Intel AMT, every one and in every state the program has for it, drawn as the program draws
// them: the program's own window over this PC's own wall, made as ui/main.cpp makes it, against stand-in engines
// (core/tests/amt_by_hand.h) at loopback addresses of their own, on the engine's own ports. The card on the wall
// (online, off the network, over plain HTTP, waiting for a consent that is never typed, in client control mode), the
// box that adds one (found by a search, refused for knowing no PC, over plain HTTP and its warning), the large view
// (stills, live, the session refused for consent), its menu (its power, its KVM switched off, a start into BIOS setup
// asked and its answer lost), the box that changes one, and this PC's wall as a file with PCs in it. Each in the light
// look and the dark one.
//
// The words of each are held to what the program says; the pictures are kept for whoever looks at them
// (QKVM_SCREENSHOTS names a folder; without it, a folder beside the file the results go to, where one is named with -o;
// without either, none is kept). A picture an engine draws (video, a still) is not in them: the program draws those
// with Direct3D under its screens, which Qt's off-screen platform has none of.

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::AmtByHand;

namespace {

constexpr quint16 tlsPort = 16993;
constexpr quint16 plainPort = 16992;

core::testing::Tls tls(const char* name)
{
    const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
    return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
}

QByteArray sha256Of(const char* name)
{
    return core::testing::StandIn::certificateIn(tls(name).certificateFile).digest(QCryptographicHash::Sha256);
}

// An engine at a loopback address of its own and at the engine's own port: the program asks one only there (16993 over
// TLS, 16992 plain) where none was typed, and finds its screen only beside them (16995, 16994).
AmtByHand::Where at(const char* host, quint16 port)
{
    return AmtByHand::Where{QHostAddress(QString::fromLatin1(host)), port};
}

// Where the pictures go: the folder QKVM_SCREENSHOTS names; else one beside the file the results are written to (-o
// file,format), as the build machine's runs bring back what is beside that; else none.
QString picturesFolder()
{
    QString asked = qEnvironmentVariable("QKVM_SCREENSHOTS");
    if (!asked.isEmpty()) {
        return asked;
    }
    const QStringList arguments = QCoreApplication::arguments();
    const qsizetype output = arguments.indexOf(u"-o"_s);
    if (output < 0 || output + 1 >= arguments.size()) {
        return {};
    }
    const QString file = arguments.at(output + 1).section(u',', 0, 0);
    return file.isEmpty() || file == u"-"_s ? QString() : QFileInfo(file).absoluteDir().filePath(u"amt-screens"_s);
}

// One of the file's devices: a PC with Intel AMT, held to the PC of this number (none: to none).
core::exchange::Device pcIn(const QString& address, const QString& name, const QString& machine)
{
    core::exchange::Device device = ui::testing::kvmAt(address, name);
    device.kind = u"amt"_s;
    device.machine = machine;
    return device;
}

// The program of one window over this PC's own wall, as ui/main.cpp makes it and in its order, with the stand-ins'
// times; no graphics device (its pictures are drawn under the screens, and nothing here shows them).
class Program {
public:
    Program()
        : settings(folder.filePath(u"settings.json"_s)), own(settings, secrets, pace()),
          look(settings, [this](Qt::ColorScheme scheme) { lookTold = scheme; }), ownSettings(start, settings),
          keeper(tray, view, all, settings), wallPace(settings), session(view, all, settings, secrets, 250),
          screens(&engine), windows(makers(), all, settings, wallPace, keeper, session)
    {
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError>& warnings) {
            for (const QQmlError& warning : warnings) {
                complaints.append(warning.toString());
            }
        });
        ui::keepOffTheNetwork(engine);
        screens.loadFromModule("Qkvm", "Main");
        wallPace.add(all);
        kvms.use(&own.wall());
        session.useOwnWall(own.wall());
    }
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;
    Program(Program&&) = delete;
    Program& operator=(Program&&) = delete;
    ~Program() = default;

    // The window, brought up over this PC's own wall at a size of a laptop's screen; null where it did not come.
    QQuickWindow* open()
    {
        if (!screens.isReady()) {
            complaints.append(screens.errorString());
            return nullptr;
        }
        if (!windows.openAll()) {
            return nullptr;
        }
        session.begin();
        QQuickWindow* shown = windows.window(0);
        if (shown == nullptr) {
            return nullptr;
        }
        shown->resize(1280, 800);
        shown->show();
        shown->requestActivate();
        return QTest::qWaitForWindowActive(shown) ? shown : nullptr;
    }
    QQuickWindow* window() const { return windows.window(0); }
    ui::WallView& wall() const { return *windows.wall(0); }
    ui::ActionsView& actions() const { return *windows.actions(0); }

    // A card of the wall, as the box that adds one leaves it: a PC with Intel AMT at an address, its password "secret",
    // held to its PC's number and, over TLS, to its engine's own certificate. Its id on the wall; empty: refused.
    QString put(const QString& name, const QString& address, const char* certificate, const QString& machine,
                const QString& amtView = u"stills"_s)
    {
        core::OwnKvm kvm;
        kvm.kind = u"amt"_s;
        kvm.name = name;
        kvm.address = address;
        kvm.machine = machine;
        kvm.amtView = amtView;
        if (certificate != nullptr) {
            kvm.knownByCertificate = true;
            kvm.certificate = sha256Of(certificate);
        }
        const base::Result<QString> id = own.wall().add(kvm, u"secret"_s);
        if (!id) {
            complaints.append(QString::fromStdString(id.error().message));
        }
        return id ? id.value() : QString();
    }

    // What the window's wall says of the machine of this name, by one of its roles; nothing where it shows none.
    QVariant of(const QString& name, int role) const
    {
        ui::WallModel& model = *wall().machines();
        for (int row = 0; row < model.rowCount(); ++row) {
            const QModelIndex at = model.index(row, 0);
            if (at.data(ui::WallModel::NameRole).toString() == name) {
                return at.data(role);
            }
        }
        return {};
    }
    QString said(const QString& name, int role) const { return of(name, role).toString(); }
    QString keyOf(const QString& name) const { return said(name, ui::WallModel::KeyRole); }
    QString stateOf(const QString& name) const { return said(name, ui::WallModel::StateRole); }
    QVariantMap panelOf(const QString& name) const { return of(name, ui::WallModel::ServerRole).toMap(); }
    QString metaOf(const QString& name) const { return said(name, ui::WallModel::MetaRole); }

    QObject* box(const QString& name) const { return window()->findChild<QObject*>(name); }
    bool isOpen(const QString& name) const { return box(name) != nullptr && box(name)->property("opened").toBool(); }

    // Every notice the window's corner holds now, in its order.
    QStringList notices() const
    {
        QStringList said;
        ui::Notices& told = *actions().notices();
        for (int row = 0; row < told.rowCount(); ++row) {
            said.append(told.index(row, 0).data(ui::Notices::TextRole).toString());
        }
        return said;
    }

    // The screens in a look of the program's (ui/look.h), as Qt tells them where it has a screen. False where they
    // are not drawn so.
    bool lookIs(const QString& theme)
    {
        look.choose(theme);
        QObject* colours = engine.singletonInstance<QObject*>("Qkvm", "Theme");
        if (colours == nullptr || look.theme() != theme) {
            return false;
        }
        static_cast<void>(colours->setProperty("scheme", static_cast<int>(lookTold)));
        const bool dark = theme != u"light"_s;
        return QTest::qWaitFor([colours, dark] { return colours->property("dark").toBool() == dark; });
    }

    QTemporaryDir folder;
    core::Settings settings;
    core::testing::MemorySecrets secrets;
    ui::OwnWall own;
    Qt::ColorScheme lookTold = Qt::ColorScheme::Unknown;
    ui::Look look;
    ui::PretendedStart start;
    ui::SettingsView ownSettings;
    ui::AboutModel about;
    ui::OwnKvmsView kvms;
    ui::SessionView view;
    ui::WallView all;
    ui::PretendedTray tray;
    ui::TrayKeeper keeper;
    ui::WallPace wallPace;
    ui::ServerSession session;
    // The file this PC's wall is written to, and the one that is read: as somebody chose them in Windows' boxes.
    QString savesTo;
    QString opens;
    QStringList complaints;
    // (The screens before the windows, which go first: each window is taken from the session before its screens and
    // its engine go, as in the program.)
    QQmlApplicationEngine engine;
    QQmlComponent screens;
    ui::WallWindows windows;

private:
    static core::KvmAdding::Pace pace()
    {
        core::KvmAdding::Pace pace;
        pace.probe.connectWithinMs = 1500;
        pace.probe.quietMs = 1500;
        pace.probe.withinMs = 3000;
        pace.driver = ui::testing::quickDriver();
        return pace;
    }

    ui::WallWindows::Makers makers()
    {
        ui::WallWindows::Makers how;
        how.window = [this](ui::SessionView& windowSession, ui::WorkspacesView& workspaces, ui::WallView& shown,
                            ui::ActionsView& actions, ui::FilesView& files, ui::OwnFilesView& ownFiles,
                            ui::AddKvmView& adding, ui::EditKvmView& editing, ui::ControlView& control) {
            std::unique_ptr<QObject> made(screens.createWithInitialProperties({
                {u"about"_s, QVariant::fromValue(&about)},
                {u"session"_s, QVariant::fromValue(&windowSession)},
                {u"workspaces"_s, QVariant::fromValue(&workspaces)},
                {u"wall"_s, QVariant::fromValue(&shown)},
                {u"actions"_s, QVariant::fromValue(&actions)},
                {u"look"_s, QVariant::fromValue(&look)},
                {u"settings"_s, QVariant::fromValue(&ownSettings)},
                {u"files"_s, QVariant::fromValue(&files)},
                {u"ownFiles"_s, QVariant::fromValue(&ownFiles)},
                {u"adding"_s, QVariant::fromValue(&adding)},
                {u"editing"_s, QVariant::fromValue(&editing)},
                {u"control"_s, QVariant::fromValue(&control)},
                {u"kvms"_s, QVariant::fromValue(&kvms)},
            }));
            std::unique_ptr<QQuickWindow> window;
            if (qobject_cast<QQuickWindow*>(made.get()) != nullptr) {
                window.reset(qobject_cast<QQuickWindow*>(made.release()));
            } else {
                complaints.append(screens.errorString());
            }
            return window;
        };
        how.adds = [this](ui::AddKvmView& adding) { own.serve(adding); };
        how.edits = [this](ui::EditKvmView& editing) { own.serve(editing); };
        how.ownFiles = [this](ui::OwnFilesView& ownFiles) {
            // (What a list holds still for after a taking, and before it is taken from, a quarter of a second.)
            ownFiles.restFor(250, 250);
            own.serve(ownFiles);
        };
        how.door = [this](QWindow*) {
            return ui::FileDoor{[this](const QString&) { return base::Result<QString>(savesTo); },
                                [this] { return base::Result<QString>(opens); }};
        };
        how.screens = [] { return QList<QRect>{QRect(0, 0, 1920, 1200)}; };
        how.restMs = 60;
        // (The display is never kept awake by a test, and no key of this PC is listened for.)
        how.keepAwake = [](bool) {};
        how.keys = [](QWindow&) -> std::unique_ptr<ui::KeySource> { return std::make_unique<ui::KeysByHand>(); };
        return how;
    }
};

} // namespace

class TestAmtScreens : public ScreensTest {
    Q_OBJECT

    // What was not as it should be, gathered while the pictures are drawn, and said at the end of each case: every
    // picture is drawn whatever went wrong before it.
    QStringList m_wrong;
    std::optional<core::testing::AloneOnPorts> m_alone;

    void expect(bool holds, const QString& what)
    {
        if (!holds) {
            m_wrong.append(what);
        }
    }
    void expectSaid(const QString& said, const QString& part, const QString& where)
    {
        expect(said.contains(part), u"%1 says \"%2\", without \"%3\""_s.arg(where, said, part));
    }

    // Whether a visible line of text in the window holds these words.
    static bool shows(const QQuickItem* under, const QString& part)
    {
        if (under == nullptr || !under->isVisible()) {
            return false;
        }
        if (under->inherits("QQuickText") && under->property("text").toString().contains(part)) {
            return true;
        }
        const QList<QQuickItem*> children = under->childItems();
        return std::ranges::any_of(children, [&](const QQuickItem* child) { return shows(child, part); });
    }
    void expectShown(const Program& program, const QString& part, const QString& where)
    {
        expect(shows(program.window()->contentItem(), part), u"%1: nothing shows \"%2\""_s.arg(where, part));
    }

    // Every visible line of text under an item.
    static void visibleTexts(const QQuickItem* under, QList<const QQuickItem*>& found)
    {
        if (under == nullptr || !under->isVisible()) {
            return;
        }
        if (under->inherits("QQuickText") && !under->property("text").toString().isEmpty()) {
            found.append(under);
        }
        const QList<QQuickItem*> children = under->childItems();
        for (const QQuickItem* child : children) {
            visibleTexts(child, found);
        }
    }
    // Nothing a card's panel says reaches past its edge, where the panel cuts it off (its foot is the card's line
    // under it).
    void expectWithinThePanel(const QQuickItem* card, const QString& where)
    {
        const QQuickItem* panel = inCard(card, u"serverPanel"_s);
        expect(panel != nullptr, where + u": no panel"_s);
        if (panel == nullptr) {
            return;
        }
        QList<const QQuickItem*> texts;
        visibleTexts(panel, texts);
        for (const QQuickItem* text : std::as_const(texts)) {
            const QRectF lies = text->mapRectToItem(panel, QRectF(0, 0, text->width(), text->height()));
            expect(lies.top() >= 0 && lies.bottom() <= panel->height(),
                   u"%1: \"%2\" lies at %3 to %4 of a panel %5 high, cut off"_s
                       .arg(where, text->property("text").toString())
                       .arg(lies.top())
                       .arg(lies.bottom())
                       .arg(panel->height()));
        }
    }

    // Whether these words of a visible line of text are all shown: where it is cut at its last line (its most lines, an
    // ellipsis at the end of the last), they end on a line before that one, or on that one with room for the ellipsis
    // after them, as Qt Quick's Text lays out its words (wrapped at words to its width, the last line elided at its
    // right).
    static bool shownWhole(const QQuickItem* text, const QString& words)
    {
        if (text == nullptr || !text->isVisible()) {
            return false;
        }
        const QString all = text->property("text").toString();
        const qsizetype at = all.indexOf(words);
        if (at < 0) {
            return false;
        }
        if (!text->property("truncated").toBool()) {
            return true;
        }
        const qsizetype end = at + words.size();
        const auto font = text->property("font").value<QFont>();
        const int most = std::max(1, text->property("maximumLineCount").toInt());
        const qreal width = text->width();
        QTextLayout layout(all, font);
        QTextOption wrapped;
        wrapped.setWrapMode(QTextOption::WordWrap);
        layout.setTextOption(wrapped);
        layout.beginLayout();
        bool whole = false;
        for (int line = 1; line <= most; ++line) {
            QTextLine laid = layout.createLine();
            if (!laid.isValid()) {
                whole = true;
                break;
            }
            laid.setLineWidth(width);
            const qsizetype from = laid.textStart();
            if (line < most) {
                if (end <= from + laid.textLength()) {
                    whole = true;
                    break;
                }
                continue;
            }
            const QChar ellipsis(0x2026);
            whole = QFontMetricsF(font).horizontalAdvance(all.mid(from, end - from) + ellipsis) <= width;
        }
        layout.endLayout();
        return whole;
    }

    // The visible item of this name under an item, the first in the order of their children; null where none is.
    static QQuickItem* seenUnder(QQuickItem* under, const QString& name)
    {
        if (under == nullptr || !under->isVisible()) {
            return nullptr;
        }
        if (under->objectName() == name) {
            return under;
        }
        const QList<QQuickItem*> children = under->childItems();
        for (QQuickItem* child : children) {
            if (QQuickItem* found = seenUnder(child, name)) {
                return found;
            }
        }
        return nullptr;
    }
    // Every item of this name under an item, seen or not.
    static void everyUnder(QQuickItem* under, const QString& name, QList<QQuickItem*>& found)
    {
        if (under->objectName() == name) {
            found.append(under);
        }
        const QList<QQuickItem*> children = under->childItems();
        for (QQuickItem* child : children) {
            everyUnder(child, name, found);
        }
    }
    // The visible item of this name in the window.
    static QQuickItem* seen(const QQuickWindow* window, const QString& name)
    {
        return seenUnder(window->contentItem(), name);
    }

    // The window as it is drawn now, kept under a name of the screen and its state, and of the look it is in; or a
    // part of it, where one is named.
    static void keep(Program& program, const QString& name, const QQuickItem* part = nullptr)
    {
        const QString folder = picturesFolder();
        if (folder.isEmpty()) {
            return;
        }
        letTheWallComeToRest(program.window());
        QImage picture = program.window()->grabWindow();
        if (part != nullptr) {
            const QRectF where = part->mapRectToScene(QRectF(0, 0, part->width(), part->height()));
            const qreal ratio = picture.devicePixelRatio();
            picture = picture.copy(QRectF(where.topLeft() * ratio, where.size() * ratio)
                                       .toAlignedRect()
                                       .adjusted(-6, -6, 6, 6)
                                       .intersected(picture.rect()));
        }
        QVERIFY(QDir().mkpath(folder));
        const QString look = program.look.theme();
        QVERIFY(picture.save(QDir(folder).filePath(u"%1-%2.png"_s.arg(name, look))));
    }
    // The same in both looks, the light one first.
    static void keepInBothLooks(Program& program, const QString& name,
                                const std::function<const QQuickItem*()>& part = {})
    {
        for (const QString& look : {u"light"_s, u"dark"_s}) {
            QVERIFY(program.lookIs(look));
            // (Until what changes colour with the look has done so: a button takes Theme.fast.)
            QTest::qWait(400);
            keep(program, name, part ? part() : nullptr);
        }
    }

    void sayWhatWasWrong(const Program& program)
    {
        const QStringList wrong = m_wrong + program.complaints;
        m_wrong.clear();
        QVERIFY2(wrong.isEmpty(), qPrintable(u"%1 times:\n"_s.arg(wrong.size()) + wrong.join(u'\n')));
    }

    // A box of the program's opened as a person opens it, and true once it stands open.
    static bool openBox(Program& program, const QString& name)
    {
        return QMetaObject::invokeMethod(program.box(name), "open") &&
               QTest::qWaitFor([&] { return program.isOpen(name); }, 20000);
    }
    // Typed into a line of a box, as a person types it there.
    static bool typeInto(Program& program, const QString& line, const QString& text)
    {
        QQuickItem* field = seen(program.window(), line);
        return field != nullptr && field->setProperty("text", text);
    }

private slots:
    void initTestCase()
    {
        // (Closing the last window of a case is not the end of the cases.)
        QGuiApplication::setQuitOnLastWindowClosed(false);
    }
    // (What a case found wrong is its own: one that stopped early leaves nothing to the next. And its stand-ins are at
    // the engine's own ports, each case's at addresses of its own: a second copy of this program waits for them.)
    void init()
    {
        m_wrong.clear();
        m_alone.emplace(u"amt-screens-"_s + QString::fromLatin1(QTest::currentTestFunction()));
    }
    // (And a note of a boot that may be set is the program's own, kept beyond a case: it goes with it.)
    void cleanup()
    {
        m_alone.reset();
        core::SetupOverrides& kept = core::SetupOverrides::program();
        for (const core::SetupOverrides::Left& one : kept.all()) {
            kept.forget(QUrl(one.address), one.machine);
        }
    }

    // The card of a PC with Intel AMT: online over TLS, off the network, over plain HTTP, and where every session to
    // its screen would show a code on the PC's own screen that nobody here can type (user consent on, or client control
    // mode).
    void theCardsOnTheWall()
    {
        AmtByHand secure(tls("first"), std::nullopt, at("127.0.1.1", tlsPort));
        AmtByHand plain({}, std::nullopt, at("127.0.1.2", plainPort));
        AmtByHand asking(tls("second"), std::nullopt, at("127.0.1.3", tlsPort));
        AmtByHand client({}, std::nullopt, at("127.0.1.5", plainPort));
        QVERIFY(secure.isListening() && plain.isListening() && asking.isListening() && client.isListening());
        plain.guid = "99887766554433221100FFEEDDCCBBAA";
        plain.hostname = "desk-9";
        asking.guid = "0F1E2D3C4B5A69788796A5B4C3D2E1F0";
        asking.hostname = "desk-8";
        asking.consent = true;
        client.guid = "5A4B3C2D1E0F11223344556677889900";
        client.hostname = "desk-5";
        client.control = 1;
        Program program;
        const auto numberOf = [](const AmtByHand& engine) {
            return core::amt::ownNumber(QString::fromLatin1(engine.guid));
        };
        QVERIFY(!program.put(u"Desk 7"_s, u"https://127.0.1.1:16993"_s, "first", numberOf(secure)).isEmpty());
        QVERIFY(!program.put(u"Desk 9"_s, u"http://127.0.1.2:16992"_s, nullptr, numberOf(plain)).isEmpty());
        QVERIFY(!program.put(u"Desk 8"_s, u"https://127.0.1.3:16993"_s, "second", numberOf(asking)).isEmpty());
        QVERIFY(
            !program.put(u"Desk 6"_s, u"https://127.0.1.4:16993"_s, "comet", u"amt:0123456789abcdef0123456789abcdef"_s)
                 .isEmpty());
        QVERIFY(!program.put(u"Desk 5"_s, u"http://127.0.1.5:16992"_s, nullptr, numberOf(client)).isEmpty());
        QVERIFY(program.open() != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(program.wall().machines()->rowCount(), 5, 20000);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 7"_s), u"online"_s, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 9"_s), u"online"_s, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 8"_s), u"online"_s, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 6"_s), u"offline"_s, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 5"_s), u"online"_s, 30000);
        // (Until each has said how its KVM is set up.)
        QTRY_VERIFY_WITH_TIMEOUT(program.panelOf(u"Desk 8"_s).value(u"why"_s).toString().contains(u"consent"_s), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(
            program.panelOf(u"Desk 5"_s).value(u"why"_s).toString().contains(u"Client control mode"_s), 30000);

        keepInBothLooks(program, u"wall-cards"_s);
        const QList<std::pair<QString, QString>> cards{{u"Desk 7"_s, u"card-online"_s},
                                                       {u"Desk 6"_s, u"card-offline"_s},
                                                       {u"Desk 9"_s, u"card-plain"_s},
                                                       {u"Desk 8"_s, u"card-consent"_s},
                                                       {u"Desk 5"_s, u"card-client"_s}};
        for (const auto& [name, picture] : cards) {
            const QString key = program.keyOf(name);
            keepInBothLooks(program, picture, [&program, key] { return cardOf(program.window()->contentItem(), key); });
        }

        // What each says: the address a plain one is spoken to at, as every family's card says it (L8: the web's
        // tile says nothing more of it).
        expectSaid(program.said(u"Desk 9"_s, ui::WallModel::HostRole), u"http://"_s, u"the plain card's address"_s);
        expect(!program.said(u"Desk 7"_s, ui::WallModel::HostRole).contains(u"http"_s),
               u"the card over TLS names its way: "_s + program.said(u"Desk 7"_s, ui::WallModel::HostRole));
        expectSaid(program.said(u"Desk 7"_s, ui::WallModel::MetaRole), u"Stills"_s, u"the online card's line"_s);
        expectSaid(program.panelOf(u"Desk 8"_s).value(u"why"_s).toString(),
                   u"Its screen is not shown: User consent is on"_s, u"the consent card's panel"_s);
        expectShown(program, u"User consent is on"_s, u"the wall"_s);
        // Within its card, and where to change it said whole there: what the card has no room for is cut at its last
        // line only after that (C5: it was cut at "set User Consent to None in the PC's").
        const QQuickItem* consentCard = cardOf(program.window()->contentItem(), program.keyOf(u"Desk 8"_s));
        expectWithinThePanel(consentCard, u"the consent card"_s);
        const QString remedy = u"set User Consent to None in the PC's MEBx"_s;
        const QQuickItem* consentWhy = inCard(consentCard, u"serverPanelWhy"_s);
        expect(shownWhole(consentWhy, remedy),
               u"the consent card does not show \"%1\" whole: \"%2\""_s.arg(
                   remedy, consentWhy != nullptr ? consentWhy->property("text").toString() : u"(no reason)"_s));
        // So too in client control mode: what to set up again, and where, said whole on its card (W2: it was cut at
        // "set the PC up again in admin").
        const QQuickItem* clientCard = cardOf(program.window()->contentItem(), program.keyOf(u"Desk 5"_s));
        expectWithinThePanel(clientCard, u"the client control mode card"_s);
        const QString clientRemedy = u"set the PC up again in admin control mode with user consent off (in its MEBx, "
                                     u"or with Intel's or MeshCentral's tools)"_s;
        const QQuickItem* clientWhy = inCard(clientCard, u"serverPanelWhy"_s);
        expect(shownWhole(clientWhy, clientRemedy),
               u"the client control mode card does not show \"%1\" whole: \"%2\""_s.arg(
                   clientRemedy, clientWhy != nullptr ? clientWhy->property("text").toString() : u"(no reason)"_s));
        // Its panel's tag says what it is, as the page's does (the kind's word), not "Server".
        expectShown(program, u"PC with Intel AMT"_s, u"the wall"_s);
        sayWhatWasWrong(program);
    }

    // The box that adds one: a PC found by a search, one whose engine gives no number for its PC and
    // would be held to no certificate (refused), one that answers over plain HTTP alone (the sentence that says how to
    // add it so, and its card's words once it is), and one over TLS.
    void theBoxThatAddsOne()
    {
        AmtByHand found(tls("twin-one"), std::nullopt, at("127.0.2.1", tlsPort));
        AmtByHand plain({}, std::nullopt, at("127.0.2.2", plainPort));
        AmtByHand unbound({}, std::nullopt, at("127.0.2.5", plainPort));
        QVERIFY(found.isListening() && plain.isListening() && unbound.isListening());
        plain.guid = "99887766554433221100FFEEDDCCBBAA";
        unbound.guid.clear();
        Program program;
        QVERIFY(program.open() != nullptr);
        QVERIFY(openBox(program, u"addKvm"_s));

        // Found by a search. The program's search asks only private and link-local addresses
        // (core::Discovery::planFor), where no stand-in here is; so its box is drawn over a search of its own, at a
        // private address, whose asking is a test's: nothing is asked anywhere, and the engine's TLS port answers there
        // as a PC with Intel AMT does; then one whose engine answers over plain HTTP alone (nothing listens on its TLS
        // port), whose row says what that gives away (the second security review of 0.3.0, 3-C1), whole, and not
        // another family's words for plain HTTP.
        for (const bool overTls : {true, false}) {
            const core::Discovery::Probe nothingOfTheFamilies =
                [](const QUrl&, QObject*, const std::function<void(core::KvmProbe::Found)>& done) {
                    core::KvmProbe::Found none;
                    none.nothingListens = true;
                    done(none);
                };
            const core::Discovery::Probe anEngine = [overTls](const QUrl& place, QObject*,
                                                              const std::function<void(core::KvmProbe::Found)>& done) {
                core::KvmProbe::Found said;
                if (place.scheme() == (overTls ? u"https"_s : u"http"_s)) {
                    said.kind = core::KvmProbe::Kind::Amt;
                } else {
                    said.nothingListens = true;
                }
                done(said);
            };
            core::Discovery scanner(nothingOfTheFamilies, anEngine);
            ui::DiscoveryView search(scanner, {});
            QQmlComponent made(&program.engine);
            made.setData(R"(import QtQuick
import Qkvm
DiscoverKvms { objectName: "amtSearch" }
)",
                         QUrl());
            QVERIFY2(made.isReady(), qPrintable(made.errorString()));
            std::unique_ptr<QObject> box(made.createWithInitialProperties(
                {{u"discovery"_s, QVariant::fromValue(&search)},
                 {u"parent"_s, QVariant::fromValue(program.window()->contentItem())}}));
            QVERIFY(box != nullptr);
            QVERIFY(QMetaObject::invokeMethod(box.get(), "open"));
            QTRY_VERIFY(box->property("opened").toBool());
            search.setActive(true);
            search.setManualScope(u"192.168.40.10"_s);
            clickOn(program.window(), seen(program.window(), u"discoveryStart"_s));
            QTRY_VERIFY_WITH_TIMEOUT(search.count() > 0 && !search.busy(), 10000);
            expectShown(program, u"PC with Intel AMT"_s, u"the search"_s);
            expectShown(program, overTls ? u"https://192.168.40.10:16993"_s : u"http://192.168.40.10:16992"_s,
                        u"the search"_s);
            // (One device is one: "1 devices were found" is no English.)
            expectShown(program, u"Asked 1 address. 1 device was found."_s, u"the search"_s);
            if (!overTls) {
                expectShown(program,
                            u"Plain HTTP, unencrypted: anything on the way could make this PC's engine do whatever its "
                            "account may, type into its screen, and work out a weak password from what it sees. Use "
                            "TLS where the PC has it."_s,
                            u"the search"_s);
                expect(!shows(program.window()->contentItem(), u"traffic is unencrypted"_s),
                       u"the search says a PC over plain HTTP in another family's words"_s);
                const QQuickItem* said = seen(program.window(), u"discoverySaid"_s);
                expect(said != nullptr && !said->property("truncated").toBool(),
                       u"the search's words of a PC over plain HTTP are cut short"_s);
            }
            QTest::qWait(300);
            keepInBothLooks(program, overTls ? u"add-found"_s : u"add-found-plain"_s);
            QVERIFY(QMetaObject::invokeMethod(box.get(), "close"));
            QTRY_VERIFY(!box->property("visible").toBool());
        }

        ui::AddKvmView& adding = *program.windows.adding(0);
        const auto add = [&](const QString& address) {
            QVERIFY(typeInto(program, u"kvmAddress"_s, address));
            QVERIFY(typeInto(program, u"kvmUser"_s, u"admin"_s));
            QVERIFY(typeInto(program, u"kvmPassword"_s, u"secret"_s));
            clickOn(program.window(), seen(program.window(), u"kvmAdd"_s));
            QTRY_VERIFY(adding.busy());
            QTRY_VERIFY_WITH_TIMEOUT(!adding.busy(), 60000);
        };

        // Knowing no number for its PC, over plain HTTP: refused, with why.
        add(u"http://127.0.2.5:16992"_s);
        expectSaid(adding.problem(), u"gives this account no number for its PC"_s, u"the box's refusal"_s);
        expectShown(program, u"It was not added."_s, u"the box"_s);
        keepInBothLooks(program, u"add-unbound-refused"_s);

        // Typed as TLS, where only its plain port answers: how to add it so.
        add(u"https://127.0.2.2"_s);
        // (With what that way gives away, whole: 3-C1.)
        expectSaid(adding.problem(),
                   u"Nothing answers over TLS at this address, but an Intel AMT machine answers over plain HTTP. Over "
                   "plain HTTP, anything on the way can make its engine do whatever its account may (switch the PC on "
                   "or off, change how it starts, change the engine's own accounts), type into its screen while that "
                   "is open, and work out a weak password from what it sees. To add it that way, type "
                   "http://127.0.2.2:16992"_s,
                   u"the box's refusal"_s);
        keepInBothLooks(program, u"add-plain-only"_s);
        add(u"http://127.0.2.2:16992"_s);
        expect(adding.problem().isEmpty(), u"the box still says: "_s + adding.problem());
        expectSaid(adding.added(), u"over plain HTTP"_s, u"the box's word of what was added"_s);
        keepInBothLooks(program, u"add-plain-added"_s);

        // Over TLS: added, and the certificate it is known by from now on said.
        add(u"127.0.2.1"_s);
        expectSaid(adding.added(), u"added"_s, u"the box's word of what was added"_s);
        expect(!adding.certificate().isEmpty(), u"no certificate is said of one added over TLS"_s);
        keepInBothLooks(program, u"add-tls-added"_s);
        clickOn(program.window(), seen(program.window(), u"kvmClose"_s));
        QTRY_VERIFY(!program.isOpen(u"addKvm"_s));
        sayWhatWasWrong(program);
    }

    // Shown large: in stills (live in the large view), switched to live, and one whose every session would ask for
    // a consent code (none is opened, and it says why).
    void theViewer()
    {
        AmtByHand secure(tls("first"), std::nullopt, at("127.0.3.1", tlsPort));
        AmtByHand asking(tls("second"), std::nullopt, at("127.0.3.3", tlsPort));
        QVERIFY(secure.isListening() && asking.isListening());
        asking.guid = "0F1E2D3C4B5A69788796A5B4C3D2E1F0";
        asking.consent = true;
        Program program;
        QVERIFY(!program
                     .put(u"Desk 7"_s, u"https://127.0.3.1:16993"_s, "first",
                          core::amt::ownNumber(QString::fromLatin1(secure.guid)))
                     .isEmpty());
        QVERIFY(!program
                     .put(u"Desk 8"_s, u"https://127.0.3.3:16993"_s, "second",
                          core::amt::ownNumber(QString::fromLatin1(asking.guid)))
                     .isEmpty());
        QVERIFY(program.open() != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 7"_s), u"online"_s, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 8"_s), u"online"_s, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(program.panelOf(u"Desk 8"_s).value(u"why"_s).toString().contains(u"consent"_s), 30000);
        const QString desk7 = program.keyOf(u"Desk 7"_s);
        const QString desk8 = program.keyOf(u"Desk 8"_s);

        program.wall().enlarge(desk7);
        QTRY_COMPARE(program.wall().enlarged(), desk7);
        expectSaid(program.said(u"Desk 7"_s, ui::WallModel::LargeMetaRole), u"Stills on the wall, live here"_s,
                   u"the large view's line"_s);
        QTest::qWait(1500);
        keepInBothLooks(program, u"viewer-stills"_s);

        program.actions().open(desk7);
        QTRY_VERIFY(program.isOpen(u"machineMenu"_s));
        program.actions().choose(u"view:live"_s);
        QTRY_COMPARE_WITH_TIMEOUT(program.said(u"Desk 7"_s, ui::WallModel::AmtViewRole), u"live"_s, 20000);
        program.actions().close();
        QTRY_VERIFY(!program.isOpen(u"machineMenu"_s));
        expectSaid(program.said(u"Desk 7"_s, ui::WallModel::LargeMetaRole), u"Live KVM"_s, u"the large view's line"_s);
        QTest::qWait(1500);
        // Its foot names its pictures as they come, RFB's raw screens, not JPEG (C6).
        const auto footOf = [&program] {
            const QQuickItem* foot = seen(program.window(), u"enlargedLive"_s);
            return foot != nullptr ? foot->property("text").toString() : QString();
        };
        const bool named = QTest::qWaitFor(
            [&] {
                const QString foot = footOf();
                return foot.startsWith(u"Live"_s) && !foot.contains(u"connecting"_s) && !foot.contains(u"waiting"_s);
            },
            20000);
        expect(named, u"the large view's foot named no picture: \"%1\""_s.arg(footOf()));
        expectSaid(footOf(), u" RFB "_s, u"the large view's foot"_s);
        expect(!footOf().contains(u"JPEG"_s), u"the large view's foot says \"%1\""_s.arg(footOf()));
        keepInBothLooks(program, u"viewer-live"_s);

        program.wall().closeEnlarged();
        program.wall().enlarge(desk8);
        QTRY_COMPARE(program.wall().enlarged(), desk8);
        QTest::qWait(1500);
        expectShown(program, u"User consent is on"_s, u"the large view"_s);
        // Its foot says why it has no live picture, in its card's words (Y2), and not "stills".
        const QQuickItem* foot = seen(program.window(), u"enlargedLive"_s);
        const QString footSays = foot != nullptr ? foot->property("text").toString() : QString();
        expectSaid(footSays, u"User consent is on"_s, u"the large view's foot"_s);
        keepInBothLooks(program, u"viewer-consent-refused"_s);
        program.wall().closeEnlarged();
        sayWhatWasWrong(program);
    }

    // Its menu (its views, its KVM, its power), its KVM to be switched off asked about, a start into BIOS setup
    // asked about, and that start's answer lost: it may have been done, and its card says its setup boot may be
    // set.
    void theMenu()
    {
        AmtByHand secure(tls("first"), std::nullopt, at("127.0.4.1", tlsPort));
        AmtByHand setUp(tls("second"), std::nullopt, at("127.0.4.2", tlsPort));
        QVERIFY(secure.isListening() && setUp.isListening());
        setUp.guid = "0F1E2D3C4B5A69788796A5B4C3D2E1F0";
        Program program;
        QVERIFY(!program
                     .put(u"Desk 7"_s, u"https://127.0.4.1:16993"_s, "first",
                          core::amt::ownNumber(QString::fromLatin1(secure.guid)))
                     .isEmpty());
        // (One in health only for the start into BIOS setup: its card shows its panel, where what may be left is said,
        // and no picture in its stead.)
        QVERIFY(!program
                     .put(u"Desk 5"_s, u"https://127.0.4.2:16993"_s, "second",
                          core::amt::ownNumber(QString::fromLatin1(setUp.guid)), u"health"_s)
                     .isEmpty());
        QVERIFY(program.open() != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 7"_s), u"online"_s, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 5"_s), u"online"_s, 30000);
        const QString desk7 = program.keyOf(u"Desk 7"_s);
        const QString desk5 = program.keyOf(u"Desk 5"_s);

        program.actions().open(desk7);
        QTRY_VERIFY(program.isOpen(u"machineMenu"_s));
        // (Until it has said what it can: its KVM switch comes with that.)
        const auto rowIds = [&program] {
            QStringList ids;
            for (const QVariant& section : program.actions().menu().value(u"sections"_s).toList()) {
                for (const QVariant& row : section.toMap().value(u"rows"_s).toList()) {
                    ids.append(row.toMap().value(u"id"_s).toString());
                }
            }
            return ids;
        };
        QTRY_VERIFY_WITH_TIMEOUT(rowIds().contains(u"kvm:off"_s), 20000);
        for (const QString& row : {u"view:health"_s, u"view:stills"_s, u"view:live"_s, u"power:bios_setup"_s}) {
            expect(rowIds().contains(row), u"the menu has no row "_s + row);
        }
        // Which view it is in, as its menu says it ("now") and its card's line does: the same.
        const auto hintOf = [&program](const QString& id) {
            for (const QVariant& section : program.actions().menu().value(u"sections"_s).toList()) {
                for (const QVariant& row : section.toMap().value(u"rows"_s).toList()) {
                    if (row.toMap().value(u"id"_s).toString() == id) {
                        return row.toMap().value(u"hint"_s).toString();
                    }
                }
            }
            return QString();
        };
        expectSaid(hintOf(u"view:stills"_s), u"now"_s, u"Desk 7's menu, of Stills"_s);
        expect(program.metaOf(u"Desk 7"_s).contains(u"Stills"_s),
               u"Desk 7's card says \"%1\", in Stills"_s.arg(program.metaOf(u"Desk 7"_s)));
        // (Stills shows its screen: its keys and text are offered, as on the page.)
        expect(rowIds().contains(u"sendKeys"_s), u"Desk 7, in Stills, offers no keys"_s);
        // (All of it in sight, its power at its foot: it does not scroll in a window of this size.)
        keepInBothLooks(program, u"menu"_s);

        program.actions().choose(u"kvm:off"_s);
        QTRY_VERIFY(program.isOpen(u"question"_s));
        expectSaid(program.actions().question().value(u"title"_s).toString(), u"Switch off its KVM"_s,
                   u"the KVM switch's question"_s);
        keepInBothLooks(program, u"kvm-off-confirm"_s);
        program.actions().answer(false);
        QTRY_VERIFY(!program.isOpen(u"question"_s));

        program.actions().open(desk5);
        QTRY_VERIFY(program.isOpen(u"machineMenu"_s));
        QTRY_VERIFY_WITH_TIMEOUT(rowIds().contains(u"power:bios_setup"_s), 20000);
        // Health only, as its card's line says it; and so no keys nor text, as its menu's note says (no KVM session is
        // opened for it, and its engine is not asked for one: the page's Actions box has no Keyboard there either).
        expectSaid(hintOf(u"view:health"_s), u"now"_s, u"Desk 5's menu, of Health only"_s);
        expect(program.metaOf(u"Desk 5"_s).contains(u"Health only"_s),
               u"Desk 5's card says \"%1\", in Health only"_s.arg(program.metaOf(u"Desk 5"_s)));
        for (const QString& id : rowIds()) {
            expect(!id.startsWith(u"keys:"_s) && id != u"sendKeys"_s && id != u"typeText"_s,
                   u"Desk 5, in Health only, offers "_s + id);
        }
        keepInBothLooks(program, u"menu-health-only"_s);
        program.actions().choose(u"power:bios_setup"_s);
        QTRY_VERIFY(program.isOpen(u"question"_s));
        expectSaid(program.actions().question().value(u"title"_s).toString(), u"BIOS"_s, u"the question's title"_s);
        // In Health only its screen is not to be had: the question promises no setup to watch (Y1).
        const QString question = program.actions().question().value(u"text"_s).toString();
        expectSaid(question, u"Its screen cannot be shown here"_s, u"the question of a PC in Health only"_s);
        expect(!question.contains(u"watch the setup"_s),
               u"the question of a PC in Health only says \"%1\""_s.arg(question));
        keepInBothLooks(program, u"bios-setup-confirm"_s);
        // The command that restarts it goes, and its answer is lost; and it did not restart, so its setup boot
        // stays armed, and a look reads it so (its card's word stands until a look reads it off).
        setUp.troubles.insert("RequestPowerStateChange", AmtByHand::Trouble{std::nullopt, false, true, 0});
        setUp.drops = {2, 5, 10};
        program.actions().answer(true);
        QTRY_VERIFY(!program.isOpen(u"question"_s));
        QTRY_VERIFY_WITH_TIMEOUT(program.notices().join(u'\n').contains(u"may or may not have gone through"_s), 60000);
        keepInBothLooks(program, u"bios-setup-may-have-been-done"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!program.panelOf(u"Desk 5"_s).value(u"setupLeft"_s).toString().isEmpty(), 30000);
        keepInBothLooks(program, u"large-setup-left"_s);
        // (Its large view opened for the setup: the card is under it until it is closed.)
        if (QQuickItem* close = seen(program.window(), u"enlargedClose"_s)) {
            clickOn(program.window(), close);
        }
        QTRY_VERIFY(seen(program.window(), u"enlargedClose"_s) == nullptr);
        keepInBothLooks(program, u"card-setup-left"_s,
                        [&program, desk5] { return cardOf(program.window()->contentItem(), desk5); });
        // Its card says it all within its panel, what may be left of the start whole; and its line says it too, as it
        // does whatever its screen shows (a picture says nothing of it).
        const QQuickItem* card = cardOf(program.window()->contentItem(), desk5);
        expectWithinThePanel(card, u"Desk 5's card"_s);
        const QQuickItem* note = inCard(card, u"serverPanelSetupLeft"_s);
        expect(note != nullptr && note->isVisible() && !note->property("truncated").toBool(),
               u"Desk 5's card does not say whole what may be left of its start into BIOS setup"_s);
        // (What to look at, in plain words: no "look" of the program's, and no start into BIOS setup offered as the way
        // to end it, C7.)
        const QString noteSays = note != nullptr ? note->property("text").toString() : QString();
        expectSaid(noteSays, u"Look at the PC when it next starts"_s, u"Desk 5's card"_s);
        expect(!noteSays.contains(u"a look"_s) && !noteSays.contains(u"start into BIOS setup again"_s),
               u"Desk 5's card says \"%1\""_s.arg(noteSays));
        expect(shows(card, u"Next boot may land in the BIOS setup"_s),
               u"Desk 5's card line does not say its next boot may land in the BIOS setup"_s);
        sayWhatWasWrong(program);
    }

    // The box that changes one: over plain HTTP (its warning), and over TLS (the certificate it is known by).
    void theBoxThatChangesOne()
    {
        AmtByHand secure(tls("first"), std::nullopt, at("127.0.5.1", tlsPort));
        AmtByHand plain({}, std::nullopt, at("127.0.5.2", plainPort));
        QVERIFY(secure.isListening() && plain.isListening());
        plain.guid = "99887766554433221100FFEEDDCCBBAA";
        Program program;
        const QString desk7 = program.put(u"Desk 7"_s, u"https://127.0.5.1:16993"_s, "first",
                                          core::amt::ownNumber(QString::fromLatin1(secure.guid)));
        const QString desk9 = program.put(u"Desk 9"_s, u"http://127.0.5.2:16992"_s, nullptr,
                                          core::amt::ownNumber(QString::fromLatin1(plain.guid)));
        QVERIFY(!desk7.isEmpty() && !desk9.isEmpty());
        QVERIFY(program.open() != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(program.stateOf(u"Desk 9"_s), u"online"_s, 30000);
        ui::EditKvmView& editing = *program.windows.editing(0);

        for (const auto& [id, picture] :
             {std::pair<QString, QString>{desk9, u"edit-plain"_s}, std::pair<QString, QString>{desk7, u"edit-tls"_s}}) {
            editing.openFor(id, false);
            QTRY_VERIFY(program.isOpen(u"editKvm"_s));
            QTest::qWait(500);
            keepInBothLooks(program, picture);
            if (id == desk9) {
                // What the plain way gives away, whole (the second security review of 0.3.0, 3-C1), a weak password
                // worked out from what is seen on the way with it; and not that its password travels (its engine signs
                // in by Digest), nor in a KVM's or a VNC server's words.
                expectShown(
                    program,
                    u"This PC's Intel AMT engine is spoken to over plain HTTP, unencrypted: anything on the way "
                    "can make it do whatever this card's account may (switch the PC on or off, change how it "
                    "starts, change the engine's own accounts), type into its screen while that is open, and "
                    "work out a weak password from what it sees. Use its TLS port where the PC has one."_s,
                    u"the box"_s);
                for (const QString& aPasswords : {u"its password worked out"_s, u"its password travels"_s,
                                                  u"its password, and what is seen and typed"_s}) {
                    expect(!shows(program.window()->contentItem(), aPasswords),
                           u"the box of a PC over plain HTTP says \"%1\""_s.arg(aPasswords));
                }
            }
            // What it is, under its address, as the page's box says it.
            expectShown(program, u"Type: PC with Intel AMT"_s, u"the box"_s);
            expect(!shows(program.window()->contentItem(), u"Type: GL.iNet Comet / PiKVM"_s),
                   u"the box calls a PC with Intel AMT a GL.iNet Comet / PiKVM"_s);
            QVERIFY(QMetaObject::invokeMethod(program.box(u"editKvm"_s), "close"));
            QTRY_VERIFY(!program.isOpen(u"editKvm"_s));
        }

        // The one over TLS moved to plain HTTP at another address: what would be given up there is put before
        // somebody first, in its family's words (3-C1), and not as a KVM's password that would travel.
        editing.openFor(desk7, false);
        QTRY_VERIFY(program.isOpen(u"editKvm"_s));
        QVERIFY(typeInto(program, u"editAddress"_s, u"http://127.0.5.3:16992"_s));
        QVERIFY(typeInto(program, u"editPassword"_s, u"secret"_s));
        clickOn(program.window(), seen(program.window(), u"editSave"_s));
        QTRY_VERIFY_WITH_TIMEOUT(editing.differs() && editing.isPlainHttpThere(), 20000);
        QTest::qWait(300);
        keepInBothLooks(program, u"edit-plain-there"_s);
        expectShown(program,
                    u"Plain HTTP at 127.0.5.3:16992: nothing shows who answers there, and anything on the way could "
                    "make this PC's engine do whatever its account may, type into its screen, and work out a weak "
                    "password from what it sees"_s,
                    u"the box"_s);
        expect(!shows(program.window()->contentItem(), u"its password, and what is seen and typed"_s),
               u"the box says a PC's password would travel over plain HTTP"_s);
        QVERIFY(QMetaObject::invokeMethod(program.box(u"editKvm"_s), "close"));
        QTRY_VERIFY(!program.isOpen(u"editKvm"_s));
        sayWhatWasWrong(program);
    }

    // This PC's wall as a file: written with PCs on it (what is not in the file said), and a file of PCs read (what
    // each row says of how it is spoken to, and which PC it is held to).
    void theWallAsAFile()
    {
        Program program;
        QVERIFY(
            !program.put(u"Desk 7"_s, u"https://127.0.6.1:16993"_s, "first", u"amt:0123456789abcdef0123456789abcdef"_s)
                 .isEmpty());
        QVERIFY(!program
                     .put(u"Desk 9"_s, u"http://127.0.6.2:16992"_s, nullptr, u"amt:fedcba9876543210fedcba9876543210"_s,
                          u"health"_s)
                     .isEmpty());
        QVERIFY(program.open() != nullptr);

        // Written.
        program.savesTo = program.folder.filePath(u"wall.json"_s);
        program.ownSettings.show(u"files"_s);
        QVERIFY(openBox(program, u"settingsBox"_s));
        QTRY_VERIFY_WITH_TIMEOUT(seen(program.window(), u"settingsExport"_s) != nullptr, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!program.windows.ownFiles(0)->isHeldAfterTaking(), 20000);
        clickOn(program.window(), seen(program.window(), u"settingsExport"_s));
        QTRY_VERIFY(program.isOpen(u"ownExportBox"_s));
        keepInBothLooks(program, u"export-asked"_s);
        clickOn(program.window(), seen(program.window(), u"ownExportMake"_s));
        QTRY_VERIFY_WITH_TIMEOUT(seen(program.window(), u"ownExportSave"_s) != nullptr, 20000);
        keepInBothLooks(program, u"export-made"_s);
        clickOn(program.window(), seen(program.window(), u"ownExportCancel"_s));
        QTRY_VERIFY(!program.isOpen(u"ownExportBox"_s));

        // Read: a PC over TLS held to its certificate and its PC, one over plain HTTP held to its PC, and one over
        // plain HTTP held to none.
        const QByteArray file = ui::testing::fileOf(
            {ui::testing::knownBy(
                 pcIn(u"https://127.0.6.11:16993"_s, u"Desk 17"_s, u"amt:00112233445566778899aabbccddeeff"_s),
                 "second"),
             pcIn(u"http://127.0.6.12:16992"_s, u"Desk 19"_s, u"amt:ffeeddccbbaa99887766554433221100"_s),
             pcIn(u"http://127.0.6.13:16992"_s, u"Desk 20"_s, QString())},
            false);
        QVERIFY(!file.isEmpty());
        program.opens = program.folder.filePath(u"pcs.json"_s);
        {
            QFile written(program.opens);
            QVERIFY(written.open(QIODevice::WriteOnly) && written.write(file) == file.size());
        }
        QTRY_VERIFY_WITH_TIMEOUT(seen(program.window(), u"settingsImport"_s) != nullptr, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!program.windows.ownFiles(0)->isHeldAfterTaking(), 20000);
        clickOn(program.window(), seen(program.window(), u"settingsImport"_s));
        QTRY_VERIFY(program.isOpen(u"ownImportBox"_s));
        clickOn(program.window(), seen(program.window(), u"ownImportChoose"_s));
        QTRY_VERIFY(!program.windows.ownFiles(0)->fileName().isEmpty());
        clickOn(program.window(), seen(program.window(), u"ownImportRead"_s));
        QTRY_VERIFY_WITH_TIMEOUT(program.windows.ownFiles(0)->isLaidOut(), 60000);
        QTRY_VERIFY_WITH_TIMEOUT(program.windows.ownFiles(0)->isSettled(), 20000);
        expectShown(program, u"Unencrypted (http)"_s, u"the import's rows"_s);
        keepInBothLooks(program, u"import-read"_s);
        // Each row opened to its words, one at a time and closed again (the box holds still: what opens below the
        // list's end is out of sight), its rows found anew each time (a row opened may make the list anew).
        const auto detailsOf = [&program](qsizetype which) -> QQuickItem* {
            QList<QQuickItem*> rows;
            everyUnder(program.window()->contentItem(), u"ownImportRow"_s, rows);
            rows.removeIf([](const QQuickItem* row) { return row->property("kind").toString() != u"device"_s; });
            // (In the list's order: its rows are made anew as one opens, and stand among their parent's children in
            // no order of their own.)
            std::ranges::sort(rows, {}, [](const QQuickItem* row) { return row->property("place").toInt(); });
            return which < rows.size() ? seenUnder(rows.at(which), u"ownImportDetails"_s) : nullptr;
        };
        const QStringList rowPictures{u"import-details-tls"_s, u"import-details-plain"_s, u"import-details-unbound"_s};
        for (qsizetype which = 0; which < rowPictures.size(); ++which) {
            // (Pressed by its own signal, as a click gives it: where a row stands moves while the list is laid out
            // anew. Once the list has stood for its moment: until then it takes no press.)
            QTRY_VERIFY(program.windows.ownFiles(0)->isSettled());
            QQuickItem* details = detailsOf(which);
            expect(details != nullptr, u"the import's row %1 has no Details"_s.arg(which + 1));
            if (details == nullptr) {
                continue;
            }
            QVERIFY(QMetaObject::invokeMethod(details, "clicked"));
            QTRY_VERIFY(detailsOf(which) != nullptr && detailsOf(which)->property("checked").toBool());
            QTest::qWait(300);
            keepInBothLooks(program, rowPictures.at(which));
            QTRY_VERIFY(program.windows.ownFiles(0)->isSettled() && detailsOf(which) != nullptr);
            QVERIFY(QMetaObject::invokeMethod(detailsOf(which), "clicked"));
            QTRY_VERIFY(detailsOf(which) != nullptr && !detailsOf(which)->property("checked").toBool());
        }
        clickOn(program.window(), seen(program.window(), u"ownImportCancel"_s));
        QTRY_VERIFY(!program.isOpen(u"ownImportBox"_s));
        sayWhatWasWrong(program);
    }
};

int main(int argc, char* argv[])
{
    // (Nothing of a test is written where the program keeps its own.)
    QStandardPaths::setTestModeEnabled(true);
    return runScreensTests<TestAmtScreens>(argc, argv);
}

#include "test_amt_screens.moc"
