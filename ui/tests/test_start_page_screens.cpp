#include <QCryptographicHash>
#include <QScreen>

#include <qkvm/core/local_wall.h>

#include "app_lock.h"
#include "memory_secrets.h"
#include "own_actions_view.h"
#include "screens_test.h"

// The page before there is a wall: where its card and the buttons at the foot of the window stand, at Windows' scales.
// (A program of its own: a window is laid out and drawn anew for each of its sizes, pages and states.)
class TestStartPageScreens : public ScreensTest {
    Q_OBJECT

    static QRectF placeOf(const QQuickItem* item)
    {
        return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
    }

    // One frame drawn.
    static void aFrame(QQuickWindow* window)
    {
        QSignalSpy drawn(window, &QQuickWindow::frameSwapped);
        window->update();
        static_cast<void>(drawn.wait(QTest::defaultTryTimeout.load()));
    }

private slots:
    // After each test, when its windows are gone: what they were handed goes too.
    void cleanup() { forgetWhatTheWindowsWereHanded(); }

    void theStartPagesCardIsClearOfTheButtonsUnderIt_data()
    {
        QTest::addColumn<int>("percent");
        QTest::newRow("100 %") << 100;
        QTest::newRow("125 %") << 125;
        QTest::newRow("150 %") << 150;
        QTest::newRow("200 %") << 200;
    }

    // The page before there is a wall: its card is never over a button at its foot, whatever it asks for, whatever the
    // app lock is at and however small the window is, at Windows' scales and in both looks. The buttons keep their size
    // and their place at the window's edges for it, the card is whole in the window, and it stands in the middle where
    // there is the room. (Until 0.6.0 it was over "Saved workspaces" by 19 px in a window as narrow as one can be, up
    // to 600 px high, and under "Sign out wall screen" by 22.)
    void theStartPagesCardIsClearOfTheButtonsUnderIt()
    {
        QFETCH(int, percent);
        QScreen* screen = screenAt(percent);
        QVERIFY2(screen != nullptr, "no screen at that scale");
        QList<qkvm::ui::SessionView::Shown> pages(3);
        // A short one; one with all there is, longer than a low window; and the browser's code.
        pages[1].stage = u"signIn"_s;
        pages[1].address = u"192.168.1.10:8787"_s;
        pages[1].locked = true;
        pages[1].asksName = true;
        pages[1].asksCode = true;
        pages[1].browserOffered = true;
        pages[1].problem = u"That is not the password."_s;
        pages[2].stage = u"browser"_s;
        pages[2].address = u"192.168.1.10:8787"_s;
        pages[2].encrypted = true;
        pages[2].browserPlace = u"https://192.168.1.10:8787"_s;
        pages[2].browserConnectedTo = u"https://192.168.1.10:8787"_s;
        pages[2].browserCode = u"WDJB-MJHT"_s;
        pages[2].browserUntil = u"14:35"_s;
        pages[2].browserOpened = true;
        const auto fast = [](QByteArrayView text, QByteArrayView salt,
                             const std::stop_token&) -> qkvm::base::Result<QByteArray> {
            QCryptographicHash hash(QCryptographicHash::Sha256);
            hash.addData(salt);
            hash.addData(text);
            return hash.result();
        };
        const bool pictured = qEnvironmentVariableIsSet("QKVM_SCREENSHOTS");
        QStringList wrong;
        for (const QString& state : {u"none"_s, u"unlocked"_s, u"locked"_s, u"screen"_s}) {
            const QTemporaryDir folder;
            qkvm::core::Settings settings(folder.filePath(u"settings.json"_s));
            qkvm::core::testing::MemorySecrets secrets;
            qkvm::core::LocalWall own(settings, secrets);
            qkvm::ui::AppLock lock(secrets, fast, [] { return 1000; });
            lock.submit({}, u"example-password"_s, u"example-password"_s);
            QTRY_VERIFY(!lock.restricted());
            if (state == u"locked"_s) {
                lock.lock();
                lock.cancel();
            } else if (state == u"screen"_s) {
                lock.becameWallScreen();
            }
            QCOMPARE(lock.restricted(), state == u"locked"_s || state == u"screen"_s);
            qkvm::ui::OwnActionsView savedActions(own.actions(), lock);
            qkvm::ui::WorkspacesView workspaces(settings);
            workspaces.useAppLock(lock);
            qkvm::ui::AboutModel about;
            qkvm::ui::WallView wall;
            qkvm::ui::SessionView session;
            session.show(pages.constFirst());
            QQmlApplicationEngine engine;
            QQuickWindow* window = load(engine, about, session, wall);
            QVERIFY(window != nullptr);
            if (state != u"none"_s) {
                m_ownSettings.back()->useSecurity(lock, savedActions);
            }
            QVERIFY(window->setProperty("workspaces", QVariant::fromValue(&workspaces)));
            session.showSources({}, u"connect"_s, !lock.restricted());
            window->setScreen(screen);
            window->setPosition(screen->geometry().topLeft() + QPoint(40, 40));
            window->resize(640, 400);
            QVERIFY(bringUp(window));
            QTRY_COMPARE(window->devicePixelRatio(), percent / 100.0);
            auto* colours = engine.singletonInstance<QObject*>("Qkvm", "Theme");
            QVERIFY(colours != nullptr);
            const auto lookIs = [&](bool dark) {
                m_looks.back()->choose(dark ? u"dark"_s : u"light"_s);
                static_cast<void>(colours->setProperty(
                    "scheme", static_cast<int>(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light)));
                return QTest::qWaitFor([&] { return colours->property("dark").toBool() == dark; });
            };

            const QQuickItem* card = theOne(window, u"startCard"_s);
            const QQuickItem* saved = theOne(window, u"startWorkspaces"_s);
            const QQuickItem* sources = theOne(window, u"startSources"_s);
            const QQuickItem* locking = theOne(window, u"appLockButton"_s);
            QVERIFY(card != nullptr && saved != nullptr && sources != nullptr && locking != nullptr);
            QCOMPARE(isSeen(saved), !lock.restricted());
            QCOMPARE(isSeen(sources), !lock.restricted());
            QCOMPARE(isSeen(locking), state != u"none"_s);
            const QSizeF sizes[] = {saved->size(), sources->size(), locking->size()};
            const auto look = [&](const QSize& size, qsizetype page) {
                session.show(pages.at(page));
                window->resize(size);
                if (!QTest::qWaitFor([&] { return window->size() == size; })) {
                    wrong.append(u"the window is not %1x%2"_s.arg(size.width()).arg(size.height()));
                    return;
                }
                aFrame(window);
                if (pictured) {
                    aFrame(window); // (what the card brings into sight has come: where it stands is settled before)
                }
                const QString at =
                    u"%1x%2, %3, page %4: "_s.arg(size.width()).arg(size.height()).arg(state).arg(page + 1);
                const QRectF stands = placeOf(card);
                for (const QQuickItem* button : {saved, sources, locking}) {
                    const QRectF there = placeOf(button);
                    const QRectF both = there.intersected(stands);
                    if (isSeen(button) && !both.isEmpty()) {
                        wrong.append(at + u"the card is over \"%1\" by %2x%3"_s.arg(button->property("text").toString())
                                              .arg(both.width())
                                              .arg(both.height()));
                    }
                }
                if (stands.top() < 15 || stands.left() < 16 || stands.right() > size.width() - 16) {
                    wrong.append(at + u"the card begins at %1, %2"_s.arg(stands.left()).arg(stands.top()));
                }
                // (The room under it: the buttons' height, 16 px under them and 8 over them.)
                const qreal under = 16 + saved->height() + 8;
                if (stands.height() + 2 * under <= size.height() &&
                    qAbs(stands.center().y() - size.height() / 2.0) > 1) {
                    wrong.append(at + u"the card is not in the middle"_s);
                }
                // The buttons, as large as they were and at their edges.
                if (saved->size() != sizes[0] || sources->size() != sizes[1] || locking->size() != sizes[2]) {
                    wrong.append(at + u"a button has another size"_s);
                }
                const QPointF corner(size.width(), size.height());
                const bool narrow = size.width() < 760;
                // (On the line of the lock's button, where that is there.)
                const qreal foot = state == u"none"_s ? 16 : 12;
                if (placeOf(saved).bottomLeft() != QPointF(narrow ? 8 : 16, corner.y() - foot)) {
                    wrong.append(at + u"\"Saved workspaces\" stands elsewhere"_s);
                }
                QPointF wanted = corner - QPointF(16, 16);
                if (state != u"none"_s) {
                    if (placeOf(locking).bottomRight() != corner - QPointF(12, 12)) {
                        wrong.append(at + u"the lock's button stands elsewhere"_s);
                    }
                    wanted = narrow ? corner - QPointF(12, 12 + locking->height() + 8)
                                    : corner - QPointF(12 + locking->width() + 8, 12);
                }
                if (isSeen(sources) && placeOf(sources).bottomRight() != wanted) {
                    wrong.append(at + u"\"Sources\" stands elsewhere"_s);
                }
            };
            for (const bool dark : {false, true}) {
                QVERIFY(lookIs(dark));
                if (pictured) {
                    QTest::qWait(400); // (what changes its colour with the look has done so: Theme.fast)
                }
                for (qsizetype page = 0; page < pages.size(); ++page) {
                    look(QSize(640, 400), page);
                    keepPictureOf(window, u"start-clear-%1-%2-page-%3-%4"_s.arg(percent).arg(state).arg(page + 1).arg(
                                              dark ? u"dark"_s : u"light"_s));
                }
            }
            for (const QSize& size : {QSize(640, 480), QSize(640, 600), QSize(759, 400), QSize(760, 400),
                                      QSize(820, 560), QSize(1280, 400), QSize(1280, 800)}) {
                for (qsizetype page = 0; page < pages.size(); ++page) {
                    look(size, page);
                    if (page == 1) {
                        keepPictureOf(
                            window,
                            u"start-clear-%1-%2-%3x%4"_s.arg(percent).arg(state).arg(size.width()).arg(size.height()));
                    }
                }
            }
            QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(u"%1:\n"_s.arg(wrong.size()) + wrong.mid(0, 24).join(u'\n')));
    }
};

int main(int argc, char* argv[])
{
    // (Beside the one the windows open on, at 100 %: screens at 125, 150 and 200 %.)
    return runScreensTests<TestStartPageScreens>(argc, argv, {125, 150, 200});
}

#include "test_start_page_screens.moc"
