#include "screens_test.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>

#include <utility>

// The boxes: a machine's menu and its questions, keys and text, the wall as a file, signing in and the account, and the
// settings. (Those that add and change a KVM of this PC's own wall: test_kvm_box_screens.cpp.)
class TestBoxScreens : public ScreensTest {
    Q_OBJECT

private slots:
    // After each test, when its windows are gone: what they were handed goes too.
    void cleanup() { forgetWhatTheWindowsWereHanded(); }

    void aMachinesMenuShowsWhatItIsGivenAndSaysWhatWasChosen()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(1280, 1000);
        QVERIFY(bringUp(window));
        QObject* menu = window->findChild<QObject*>(u"machineMenu"_s);
        QVERIFY(menu != nullptr);
        QVERIFY(!menu->property("opened").toBool());
        const QSignalSpy chosen(&actions, &qkvm::ui::ActionsView::chosen);
        const QSignalSpy closeAsked(&actions, &qkvm::ui::ActionsView::closeAsked);

        // The program opens it, and it shows what it was given: the machine, how it is, and under
        // each heading the things to do.
        actions.showMenu(menuOfAKvm());
        QTRY_VERIFY(menu->property("opened").toBool());
        for (const QString& text : {u"NAS"_s,
                                    u"192.168.1.22 · KVM-A · 4.82"_s,
                                    u"The computer is off, asleep or not plugged into the KVM."_s,
                                    u"Enlarge"_s,
                                    u"Computer on screen"_s,
                                    u"Build box"_s,
                                    u"port 2"_s,
                                    u"on screen"_s,
                                    u"Keyboard"_s,
                                    u"Wake screen"_s,
                                    u"Shift"_s,
                                    u"Ctrl+Alt+Del"_s,
                                    u"Close window"_s,
                                    u"Alt+F4"_s,
                                    u"Your actions"_s,
                                    u"Lock it"_s,
                                    u"Win+L"_s,
                                    u"Power"_s,
                                    u"Keep awake"_s,
                                    u"Press power button"_s,
                                    u"Hold power button"_s,
                                    u"Press reset button"_s,
                                    u"This KVM"_s,
                                    u"Reboot KVM"_s}) {
            QVERIFY2(saying(window->contentItem(), text) != nullptr, qPrintable(text));
        }
        // All of it inside the window.
        const QQuickItem* last = theOne(window, u"row:reboot"_s);
        QVERIFY(last != nullptr);
        QVERIFY(last->mapToScene(QPointF(0, last->height())).y() < window->height());
        keepPictureOf(window, u"machine-menu"_s);

        // A row is chosen: the program is told which.
        const QQuickItem* hold = theOne(window, u"row:power:atx_power_long"_s);
        QVERIFY(hold != nullptr);
        clickOn(window, hold);
        QTRY_COMPARE(chosen.count(), 1);
        QCOMPARE(chosen[0][0].toString(), u"power:atx_power_long"_s);
        // The computer that is on the screen already cannot be chosen.
        const QQuickItem* onScreen = theOne(window, u"row:port:0"_s);
        QVERIFY(onScreen != nullptr);
        QVERIFY(!onScreen->isEnabled());
        clickOn(window, onScreen);
        // While something it sent is being answered, the menu holds still.
        actions.setBusy(true);
        clickOn(window, hold);
        QTest::qWait(150);
        QCOMPARE(chosen.count(), 1);
        actions.setBusy(false);
        // With the keyboard: Return on a row chooses it.
        QVERIFY(tabTo(window->contentItem(), u"row:keys:Enter"_s));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(chosen.count(), 2);
        QCOMPARE(chosen[1][0].toString(), u"keys:Enter"_s);

        // The menu follows the machine: a row that is no longer offered is gone.
        QVariantMap other = menuOfAKvm();
        other[u"sections"_s] = other.value(u"sections"_s).toList().mid(0, 1);
        actions.showMenu(other);
        QTRY_VERIFY(theOne(window, u"row:reboot"_s) == nullptr);
        QVERIFY(theOne(window, u"row:enlarge"_s) != nullptr);
        QVERIFY(menu->property("opened").toBool());
        // The battery of its Fingerbot, where that is low, is warned of at the top; and nothing is there without.
        const QQuickItem* battery = theOne(window, u"menuBattery"_s);
        QVERIFY(battery != nullptr);
        QVERIFY(!battery->isVisible());
        other[u"battery"_s] = u"The battery of its Fingerbot is low (9 %). A press may fail: charge it."_s;
        actions.showMenu(other);
        QTRY_VERIFY(saying(window->contentItem(),
                           u"The battery of its Fingerbot is low (9 %). A press may fail: charge it."_s) != nullptr);
        QVERIFY(battery->isVisible());

        // Closed by hand, the program is told; and it is the program that closes it.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(closeAsked.count(), 1);
        actions.showMenu({});
        QTRY_VERIFY(!menu->property("opened").toBool());
        actions.showMenu(menuOfAKvm());
        QTRY_VERIFY(menu->property("opened").toBool());
        actions.showMenu({});
        QTRY_VERIFY(!menu->property("opened").toBool());
        QCOMPARE(closeAsked.count(), 1);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // The menu of a machine of a qKVM server that does not say it is 0.4.0 or later (the outside security review of
    // 0.3.0, 8-F2): at its top it says why nothing that would act on the machine is offered, and what to do about it;
    // what is left of it is drawn as in any menu, and its way out keeps its size and its place in the box.
    void aMenuOfAMachineOnlyLookedAtSaysWhyAndHoldsStill()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(1280, 1000);
        QVERIFY(bringUp(window));
        QObject* menu = window->findChild<QObject*>(u"machineMenu"_s);
        QVERIFY(menu != nullptr);
        // Where a part of the box is, from the box's own corner, and how large.
        const auto inTheBox = [&](const QString& name) {
            const QQuickItem* item = theOneSeen(window, name);
            const auto* frame = menu->property("background").value<QQuickItem*>();
            return item == nullptr || frame == nullptr ? QRectF()
                                                       : QRectF(item->mapToItem(frame, QPointF(0, 0)), item->size());
        };
        actions.showMenu(menuOfAKvm());
        QTRY_VERIFY(menu->property("opened").toBool());
        QTRY_VERIFY(theOneSeen(window, u"row:enlarge"_s) != nullptr);
        const QRectF wayOut = inTheBox(u"closeBox"_s);
        const QSizeF enlarging = theOneSeen(window, u"row:enlarge"_s)->size();
        QVERIFY(!wayOut.isEmpty());
        QVERIFY(theOneSeen(window, u"menuKeptToLooking"_s) == nullptr);

        const QString said = QString::fromUtf8(qkvm::core::olderServerSaid);
        actions.showMenu(menuOfAKvm(said));
        QTRY_VERIFY(theOneSeen(window, u"menuKeptToLooking"_s) != nullptr);
        QVERIFY(saying(window->contentItem(), said) != nullptr);
        // Nothing that would act on it.
        for (const QString& gone : {u"row:keys:Enter"_s, u"row:power:atx_power_long"_s, u"row:port:1"_s,
                                    u"row:saved:a1"_s, u"row:reboot"_s}) {
            QVERIFY2(theOneSeen(window, gone) == nullptr, qPrintable(gone));
        }
        // Its large view as in any menu, under the sentence; the way out as it was; all of it inside the window.
        const QQuickItem* enlarge = theOneSeen(window, u"row:enlarge"_s);
        QVERIFY(enlarge != nullptr);
        QCOMPARE(enlarge->size(), enlarging);
        QTRY_COMPARE(inTheBox(u"closeBox"_s), wayOut);
        const QQuickItem* note = theOneSeen(window, u"menuKeptToLooking"_s);
        QTRY_VERIFY(note->mapToScene(QPointF(0, note->height())).y() <= enlarge->mapToScene(QPointF(0, 0)).y());
        QVERIFY(enlarge->mapToScene(QPointF(0, enlarge->height())).y() < window->height());
        keepPictureOf(window, u"machine-menu-looked-at"_s);
        actions.showMenu({});
        QTRY_VERIFY(!menu->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // Publicly known holes of a machine's firmware (0.6.0): a plain note under what the machine is, with no colour of a
    // warning, what is to be done before an update said before it; and what is known in a box of its own, so that
    // nothing in the menu moves for it. A server's words are text, whatever is in them.
    void theHolesOfAFirmwareAreAPlainNoteAndWhatIsKnownABoxOfItsOwn()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        // (High enough for all of the menu: where it scrolls, its rows give way to the mark that says so.)
        window->resize(1280, 1400);
        QVERIFY(bringUp(window));
        QObject* menu = window->findChild<QObject*>(u"machineMenu"_s);
        QObject* box = window->findChild<QObject*>(u"firmwareBox"_s);
        QVERIFY(menu != nullptr);
        QVERIFY(box != nullptr);
        const QSignalSpy asked(&actions, &qkvm::ui::ActionsView::firmwareSourceAsked);
        const QSignalSpy closeAsked(&actions, &qkvm::ui::ActionsView::closeAsked);
        actions.showMenu(menuOfAKvm());
        QTRY_VERIFY(menu->property("opened").toBool());
        QTRY_VERIFY(theOneSeen(window, u"row:enlarge"_s) != nullptr);
        QVERIFY(theOneSeen(window, u"menuFirmware"_s) == nullptr);
        const QSizeF row = theOneSeen(window, u"row:enlarge"_s)->size();

        const QString bold = u"It <b>could</b> be <a href='https://example.com/'>opened</a>."_s;
        const QString before =
            u"If it was ever connected to a cloud, look for signs of misuse <i>before</i> you update."_s;
        const QList<qkvm::core::FirmwareHole> holes{
            {u"one"_s, bold, before, {u"CVE-2026-1"_s, u"GHSA-2"_s}, QUrl(u"https://www.example.com/one"_s)},
            {u"two"_s, u"Its password could be guessed."_s, QString(), {}, QUrl(u"https://example.org/two"_s)},
            {u"three"_s, u"It could be brought down."_s, QString(), {u"CVE-2026-3"_s}, QUrl()},
        };
        actions.showMenu(withHoles(holes));
        QTRY_VERIFY(theOneSeen(window, u"menuFirmware"_s) != nullptr);
        const QQuickItem* note = theOneSeen(window, u"menuFirmware"_s);
        QCOMPARE(note->property("tone").toString(), QString());
        const auto topOf = [&](const QString& text) {
            const QQuickItem* line = saying(note, text);
            return line == nullptr ? -1.0 : line->mapToScene(QPointF(0, 0)).y();
        };
        const auto nameTopOf = [&](const QString& name) {
            const QQuickItem* item = theOneSeen(window, name);
            return item == nullptr ? -1.0 : item->mapToScene(QPointF(0, 0)).y();
        };
        // Under what the machine is and over how it is; and in it, in this order.
        QTRY_VERIFY(nameTopOf(u"menuAbout"_s) < nameTopOf(u"menuFirmware"_s));
        QVERIFY(nameTopOf(u"menuFirmware"_s) < nameTopOf(u"menuWarning"_s));
        const QString update = u"Update it to 1.10.3 or later. Install it on the KVM's <b>own</b> page."_s;
        const QList<qreal> inOrder{topOf(u"This firmware has publicly known holes."_s), topOf(before),
                                   topOf(u"Read more at www.example.com"_s), topOf(update), topOf(u"What is known"_s)};
        QVERIFY(inOrder.first() > 0);
        QVERIFY(std::ranges::adjacent_find(inOrder, std::greater_equal<>()) == inOrder.end());
        // Of a hole that asks for nothing before the update, nothing here: that is behind the button.
        QVERIFY(saying(window->contentItem(), u"Its password could be guessed."_s) == nullptr);
        QCOMPARE(theOneSeen(window, u"row:enlarge"_s)->size(), row);
        QVERIFY(note->mapToScene(QPointF(0, note->height())).y() < window->height());
        keepPictureOf(window, u"machine-menu-firmware"_s);
        clickOn(window, theOneSeen(window, u"firmwareFirst:0"_s));
        QTRY_COMPARE(asked.count(), 1);
        QCOMPARE(asked[0][0].toInt(), 0);

        // What is known: a box over the menu, in which nothing moves for it.
        const auto whereItAllIs = [&] {
            QList<QRectF> all;
            for (const QString& name : {u"menuAbout"_s, u"menuFirmware"_s, u"firmwareKnown"_s, u"row:enlarge"_s,
                                        u"row:power:atx_power_long"_s, u"row:reboot"_s}) {
                const QQuickItem* item = theOne(window, name);
                all.append(item == nullptr ? QRectF() : item->mapRectToScene(QRectF(QPointF(), item->size())));
            }
            return all;
        };
        const QList<QRectF> places = whereItAllIs();
        QVERIFY(std::ranges::none_of(places, [](const QRectF& place) { return place.isEmpty(); }));
        clickOn(window, theOneSeen(window, u"firmwareKnown"_s));
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(menu->property("opened").toBool());
        QCOMPARE(whereItAllIs(), places);
        const auto* list = box->property("contentItem").value<QQuickItem*>();
        for (const QString& text :
             {bold, u"CVE-2026-1, GHSA-2"_s, u"Read more at www.example.com"_s, u"Its password could be guessed."_s,
              u"Read more at example.org"_s, u"It could be brought down."_s, u"CVE-2026-3"_s}) {
            QVERIFY2(saying(list, text) != nullptr, qPrintable(text));
        }
        QVERIFY(saying(window->contentItem(), u"What is known of this firmware"_s) != nullptr);
        // (Of a hole with no way to where it is public there is none to press.)
        QVERIFY(theOneSeen(window, u"firmwareSource:2"_s) == nullptr);
        QCOMPARE(asked.count(), 1);
        keepPictureOf(window, u"firmware-known"_s);
        clickOn(window, theOneSeen(window, u"firmwareSource:1"_s));
        QTRY_COMPARE(asked.count(), 2);
        QCOMPARE(asked[1][0].toInt(), 1);
        QVERIFY(box->property("opened").toBool());
        // The menu told the same again, as each look at the wall has it: the box stays as it is.
        const QRectF wayOut = list->mapRectToScene(QRectF(QPointF(), list->size()));
        QVariantMap other = withHoles(holes);
        other[u"battery"_s] = u"The battery of its Fingerbot is low (9 %). A press may fail: charge it."_s;
        actions.showMenu(other);
        QTRY_VERIFY(theOne(window, u"menuBattery"_s)->isVisible());
        QVERIFY(box->property("opened").toBool());
        QCOMPARE(list->mapRectToScene(QRectF(QPointF(), list->size())), wayOut);
        // Closed by hand, the menu under it stays; and where nothing is told any more, it goes by itself, and so it
        // does with the menu.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY(menu->property("opened").toBool());
        QCOMPARE(closeAsked.count(), 0);
        clickOn(window, theOneSeen(window, u"firmwareKnown"_s));
        QTRY_VERIFY(box->property("opened").toBool());
        actions.showMenu(menuOfAKvm());
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY(menu->property("opened").toBool());
        QTRY_VERIFY(theOneSeen(window, u"menuFirmware"_s) == nullptr);
        actions.showMenu(withHoles(holes));
        QTRY_VERIFY(theOneSeen(window, u"firmwareKnown"_s) != nullptr);
        QVERIFY(!box->property("opened").toBool());
        clickOn(window, theOneSeen(window, u"firmwareKnown"_s));
        QTRY_VERIFY(box->property("opened").toBool());
        actions.showMenu({});
        QTRY_VERIFY(!box->property("opened").toBool());
        QTRY_VERIFY(!menu->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // As many holes as a server may tell of, each as long as it may be, in a window as low and as narrow as one gets:
    // the box stays inside it, scrolls, and the keyboard brings each way out of it into sight.
    void whatIsKnownOfAFirmwareStaysInTheWindowHoweverMuchItIs()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(window->minimumWidth(), 400);
        QVERIFY(bringUp(window));
        QTRY_COMPARE(window->height(), 400);
        QObject* box = window->findChild<QObject*>(u"firmwareBox"_s);
        const QString site = u"https://"_s + QStringList(6, QString(40, u'w')).join(u'.') + u"/"_s;
        const QString name = QString(200, u'N');
        const QString sentence = u"word "_s.repeated(40) + QString(200, u'W');
        const QList<qkvm::core::FirmwareHole> holes(64,
                                                    {u"one"_s, sentence, sentence, QStringList(16, name), QUrl(site)});
        actions.showMenu(withHoles(holes));
        QTRY_VERIFY(theOneSeen(window, u"firmwareKnown"_s) != nullptr);
        QVERIFY(tabTo(window->contentItem(), u"firmwareKnown"_s));
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(box->property("opened").toBool());
        const auto* list = box->property("contentItem").value<QQuickItem*>();
        const auto onTheScreen = [&](const QString& what) {
            const QQuickItem* item = theOne(window, what);
            return item == nullptr ? QRectF() : item->mapRectToScene(QRectF(QPointF(), item->size()));
        };
        const QRectF seen = list->mapRectToScene(QRectF(QPointF(), list->size()));
        QVERIFY(seen.height() > 100);
        QVERIFY(QRectF(QPointF(), QSizeF(window->size())).contains(seen));
        QVERIFY(!seen.contains(onTheScreen(u"firmwareSource:63"_s)));
        // (And no way out of it is wider than what it stands in.)
        QVERIFY(!onTheScreen(u"firmwareSource:0"_s).isEmpty());
        QVERIFY(onTheScreen(u"firmwareSource:0"_s).right() <= seen.right());
        QVERIFY(!onTheScreen(u"firmwareFirst:0"_s).isEmpty());
        QVERIFY(onTheScreen(u"firmwareFirst:0"_s).right() <= onTheScreen(u"menuFirmware"_s).right());
        QVERIFY(tabTo(window->contentItem(), u"firmwareSource:63"_s));
        QTRY_VERIFY(seen.contains(onTheScreen(u"firmwareSource:63"_s)));
        keepPictureOf(window, u"firmware-known-low"_s);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aMenuLongerThanTheWindowScrollsAndFollowsTheKeyboard()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        // As low as a window gets.
        window->resize(1000, 400);
        QVERIFY(bringUp(window));
        QTRY_COMPARE(window->height(), 400);
        QObject* menu = window->findChild<QObject*>(u"machineMenu"_s);
        actions.showMenu(menuOfAKvm());
        QTRY_VERIFY(menu->property("opened").toBool());
        // The box itself is inside the window, and says that there is more of it.
        const QQuickItem* mark = theOne(window, u"menuScrollMark"_s);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY(mark->isVisible());
        const QQuickItem* first = theOne(window, u"row:enlarge"_s);
        const QQuickItem* last = theOne(window, u"row:reboot"_s);
        QVERIFY(first != nullptr);
        QVERIFY(last != nullptr);
        const auto inSight = [&](const QQuickItem* row) {
            const qreal top = row->mapToScene(QPointF(0, 0)).y();
            const qreal ends = mark->parentItem()->mapToScene(QPointF(0, mark->parentItem()->height())).y();
            return top >= mark->parentItem()->mapToScene(QPointF(0, 0)).y() && top + row->height() <= ends;
        };
        QVERIFY(mark->parentItem()->mapToScene(QPointF(0, mark->parentItem()->height())).y() <= window->height());
        QVERIFY(inSight(first));
        QVERIFY(!inSight(last));
        keepPictureOf(window, u"machine-menu-low"_s);

        // The keyboard comes to the last row: it is brought into sight, and the mark has moved.
        const qreal markWas = mark->y();
        QVERIFY(tabTo(window->contentItem(), u"row:reboot"_s));
        QTRY_VERIFY(inSight(last));
        QVERIFY(!inSight(first));
        QVERIFY(mark->y() > markWas);
        keepPictureOf(window, u"machine-menu-low-end"_s);
        // And back to the first.
        QVERIFY(tabTo(window->contentItem(), u"row:enlarge"_s));
        QTRY_VERIFY(inSight(first));

        // Opened anew, it starts at its top.
        QVERIFY(tabTo(window->contentItem(), u"row:reboot"_s));
        QTRY_VERIFY(inSight(last));
        actions.showMenu({});
        QTRY_VERIFY(!menu->property("opened").toBool());
        actions.showMenu(menuOfAKvm());
        QTRY_VERIFY(menu->property("opened").toBool());
        QTRY_VERIFY(theOne(window, u"row:enlarge"_s) != nullptr && inSight(theOne(window, u"row:enlarge"_s)));
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatCannotBeTakenBackIsAskedInItsOwnBox()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* question = window->findChild<QObject*>(u"question"_s);
        QVERIFY(question != nullptr);
        QVERIFY(!question->property("opened").toBool());
        const QSignalSpy answered(&actions, &qkvm::ui::ActionsView::answered);

        // Over the menu it came from.
        actions.showMenu(menuOfAKvm());
        actions.setBusy(true);
        actions.showQuestion(aQuestion());
        QTRY_VERIFY(question->property("opened").toBool());
        QVERIFY(saying(window->contentItem(), u"Hold power button on NAS?"_s) != nullptr);
        QVERIFY(saying(window->contentItem(), u"A long press cuts the power. Unsaved work is lost."_s) != nullptr);
        const QQuickItem* yes = theOne(window, u"questionYes"_s);
        const QQuickItem* no = theOne(window, u"questionNo"_s);
        QVERIFY(yes != nullptr);
        QVERIFY(no != nullptr);
        // The yes is called what it does, and the no is where the keyboard starts.
        QVERIFY(says(yes, u"Hold power button"_s));
        QVERIFY(says(no, u"Cancel"_s));
        QTRY_VERIFY(no->hasActiveFocus());
        keepPictureOf(window, u"question"_s);

        clickOn(window, yes);
        QTRY_COMPARE(answered.count(), 1);
        QCOMPARE(answered[0][0].toBool(), true);
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());
        // Taken away by the program, it has not been answered a second time.
        QTest::qWait(100);
        QCOMPARE(answered.count(), 1);

        // Esc is a no.
        actions.showQuestion(aQuestion());
        QTRY_VERIFY(question->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(answered.count(), 2);
        QCOMPARE(answered[1][0].toBool(), false);
        actions.showQuestion({});
        QTest::qWait(100);
        QCOMPARE(answered.count(), 2);
        // The menu behind it was not closed by that.
        QVERIFY(window->findChild<QObject*>(u"machineMenu"_s)->property("opened").toBool());

        // And so is Cancel; with the keyboard, which is there already.
        actions.showQuestion(aQuestion());
        QTRY_VERIFY(question->property("opened").toBool());
        QTRY_VERIFY(theOne(window, u"questionNo"_s) != nullptr && theOne(window, u"questionNo"_s)->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(answered.count(), 3);
        QCOMPARE(answered[2][0].toBool(), false);
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());
        QCOMPARE(answered.count(), 3);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aQuestionWhoseNoSendsSomethingStartsTheKeyboardAtNeitherAnswer()
    {
        // (Review cx2-3, L-d; cx2-4, M1.) A card's question, Yes or No, whose No makes the card refuse that computer
        // until its password is typed, and whose Yes takes that computer for the card: no answer has the keyboard as it
        // opens, so neither Space nor Enter says either by a slip; and so every time it opens in a window, whatever an
        // earlier question there did: one answered by a click on its Yes (which took the keyboard), one put away with
        // the keyboard on its no, one put away by the cross; nor does a press on either answer slid off before its
        // release give it the keyboard (review cx2-5, L1). The keyboard is on the box's item that takes no key
        // (questionKeyless), and not outside the box (L2). Esc is a no that sends nothing, as ever; Tab reaches the
        // answers; the No by its button is said as the card's No (saidNo). An ordinary question still starts at Cancel.
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* question = window->findChild<QObject*>(u"question"_s);
        QVERIFY(question != nullptr);
        const QSignalSpy answered(&actions, &qkvm::ui::ActionsView::answered);
        const QSignalSpy saidNo(&actions, &qkvm::ui::ActionsView::saidNo);
        const QVariantMap ordinary{
            {u"title"_s, u"Power on"_s}, {u"text"_s, u"Power on db-01?"_s}, {u"yes"_s, u"Power on"_s}};
        const QVariantMap asks{{u"title"_s, u"Is it this server?"_s},
                               {u"text"_s, u"Is the server that answers now at db-01's place the server you added?"_s},
                               {u"detail"_s, u"It says it is: SRV-2200, named db-01.lan."_s},
                               {u"yes"_s, u"Yes, it is"_s},
                               {u"no"_s, u"No"_s}};
        const auto shown = [&](const QVariantMap& what) {
            actions.showQuestion({});
            QTRY_VERIFY(!question->property("opened").toBool());
            actions.showQuestion(what);
            QTRY_VERIFY(question->property("opened").toBool());
            QTest::qWait(100);
        };
        // Neither answer has the keyboard, and no key but Esc says anything; Esc a no that sends nothing.
        const auto keysSayNothing = [&](const char* after) {
            const QString why = QString::fromLatin1(after);
            const qsizetype answers = answered.count();
            const qsizetype noes = saidNo.count();
            const QQuickItem* no = theOne(window, u"questionNo"_s);
            const QQuickItem* yes = theOne(window, u"questionYes"_s);
            const QQuickItem* keyless = theOne(window, u"questionKeyless"_s);
            QVERIFY2(no != nullptr && yes != nullptr && keyless != nullptr, qPrintable(why));
            QVERIFY2(!no->hasActiveFocus(), qPrintable(why));
            QVERIFY2(!yes->hasActiveFocus(), qPrintable(why));
            QVERIFY2(keyless->hasActiveFocus(), qPrintable(why));
            for (const Qt::Key key : {Qt::Key_Space, Qt::Key_Return, Qt::Key_Enter}) {
                QTest::keyClick(window, key);
            }
            QTest::qWait(100);
            QVERIFY2(answered.count() == answers && saidNo.count() == noes, qPrintable(why));
            QVERIFY2(question->property("opened").toBool(), qPrintable(why));
        };
        // An ordinary question answered by a click on its Yes: its Yes takes the keyboard.
        shown(ordinary);
        QTRY_VERIFY(theOne(window, u"questionNo"_s)->hasActiveFocus());
        clickOn(window, theOne(window, u"questionYes"_s));
        QTRY_COMPARE(answered.count(), 1);
        QCOMPARE(answered[0][0].toBool(), true);
        shown(asks);
        QVERIFY(says(theOne(window, u"questionNo"_s), u"No"_s));
        QVERIFY(says(theOne(window, u"questionYes"_s), u"Yes, it is"_s));
        keysSayNothing("after a Yes clicked");
        // (Tab reaches them.) Put away with the keyboard on its No, by Esc.
        for (int tab = 0; tab < 6 && !theOne(window, u"questionNo"_s)->hasActiveFocus(); ++tab) {
            QTest::keyClick(window, Qt::Key_Tab);
        }
        QTRY_VERIFY(theOne(window, u"questionNo"_s)->hasActiveFocus());
        QVERIFY(saidNo.isEmpty());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(answered.count(), 2);
        QCOMPARE(answered[1][0].toBool(), false);
        QVERIFY(saidNo.isEmpty());
        shown(asks);
        keysSayNothing("after Tab to the No and Esc");
        // Put away by the cross.
        clickOn(window, theOneSeen(window, u"closeBox"_s));
        QTRY_COMPARE(answered.count(), 3);
        QCOMPARE(answered[2][0].toBool(), false);
        shown(asks);
        keysSayNothing("after the cross");
        // A press on either answer, slid off before its release: nothing is said, and the keyboard stays where it was.
        for (const QString& answer : {u"questionYes"_s, u"questionNo"_s}) {
            const QQuickItem* pressed = theOne(window, answer);
            const QQuickItem* beside = theOne(window, u"questionText"_s);
            QVERIFY(pressed != nullptr && beside != nullptr);
            letTheWallComeToRest(window);
            const QPoint on = pressed->mapToScene(QPointF(pressed->width() / 2, pressed->height() / 2)).toPoint();
            const QPoint off = beside->mapToScene(QPointF(beside->width() / 2, beside->height() / 2)).toPoint();
            QTest::mousePress(window, Qt::LeftButton, {}, on);
            QTest::mouseMove(window, off);
            QTest::mouseRelease(window, Qt::LeftButton, {}, off);
            QTest::qWait(100);
            QCOMPARE(answered.count(), 3);
            QVERIFY(saidNo.isEmpty());
            keysSayNothing(answer == u"questionYes"_s ? "after a press on Yes slid off"
                                                      : "after a press on No slid off");
        }
        // The No by its button.
        clickOn(window, theOne(window, u"questionNo"_s));
        QTRY_COMPARE(saidNo.count(), 1);
        QCOMPARE(answered.count(), 3);
        shown(asks);
        keysSayNothing("after the No clicked");
        // An ordinary question after them starts at Cancel, as ever.
        shown(ordinary);
        QTRY_VERIFY(theOne(window, u"questionNo"_s)->hasActiveFocus());
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxForKeysSaysWhatWasChosen()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"sendKeys"_s);
        QVERIFY(box != nullptr);
        QVERIFY(!box->property("opened").toBool());
        const QSignalSpy keysAsked(&actions, &qkvm::ui::ActionsView::keysAsked);
        const QSignalSpy closeAsked(&actions, &qkvm::ui::ActionsView::formCloseAsked);
        const QVariantMap forKeys{{u"kind"_s, u"keys"_s}, {u"machine"_s, u"NAS"_s}, {u"problem"_s, QString()}};

        actions.showForm(forKeys);
        QTRY_VERIFY(box->property("opened").toBool());
        // The page's four keys to hold, the list of the others, and nothing chosen yet.
        for (const QString& text :
             {u"Send keys"_s, u"Pressed together on the connected computer, then released."_s, u"Ctrl"_s, u"Alt"_s,
              u"Shift"_s, u"Win"_s, u"No other key"_s, u"Nothing chosen"_s, u"Cancel"_s, u"Continue"_s}) {
            QVERIFY2(saying(window->contentItem(), text) != nullptr, qPrintable(text));
        }
        keepPictureOf(window, u"send-keys"_s);

        // Shift and then Ctrl are turned on: what that makes is said, in the order they are pressed.
        clickOn(window, theOne(window, u"held:ShiftLeft"_s));
        clickOn(window, theOne(window, u"held:ControlLeft"_s));
        QTRY_VERIFY(saying(window->contentItem(), u"Ctrl+Shift"_s) != nullptr);
        // One key more, from the list, which opens under its button.
        QVERIFY(theOne(window, u"otherKey"_s) != nullptr);
        clickOn(window, theOne(window, u"otherKey"_s));
        QTRY_VERIFY(seenNamed(window, u"choice"_s) > 5);
        const QQuickItem* letter = saying(window->contentItem(), u"C"_s);
        QVERIFY(letter != nullptr);
        keepPictureOf(window, u"send-keys-list"_s);
        clickOn(window, letter);
        QTRY_VERIFY(saying(window->contentItem(), u"Ctrl+Shift+C"_s) != nullptr);
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 0);
        keepPictureOf(window, u"send-keys-chosen"_s);

        // Continue: the program is told what was chosen.
        clickOn(window, theOne(window, u"keysContinue"_s));
        QTRY_COMPARE(keysAsked.count(), 1);
        QCOMPARE(keysAsked[0][0].toString(), u"ControlLeft,ShiftLeft,KeyC"_s);
        // The box stays until the program takes it away. A chip is turned off again.
        QVERIFY(box->property("opened").toBool());
        clickOn(window, theOne(window, u"held:ShiftLeft"_s));
        QTRY_VERIFY(saying(window->contentItem(), u"Ctrl+C"_s) != nullptr);

        // With the keyboard: the list opens from its button, the arrows move in it, Return chooses.
        QVERIFY(tabTo(window->contentItem(), u"otherKey"_s));
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(seenNamed(window, u"choice"_s) > 5);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(saying(window->contentItem(), u"Ctrl+D"_s) != nullptr);
        // Esc in the list closes the list, and not the box.
        QVERIFY(tabTo(window->contentItem(), u"otherKey"_s));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(seenNamed(window, u"choice"_s) > 5);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 0);
        QVERIFY(box->property("opened").toBool());
        QCOMPARE(closeAsked.count(), 0);

        // What the program finds amiss is said in the box.
        QVariantMap amiss = forKeys;
        amiss[u"problem"_s] = u"Choose at least one key."_s;
        actions.showForm(amiss);
        QTRY_VERIFY(saying(window->contentItem(), u"Choose at least one key."_s) != nullptr);
        QVERIFY(box->property("opened").toBool());

        // Cancel: the program is told, and takes the box away.
        clickOn(window, theOne(window, u"keysCancel"_s));
        QTRY_COMPARE(closeAsked.count(), 1);
        actions.showForm({});
        QTRY_VERIFY(!box->property("opened").toBool());
        // Opened anew, nothing is chosen: what was chosen for one machine is not another's.
        actions.showForm(forKeys);
        QTRY_VERIFY(box->property("opened").toBool());
        QTRY_VERIFY(saying(window->contentItem(), u"Nothing chosen"_s) != nullptr);
        clickOn(window, theOne(window, u"keysContinue"_s));
        QTRY_COMPARE(keysAsked.count(), 2);
        QCOMPARE(keysAsked[1][0].toString(), QString());
        // Closed by hand, the program is told.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(closeAsked.count(), 2);
        actions.showForm({});
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theMediaBoxHoldsStillAndOnlyItsListScrolls_data()
    {
        QTest::addColumn<bool>("jetKvm");
        QTest::newRow("a kvmd KVM's") << false;
        // (A JetKVM's, A3: a CD-ROM drive or a disk, and its foot and question say first that a switch between the two
        // drops its keyboard and mouse: more words, and the box holds still all the same.)
        QTest::newRow("a JetKVM's") << true;
    }
    void theMediaBoxHoldsStillAndOnlyItsListScrolls()
    {
        QFETCH(bool, jetKvm);
        // A QKVM 0.4.0 with one machine's media, more images than the box has room for, and a mount that takes its
        // time. (Its list says the mark of the machine it is of, as every one from 0.3.2 does: a change goes with it.)
        QJsonArray images;
        for (int at = 1; at <= 40; ++at) {
            images.append(QJsonObject{{u"id"_s, u"image-%1.iso"_s.arg(at)},
                                      {u"name"_s, u"image-%1.iso"_s.arg(at)},
                                      {u"size"_s, 700'000'000},
                                      {u"partial"_s, false}});
        }
        const QByteArray list =
            QJsonDocument(QJsonObject{{u"images"_s, images},
                                      {u"offers"_s, QJsonObject{{u"drives"_s, jetKvm ? QJsonArray{u"cd"_s, u"disk"_s}
                                                                                     : QJsonArray{u"cd"_s, u"flash"_s}},
                                                                {u"boot"_s, QJsonArray{}},
                                                                {u"restart"_s, !jetKvm},
                                                                {u"upload"_s, true},
                                                                {u"where"_s, u"device"_s},
                                                                {u"delete"_s, true},
                                                                {u"drops_input"_s, jetKvm}}},
                                      {u"mounted"_s, QJsonValue()},
                                      {u"listed"_s, u"5d41402abc4b2a76b9719d911017c592"_s}})
                .toJson(QJsonDocument::Compact);
        int mounts = 0;
        qkvm::core::testing::StandIn server([&](const qkvm::core::testing::Asked& asked) {
            if (asked.method == "POST") {
                ++mounts;
                qkvm::core::testing::Answered later{200, R"({"ok": true, "note": null, "mounted": null})"};
                later.afterMs = 1500;
                return later;
            }
            return qkvm::core::testing::Answered{200, list};
        });
        server.saysItIs =
            QJsonDocument(
                QJsonObject{{u"status"_s, u"ok"_s}, {u"version"_s, u"0.4.0"_s}, {u"api"_s, QJsonArray{u"v1"_s}}})
                .toJson(QJsonDocument::Compact);
        qkvm::core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession(QByteArray(43, 's'));
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        // (Before the actions, whose media box holds a place in it until it goes.)
        qkvm::ui::MediaView::UnderWay underWay;
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"mediaBox"_s);
        QVERIFY(box != nullptr);
        actions.media()->open(&client, u"kvm"_s, QString::fromLatin1(qkvm::core::testing::aTarget), u"NAS"_s, u"kvm"_s,
                              &underWay, u"kvm"_s, u"srv"_s);
        QTRY_VERIFY(box->property("opened").toBool());
        // Where everything stands while nothing is listed yet: so it stands throughout.
        const auto place = [&](const QString& name) {
            const QQuickItem* item = theOne(window, name);
            return item == nullptr ? QRectF() : item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        const QStringList still{u"mediaMount"_s,   u"mediaUpload"_s, u"mediaDelete"_s,
                                u"mediaUnmount"_s, u"mediaDrive"_s,  u"mediaBoot"_s,
                                u"mediaRestart"_s, u"mediaList"_s,   u"mediaSaid"_s};
        QQuickItem* whole = qobject_cast<QQuickItem*>(box->property("contentItem").value<QObject*>());
        QVERIFY(whole != nullptr);
        letTheWallComeToRest(window);
        const QRectF boxAt = whole->mapRectToScene(QRectF(0, 0, whole->width(), whole->height()));
        QHash<QString, QRectF> at;
        for (const QString& name : still) {
            at.insert(name, place(name));
            QVERIFY2(!at.value(name).isEmpty(), qPrintable(name));
        }
        const auto holdsStill = [&](const char* when) {
            letTheWallComeToRest(window);
            QCOMPARE(whole->mapRectToScene(QRectF(0, 0, whole->width(), whole->height())), boxAt);
            for (const QString& name : still) {
                QVERIFY2(place(name) == at.value(name), qPrintable(name + u" moved "_s + QString::fromLatin1(when)));
            }
        };
        // Forty images: the list scrolls, and nothing else moves.
        const QQuickItem* listed = theOne(window, u"mediaList"_s);
        QTRY_COMPARE(listed->property("count").toInt(), 40);
        QVERIFY(listed->property("contentHeight").toReal() > listed->height());
        holdsStill("once the images were listed");
        QVERIFY(!theOne(window, u"mediaMount"_s)->isEnabled());
        // One picked by a click: Mount can be had.
        QList<const QQuickItem*> rows;
        named(window->contentItem(), u"mediaPick"_s, rows);
        QVERIFY(!rows.isEmpty());
        clickOn(window, rows.constFirst());
        QTRY_VERIFY(theOne(window, u"mediaMount"_s)->isEnabled());
        clickOn(window, theOne(window, u"mediaMount"_s));
        // Asked first, over the box, naming the machine and the image; nothing sent before the yes.
        QObject* question = window->findChild<QObject*>(u"mediaQuestion"_s);
        QVERIFY(question != nullptr);
        QTRY_VERIFY(question->property("opened").toBool());
        QVERIFY(saying(window->contentItem(),
                       u"NAS gets image-1.iso in its CD-ROM drive, read-only, and nothing else "
                       "is done: pick the KVM's drive in its boot menu at its next start."_s +
                           (jetKvm ? u" Its keyboard and mouse drop for a moment if this switches its drive between "
                                     u"CD-ROM and disk."_s
                                   : QString())) != nullptr);
        QCOMPARE(mounts, 0);
        const QString of = jetKvm ? u"-jetkvm"_s : QString();
        keepPictureOf(window, u"media-question"_s + of);
        clickOn(window, theOne(window, u"mediaYes"_s));
        QTRY_VERIFY(!question->property("opened").toBool());
        // While it is out, nothing in the box takes a click, and nothing moves.
        QTRY_COMPARE(mounts, 1);
        QVERIFY(actions.media()->busy());
        QVERIFY(!theOne(window, u"mediaMount"_s)->isEnabled());
        QVERIFY(!theOne(window, u"mediaDelete"_s)->isEnabled());
        holdsStill("while the mount was out");
        keepPictureOf(window, u"media-box"_s + of);
        QTRY_VERIFY2(!actions.media()->busy(), qPrintable(actions.media()->said()));
        QTRY_COMPARE(theOne(window, u"mediaSaid"_s)->property("text").toString(), u"Mount image-1.iso: done."_s);
        holdsStill("once it was answered");
        // Closed (Esc, as its way out): the view is closed too.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!actions.media()->opened());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // Where else a KVM of this PC's own wall is opened, in its box: the web's three lines and their words, with the
    // links the KVM has, handed over as they are typed; what is amiss is said under them and leaves them as they are.
    // It holds still meanwhile, its buttons in the window, in the smallest there is too, where its lines scroll and the
    // one the keyboard goes to is in sight.
    void theBoxForOpenInHandsOverWhatWasTyped_data()
    {
        QTest::addColumn<bool>("smallest");
        QTest::newRow("as it opens") << false;
        QTest::newRow("in the smallest window") << true;
    }

    void theBoxForOpenInHandsOverWhatWasTyped()
    {
        QFETCH(bool, smallest);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        if (smallest) {
            window->resize(window->minimumWidth(), window->minimumHeight());
        }
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"openInBox"_s);
        QVERIFY(box != nullptr);
        const QSignalSpy saveAsked(&actions, &qkvm::ui::ActionsView::openInAsked);
        const QSignalSpy closeAsked(&actions, &qkvm::ui::ActionsView::formCloseAsked);
        const QVariantMap form{{u"kind"_s, u"openIn"_s},        {u"machine"_s, u"NAS"_s},
                               {u"problem"_s, QString()},       {u"meshCentral"_s, QString()},
                               {u"rustDesk"_s, u"123456789"_s}, {u"rdp"_s, QString()}};
        actions.showForm(form);
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(window->property("boxOpen").toBool());
        for (const QString& text :
             {u"Open in: NAS"_s,
              u"Links in this machine's menu, to open it in another tool. No password is kept for them or put in "
              u"them: each tool asks for its own."_s,
              u"MeshCentral"_s,
              u"The https address of the machine's page on your MeshCentral, as its browser shows it."_s, u"RustDesk"_s,
              u"The machine's RustDesk ID, as the RustDesk app shows it. The link opens the app at that ID."_s,
              u"Remote Desktop"_s,
              u"Its host name or address, with :port where it is not 3389. The menu gives a small .rdp file holding "
              u"only that."_s,
              u"Cancel"_s, u"Save"_s}) {
            QVERIFY2(saying(window->contentItem(), text) != nullptr, qPrintable(text));
        }
        const QQuickItem* mesh = theOne(window, u"openInMeshCentral"_s);
        const QQuickItem* rustDesk = theOne(window, u"openInRustDesk"_s);
        const QQuickItem* rdp = theOne(window, u"openInRdp"_s);
        QVERIFY(mesh != nullptr && rustDesk != nullptr && rdp != nullptr);
        QCOMPARE(mesh->property("text").toString(), QString());
        QCOMPARE(rustDesk->property("text").toString(), u"123456789"_s);
        QCOMPARE(mesh->property("placeholder").toString(), u"https://mesh.example.org/?gotonode=..."_s);
        QCOMPARE(rustDesk->property("placeholder").toString(), u"123 456 789"_s);
        QCOMPARE(rdp->property("placeholder").toString(), u"pc-7.example.org"_s);
        QCOMPARE(window->property("unsavedEdit").toString(), QString());
        const QString of = smallest ? u"-smallest"_s : QString();
        keepPictureOf(window, u"open-in"_s + of);
        const auto standing = [window, box] {
            QList<QRectF> places{QRectF(box->property("x").toReal(), box->property("y").toReal(),
                                        box->property("width").toReal(), box->property("height").toReal())};
            for (const QString& name : {u"openInCancel"_s, u"openInSave"_s}) {
                const auto* one = window->findChild<QQuickItem*>(name);
                places.append(one->mapRectToScene(QRectF(0, 0, one->width(), one->height())));
            }
            return places;
        };
        letTheWallComeToRest(window);
        const QList<QRectF> before = standing();
        for (const QRectF& place : before) {
            QVERIFY(QRectF(0, 0, window->width(), window->height()).contains(place));
        }
        const auto* lines = window->findChild<QQuickItem*>(u"openInLines"_s);
        QVERIFY(lines != nullptr);
        const auto inSight = [lines](const QQuickItem* one) {
            const QRectF where = one->mapRectToItem(lines, QRectF(0, 0, one->width(), one->height()));
            return where.top() >= 0 && where.bottom() <= lines->height();
        };
        // The keyboard is in the first of them from the start, and Tab goes to the next.
        QTRY_VERIFY(mesh->property("hasKeyboard").toBool());
        type(window, u"https://mesh"_s);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(rustDesk->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(rdp->property("hasKeyboard").toBool());
        QTRY_VERIFY(inSight(rdp));
        type(window, u"pc-7"_s);
        // Changed and not saved: an update that would close the program waits for it, and names the box.
        QCOMPARE(window->property("unsavedEdit").toString(), u"Open in: NAS"_s);
        clickOn(window, theOne(window, u"openInSave"_s));
        QTRY_COMPARE(saveAsked.count(), 1);
        QCOMPARE(saveAsked[0], (QVariantList{u"https://mesh"_s, u"123456789"_s, u"pc-7"_s}));
        // What is amiss is said, the longest of it too, the lines stay as they were typed, and the buttons where they
        // were.
        QVariantMap amiss = form;
        amiss[u"problem"_s] =
            u"A RustDesk ID has 6 to 32 letters, digits, hyphens and underscores (the ID the RustDesk "
            u"app shows), and no password."_s;
        actions.showForm(amiss);
        const auto* problem = window->findChild<QQuickItem*>(u"openInProblem"_s);
        QVERIFY(problem != nullptr);
        QTRY_VERIFY(problem->isVisible());
        QCOMPARE(problem->property("text").toString(), amiss[u"problem"_s].toString());
        QVERIFY(!problem->property("truncated").toBool());
        letTheWallComeToRest(window);
        QCOMPARE(standing(), before);
        QCOMPARE(mesh->property("text").toString(), u"https://mesh"_s);
        QCOMPARE(rdp->property("text").toString(), u"pc-7"_s);
        keepPictureOf(window, u"open-in-amiss"_s + of);
        // Enter in a line saves, as in the web's form. (The keyboard is on Save since it was pressed.)
        clickOn(window, rdp->findChild<QQuickItem*>(u"line"_s));
        QTRY_VERIFY(rdp->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(saveAsked.count(), 2);
        // Closed, and opened for another: that one's, and nothing of what was typed.
        clickOn(window, theOne(window, u"openInCancel"_s));
        QTRY_COMPARE(closeAsked.count(), 1);
        actions.showForm({});
        QTRY_VERIFY(!box->property("opened").toBool());
        QVariantMap another = form;
        another[u"machine"_s] = u"Build"_s;
        another[u"rustDesk"_s] = QString();
        another[u"rdp"_s] = u"build:3390"_s;
        actions.showForm(another);
        QTRY_VERIFY(box->property("opened").toBool());
        QCOMPARE(mesh->property("text").toString(), QString());
        QCOMPARE(rustDesk->property("text").toString(), QString());
        QCOMPARE(rdp->property("text").toString(), u"build:3390"_s);
        // Esc closes it, and asks for nothing to be kept.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(closeAsked.count(), 2);
        QCOMPARE(saveAsked.count(), 2);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // (0.6.0) The box a KVM's two-factor code is typed in, in the web's words: of this PC's own wall, and of a
    // server's, whose whole wall it signs in. The code goes once, as typed, and is gone from the line as it comes back;
    // what is amiss with it stands in a place kept for it, and the box and its buttons hold still whatever is said, in
    // the smallest window too.
    void theBoxForATwoFactorCodeHandsItOverOnceAndHoldsStill_data()
    {
        QTest::addColumn<bool>("smallest");
        QTest::newRow("as it opens") << false;
        QTest::newRow("in the smallest window") << true;
    }

    void theBoxForATwoFactorCodeHandsItOverOnceAndHoldsStill()
    {
        QFETCH(bool, smallest);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        if (smallest) {
            window->resize(window->minimumWidth(), window->minimumHeight());
        }
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"typeCode"_s);
        QVERIFY(box != nullptr);
        const QSignalSpy codeAsked(&actions, &qkvm::ui::ActionsView::codeAsked);
        const QSignalSpy closeAsked(&actions, &qkvm::ui::ActionsView::formCloseAsked);
        const auto form = [](bool own, const QString& problem, bool sending) {
            return QVariantMap{{u"kind"_s, u"code"_s},
                               {u"machine"_s, u"Rack KVM"_s},
                               {u"problem"_s, problem},
                               {u"own"_s, own},
                               {u"sending"_s, sending}};
        };
        actions.showForm(form(true, {}, false));
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(window->property("boxOpen").toBool());
        for (const QString& text :
             {u"Sign in to Rack KVM"_s,
              u"This KVM asks for a two-factor code. Type the one its authenticator app shows now. It is used once, "
              u"and is not kept."_s,
              u"Two-factor code"_s, u"Cancel"_s, u"Sign in"_s}) {
            QVERIFY2(saying(window->contentItem(), text) != nullptr, qPrintable(text));
        }
        const QQuickItem* line = theOne(window, u"codeLine"_s);
        const QQuickItem* problem = theOne(window, u"codeProblem"_s);
        const QQuickItem* signIn = theOne(window, u"codeSignIn"_s);
        QVERIFY(line != nullptr && problem != nullptr && signIn != nullptr);
        const auto standing = [window, box] {
            QList<QRectF> places{QRectF(box->property("x").toReal(), box->property("y").toReal(),
                                        box->property("width").toReal(), box->property("height").toReal())};
            for (const QString& name : {u"codeLine"_s, u"codeCancel"_s, u"codeSignIn"_s}) {
                const auto* one = window->findChild<QQuickItem*>(name);
                places.append(one->mapRectToScene(QRectF(0, 0, one->width(), one->height())));
            }
            return places;
        };
        letTheWallComeToRest(window);
        const QList<QRectF> before = standing();
        for (const QRectF& place : before) {
            QVERIFY(QRectF(0, 0, window->width(), window->height()).contains(place));
        }
        const QString of = smallest ? u"-smallest"_s : QString();
        keepPictureOf(window, u"type-code"_s + of);

        // The keyboard is in its line from the start; Enter there signs in, with what was typed.
        QTRY_VERIFY(line->property("hasKeyboard").toBool());
        QCOMPARE(window->property("unsavedEdit").toString(), QString());
        type(window, u"481 516"_s);
        QCOMPARE(window->property("unsavedEdit").toString(), u"Sign in to Rack KVM"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(codeAsked.count(), 1);
        QCOMPARE(codeAsked[0], QVariantList{u"481 516"_s});
        // On its way: said, and no second goes; the way out stays.
        actions.showForm(form(true, {}, true));
        QTRY_COMPARE(problem->property("text").toString(), u"Checking…"_s);
        QVERIFY(!signIn->isEnabled() && !line->isEnabled());
        QVERIFY(theOne(window, u"codeCancel"_s)->isEnabled());
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(codeAsked.count(), 1);
        letTheWallComeToRest(window);
        QCOMPARE(standing(), before);

        // Not taken: why, the longest there is too, all of it in its place; the line is empty and has the keyboard.
        const QString longest =
            u"The KVM did not take it. The code may be wrong or run out, the KVM's clock may be off, or the saved "
            "password may not be right any more: the KVM does not say which. Type the next code."_s;
        actions.showForm(form(true, longest, false));
        QTRY_COMPARE(problem->property("text").toString(), longest);
        QVERIFY(!problem->property("truncated").toBool());
        QCOMPARE(line->property("text").toString(), QString());
        QTRY_VERIFY(line->property("hasKeyboard").toBool());
        letTheWallComeToRest(window);
        QCOMPARE(standing(), before);
        keepPictureOf(window, u"type-code-refused"_s + of);
        type(window, u"481517"_s);
        clickOn(window, signIn);
        QTRY_COMPARE(codeAsked.count(), 2);
        QCOMPARE(codeAsked[1], QVariantList{u"481517"_s});

        // It is another KVM's from now on, with nothing in between: what was typed for the first is not there.
        QCOMPARE(line->property("text").toString(), u"481517"_s);
        QVariantMap next = form(true, longest, false);
        next.insert(u"opening"_s, 2);
        actions.showForm(next);
        QCOMPARE(line->property("text").toString(), QString());

        // Taken: it closes, and nothing that was typed is left. Closed by hand: said, and nothing is sent.
        actions.showForm({});
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(line->property("text").toString(), QString());
        actions.showForm(form(false, {}, false));
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(
            saying(window->contentItem(),
                   u"This KVM asks for a two-factor code. Type the one its authenticator app shows now. It signs in "
                   "the whole wall, and is not kept."_s) != nullptr);
        letTheWallComeToRest(window);
        QCOMPARE(standing(), before);
        type(window, u"481518"_s);
        clickOn(window, theOne(window, u"codeCancel"_s));
        QTRY_VERIFY(closeAsked.count() > 0);
        actions.showForm({});
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(line->property("text").toString(), QString());
        QCOMPARE(codeAsked.count(), 2);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // (0.6.0) The box for a two-factor code and the box of what is known of a firmware are each there by somebody's
    // press alone. The code's box takes the place of the menu and of what lay over it: it is on top, has the keyboard,
    // and Esc closes it and nothing else. What is told of a machine's firmware opens nothing over it, and closes
    // nothing; and what is told of a code does the same to what is known.
    void theBoxForACodeAndWhatIsKnownOfAFirmwareLeaveEachOtherAlone()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(1280, 1400);
        QVERIFY(bringUp(window));
        const QObject* menu = window->findChild<QObject*>(u"machineMenu"_s);
        const QObject* known = window->findChild<QObject*>(u"firmwareBox"_s);
        const QObject* code = window->findChild<QObject*>(u"typeCode"_s);
        QVERIFY(menu != nullptr && known != nullptr && code != nullptr);
        const QSignalSpy menuCloseAsked(&actions, &qkvm::ui::ActionsView::closeAsked);
        const QSignalSpy formCloseAsked(&actions, &qkvm::ui::ActionsView::formCloseAsked);
        const auto areOpen = [&] {
            QStringList open;
            for (const QObject* one : {menu, known, code}) {
                if (one->property("opened").toBool()) {
                    open.append(one->objectName());
                }
            }
            return open;
        };
        const QList<qkvm::core::FirmwareHole> holes{
            {u"one"_s, u"It could be opened."_s, QString(), {u"CVE-2026-1"_s}, QUrl(u"https://example.org/one"_s)}};
        QVariantMap form;
        form.insert(u"kind"_s, u"code"_s);
        form.insert(u"opening"_s, 1);
        form.insert(u"machine"_s, u"Rack KVM"_s);
        form.insert(u"own"_s, true);

        // What is known lies over the menu; a form that goes or a notice beside it closes neither.
        actions.showMenu(withHoles(holes));
        QTRY_VERIFY(theOneSeen(window, u"firmwareKnown"_s) != nullptr);
        clickOn(window, theOneSeen(window, u"firmwareKnown"_s));
        QTRY_COMPARE(areOpen(), (QStringList{u"machineMenu"_s, u"firmwareBox"_s}));
        actions.showForm({});
        actions.notices()->tell(qkvm::ui::Notices::Kind::Done, u"Rack KVM is signed in"_s);
        QTest::qWait(50);
        QCOMPARE(areOpen(), (QStringList{u"machineMenu"_s, u"firmwareBox"_s}));

        // The code's box is asked for: the program closes the menu first, and all that lay over it goes.
        actions.showMenu({});
        actions.showForm(form);
        QTRY_COMPARE(areOpen(), QStringList{u"typeCode"_s});
        const QQuickItem* line = theOne(window, u"codeLine"_s);
        QVERIFY(line != nullptr);
        QTRY_VERIFY(line->property("hasKeyboard").toBool());
        QVERIFY(window->property("boxOpen").toBool());
        type(window, u"481"_s);
        // A look at the wall tells of the firmware again, of no menu: nothing opens, and the typing goes on.
        actions.showMenu({});
        QTest::qWait(50);
        type(window, u"516"_s);
        QCOMPARE(line->property("text").toString(), u"481516"_s);
        QCOMPARE(areOpen(), QStringList{u"typeCode"_s});
        QCOMPARE(menuCloseAsked.count(), 0);

        // Esc closes the code's box, once, and nothing comes up from under it.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(areOpen(), QStringList());
        QCOMPARE(formCloseAsked.count(), 1);
        actions.showForm({});
        QTest::qWait(50);
        QCOMPARE(areOpen(), QStringList());
        QVERIFY(!window->property("boxOpen").toBool());
        QCOMPARE(menuCloseAsked.count(), 0);

        // And the menu after it: what is known opens over it again by a press alone, and Esc closes one at a time.
        actions.showMenu(withHoles(holes));
        QTRY_COMPARE(areOpen(), QStringList{u"machineMenu"_s});
        clickOn(window, theOneSeen(window, u"firmwareKnown"_s));
        QTRY_COMPARE(areOpen(), (QStringList{u"machineMenu"_s, u"firmwareBox"_s}));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(areOpen(), QStringList{u"machineMenu"_s});
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(areOpen(), QStringList());
        QCOMPARE(menuCloseAsked.count(), 1);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxForATextHandsOverWhatWasTyped()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"typeText"_s);
        QVERIFY(box != nullptr);
        const QSignalSpy textAsked(&actions, &qkvm::ui::ActionsView::textAsked);
        const QSignalSpy closeAsked(&actions, &qkvm::ui::ActionsView::formCloseAsked);
        const QVariantMap forText{{u"kind"_s, u"text"_s}, {u"machine"_s, u"NAS"_s}, {u"problem"_s, QString()}};

        actions.showForm(forText);
        QTRY_VERIFY(box->property("opened").toBool());
        int clipboardReads = 0;
        QString fromClipboard = u"clipboard fixture\nsecond line"_s;
        actions.readClipboardWith([&] {
            ++clipboardReads;
            return fromClipboard;
        });
        QCOMPARE(clipboardReads, 0);
        clickOn(window, theOne(window, u"loadClipboard"_s));
        QCOMPARE(clipboardReads, 1);
        QCOMPARE(theOne(window, u"textBox"_s)->property("text").toString(), fromClipboard);
        QVERIFY(!theOne(window, u"pressEnter"_s)->property("checked").toBool());
        QCOMPARE(textAsked.count(), 0);
        keepPictureOf(window, u"clipboard-preview"_s);
        // The QML text field keeps 2,000 complete supplementary characters, not
        // 2,000 UTF-16 units; an oversized clipboard does not replace that preview.
        const char32_t sign = 0x1F642;
        fromClipboard = QString::fromUcs4(&sign, 1).repeated(2000);
        clickOn(window, theOne(window, u"loadClipboard"_s));
        QCOMPARE(theOne(window, u"textBox"_s)->property("text").toString(), fromClipboard);
        fromClipboard += QString::fromUcs4(&sign, 1);
        clickOn(window, theOne(window, u"loadClipboard"_s));
        QCOMPARE(theOne(window, u"textBox"_s)->property("text").toString().toUcs4().size(), 2000);
        QVERIFY(!actions.form().value(u"problem"_s).toString().isEmpty());
        QCOMPARE(textAsked.count(), 0);
        actions.showForm({});
        QTRY_VERIFY(!box->property("opened").toBool());
        actions.showForm(forText);
        QTRY_VERIFY(box->property("opened").toBool());
        for (const QString& text :
             {u"Type text"_s, u"Text"_s, u"ipconfig /all"_s,
              u"Typed on the connected computer as if on its keyboard (US layout; on a JetKVM, the layout set on "
              u"its own page). It is not saved, and its content is not written to the activity log."_s,
              u"Press Enter afterwards"_s, u"Cancel"_s, u"Continue"_s}) {
            QVERIFY2(saying(window->contentItem(), text) != nullptr, qPrintable(text));
        }
        // The keyboard is in the text from the start.
        const QQuickItem* typed = theOne(window, u"textBox"_s);
        QVERIFY(typed != nullptr);
        QTRY_VERIFY(typed->hasActiveFocus());
        type(window, u"dir c:"_s);
        // Enter there is a line end in the text, not the end of the box.
        QTest::keyClick(window, Qt::Key_Return);
        type(window, u"ver"_s);
        QCOMPARE(typed->property("text").toString(), u"dir c:\nver"_s);
        QVERIFY(box->property("opened").toBool());
        // A text typed and not sent: an update that would close the program waits for it, and names the box.
        QCOMPARE(window->property("unsavedEdit").toString(), u"Type text"_s);
        keepPictureOf(window, u"type-text"_s);

        // Continue: the program is handed the text, and that Enter follows it.
        clickOn(window, theOne(window, u"textContinue"_s));
        QTRY_COMPARE(textAsked.count(), 1);
        QCOMPARE(textAsked[0][0].toString(), u"dir c:\nver"_s);
        QCOMPARE(textAsked[0][1].toBool(), true);
        // Without Enter after it.
        clickOn(window, theOne(window, u"pressEnter"_s));
        clickOn(window, theOne(window, u"textContinue"_s));
        QTRY_COMPARE(textAsked.count(), 2);
        QCOMPARE(textAsked[1][1].toBool(), false);

        // What the program finds amiss is said in the box.
        QVariantMap amiss = forText;
        amiss[u"problem"_s] = u"Enter the text to type."_s;
        actions.showForm(amiss);
        QTRY_VERIFY(saying(window->contentItem(), u"Enter the text to type."_s) != nullptr);

        // Taken away and opened anew: empty, and Enter follows again. What was typed is not kept.
        clickOn(window, theOne(window, u"textCancel"_s));
        QTRY_COMPARE(closeAsked.count(), 1);
        actions.showForm({});
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(typed->property("text").toString(), QString());
        actions.showForm(forText);
        QTRY_VERIFY(box->property("opened").toBool());
        QCOMPARE(typed->property("text").toString(), QString());
        QCOMPARE(window->property("unsavedEdit").toString(), QString());
        clickOn(window, theOne(window, u"textContinue"_s));
        QTRY_COMPARE(textAsked.count(), 3);
        QCOMPARE(textAsked[2][0].toString(), QString());
        QCOMPARE(textAsked[2][1].toBool(), true);

        // Not more letters than a machine is sent at once.
        QVERIFY(tabTo(window->contentItem(), u"textBox"_s));
        QTRY_VERIFY(typed->hasActiveFocus());
        QGuiApplication::clipboard()->setText(QString(2100, u'x'));
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE(typed->property("length").toInt(), 2000);
        // Tab leaves the text for the next control: a tab is not typed.
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(!typed->hasActiveFocus());
        QCOMPARE(typed->property("length").toInt(), 2000);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(closeAsked.count(), 2);
        actions.showForm({});
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatWouldBeTypedIsShownOnceMoreInTheQuestion()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* question = window->findChild<QObject*>(u"question"_s);
        QVERIFY(question != nullptr);
        actions.showQuestion({{u"title"_s, u"Type text"_s},
                              {u"text"_s, u"Type this on NAS?"_s},
                              {u"detail"_s, u"shutdown /r /t 0 ⏎"_s},
                              {u"warning"_s, QString()},
                              {u"danger"_s, false}});
        QTRY_VERIFY(question->property("opened").toBool());
        const QQuickItem* detail = theOne(window, u"questionDetail"_s);
        QVERIFY(detail != nullptr);
        QVERIFY(detail->isVisible());
        QVERIFY(says(detail, u"shutdown /r /t 0 ⏎"_s));
        // No warning goes with it, and none is drawn.
        QVERIFY(!theOne(window, u"questionWarning"_s)->isVisible());
        keepPictureOf(window, u"question-text"_s);
        // A question about something else shows no such thing.
        actions.showQuestion(aQuestion());
        QTRY_VERIFY(!detail->isVisible());
        QVERIFY(theOne(window, u"questionWarning"_s)->isVisible());
        actions.showQuestion({});
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whoeverManagesTheQkvmFindsItsWallAsAFileInTheSettings_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<QString>("theme");
        for (const QSize& size : {QSize(640, 400), QSize(800, 600), QSize(1280, 800)}) {
            for (const QString& theme : {u"dark"_s, u"light"_s}) {
                QTest::addRow("%d wide, %s", size.width(), qPrintable(theme)) << size << theme;
            }
        }
    }

    // A server's wall as a file is in the settings, as the page has it (app.js, SETTINGS, "Export
    // and import"), for whoever manages that server: listed under a heading of its own, with its two
    // buttons in its first line. Each opens its box over the settings, which it closes back to.
    // Whoever only acts, or only looks, is offered neither: the server would say no. The account's
    // drop has neither any more.
    void whoeverManagesTheQkvmFindsItsWallAsAFileInTheSettings()
    {
        QFETCH(QSize, size);
        QFETCH(QString, theme);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        m_looks.back()->choose(theme);
        auto* colours = engine.singletonInstance<QObject*>("Qkvm", "Theme");
        QVERIFY(colours != nullptr);
        QVERIFY(colours->setProperty(
            "scheme", static_cast<int>(theme == u"light" ? Qt::ColorScheme::Light : Qt::ColorScheme::Dark)));
        window->resize(size);
        QVERIFY(bringUp(window));
        QTRY_COMPARE(window->size(), size);
        QObject* settings = window->findChild<QObject*>(u"settingsBox"_s);
        QObject* exportBox = window->findChild<QObject*>(u"exportBox"_s);
        QObject* importBox = window->findChild<QObject*>(u"importBox"_s);
        QVERIFY(settings != nullptr && exportBox != nullptr && importBox != nullptr);
        const auto sectionKeys = [&] {
            QList<const QQuickItem*> found;
            named(window->contentItem(), u"settingsSection"_s, found);
            QStringList keys;
            for (const QQuickItem* one : std::as_const(found)) {
                if (isSeen(one)) {
                    keys.append(one->property("key").toString());
                }
            }
            return keys;
        };

        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(settings->property("opened").toBool());
        QTRY_COMPARE(sectionKeys(), (QStringList{u"general"_s, u"video"_s, u"alerts"_s, u"security"_s, u"updates"_s,
                                                 u"about"_s, u"files"_s}));
        // (Under a heading of its own, where the window is wide enough for the list's headings.)
        QCOMPARE(says(window->contentItem(), u"The server's wall"_s), size.width() >= 784);
        QVERIFY(chooseSection(window, u"files"_s));
        QTRY_VERIFY(theOneSeen(window, u"serverExport"_s) != nullptr);
        QVERIFY(theOneSeen(window, u"serverImport"_s) != nullptr);
        QVERIFY(isInside(window, theOneSeen(window, u"serverImport"_s)));
        QVERIFY(says(window->contentItem(), u"The wall as a file: to keep, or to take to another qKVM."_s));
        keepPictureOf(window, u"settings-server-files-%1-%2"_s.arg(size.width()).arg(theme));
        clickOn(window, theOneSeen(window, u"serverExport"_s));
        QTRY_VERIFY(exportBox->property("opened").toBool());
        QVERIFY(settings->property("opened").toBool());
        QVERIFY(!importBox->property("opened").toBool());
        clickOn(window, theOne(window, u"exportCancel"_s));
        QTRY_VERIFY(!exportBox->property("opened").toBool());
        QVERIFY(settings->property("opened").toBool());
        clickOn(window, theOneSeen(window, u"serverImport"_s));
        QTRY_VERIFY(importBox->property("opened").toBool());
        QVERIFY(settings->property("opened").toBool());
        QVERIFY(!exportBox->property("opened").toBool());
        clickOn(window, theOne(window, u"importCancel"_s));
        QTRY_VERIFY(!importBox->property("opened").toBool());
        QVERIFY(settings->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settings->property("opened").toBool());

        // The account's drop has neither.
        QObject* account = window->findChild<QObject*>(u"accountMenu"_s);
        QVERIFY(account != nullptr);
        clickOn(window, theOne(window, u"accountButton"_s));
        QTRY_VERIFY(account->property("opened").toBool());
        QVERIFY(!says(window->contentItem(), u"Export…"_s));
        QVERIFY(!says(window->contentItem(), u"Import…"_s));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!account->property("opened").toBool());

        // Whoever only looks, or only acts, is offered neither: the server would say no.
        qkvm::ui::SessionView::Shown operates = signedIn();
        operates.manages = false;
        session.show(operates);
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(settings->property("opened").toBool());
        QTRY_COMPARE(sectionKeys(),
                     (QStringList{u"general"_s, u"video"_s, u"alerts"_s, u"security"_s, u"updates"_s, u"about"_s}));
        QVERIFY(!says(window->contentItem(), u"The server's wall"_s));
        QCOMPARE(seenNamed(window, u"serverExport"_s), 0);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // How a file is chosen in a test: it is kept here, and that one is opened.
    static qkvm::ui::FileDoor doorTo(const QString& savesTo, const QString& opens)
    {
        return {[savesTo](const QString&) { return qkvm::base::Result<QString>(savesTo); },
                [opens] { return qkvm::base::Result<QString>(opens); }};
    }

    // How the notice that was told last is drawn: "ok", "error".
    static QString kindOfTheLastNotice(qkvm::ui::ActionsView& actions)
    {
        const qkvm::ui::Notices* notices = actions.notices();
        return notices->index(notices->rowCount() - 1, 0).data(qkvm::ui::Notices::KindRole).toString();
    }

    void theWallIsWrittenToAFileFromItsBox()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        qkvm::ui::FilesView files;
        const QString kept = m_folder.filePath(u"wall.qkvm"_s);
        QFile::remove(kept);
        files.setDoor(doorTo(kept, {}));
        const QSignalSpy asked(&files, &qkvm::ui::FilesView::exportAsked);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions, &files);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"exportBox"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        // Everything a file can hold, in the page's words, and all of it ticked to begin with.
        for (const QString& label :
             {u"KVMs and servers"_s, u"Saved actions"_s, u"Alert settings"_s, u"Wall settings"_s}) {
            QVERIFY2(says(window->contentItem(), label), qPrintable(label));
        }
        QVERIFY(says(window->contentItem(), u"Passphrase for the file"_s));
        QVERIFY(says(window->contentItem(), u"Your password"_s));
        // (All of it is seen in a window of the usual size: nothing says that there is more.)
        QCOMPARE(seenNamed(window, u"exportScrollMark"_s), 0);
        keepPictureOf(window, u"export"_s);

        // Nothing typed yet: said in the box, and nothing asked.
        clickOn(window, theOne(window, u"exportSave"_s));
        QTRY_COMPARE(seenNamed(window, u"exportProblem"_s), 1);
        QVERIFY(says(window->contentItem(), u"Enter your password."_s));
        QCOMPARE(asked.count(), 0);

        // Without the alert settings; a passphrase, and one's own password.
        clickOn(window, theOne(window, u"exportPart-alerts"_s));
        clickOn(window, theOne(window, u"exportPassphrase"_s));
        type(window, u"a passphrase of mine"_s);
        clickOn(window, theOne(window, u"exportPassword"_s));
        type(window, u"my own"_s);
        clickOn(window, theOne(window, u"exportSave"_s));
        QTRY_COMPARE(asked.count(), 1);
        QCOMPARE(asked.at(0).at(1).toStringList(), (QStringList{u"devices"_s, u"actions"_s, u"wall"_s}));
        QCOMPARE(asked.at(0).at(2).toString(), u"a passphrase of mine"_s);
        QCOMPARE(asked.at(0).at(3).toString(), u"my own"_s);
        QCOMPARE(seenNamed(window, u"exportProblem"_s), 0);
        // While the server works there is nothing to press twice, and what it was asked is not
        // written over.
        QTRY_VERIFY(!theOne(window, u"exportSave"_s)->isEnabled());
        QVERIFY(!theOne(window, u"exportPassphrase"_s)->isEnabled());
        QVERIFY(!theOne(window, u"exportPassword"_s)->isEnabled());
        QVERIFY(!theOne(window, u"exportPart-devices"_s)->isEnabled());

        // Refused: said in the box, which stays.
        files.exported(asked.at(0).at(0).toULongLong(), qkvm::base::Error{"bad_password", "Wrong password"});
        QTRY_VERIFY(says(window->contentItem(), u"Wrong password"_s));
        QVERIFY(box->property("opened").toBool());
        QVERIFY(theOne(window, u"exportSave"_s)->isEnabled());
        QVERIFY(theOne(window, u"exportPassword"_s)->isEnabled());

        // Made and written: the box goes, and what came of it is told in the window's corner, as
        // something that was done.
        clickOn(window, theOne(window, u"exportSave"_s));
        QTRY_COMPARE(asked.count(), 2);
        qkvm::core::WallFile made;
        made.text = "{\"format\": \"qkvm-export\", \"sealed\": {\"v\": 1}}";
        made.sealed = true;
        const int toldBefore = actions.notices()->rowCount();
        files.exported(asked.at(1).at(0).toULongLong(), made);
        QTRY_VERIFY(!box->property("opened").toBool());
        QTRY_VERIFY(
            says(window->contentItem(), u"Exported. The file opens with its passphrase only: keep the two apart."_s));
        QCOMPARE(kindOfTheLastNotice(actions), u"ok"_s);
        // (Told once: by the box that asked, and not by the other one as well.)
        QCOMPARE(actions.notices()->rowCount(), toldBefore + 1);
        QVERIFY(QFile::exists(kept));
        // What was typed is gone with the box: both lines, and what was unticked is ticked again.
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        QCOMPARE(theOne(window, u"exportPassphrase"_s)->property("text").toString(), QString());
        QCOMPARE(theOne(window, u"exportPassword"_s)->property("text").toString(), QString());
        QVERIFY(theOne(window, u"exportPart-alerts"_s)->property("checked").toBool());
        QCOMPARE(seenNamed(window, u"exportProblem"_s), 0);

        // A file that lacks something is told as something to be looked at.
        clickOn(window, theOne(window, u"exportPassword"_s));
        type(window, u"my own"_s);
        clickOn(window, theOne(window, u"exportSave"_s));
        QTRY_COMPARE(asked.count(), 3);
        QCOMPARE(asked.at(2).at(2).toString(), QString());
        made.text = "{\"format\": \"qkvm-export\", \"devices\": []}";
        made.sealed = false;
        made.notOpened = 1;
        files.exported(asked.at(2).at(0).toULongLong(), made);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(kindOfTheLastNotice(actions), u"error"_s);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aSlipOfTheHandDoesNotEndWhatAFileBoxAskedFor()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        qkvm::ui::FilesView files;
        const QString kept = m_folder.filePath(u"given-up.json"_s);
        QFile::remove(kept);
        files.setDoor(doorTo(kept, {}));
        const QSignalSpy asked(&files, &qkvm::ui::FilesView::exportAsked);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions, &files);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"exportBox"_s);
        const QPoint beside(8, window->height() - 8);
        // With nothing under way, a click beside the box closes it, as it does every box.
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        clickOn(window, beside);
        QTRY_VERIFY(!box->property("opened").toBool());

        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        clickOn(window, theOne(window, u"exportPassword"_s));
        type(window, u"my own"_s);
        clickOn(window, theOne(window, u"exportSave"_s));
        QTRY_COMPARE(asked.count(), 1);
        QVERIFY(files.isBusy());
        // While the server works, neither a click beside it nor Esc closes it.
        clickOn(window, beside);
        QTest::keyClick(window, Qt::Key_Escape);
        QTest::qWait(250);
        QVERIFY(box->property("opened").toBool());
        QVERIFY(files.isBusy());
        // "Cancel" does, and means it: what was asked for is given up, and the file that comes
        // all the same is written nowhere and told to nobody.
        const int toldBefore = actions.notices()->rowCount();
        clickOn(window, theOne(window, u"exportCancel"_s));
        QTRY_VERIFY(!box->property("opened").toBool());
        QTRY_VERIFY(!files.isBusy());
        qkvm::core::WallFile made;
        made.text = "{\"format\": \"qkvm-export\", \"devices\": []}";
        files.exported(asked.at(0).at(0).toULongLong(), made);
        QTest::qWait(100);
        QVERIFY(!QFile::exists(kept));
        QCOMPARE(actions.notices()->rowCount(), toldBefore);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // What a file holds, as a server would say it: a device to add, one that is here, and a
    // saved action that types.
    static qkvm::core::FileContents aFileOfAnotherWall()
    {
        qkvm::core::FileContents held;
        held.encrypted = true;
        held.program = u"0.1.0"_s;
        qkvm::core::FileDevice kvm;
        kvm.name = u"Build server"_s;
        kvm.host = u"192.168.1.21"_s;
        kvm.hasPassword = true;
        kvm.isNew = true;
        qkvm::core::FileDevice here;
        here.name = u"NAS"_s;
        here.host = u"192.168.1.22"_s;
        held.devices = QList<qkvm::core::FileDevice>{kvm, here};
        qkvm::core::FileAction restart;
        restart.name = u"Restart now"_s;
        restart.types = true;
        restart.text = u"shutdown /r /t 0"_s;
        restart.enter = true;
        restart.isNew = true;
        held.actions = QList<qkvm::core::FileAction>{restart};
        qkvm::core::FileAlerts alerts;
        alerts.enabled = true;
        held.alerts = alerts;
        held.leftOut = {u"device 3: no address"_s};
        return held;
    }

    void aFileIsTakenInFromItsBox()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        qkvm::ui::FilesView files;
        const QString chosen = m_folder.filePath(u"from-another-wall.qkvm"_s);
        {
            QFile file(chosen);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{\"format\": \"qkvm-export\", \"sealed\": {\"v\": 1}}");
        }
        files.setDoor(doorTo({}, chosen));
        const QSignalSpy readAsked(&files, &qkvm::ui::FilesView::readAsked);
        const QSignalSpy takeAsked(&files, &qkvm::ui::FilesView::takeAsked);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions, &files);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"importBox"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        // No file yet: no passphrase to ask for, nothing said of any file, and nothing to take.
        QCOMPARE(seenNamed(window, u"importPassphrase"_s), 0);
        QCOMPARE(seenNamed(window, u"importAbout"_s), 0);
        QCOMPARE(seenNamed(window, u"importNothing"_s), 0);
        QCOMPARE(seenNamed(window, u"importTake"_s), 0);
        clickOn(window, theOne(window, u"importRead"_s));
        QTRY_VERIFY(says(window->contentItem(), u"Choose a file first."_s));

        clickOn(window, theOne(window, u"importChoose"_s));
        QTRY_VERIFY(says(window->contentItem(), u"from-another-wall.qkvm"_s));
        // It says of itself that it is encrypted: its passphrase is asked for.
        QTRY_COMPARE(seenNamed(window, u"importPassphrase"_s), 1);
        keepPictureOf(window, u"import-chosen"_s);
        clickOn(window, theOne(window, u"importPassphrase"_s));
        type(window, u"of the file"_s);
        clickOn(window, theOne(window, u"importRead"_s));
        QTRY_COMPARE(readAsked.count(), 1);
        QCOMPARE(readAsked.at(0).at(2).toString(), u"of the file"_s);
        // While the server reads, no other file is chosen, nothing is read twice, and the
        // passphrase it was handed is not written over.
        QTRY_VERIFY(!theOne(window, u"importChoose"_s)->isEnabled());
        QVERIFY(!theOne(window, u"importRead"_s)->isEnabled());
        QVERIFY(!theOne(window, u"importPassphrase"_s)->isEnabled());
        // (Nor is the box closed by a slip of the hand meanwhile.)
        QTest::keyClick(window, Qt::Key_Escape);
        clickOn(window, QPoint(8, window->height() - 8));
        QTest::qWait(250);
        QVERIFY(box->property("opened").toBool());

        // The server has read it: what it holds is said before anything is taken.
        files.fileWasRead(readAsked.at(0).at(0).toULongLong(), aFileOfAnotherWall());
        QTRY_COMPARE(seenNamed(window, u"importTake"_s), 1);
        QCOMPARE(seenNamed(window, u"importRead"_s), 0);
        QVERIFY(theOne(window, u"importChoose"_s)->isEnabled());
        QVERIFY(says(window->contentItem(), u"An encrypted file, made by qKVM 0.1.0."_s));
        QVERIFY(says(window->contentItem(), u"KVMs and servers: 1 to add"_s));
        QVERIFY(says(window->contentItem(), u"1 are on this wall already and stay as they are."_s));
        QVERIFY(says(window->contentItem(), u"Build server · 192.168.1.21"_s));
        QVERIFY(says(window->contentItem(), u"Saved actions: 1 to add"_s));
        QVERIFY(says(window->contentItem(), u"Restart now · types a text, then Enter"_s));
        QVERIFY(says(window->contentItem(), u"1 entry was left out: device 3: no address"_s));
        QCOMPARE(seenNamed(window, u"importNothing"_s), 0);
        // (Its passwords are not in the open: nothing to warn of.)
        QCOMPARE(seenNamed(window, u"importPlainSecrets"_s), 0);
        // What adds is ticked; what replaces a setting of this wall is not.
        QVERIFY(theOne(window, u"importPart-devices"_s)->property("checked").toBool());
        QVERIFY(theOne(window, u"importPart-actions"_s)->property("checked").toBool());
        QVERIFY(!theOne(window, u"importPart-alerts"_s)->property("checked").toBool());
        // What a button will type is shown to whoever asks, and not before; and only an action
        // that types has anything to show.
        QVERIFY(!says(window->contentItem(), u"shutdown /r /t 0"_s));
        QCOMPARE(seenNamed(window, u"importShowTyped"_s), 1);
        clickOn(window, theOneSeen(window, u"importShowTyped"_s));
        QTRY_VERIFY(says(window->contentItem(), u"shutdown /r /t 0"_s));
        // (All of it is seen: nothing says that there is more.)
        QCOMPARE(seenNamed(window, u"importScrollMark"_s), 0);
        keepPictureOf(window, u"import-read"_s);

        // Enter in the passphrase's line reads nothing again: what was unticked stays so.
        clickOn(window, theOne(window, u"importPart-actions"_s));
        clickOn(window, theOne(window, u"importPassphrase"_s));
        QTest::keyClick(window, Qt::Key_Return);
        QTest::qWait(100);
        QCOMPARE(readAsked.count(), 1);
        QVERIFY(files.wasRead());
        QVERIFY(!theOne(window, u"importPart-actions"_s)->property("checked").toBool());
        // The passphrase is changed: what was read with the other is not what would be taken.
        // The file is read again, with that one.
        type(window, u"x"_s);
        QTRY_COMPARE(seenNamed(window, u"importRead"_s), 1);
        QCOMPARE(seenNamed(window, u"importTake"_s), 0);
        QCOMPARE(seenNamed(window, u"importAbout"_s), 0);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(readAsked.count(), 2);
        QCOMPARE(readAsked.at(1).at(2).toString(), u"of the filex"_s);
        files.fileWasRead(readAsked.at(1).at(0).toULongLong(), aFileOfAnotherWall());
        QTRY_COMPARE(seenNamed(window, u"importTake"_s), 1);

        // Without the saved actions: the devices only.
        clickOn(window, theOne(window, u"importPart-actions"_s));
        clickOn(window, theOne(window, u"importTake"_s));
        QTRY_COMPARE(takeAsked.count(), 1);
        QCOMPARE(takeAsked.at(0).at(2).toString(), u"of the filex"_s);
        QCOMPARE(takeAsked.at(0).at(3).toStringList(), (QStringList{u"devices"_s}));
        // While the server takes it in, the box cannot be closed: not by its buttons, not by Esc,
        // not by a click beside it. That cannot be given up, and what came of it is to be told.
        QTRY_VERIFY(!theOne(window, u"importCancel"_s)->isEnabled());
        QVERIFY(!theOne(window, u"importTake"_s)->isEnabled());
        QVERIFY(theOneSeen(window, u"closeBox"_s) != nullptr);
        QVERIFY(!theOneSeen(window, u"closeBox"_s)->isEnabled());
        QTest::keyClick(window, Qt::Key_Escape);
        clickOn(window, QPoint(8, window->height() - 8));
        QTest::qWait(250);
        QVERIFY(box->property("opened").toBool());
        // The server refuses: said in the box, which can be closed again, and what was ticked
        // and what was not is as it was. The same is asked for at the next press.
        files.fileWasTaken(takeAsked.at(0).at(0).toULongLong(),
                           qkvm::base::Error{"busy", "Another file is being worked on just now."});
        QTRY_VERIFY(says(window->contentItem(), u"Another file is being worked on just now."_s));
        QVERIFY(theOne(window, u"importCancel"_s)->isEnabled());
        QVERIFY(theOneSeen(window, u"closeBox"_s)->isEnabled());
        QVERIFY(theOne(window, u"importPart-devices"_s)->property("checked").toBool());
        QVERIFY(!theOne(window, u"importPart-actions"_s)->property("checked").toBool());
        QVERIFY(!theOne(window, u"importPart-alerts"_s)->property("checked").toBool());
        clickOn(window, theOne(window, u"importTake"_s));
        QTRY_COMPARE(takeAsked.count(), 2);
        QCOMPARE(takeAsked.at(1).at(3).toStringList(), (QStringList{u"devices"_s}));
        qkvm::core::Taken taken;
        taken.devices = 1;
        const int toldBefore = actions.notices()->rowCount();
        files.fileWasTaken(takeAsked.at(1).at(0).toULongLong(), taken);
        QTRY_VERIFY(!box->property("opened").toBool());
        QTRY_VERIFY(says(window->contentItem(), u"1 device added"_s));
        QCOMPARE(kindOfTheLastNotice(actions), u"ok"_s);
        // (Told once: by the box that asked, and not by the other one as well.)
        QCOMPARE(actions.notices()->rowCount(), toldBefore + 1);
        // Opened again, the box has nothing of that time: no file, no passphrase.
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        QCOMPARE(theOne(window, u"importPassphrase"_s)->property("text").toString(), QString());
        QCOMPARE(theOne(window, u"importFileName"_s)->property("text").toString(), QString());
        QCOMPARE(seenNamed(window, u"importPassphrase"_s), 0);
        QVERIFY(theOne(window, u"importCancel"_s)->isEnabled());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // A server's file box goes where the window no longer shows a wall it may be used on: also
    // while Settings are not open (a Windows notice's machine shown large closes them, and the box
    // stays). One that is taking a file in, closed so, says that the taking was cut off and what may
    // have come of it, where it is seen: in the corner of the window. And a machine shown large from
    // a notice takes away the boxes that can be closed, and leaves the one that cannot.
    void aServersFileBoxGoesWithTheWallItWasForAndSaysWhatWasCutOff()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        const auto tiles = qkvm::ui::pretendWall();
        wall.machines()->setTiles(tiles);
        qkvm::ui::SessionView session;
        session.show(signedIn());
        QVERIFY(session.manages());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        qkvm::ui::FilesView files;
        const QString chosen = m_folder.filePath(u"cut-off.qkvm"_s);
        {
            QFile file(chosen);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{\"format\": \"qkvm-export\", \"sealed\": {\"v\": 1}}");
        }
        files.setDoor(doorTo({}, chosen));
        const QSignalSpy readAsked(&files, &qkvm::ui::FilesView::readAsked);
        const QSignalSpy takeAsked(&files, &qkvm::ui::FilesView::takeAsked);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions, &files);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* exportBox = window->findChild<QObject*>(u"exportBox"_s);
        QObject* importBox = window->findChild<QObject*>(u"importBox"_s);
        QVERIFY(exportBox != nullptr && importBox != nullptr);

        // Export, opened with Settings closed: the role that manages goes, and so does the box.
        QVERIFY(QMetaObject::invokeMethod(exportBox, "open"));
        QTRY_VERIFY(exportBox->property("opened").toBool());
        qkvm::ui::SessionView::Shown operating = signedIn();
        operating.manages = false;
        session.show(operating);
        QTRY_VERIFY(!exportBox->property("opened").toBool());
        session.show(signedIn());

        // Import, read and taking in: a machine shown large from a notice leaves it, and takes the
        // export box away.
        QVERIFY(QMetaObject::invokeMethod(importBox, "open"));
        QTRY_VERIFY(importBox->property("opened").toBool());
        clickOn(window, theOne(window, u"importChoose"_s));
        QTRY_COMPARE(seenNamed(window, u"importPassphrase"_s), 1);
        clickOn(window, theOne(window, u"importPassphrase"_s));
        type(window, u"of the file"_s);
        clickOn(window, theOne(window, u"importRead"_s));
        QTRY_COMPARE(readAsked.count(), 1);
        files.fileWasRead(readAsked.at(0).at(0).toULongLong(), aFileOfAnotherWall());
        QTRY_COMPARE(seenNamed(window, u"importTake"_s), 1);
        clickOn(window, theOne(window, u"importTake"_s));
        QTRY_COMPARE(takeAsked.count(), 1);
        QTRY_VERIFY(files.isTaking());
        QVERIFY(QMetaObject::invokeMethod(&wall, "revealAsked"));
        QTest::qWait(150);
        QVERIFY(importBox->property("opened").toBool());
        // The role goes while it takes the file in: the box goes, and says so where it is seen.
        const int toldBefore = actions.notices()->rowCount();
        session.show(operating);
        QTRY_VERIFY(!importBox->property("opened").toBool());
        QTRY_COMPARE(actions.notices()->rowCount(), toldBefore + 1);
        QTRY_VERIFY(says(
            window->contentItem(),
            u"Taking the file in was cut off before the server said what came of it. The file may have been taken in all the same: look at the wall before trying again."_s));
        QVERIFY(kindOfTheLastNotice(actions) != u"ok"_s);
        // The server's answer, when it comes, is nobody's: nothing more is said.
        qkvm::core::Taken taken;
        taken.devices = 1;
        files.fileWasTaken(takeAsked.at(0).at(0).toULongLong(), taken);
        QTest::qWait(150);
        QCOMPARE(actions.notices()->rowCount(), toldBefore + 1);
        QVERIFY(!says(window->contentItem(), u"1 device added"_s));

        // A box that can be closed goes where a notice's machine is shown large: export again.
        session.show(signedIn());
        QVERIFY(QMetaObject::invokeMethod(exportBox, "open"));
        QTRY_VERIFY(exportBox->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(&wall, "revealAsked"));
        QTRY_VERIFY(!exportBox->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aFileWithNothingToTakeOffersNoTaking()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        qkvm::ui::FilesView files;
        const QString chosen = m_folder.filePath(u"of-this-wall.json"_s);
        {
            QFile file(chosen);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{\"format\": \"qkvm-export\", \"devices\": []}");
        }
        files.setDoor(doorTo({}, chosen));
        const QSignalSpy readAsked(&files, &qkvm::ui::FilesView::readAsked);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions, &files);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"importBox"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        clickOn(window, theOne(window, u"importChoose"_s));
        QTRY_VERIFY(says(window->contentItem(), u"of-this-wall.json"_s));
        // A plain file: no passphrase is asked for.
        QCOMPARE(seenNamed(window, u"importPassphrase"_s), 0);
        clickOn(window, theOne(window, u"importRead"_s));
        QTRY_COMPARE(readAsked.count(), 1);
        // Everything in it is on this wall already; and it has passwords in the open.
        qkvm::core::FileContents held;
        held.hasSecrets = true;
        qkvm::core::FileDevice here;
        here.name = u"NAS"_s;
        here.host = u"192.168.1.22"_s;
        held.devices = QList<qkvm::core::FileDevice>{here};
        files.fileWasRead(readAsked.at(0).at(0).toULongLong(), held);
        QTRY_VERIFY(says(window->contentItem(), u"KVMs and servers: 0 to add"_s));
        QCOMPARE(seenNamed(window, u"importPlainSecrets"_s), 1);
        QVERIFY(!theOne(window, u"importPart-devices"_s)->isEnabled());
        QVERIFY(!theOne(window, u"importPart-devices"_s)->property("checked").toBool());
        // Nothing can be taken: there is no button for it, and none for reading it again.
        QCOMPARE(seenNamed(window, u"importTake"_s), 0);
        QCOMPARE(seenNamed(window, u"importRead"_s), 0);
        QCOMPARE(seenNamed(window, u"importNothing"_s), 0);

        // A file with no part at all says so.
        clickOn(window, theOne(window, u"importChoose"_s));
        QTRY_COMPARE(seenNamed(window, u"importRead"_s), 1);
        // (Read off the disk beside the window first, 1-F2: until then its button is there and cannot be pressed. Its
        // name is said already, the one before's, so nothing else tells when that is done.)
        QTRY_VERIFY(theOne(window, u"importRead"_s)->isEnabled());
        clickOn(window, theOne(window, u"importRead"_s));
        QTRY_COMPARE(readAsked.count(), 2);
        files.fileWasRead(readAsked.at(1).at(0).toULongLong(), qkvm::core::FileContents{});
        QTRY_COMPARE(seenNamed(window, u"importNothing"_s), 1);
        QVERIFY(says(window->contentItem(), u"There is nothing in this file to take in."_s));
        QCOMPARE(seenNamed(window, u"importPlainSecrets"_s), 0);
        QCOMPARE(seenNamed(window, u"importTake"_s), 0);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxesOfAFileFitTheSmallestWindow()
    {
        // The smallest window the program has is lower than what the boxes hold: the buttons stay
        // in it, what is above them scrolls, and a mark at its edge says that there is more.
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        qkvm::ui::FilesView files;
        const QString chosen = m_folder.filePath(u"long.qkvm"_s);
        {
            QFile file(chosen);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{\"format\": \"qkvm-export\", \"sealed\": {}}");
        }
        files.setDoor(doorTo(m_folder.filePath(u"small.json"_s), chosen));
        const QSignalSpy exportAsked(&files, &qkvm::ui::FilesView::exportAsked);
        const QSignalSpy readAsked(&files, &qkvm::ui::FilesView::readAsked);
        const QSignalSpy takeAsked(&files, &qkvm::ui::FilesView::takeAsked);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions, &files);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        window->resize(window->minimumWidth(), window->minimumHeight());
        QTRY_COMPARE(window->height(), 400);
        const auto isInTheWindow = [&](const QString& name) {
            const QQuickItem* item = theOne(window, name);
            if (item == nullptr) {
                return false;
            }
            const QRectF place = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
            return QRectF(0, 0, window->width(), window->height()).contains(place);
        };

        // Whether a box lies wholly in the window, from its upper edge to its lower one.
        const auto fitsTheWindow = [&](const QObject* box) {
            const qreal top = box->property("y").toReal();
            return top >= 0 && top + box->property("height").toReal() <= window->height();
        };
        // Whether one thing lies wholly within what another shows of itself.
        const auto isSeenWithin = [&](const QString& name, const QString& around) {
            const QQuickItem* item = theOne(window, name);
            const QQuickItem* frame = theOne(window, around);
            if (item == nullptr || frame == nullptr) {
                return false;
            }
            return frame->mapRectToScene(QRectF(0, 0, frame->width(), frame->height()))
                .adjusted(-1, -1, 1, 1)
                .contains(item->mapRectToScene(QRectF(0, 0, item->width(), item->height())));
        };

        QObject* exportBox = window->findChild<QObject*>(u"exportBox"_s);
        QVERIFY(QMetaObject::invokeMethod(exportBox, "open"));
        QTRY_VERIFY(exportBox->property("opened").toBool());
        QTRY_VERIFY(isInTheWindow(u"exportSave"_s));
        QVERIFY(isInTheWindow(u"exportCancel"_s));
        QVERIFY(isInTheWindow(u"closeBox"_s));
        QTRY_VERIFY(fitsTheWindow(exportBox));
        QCOMPARE(seenNamed(window, u"exportScrollMark"_s), 1);
        // The line the keyboard is in is seen. The password's lies below what the box shows at
        // first: gone to with Enter from the passphrase's, it is scrolled to.
        QTRY_VERIFY(isSeenWithin(u"exportPassphrase"_s, u"exportAsked"_s));
        QVERIFY(!isSeenWithin(u"exportPassword"_s, u"exportAsked"_s));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(isSeenWithin(u"exportPassword"_s, u"exportAsked"_s));
        // And stays seen when something said to be wrong takes room from above the buttons.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(seenNamed(window, u"exportProblem"_s), 1);
        QTRY_VERIFY(isSeenWithin(u"exportPassword"_s, u"exportAsked"_s));
        QVERIFY(isInTheWindow(u"exportSave"_s));
        QTRY_VERIFY(fitsTheWindow(exportBox));
        // Also where it is as long as the server's sentences get: four lines of it.
        type(window, u"my own"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(exportAsked.count(), 1);
        const std::string long4 =
            "The saved passwords are locked just now, and the file cannot be made while they are. Sign in again, "
            "wait until the wall shows its machines, and try once more. If it happens again, qKVM's log says why "
            "they could not be opened, and what was tried before that.";
        files.exported(exportAsked.at(0).at(0).toULongLong(), qkvm::base::Error{"locked", long4});
        QTRY_VERIFY(theOne(window, u"exportProblem"_s)->height() > 60);
        // (Looked at once the box has come to rest: asked at once, it says where it lay before.)
        QTest::qWait(300);
        QVERIFY(fitsTheWindow(exportBox));
        QVERIFY(isInTheWindow(u"exportSave"_s));
        QVERIFY(isInTheWindow(u"exportProblem"_s));
        keepPictureOf(window, u"export-small"_s);
        clickOn(window, theOne(window, u"exportCancel"_s));
        QTRY_VERIFY(!exportBox->property("opened").toBool());

        // The import box with a long file in it, a passphrase asked for and something wrong.
        QObject* importBox = window->findChild<QObject*>(u"importBox"_s);
        QVERIFY(QMetaObject::invokeMethod(importBox, "open"));
        QTRY_VERIFY(importBox->property("opened").toBool());
        // (Nothing to scroll yet: no mark.)
        QCOMPARE(seenNamed(window, u"importScrollMark"_s), 0);
        clickOn(window, theOne(window, u"importChoose"_s));
        QTRY_COMPARE(seenNamed(window, u"importPassphrase"_s), 1);
        clickOn(window, theOne(window, u"importRead"_s));
        QTRY_COMPARE(readAsked.count(), 1);
        qkvm::core::FileContents held = aFileOfAnotherWall();
        for (int number = 0; number < 40; ++number) {
            qkvm::core::FileDevice more;
            more.name = u"Machine %1"_s.arg(number);
            more.host = u"192.168.1.%1"_s.arg(100 + number);
            more.isNew = true;
            held.devices->append(more);
        }
        files.fileWasRead(readAsked.at(0).at(0).toULongLong(), held);
        QTRY_COMPARE(seenNamed(window, u"importTake"_s), 1);
        QTRY_VERIFY(isInTheWindow(u"importTake"_s));
        QVERIFY(isInTheWindow(u"importCancel"_s));
        QTRY_COMPARE(seenNamed(window, u"importScrollMark"_s), 1);
        QTRY_VERIFY(fitsTheWindow(importBox));
        // With something said to be wrong in it as well, two lines of it: the buttons are still
        // there, and the box is in the window from top to bottom.
        clickOn(window, theOne(window, u"importTake"_s));
        QTRY_COMPARE(takeAsked.count(), 1);
        files.fileWasTaken(takeAsked.at(0).at(0).toULongLong(),
                           qkvm::base::Error{"locked", "The saved passwords are locked just now, and nothing was "
                                                       "taken in. Sign in again and try once more."});
        QTRY_COMPARE(seenNamed(window, u"importProblem"_s), 1);
        QTRY_VERIFY(theOne(window, u"importProblem"_s)->height() > 25);
        QTest::qWait(300);
        QVERIFY(isInTheWindow(u"importTake"_s));
        QVERIFY(fitsTheWindow(importBox));
        QVERIFY(isInTheWindow(u"importProblem"_s));
        QVERIFY(isInTheWindow(u"importPassphrase"_s));
        keepPictureOf(window, u"import-small"_s);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whoeverLeavesTheWallHasNoBoxOfAFileLeftOpen()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        qkvm::ui::FilesView files;
        const QString chosen = m_folder.filePath(u"left-behind.json"_s);
        {
            QFile file(chosen);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{\"format\": \"qkvm-export\", \"sealed\": {}}");
        }
        files.setDoor(doorTo(m_folder.filePath(u"never.qkvm"_s), chosen));
        const QSignalSpy asked(&files, &qkvm::ui::FilesView::exportAsked);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions, &files);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        qkvm::ui::SessionView::Shown signedOut;
        signedOut.stage = u"signIn"_s;
        signedOut.address = u"192.168.1.10:8787"_s;

        // The export box, with a passphrase and a password typed into it, and a file asked for.
        QObject* exportBox = window->findChild<QObject*>(u"exportBox"_s);
        QVERIFY(QMetaObject::invokeMethod(exportBox, "open"));
        QTRY_VERIFY(exportBox->property("opened").toBool());
        clickOn(window, theOne(window, u"exportPassphrase"_s));
        type(window, u"a passphrase of mine"_s);
        clickOn(window, theOne(window, u"exportPassword"_s));
        type(window, u"my own"_s);
        clickOn(window, theOne(window, u"exportSave"_s));
        QTRY_COMPARE(asked.count(), 1);
        // The server ends the session, or somebody signs out in another window.
        session.show(signedOut);
        QTRY_VERIFY(!exportBox->property("opened").toBool());
        QTRY_VERIFY(!files.isBusy());
        // Whoever signs in after that finds nothing in it of what was typed.
        session.show(signedIn());
        QVERIFY(QMetaObject::invokeMethod(exportBox, "open"));
        QTRY_VERIFY(exportBox->property("opened").toBool());
        QCOMPARE(theOne(window, u"exportPassphrase"_s)->property("text").toString(), QString());
        QCOMPARE(theOne(window, u"exportPassword"_s)->property("text").toString(), QString());
        clickOn(window, theOne(window, u"exportCancel"_s));
        QTRY_VERIFY(!exportBox->property("opened").toBool());

        // The import box, with a file chosen and its passphrase typed.
        QObject* importBox = window->findChild<QObject*>(u"importBox"_s);
        QVERIFY(QMetaObject::invokeMethod(importBox, "open"));
        QTRY_VERIFY(importBox->property("opened").toBool());
        clickOn(window, theOne(window, u"importChoose"_s));
        QTRY_COMPARE(seenNamed(window, u"importPassphrase"_s), 1);
        clickOn(window, theOne(window, u"importPassphrase"_s));
        type(window, u"of the file"_s);
        // Also while it is being taken in, when the box cannot be closed by hand.
        const QSignalSpy readAsked(&files, &qkvm::ui::FilesView::readAsked);
        clickOn(window, theOne(window, u"importRead"_s));
        QTRY_COMPARE(readAsked.count(), 1);
        files.fileWasRead(readAsked.at(0).at(0).toULongLong(), aFileOfAnotherWall());
        QTRY_COMPARE(seenNamed(window, u"importTake"_s), 1);
        clickOn(window, theOne(window, u"importTake"_s));
        QTRY_VERIFY(files.isTaking());
        session.show(signedOut);
        QTRY_VERIFY(!importBox->property("opened").toBool());
        QTRY_COMPARE(files.fileName(), QString());
        QVERIFY(!files.isBusy());
        session.show(signedIn());
        QVERIFY(QMetaObject::invokeMethod(importBox, "open"));
        QTRY_VERIFY(importBox->property("opened").toBool());
        QCOMPARE(theOne(window, u"importPassphrase"_s)->property("text").toString(), QString());
        QCOMPARE(theOne(window, u"importFileName"_s)->property("text").toString(), QString());
        clickOn(window, theOne(window, u"importCancel"_s));
        QTRY_VERIFY(!importBox->property("opened").toBool());

        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aQuestionAboutSeveralNamesThemAndTakesATickAndAPace()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* question = window->findChild<QObject*>(u"question"_s);
        QVERIFY(question != nullptr);
        const QSignalSpy answered(&actions, &qkvm::ui::ActionsView::answered);
        const qkvm::ui::Menu menu = menuOfSeveral();
        QVERIFY(menu.row(u"power:atx_power_long"_s) != nullptr);
        QVERIFY(menu.row(u"keys:ShiftLeft"_s) != nullptr);
        const QVariantMap hold = qkvm::ui::shown(*menu.row(u"power:atx_power_long"_s)->ask, severalMachines());
        const QVariantMap wake = qkvm::ui::shown(*menu.row(u"keys:ShiftLeft"_s)->ask, severalMachines());

        actions.showQuestion(hold);
        QTRY_VERIFY(question->property("opened").toBool());
        // What, and to whom: each machine with where it is and how it is.
        QTRY_COMPARE(seenNamed(window, u"questionTarget"_s), 3);
        for (const QString& text :
             {u"Hold power button on 3 KVMs?"_s, u"A long press cuts the power. Unsaved work is lost."_s, u"NAS"_s,
              u"192.168.1.22"_s, u"Online"_s, u"Build box"_s, u"Offline"_s, u"Rack server"_s, u"Powered off"_s,
              u"In the order shown"_s, u"Cancel"_s}) {
            QVERIFY2(saying(window->contentItem(), text) != nullptr, qPrintable(text));
        }
        // Each with its dot, in the colour it is handed.
        const QObject* colours = engine.singletonInstance<QObject*>("Qkvm", "Theme");
        QVERIFY(colours != nullptr);
        QList<const QQuickItem*> targets;
        named(window->contentItem(), u"questionTarget"_s, targets);
        QStringList dots;
        for (const QQuickItem* target : std::as_const(targets)) {
            const QList<QQuickItem*> parts = target->childItems();
            const auto dot = std::ranges::find_if(
                parts, [](const QQuickItem* one) { return one->property("radius").toReal() == 4.0; });
            QVERIFY(dot != parts.end());
            dots.append((*dot)->property("color").value<QColor>().name());
        }
        const auto colour = [&](const char* name) { return colours->property(name).value<QColor>().name(); };
        QCOMPARE(dots, (QStringList{colour("ok"), colour("bad"), colour("warn")}));
        const QQuickItem* yes = theOne(window, u"questionYes"_s);
        const QQuickItem* tick = theOne(window, u"questionTick"_s);
        const QQuickItem* pace = theOne(window, u"questionPace"_s);
        QVERIFY(yes != nullptr);
        QVERIFY(tick != nullptr);
        QVERIFY(pace != nullptr);
        QVERIFY(says(yes, u"Run on 3 KVMs"_s));
        QVERIFY(says(tick, u"Yes, do this on all 3 machines"_s));
        // A few at a time, unless something else is chosen.
        QVERIFY(says(pace, u"A few at a time"_s));
        // The yes is not to be had before the tick.
        QVERIFY(!yes->isEnabled());
        clickOn(window, yes);
        QTest::qWait(100);
        QCOMPARE(answered.count(), 0);
        keepPictureOf(window, u"question-several"_s);
        clickOn(window, tick);
        QTRY_VERIFY(yes->isEnabled());
        keepPictureOf(window, u"question-several-ticked"_s);
        clickOn(window, yes);
        QTRY_COMPARE(answered.count(), 1);
        QCOMPARE(answered[0], (QVariantList{true, -1, true}));
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());

        // The next question is answered for itself: nothing is ticked, and nothing chosen.
        actions.showQuestion(hold);
        QTRY_VERIFY(question->property("opened").toBool());
        QTRY_VERIFY(theOne(window, u"questionYes"_s) != nullptr && !theOne(window, u"questionYes"_s)->isEnabled());
        // One after the other, half a minute apart: from the list, which opens under its button.
        clickOn(window, theOne(window, u"questionPace"_s));
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 5);
        const QQuickItem* halfAMinute = saying(window->contentItem(), u"One after the other, 30 seconds apart"_s);
        QVERIFY(halfAMinute != nullptr);
        // Each of them can be read to its end.
        QTRY_VERIFY(choicesCanBeRead(window));
        keepPictureOf(window, u"question-several-pace"_s);
        clickOn(window, halfAMinute);
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 0);
        QTRY_VERIFY(says(theOne(window, u"questionPace"_s), u"One after the other, 30 seconds apart"_s));
        // The keyboard is back at the list's button, in the box: not at a card of the wall that
        // lies under the list, where Enter would enlarge a machine behind the question.
        QTRY_VERIFY(theOne(window, u"questionPace"_s)->hasActiveFocus());
        // The tick with the keyboard.
        QVERIFY(tabTo(window->contentItem(), u"questionTick"_s));
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(theOne(window, u"questionYes"_s)->isEnabled());
        clickOn(window, theOne(window, u"questionYes"_s));
        QTRY_COMPARE(answered.count(), 2);
        QCOMPARE(answered[1], (QVariantList{true, 30, true}));
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());

        // Esc is a no, ticked or not.
        actions.showQuestion(hold);
        QTRY_VERIFY(question->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(answered.count(), 3);
        QCOMPARE(answered[2][0].toBool(), false);
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());

        // What harms nobody takes no tick: the yes is to be had at once.
        actions.showQuestion(wake);
        QTRY_VERIFY(question->property("opened").toBool());
        QTRY_COMPARE(seenNamed(window, u"questionTarget"_s), 3);
        QCOMPARE(seenNamed(window, u"questionTick"_s), 0);
        QVERIFY(theOne(window, u"questionYes"_s) != nullptr);
        QVERIFY(theOne(window, u"questionYes"_s)->isEnabled());
        clickOn(window, theOne(window, u"questionYes"_s));
        QTRY_COMPARE(answered.count(), 4);
        QCOMPARE(answered[3], (QVariantList{true, -1, false}));
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());

        // About one machine nobody is listed, nothing is ticked, and no pace is asked for.
        actions.showQuestion(aQuestion());
        QTRY_VERIFY(question->property("opened").toBool());
        QTRY_VERIFY(saying(window->contentItem(), u"Hold power button on NAS?"_s) != nullptr);
        QCOMPARE(seenNamed(window, u"questionTargets"_s), 0);
        QCOMPARE(seenNamed(window, u"questionTarget"_s), 0);
        QCOMPARE(seenNamed(window, u"questionTick"_s), 0);
        QCOMPARE(seenNamed(window, u"questionPace"_s), 0);
        QVERIFY(theOne(window, u"questionYes"_s)->isEnabled());
        actions.showQuestion({});
        QTRY_VERIFY(!question->property("opened").toBool());

        // Many machines, in the smallest window there is: the list of them scrolls, and the box
        // with its yes and its no stays whole inside the window.
        QList<qkvm::ui::Target> many;
        QList<qkvm::ui::MenuOf> ofMany;
        for (int number = 1; number <= 40; ++number) {
            many.append({u"Node %1"_s.arg(number), u"192.168.1.%1"_s.arg(100 + number), u"online"_s, u"Online"_s});
            qkvm::ui::MenuOf one;
            one.machine.id = u"n%1"_s.arg(number);
            one.machine.name = many.constLast().name;
            qkvm::core::Status status;
            status.state = u"online"_s;
            status.powerIsKnown = true;
            one.status = status;
            ofMany.append(one);
        }
        const qkvm::ui::Menu menuOfMany = qkvm::ui::menuForSeveral(ofMany);
        QVERIFY(menuOfMany.row(u"power:atx_power_long"_s) != nullptr);
        window->setWidth(window->minimumWidth());
        window->setHeight(window->minimumHeight());
        actions.showQuestion(qkvm::ui::shown(*menuOfMany.row(u"power:atx_power_long"_s)->ask, many));
        QTRY_VERIFY(question->property("opened").toBool());
        QTRY_VERIFY(theOne(window, u"questionYes"_s) != nullptr);
        QTRY_VERIFY(isInside(window, theOne(window, u"questionYes"_s)));
        QVERIFY(isInside(window, theOne(window, u"questionNo"_s)));
        QVERIFY(isInside(window, theOne(window, u"questionText"_s)));
        QVERIFY(isInside(window, theOne(window, u"questionTick"_s)));
        QVERIFY(says(theOne(window, u"questionYes"_s), u"Run on 40 KVMs"_s));
        // (Not all forty are made for a list that shows a few.)
        QVERIFY(seenNamed(window, u"questionTarget"_s) >= 2);
        keepPictureOf(window, u"question-several-small"_s);
        // The list of how to go about it has no room under its button here: it is inside the window
        // all the same, with all it offers.
        clickOn(window, theOne(window, u"questionPace"_s));
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 5);
        QTRY_VERIFY(choicesCanBeRead(window));
        keepPictureOf(window, u"question-several-small-pace"_s);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 0);
        QVERIFY(question->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // What a line of a form is for is written above it as the page writes it (its `.field > span`):
    // as it is spelled, in the text's colour and size, a little heavier. Not in small grey capitals,
    // which made "Address of your qKVM" read "ADDRESS OF YOUR QKVM". In both themes, for a line and
    // for a box of several lines.
    void aLineOfAFormSaysWhatItIsForAsThePageWritesIt()
    {
        for (const Qt::ColorScheme scheme : {Qt::ColorScheme::Dark, Qt::ColorScheme::Light}) {
            qkvm::ui::AboutModel about;
            qkvm::ui::WallView wall;
            wall.machines()->setTiles(qkvm::ui::pretendWall());
            qkvm::ui::SessionView session;
            qkvm::ui::ActionsView actions;
            actions.setAllowed(true);
            QQmlApplicationEngine engine;
            QQuickWindow* window = load(engine, about, session, wall, &actions);
            QVERIFY(window != nullptr);
            auto* colours = engine.singletonInstance<QObject*>("Qkvm", "Theme");
            QVERIFY(colours != nullptr);
            QVERIFY(colours->setProperty("scheme", static_cast<int>(scheme)));
            QVERIFY(bringUp(window));
            const QColor text = colours->property("text").value<QColor>();
            const auto asThePageWritesIt = [&](const QQuickItem* label) {
                if (label == nullptr) {
                    return QString(u"no such line"_s);
                }
                const QFont font = label->property("font").value<QFont>();
                const QColor colour = label->property("color").value<QColor>();
                if (font.capitalization() != QFont::MixedCase || !qFuzzyIsNull(font.letterSpacing()) ||
                    font.pixelSize() != 13 || font.weight() != QFont::Medium || colour != text) {
                    return u"capitals %1, spaced %2, %3 px, weight %4, %5"_s.arg(font.capitalization())
                        .arg(font.letterSpacing())
                        .arg(font.pixelSize())
                        .arg(font.weight())
                        .arg(colour.name());
                }
                return QString();
            };

            // What is typed in, or a box's sentence, stands 6 px under what it is for, as on the page.
            const auto gapUnder = [](const QQuickItem* label) {
                const QList<QQuickItem*> beside = label->parentItem()->childItems();
                for (qsizetype at = 0; at + 1 < beside.size(); ++at) {
                    if (beside.at(at) == label) {
                        return beside.at(at + 1)->y() - (label->y() + label->height());
                    }
                }
                return -1.0;
            };

            // A line: which qKVM, before anybody is signed in.
            QCOMPARE(asThePageWritesIt(saying(window->contentItem(), u"Address of your qKVM"_s)), QString());
            QCOMPARE(gapUnder(saying(window->contentItem(), u"Address of your qKVM"_s)), 6.0);

            // A box of several lines: the text to be typed on a machine.
            session.show(signedIn());
            QObject* box = window->findChild<QObject*>(u"typeText"_s);
            QVERIFY(box != nullptr);
            actions.showForm({{u"kind"_s, u"text"_s}, {u"machine"_s, u"NAS"_s}, {u"problem"_s, QString()}});
            QTRY_VERIFY(box->property("opened").toBool());
            QCOMPARE(asThePageWritesIt(saying(box->property("contentItem").value<QQuickItem*>(), u"Text"_s)),
                     QString());
            QCOMPARE(gapUnder(saying(box->property("contentItem").value<QQuickItem*>(), u"Text"_s)), 6.0);
            QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
        }
    }

    void whatIsTypedIntoALineThatHidesItIsShownWhileItsEyeIsOpenAndNoLongerOnceItIsSent()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy asked(&m_adding, &qkvm::ui::AddKvmView::addAsked);
        const auto* button = window->findChild<QQuickItem*>(u"addButton"_s);
        QVERIFY(button != nullptr);
        clickOn(window, button);
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QTRY_VERIFY(box->property("opened").toBool());
        const auto* address = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        const auto* password = window->findChild<QQuickItem*>(u"kvmPassword"_s);
        const auto* close = window->findChild<QQuickItem*>(u"kvmClose"_s);
        QVERIFY(address != nullptr && password != nullptr && close != nullptr);

        // The line for the password has an eye; a line that hides nothing has none to be seen.
        const auto* eye = password->findChild<QQuickItem*>(u"eye"_s);
        const auto* line = password->findChild<QQuickItem*>(u"line"_s);
        const auto* noEye = address->findChild<QQuickItem*>(u"eye"_s);
        QVERIFY2(eye != nullptr && line != nullptr, "the line for the password has no eye");
        QVERIFY(eye->isVisible());
        QVERIFY(noEye != nullptr);
        QVERIFY(!noEye->isVisible());
        QCOMPARE(eye->property("focusPolicy").toInt(), static_cast<int>(Qt::NoFocus));

        // What is typed there is not read off the screen.
        type(window, u"192.168.1.20"_s);
        QTest::keyClick(window, Qt::Key_Return);
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        const auto drawn = [line] { return line->property("displayText").toString(); };
        QVERIFY(drawn() != u"a password"_s);
        QCOMPARE(drawn().size(), 10);
        // The eye is pressed: it is, and the keyboard is still in that line.
        clickOn(window, eye);
        QVERIFY(password->property("shown").toBool());
        QCOMPARE(drawn(), u"a password"_s);
        type(window, u"!"_s);
        QCOMPARE(drawn(), u"a password!"_s);
        keepPictureOf(window, u"add-kvm-password-shown"_s);
        // Pressed again: hidden.
        clickOn(window, eye);
        QVERIFY(!password->property("shown").toBool());
        QVERIFY(drawn() != u"a password!"_s);

        // On show, and sent: it is on show no longer, as on the page. What was typed went as it
        // was typed.
        clickOn(window, eye);
        QCOMPARE(drawn(), u"a password!"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(asked.count(), 1);
        QCOMPARE(asked[0][2].toString(), u"a password!"_s);
        QVERIFY(!password->property("shown").toBool());
        QVERIFY(drawn() != u"a password!"_s);

        // On show, and the box is left: when it is opened again, nothing is on show.
        clickOn(window, eye);
        QVERIFY(password->property("shown").toBool());
        clickOn(window, close);
        QTRY_VERIFY(!box->property("opened").toBool());
        QTRY_VERIFY(!password->property("shown").toBool());
    }

    void atThisPcsOwnWallTheAccountLeadsToAServer()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy anotherServerAsked(&session, &qkvm::ui::SessionView::anotherServerAsked);
        const QSignalSpy signOutAsked(&session, &qkvm::ui::SessionView::signOutAsked);

        QObject* menu = window->findChild<QObject*>(u"accountMenu"_s);
        const QQuickItem* button = theOne(window, u"accountButton"_s);
        QVERIFY(menu != nullptr && button != nullptr);
        clickOn(window, button);
        QTRY_VERIFY(menu->property("opened").toBool());
        // Nobody is signed in to anything: whose the wall is, and nothing of a server's. This PC's
        // wall as a file is not here: it is in the settings, in a section of its own
        // (test_settings_screens.cpp, test_own_files_screens.cpp).
        QCOMPARE(theOneSeen(window, u"accountWho"_s)->property("text").toString(), u"This PC"_s);
        QCOMPARE(
            theOneSeen(window, u"accountWhere"_s)->property("text").toString(),
            u"The KVMs on this wall were added on this PC, which speaks to them itself. No qKVM server is used."_s);
        const auto* signOut = window->findChild<QQuickItem*>(u"signOut"_s);
        const auto* toAServer = window->findChild<QQuickItem*>(u"connectToAServer"_s);
        QVERIFY(signOut != nullptr && toAServer != nullptr);
        QVERIFY(!signOut->isVisible());
        QVERIFY(!says(window->contentItem(), u"Export…"_s));
        QVERIFY(!says(window->contentItem(), u"Import…"_s));
        QVERIFY(toAServer->isVisible());
        keepPictureOf(window, u"account-own-wall"_s);
        clickOn(window, toAServer);
        QCOMPARE(anotherServerAsked.count(), 1);
        QCOMPARE(signOutAsked.count(), 0);
        QTRY_VERIFY(!menu->property("opened").toBool());

        // At a server's wall the same drop has the way out of the account, and not this one.
        session.show(signedIn());
        clickOn(window, button);
        QTRY_VERIFY(menu->property("opened").toBool());
        QTRY_VERIFY(signOut->isVisible());
        QVERIFY(!toAServer->isVisible());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whereAServerIsAskedForThereIsAWayToThisPcsOwnWall()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy ownWallAsked(&session, &qkvm::ui::SessionView::ownWallAsked);
        const QSignalSpy connectAsked(&session, &qkvm::ui::SessionView::connectAsked);

        const auto* way = window->findChild<QQuickItem*>(u"ownWall"_s);
        QVERIFY(way != nullptr);
        QVERIFY(way->isVisible());
        QCOMPARE(way->property("text").toString(), u"This PC's own KVMs"_s);
        clickOn(window, way);
        QCOMPARE(ownWallAsked.count(), 1);
        QCOMPARE(connectAsked.count(), 0);

        // Not while a server is being asked, and not where somebody is asked to sign in to one or
        // to look at its certificate: those have their own way back.
        qkvm::ui::SessionView::Shown shown;
        shown.busy = true;
        session.show(shown);
        QTRY_VERIFY(!way->isEnabled());
        shown.busy = false;
        shown.stage = u"signIn"_s;
        shown.address = u"192.168.1.10:8787"_s;
        session.show(shown);
        QTRY_VERIFY(!way->isVisible());
        shown.stage = u"trust"_s;
        shown.certificate = u"AB:CD"_s;
        session.show(shown);
        QTRY_VERIFY(!way->isVisible());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void beforeAnybodyIsSignedInTheWindowAsksWhichQkvmAndThenWho()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy connectAsked(&session, &qkvm::ui::SessionView::connectAsked);
        const QSignalSpy signInAsked(&session, &qkvm::ui::SessionView::signInAsked);

        // Which QKVM: no bar and no wall yet; the keyboard is in the address's line, and Enter asks.
        const auto* connectScreen = window->findChild<QQuickItem*>(u"connect"_s);
        QVERIFY(connectScreen != nullptr);
        QVERIFY(connectScreen->isVisible());
        QVERIFY(says(window->contentItem(), u"Address of your qKVM"_s));
        QVERIFY(!says(window->contentItem(), u"Nothing to show"_s));
        keepPictureOf(window, u"connect-address"_s);
        // Nothing typed, nothing asked.
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(connectAsked.count(), 0);
        type(window, u"192.168.1.10:8787"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(connectAsked.count(), 1);
        QCOMPARE(connectAsked[0][0].toString(), u"192.168.1.10:8787"_s);

        // While the server is asked, nothing more is; and what went wrong is said under the line.
        qkvm::ui::SessionView::Shown shown;
        shown.busy = true;
        session.show(shown);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(connectAsked.count(), 1);
        shown.busy = false;
        shown.problem = u"Nothing answers at that address."_s;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), u"Nothing answers at that address."_s));
        keepPictureOf(window, u"connect-problem"_s);

        // Who: a server with several accounts and a second step asks for all three, and the window
        // says that what is typed is not encrypted on its way.
        shown = {};
        shown.stage = u"signIn"_s;
        shown.address = u"192.168.1.10:8787"_s;
        shown.asksName = true;
        shown.asksCode = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), u"Sign in to 192.168.1.10:8787"_s));
        QVERIFY(says(window->contentItem(), u"User name"_s));
        QVERIFY(says(window->contentItem(), u"Password"_s));
        QVERIFY(says(window->contentItem(), u"Code from your authenticator app"_s));
        QVERIFY(!says(window->contentItem(), u"Address of your qKVM"_s));
        const auto* warning = window->findChild<QQuickItem*>(u"notEncrypted"_s);
        QVERIFY(warning != nullptr);
        QVERIFY(warning->isVisible());
        // Nothing is known of its certificate; and where it was revoked, that is said before a password goes there.
        const auto* revoked = window->findChild<QQuickItem*>(u"certificateRevoked"_s);
        QVERIFY(revoked != nullptr);
        QVERIFY(!revoked->isVisible());
        keepPictureOf(window, u"connect-sign-in"_s);
        qkvm::ui::SessionView::Shown withARevokedOne = shown;
        withARevokedOne.encrypted = true;
        withARevokedOne.certificateRevoked = true;
        session.show(withARevokedOne);
        QTRY_VERIFY(revoked->isVisible());
        QVERIFY(!warning->isVisible());
        keepPictureOf(window, u"connect-certificate-revoked"_s);
        session.show(shown);
        QTRY_VERIFY(!revoked->isVisible());
        // The keyboard is in the name's line; Enter there goes on to the password, Enter there signs in.
        type(window, u"anna"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(signInAsked.count(), 0);
        type(window, u"a password"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(signInAsked.count(), 1);
        QCOMPARE(signInAsked[0][0].toString(), u"anna"_s);
        QCOMPARE(signInAsked[0][1].toString(), u"a password"_s);
        QCOMPARE(signInAsked[0][2].toString(), QString());
        // A program on one's own PC stays signed in unless its box is cleared.
        QVERIFY(says(window->contentItem(), u"Keep this PC signed in for 30 days"_s));
        QCOMPARE(signInAsked[0][3].toBool(), true);
        auto* keep = window->findChild<QQuickItem*>(u"keep"_s);
        QVERIFY(keep != nullptr);
        QVERIFY(keep->setProperty("checked", false));
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(signInAsked.count(), 2);
        QCOMPARE(signInAsked[1][3].toBool(), false);

        // To a server spoken to with https nothing is said about encryption.
        shown.encrypted = true;
        session.show(shown);
        QTRY_VERIFY(!warning->isVisible());

        // Signed in: the wall, and nothing of the asking is left on the screen.
        session.show(signedIn());
        QTRY_VERIFY(!connectScreen->isVisible());
        QVERIFY(says(window->contentItem(), u"Nothing to show"_s));
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aQkvmThatWasRestartedLockedSaysSoAboveWhereSomebodySignsIn()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"signIn"_s;
        shown.address = u"192.168.1.10:8787"_s;
        shown.encrypted = true;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QString sentence =
            u"This qKVM was restarted locked, and reaches no machine until somebody has signed in."_s;
        const auto* locked = window->findChild<QQuickItem*>(u"locked"_s);
        const auto* password = window->findChild<QQuickItem*>(u"password"_s);
        QVERIFY(locked != nullptr && password != nullptr);
        // A QKVM that says nothing of the kind: nothing is said of it here.
        QVERIFY(!locked->isVisible());
        QVERIFY(!says(window->contentItem(), sentence));

        // One that was restarted locked: said above the lines that are typed into, in the colour
        // of what is told beside the matter (the dark one or the light one), not as a mistake.
        shown.locked = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), sentence));
        QVERIFY(locked->mapToScene(QPointF(0, locked->height())).y() <= password->mapToScene(QPointF(0, 0)).y());
        const QColor colour = locked->property("color").value<QColor>();
        QVERIFY2(colour == QColor(0x94, 0xa3, 0xb8) || colour == QColor(0x64, 0x74, 0x8b), qPrintable(colour.name()));
        keepPictureOf(window, u"connect-sign-in-locked"_s);
        // The keyboard is where the password is typed, as ever.
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);

        // Only where somebody signs in: not where a server is named, and not on the wall.
        shown.stage = u"address"_s;
        session.show(shown);
        QTRY_VERIFY(!locked->isVisible());
        shown = signedIn();
        shown.locked = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), u"Nothing to show"_s));
        QVERIFY(!says(window->contentItem(), sentence));
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // (0.4.0, B4; 0.5.0) Somebody whom the qKVM signs in through its identity provider has no password there, and the
    // wall counts such a try as a wrong one: where the browser is not offered, what can be done is said under the
    // password before anybody tries, of a qKVM before 0.5.0 and of one that is locked. The password goes on as ever.
    void whereTheBrowserIsNotOfferedItIsSaidWhatAnAccountOfTheIdentityProviderCanDo()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"address"_s;
        shown.address = u"192.168.1.10:8787"_s;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy signInAsked(&session, &qkvm::ui::SessionView::signInAsked);
        const QString older = u"An account that signs in through an identity provider cannot sign in here yet: this "
                              u"qKVM is older than 0.5.0. Update it, or ask an admin of it for an account with a "
                              u"password."_s;
        const QString locked = u"An account that signs in through an identity provider can sign in here once somebody "
                               u"has signed in with a password."_s;
        const auto* note = window->findChild<QQuickItem*>(u"providerAccounts"_s);
        const auto* password = window->findChild<QQuickItem*>(u"password"_s);
        const auto* browser = window->findChild<QQuickItem*>(u"signInInBrowser"_s);
        QVERIFY(note != nullptr && password != nullptr && browser != nullptr);
        QVERIFY(!note->isVisible());

        shown.stage = u"signIn"_s;
        shown.encrypted = true;
        shown.locked = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), locked));
        QVERIFY(!browser->isVisible());
        shown.locked = false;
        // At an address no browser opens: why it is not offered, where it would be, and nothing else of it.
        shown.browserNotHere = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(),
                         u"Signing in in your browser is not offered at this address: no browser opens one that names "
                         u"a network adapter (%)."_s));
        QVERIFY(!note->isVisible() && !browser->isVisible());
        shown.browserNotHere = false;
        shown.browserUnknown = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), older));
        QVERIFY(!says(window->contentItem(), locked));
        QVERIFY(note->isVisible() && !browser->isVisible());
        // (Under the password once the column has put what it shows now in place, at its next polish: at once, the
        // note was still where it was hidden, in one run.)
        QTRY_VERIFY(note->mapToScene(QPointF(0, 0)).y() >= password->mapToScene(QPointF(0, password->height())).y());
        const QColor colour = note->property("color").value<QColor>();
        QVERIFY2(colour == QColor(0x94, 0xa3, 0xb8) || colour == QColor(0x64, 0x74, 0x8b), qPrintable(colour.name()));
        keepPictureOf(window, u"connect-sign-in-provider"_s);
        type(window, u"a password"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(signInAsked.count(), 1);
        // Refused as a wrong password is: the sentence stays, and nothing is sent again.
        shown.problem = u"Wrong user name or password"_s;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), u"Wrong user name or password"_s));
        QVERIFY(says(window->contentItem(), older));
        QTest::qWait(100);
        QCOMPARE(signInAsked.count(), 1);

        session.show(signedIn());
        QTRY_VERIFY(says(window->contentItem(), u"Nothing to show"_s));
        QVERIFY(!says(window->contentItem(), older));
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // (0.5.0) Where the qKVM takes a sign-in in the browser, it stands above the password, as the page has its identity
    // provider's; a password is typed and sent as before, and nothing is begun without a press.
    void theBrowserIsOfferedAboveThePassword()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"signIn"_s;
        shown.address = u"192.168.1.10:8787"_s;
        shown.encrypted = true;
        shown.browserOffered = true;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy signInAsked(&session, &qkvm::ui::SessionView::signInAsked);
        const QSignalSpy browserAsked(&session, &qkvm::ui::SessionView::browserSignInAsked);
        auto* browser = window->findChild<QQuickItem*>(u"signInInBrowser"_s);
        const auto* password = window->findChild<QQuickItem*>(u"password"_s);
        const auto* note = window->findChild<QQuickItem*>(u"providerAccounts"_s);
        QVERIFY(browser != nullptr && password != nullptr && note != nullptr);
        QTRY_VERIFY(browser->isVisible());
        QCOMPARE(browser->property("text").toString(), u"Sign in in your browser"_s);
        QVERIFY(says(window->contentItem(), u"or with a password of this wall"_s));
        QVERIFY(!note->isVisible());
        QTRY_VERIFY(password->mapToScene(QPointF(0, 0)).y() >= browser->mapToScene(QPointF(0, browser->height())).y());
        keepPictureOf(window, u"connect-sign-in-browser"_s);

        // The keyboard is at the password, as ever.
        type(window, u"a password"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(signInAsked.count(), 1);
        QCOMPARE(browserAsked.count(), 0);
        clickOn(window, browser);
        QCOMPARE(browserAsked.count(), 1);
        QCOMPARE(browserAsked[0][0].toBool(), true);
        auto* keep = window->findChild<QQuickItem*>(u"keep"_s);
        QVERIFY(keep != nullptr && keep->setProperty("checked", false));
        clickOn(window, browser);
        QCOMPARE(browserAsked.count(), 2);
        QCOMPARE(browserAsked[1][0].toBool(), false);
        shown.busy = true;
        session.show(shown);
        QTRY_VERIFY(!browser->isEnabled());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // In a window lower than the card of the start page, the card stays inside it: its buttons hold their place, and
    // what is above them scrolls, by the wheel, and to the line the keyboard is at and to what went wrong. (Until 0.5.0
    // it went out over both ends of the window, its buttons with it.) Where there is room for all of it, nothing
    // scrolls.
    void theStartPagesCardScrollsWhereTheWindowIsLowerThanIt()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"signIn"_s;
        shown.address = u"192.168.1.10:8787"_s;
        shown.locked = true;
        shown.browserOffered = true;
        shown.asksName = true;
        shown.asksCode = true;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        window->resize(window->minimumWidth(), window->minimumHeight());
        QVERIFY(bringUp(window));
        QTRY_COMPARE(window->size(), QSize(640, 400));

        // What can be seen of a thing: what no part it stands in cuts off, and the window does not.
        const auto seenOf = [&](const QQuickItem* item) {
            QRectF left = item->mapRectToScene(QRectF(QPointF(0, 0), item->size()));
            for (const QQuickItem* over = item->parentItem(); over != nullptr; over = over->parentItem()) {
                if (over->clip()) {
                    left &= over->mapRectToScene(QRectF(QPointF(0, 0), over->size()));
                }
            }
            return left & QRectF(QPointF(0, 0), QSizeF(window->size()));
        };
        const auto whole = [&](const QQuickItem* item) {
            const QRectF seen = seenOf(item);
            return item->isVisible() && seen.height() > item->height() - 0.5 && seen.width() > item->width() - 0.5;
        };
        const auto buttonThatSays = [&](const QString& text) {
            const QQuickItem* words = saying(window->contentItem(), text);
            while (words != nullptr && !words->inherits("QQuickAbstractButton")) {
                words = words->parentItem();
            }
            return words;
        };
        // The wheel, a notch at a time, until something is seen whole.
        const auto wheelTo = [&](const QQuickItem* item, int notch) {
            for (int turns = 0; turns < 60 && !whole(item); ++turns) {
                QTest::wheelEvent(window, window->contentItem()->boundingRect().center(), QPoint(0, notch));
                QTest::qWait(100);
            }
            return whole(item);
        };
        const QQuickItem* signIn = buttonThatSays(u"Sign in"_s);
        const QQuickItem* another = buttonThatSays(u"Another qKVM"_s);
        const QQuickItem* browser = window->findChild<QQuickItem*>(u"signInInBrowser"_s);
        const QQuickItem* keep = window->findChild<QQuickItem*>(u"keep"_s);
        QVERIFY(signIn != nullptr && another != nullptr && browser != nullptr && keep != nullptr);
        letTheWallComeToRest(window);
        QTRY_VERIFY(whole(signIn) && whole(another));
        const QRectF itsPlace = seenOf(signIn);
        keepPictureOf(window, u"connect-low-window"_s);

        // The name's line has the keyboard and is in sight, and so is each that Tab comes to, clear of the buttons.
        type(window, u"berta"_s);
        QStringList cutOff;
        for (int stop = 0; stop < 8; ++stop) {
            const QQuickItem* at = window->activeFocusItem();
            QVERIFY(at != nullptr);
            if (!QTest::qWaitFor([&] { return whole(at); }) || (at != signIn && seenOf(at).intersects(itsPlace))) {
                cutOff.append(u"stop %1: %2"_s.arg(stop).arg(at->property("text").toString()));
            }
            QTest::keyClick(window, Qt::Key_Tab);
        }
        QVERIFY2(cutOff.isEmpty(), qPrintable(cutOff.join(u'\n')));

        // What went wrong comes into sight, and with it the line that has the keyboard again: the code's.
        shown.problem = u"That is not the password."_s;
        session.show(shown);
        const QQuickItem* problem = saying(window->contentItem(), shown.problem);
        QVERIFY(problem != nullptr);
        letTheWallComeToRest(window);
        QVERIFY(window->activeFocusItem()->inherits("QQuickTextField"));
        QTRY_VERIFY(whole(problem) && whole(window->activeFocusItem()));
        keepPictureOf(window, u"connect-low-window-problem"_s);

        // The wheel goes over all of it, and the buttons stand where they stood.
        const QQuickItem* top = saying(window->contentItem(), u"qKVM"_s);
        QVERIFY(top != nullptr);
        QVERIFY(wheelTo(browser, 120));
        QVERIFY(wheelTo(top, 120));
        keepPictureOf(window, u"connect-low-window-top"_s);
        QVERIFY(!whole(keep));
        QVERIFY(wheelTo(keep, -120));
        QVERIFY(wheelTo(problem, -120));
        QCOMPARE(seenOf(signIn), itsPlace);

        // Another question is shown from its top, however far down the one before was; here one longer than the window.
        shown = {};
        shown.stage = u"trust"_s;
        shown.address = u"192.168.1.10:8787"_s;
        shown.certificate = writtenOne();
        shown.certificateBefore = writtenAnother();
        session.show(shown);
        const QQuickItem* trust = window->findChild<QQuickItem*>(u"trust"_s);
        QVERIFY(trust != nullptr);
        QTRY_VERIFY(trust->isVisible());
        const QQuickItem* title = saying(window->contentItem(), u"This qKVM shows another certificate than before"_s);
        QVERIFY(title != nullptr);
        letTheWallComeToRest(window);
        QTRY_VERIFY(whole(title) && whole(trust));
        keepPictureOf(window, u"connect-low-window-trust"_s);
        const QQuickItem* before = window->findChild<QQuickItem*>(u"certificateBefore"_s);
        QVERIFY(before != nullptr);
        QVERIFY(!whole(before));
        QVERIFY(wheelTo(before, -120));

        // And with room for all of it, all of it is seen, and there is nothing to scroll.
        window->resize(1280, 800);
        QTRY_COMPARE(window->size(), QSize(1280, 800));
        letTheWallComeToRest(window);
        QTRY_VERIFY(whole(title) && whole(before) && whole(trust));
        const QQuickItem* mark = window->findChild<QQuickItem*>(u"startScrollMark"_s);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY(!mark->isVisible());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // The code stands here to be read and typed on the page, with the words that go with it, and is put nowhere else,
    // on the clipboard only by a press of the button beside it; a key pressed for something else does nothing.
    void theCodeToTypeInTheBrowserStandsHereUntilSomebodyHas()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"browser"_s;
        shown.busy = true;
        shown.address = u"192.168.1.10:8787"_s;
        shown.browserPlace = u"http://192.168.1.10:8787"_s;
        shown.browserConnectedTo = u"http://192.168.1.10:8787"_s;
        shown.browserCode = u"WDJB-MJHT"_s;
        shown.browserUntil = u"14:35"_s;
        shown.browserOpened = true;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy pageAsked(&session, &qkvm::ui::SessionView::browserPageAsked);
        const QSignalSpy cancelled(&session, &qkvm::ui::SessionView::browserSignInCancelled);
        const QSignalSpy signInAsked(&session, &qkvm::ui::SessionView::signInAsked);
        const QSignalSpy beganAgain(&session, &qkvm::ui::SessionView::browserSignInAsked);
        QGuiApplication::clipboard()->setText(u"what was there"_s);
        const auto* code = window->findChild<QQuickItem*>(u"browserCode"_s);
        auto* again = window->findChild<QQuickItem*>(u"openBrowserPage"_s);
        auto* cancel = window->findChild<QQuickItem*>(u"cancelBrowser"_s);
        const auto* failed = window->findChild<QQuickItem*>(u"browserFailed"_s);
        const auto* password = window->findChild<QQuickItem*>(u"password"_s);
        QVERIFY(code != nullptr && again != nullptr && cancel != nullptr && failed != nullptr && password != nullptr);
        QTRY_VERIFY(code->isVisible());
        QCOMPARE(code->property("text").toString(), u"WDJB-MJHT"_s);
        QVERIFY(says(window->contentItem(), u"Sign in to 192.168.1.10:8787"_s));
        QVERIFY(
            says(window->contentItem(),
                 u"Sign in on the page that opened in your browser, and type this code there. Type this code only on "
                 u"the page this program opened."_s));
        // Where the program is connected to, beside the code and in the page's own words, to be compared.
        QVERIFY(says(window->contentItem(), u"The program is connected to http://192.168.1.10:8787."_s));
        QVERIFY(says(window->contentItem(),
                     u"The page says so too. Type the code only if both name the same address and "
                     u"you know it as this qKVM's."_s));
        QVERIFY(says(window->contentItem(), u"The code works until 14:35."_s));
        // (Unencrypted: said here as beside the password.)
        const auto* warning = window->findChild<QQuickItem*>(u"notEncrypted"_s);
        QVERIFY(warning != nullptr && warning->isVisible());
        QVERIFY(!password->isVisible() && !failed->isVisible());
        QVERIFY(!says(window->contentItem(), u"Address of your qKVM"_s));
        keepPictureOf(window, u"connect-browser-code"_s);
        for (const int key : {int{Qt::Key_Return}, int{Qt::Key_Space}, int{Qt::Key_W}}) {
            QTest::keyClick(window, Qt::Key(key));
        }
        QCOMPARE(signInAsked.count() + beganAgain.count() + pageAsked.count() + cancelled.count(), 0);
        QCOMPARE(again->property("text").toString(), u"Open the page again"_s);
        clickOn(window, again);
        QCOMPARE(pageAsked.count(), 1);
        shown.browserFailed = true;
        session.show(shown);
        QTRY_VERIFY(failed->isVisible());
        QCOMPARE(failed->property("text").toString(), u"No browser could be opened for this qKVM's sign-in page."_s);
        keepPictureOf(window, u"connect-browser-failed"_s);
        QCOMPARE(QGuiApplication::clipboard()->text(), u"what was there"_s);

        // Copied by a press, the code alone; the button says so for a moment, and keeps its size and place, clear of
        // the code.
        auto* copies = window->findChild<QQuickItem*>(u"copyBrowserCode"_s);
        QVERIFY(copies != nullptr);
        letTheWallComeToRest(window);
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(QPointF(0, 0), item->size()));
        };
        const QRectF itsPlace = placeOf(copies);
        QVERIFY(placeOf(code).right() + 8 <= itsPlace.left());
        QCOMPARE(copies->property("text").toString(), u"Copy"_s);
        clickOn(window, copies);
        QCOMPARE(copies->property("text").toString(), u"Copied"_s);
        QCOMPARE(QGuiApplication::clipboard()->text(), u"WDJB-MJHT"_s);
        // (Marked, for Windows to keep it out of its history and on this PC.)
        for (const QString& mark : {u"CanIncludeInClipboardHistory"_s, u"CanUploadToCloudClipboard"_s,
                                    u"ExcludeClipboardContentFromMonitorProcessing"_s}) {
            QCOMPARE(QGuiApplication::clipboard()->mimeData()->data(
                         u"application/x-qt-windows-mime;value=\"%1\""_s.arg(mark)),
                     QByteArray(4, '\0'));
        }
        QCOMPARE(placeOf(copies), itsPlace);
        keepPictureOf(window, u"connect-browser-copied"_s);
        QCOMPARE(placeOf(copies), itsPlace);
        QTRY_COMPARE_WITH_TIMEOUT(copies->property("text").toString(), u"Copy"_s, 20'000);
        QCOMPARE(placeOf(copies), itsPlace);
        QVERIFY(copies->property("implicitWidth").toReal() <= itsPlace.width());
        // (Another code than was copied: not said of that one.)
        clickOn(window, copies);
        QCOMPARE(copies->property("text").toString(), u"Copied"_s);
        shown.browserCode = u"BCDF-GHJK"_s;
        session.show(shown);
        QCOMPARE(copies->property("text").toString(), u"Copy"_s);
        QCOMPARE(QGuiApplication::clipboard()->text(), u"WDJB-MJHT"_s);

        clickOn(window, cancel);
        QCOMPARE(cancelled.count(), 1);
        QCOMPARE(pageAsked.count(), 1);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void anotherAddressAndAnotherAccountAreSaidFirst()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"browser"_s;
        shown.busy = true;
        shown.encrypted = true;
        shown.address = u"192.168.1.10:8787"_s;
        shown.browserPlace = u"https://kvm.example.org"_s;
        shown.browserElsewhere = true;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy pageAsked(&session, &qkvm::ui::SessionView::browserPageAsked);
        const QSignalSpy cancelled(&session, &qkvm::ui::SessionView::browserSignInCancelled);
        const QSignalSpy answered(&session, &qkvm::ui::SessionView::browserAccountAnswered);
        const auto* code = window->findChild<QQuickItem*>(u"browserCode"_s);
        const auto* place = window->findChild<QQuickItem*>(u"browserPlace"_s);
        const auto* who = window->findChild<QQuickItem*>(u"browserAccount"_s);
        auto* open = window->findChild<QQuickItem*>(u"openBrowserPage"_s);
        auto* cancel = window->findChild<QQuickItem*>(u"cancelBrowser"_s);
        auto* meant = window->findChild<QQuickItem*>(u"browserAccountMeant"_s);
        QVERIFY(code != nullptr && place != nullptr && who != nullptr && open != nullptr && cancel != nullptr &&
                meant != nullptr);
        QTRY_VERIFY(place->isVisible());
        QCOMPARE(place->property("text").toString(), u"https://kvm.example.org"_s);
        QVERIFY(
            says(window->contentItem(), u"This qKVM has people sign in at another address than 192.168.1.10:8787:"_s));
        QVERIFY(!code->isVisible() && !who->isVisible() && !meant->isVisible());
        QCOMPARE(open->property("text").toString(), u"Open that page"_s);
        keepPictureOf(window, u"connect-browser-elsewhere"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(pageAsked.count(), 0);
        clickOn(window, open);
        QCOMPARE(pageAsked.count(), 1);

        // Somebody said yes there, and is another than was signed in here before. (The name as it is: what looks like a
        // place to fill in is none.)
        shown = {};
        shown.stage = u"browser"_s;
        shown.busy = true;
        shown.encrypted = true;
        shown.address = u"192.168.1.10:8787"_s;
        shown.browserAccount = u"berta %1 %2"_s;
        shown.browserRole = u"operator"_s;
        session.show(shown);
        QTRY_VERIFY(who->isVisible());
        QCOMPARE(
            who->property("text").toString(),
            u"berta %1 %2 (Operator) signed in in the browser. This PC used this qKVM as another account before."_s);
        QVERIFY(!place->isVisible() && !code->isVisible() && !open->isVisible());
        keepPictureOf(window, u"connect-browser-account"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(answered.count(), 0);
        clickOn(window, meant);
        QCOMPARE(answered.count(), 1);
        QCOMPARE(answered[0][0].toBool(), true);
        clickOn(window, cancel);
        QCOMPARE(answered.count(), 2);
        QCOMPARE(answered[1][0].toBool(), false);
        QCOMPARE(cancelled.count(), 0);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aScreenThatWaitsForItsQkvmSaysThatItIsTryingAndIsToldWhenSomebodyTypes()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"address"_s;
        shown.address = u"192.168.1.10:8787"_s;
        shown.problem = u"qKVM could not be reached: Connection refused"_s;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QString sentence =
            u"This screen opens by its display link, and asks again by itself until its qKVM answers."_s;
        const auto* trying = window->findChild<QQuickItem*>(u"tryingAgain"_s);
        QVERIFY(trying != nullptr);
        const QSignalSpy stopAsked(&session, &qkvm::ui::SessionView::stopTryingAsked);
        // A server that is not being asked again: nothing is said of it, and typing asks for
        // nothing to be stopped.
        QVERIFY(!trying->isVisible());
        QVERIFY(!says(window->contentItem(), sentence));
        type(window, u"1"_s);
        QCOMPARE(stopAsked.count(), 0);

        // One that is: said under why it was not reached, where its address is typed.
        shown.tryingAgain = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), sentence));
        QVERIFY(trying->isVisible());
        QVERIFY(says(window->contentItem(), shown.problem));
        QVERIFY(says(window->contentItem(), u"Address of your qKVM"_s));
        keepPictureOf(window, u"connect-trying-again"_s);
        // Somebody types there: whoever asks the server is told to stop.
        type(window, u"9"_s);
        QCOMPARE(stopAsked.count(), 1);
        // Told that it has stopped, the screen says it no longer; and what is typed after that
        // asks for nothing.
        shown.tryingAgain = false;
        session.show(shown);
        QTRY_VERIFY(!trying->isVisible());
        type(window, u"2"_s);
        QCOMPARE(stopAsked.count(), 1);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aCertificateIsShownToBeComparedAndNotSaidYesToByAKey()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"trust"_s;
        shown.address = u"192.168.1.10:8787"_s;
        shown.encrypted = true;
        shown.certificate =
            u"00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF"_s;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy trustAsked(&session, &qkvm::ui::SessionView::trustAsked);
        const QSignalSpy connectAsked(&session, &qkvm::ui::SessionView::connectAsked);
        const QSignalSpy signInAsked(&session, &qkvm::ui::SessionView::signInAsked);

        // Seen for the first time: the question, the certificate in four lines of eight, and where
        // the same is to be found.
        QVERIFY(says(window->contentItem(), u"Is this your qKVM?"_s));
        const QString inLines =
            u"00:11:22:33:44:55:66:77\n88:99:AA:BB:CC:DD:EE:FF\n00:11:22:33:44:55:66:77\n88:99:AA:BB:CC:DD:EE:FF"_s;
        QVERIFY(says(window->contentItem(), inLines));
        QVERIFY(says(window->contentItem(), u"Trust this certificate"_s));
        QVERIFY(says(window->contentItem(),
                     u"192.168.1.10:8787 shows a certificate that Windows does not know, as a qKVM does that made its "
                     "own. Nothing has been sent to it yet."_s));
        const auto* before = window->findChild<QQuickItem*>(u"certificateBefore"_s);
        QVERIFY(before != nullptr);
        QVERIFY(!before->isVisible());
        // One known by Windows' word that does not send its whole chain (2-C1: nothing of it is fetched from
        // elsewhere): said so, with what to do, and the same yes.
        shown.chainNotSent = true;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(),
                         u"Windows cannot complete this qKVM server's certificate chain from what 192.168.1.10:8787 "
                         "sends, and no part of it is fetched from elsewhere. Have the server send its whole chain, or "
                         "trust this certificate to know it by that. Nothing has been sent to it yet."_s));
        QVERIFY(says(window->contentItem(), u"Is this your qKVM?"_s));
        QVERIFY(says(window->contentItem(), u"Trust this certificate"_s));
        shown.chainNotSent = false;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(),
                         u"192.168.1.10:8787 shows a certificate that Windows does not know, as a qKVM does that made "
                         "its own. Nothing has been sent to it yet."_s));
        // No line to type into, and no password asked for yet.
        QVERIFY(!says(window->contentItem(), u"Password"_s));
        QVERIFY(!says(window->contentItem(), u"Address of your qKVM"_s));
        keepPictureOf(window, u"connect-trust"_s);

        // Enter, the space bar and what is typed do nothing here: a yes is a click on its button.
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Enter);
        QTest::keyClick(window, Qt::Key_Space);
        type(window, u"yes"_s);
        QCOMPARE(trustAsked.count(), 0);
        QCOMPARE(connectAsked.count(), 0);
        QCOMPARE(signInAsked.count(), 0);
        auto* trust = window->findChild<QQuickItem*>(u"trust"_s);
        QVERIFY(trust != nullptr);
        QVERIFY(trust->isVisible());
        QVERIFY(trust->property("primary").toBool());
        QTest::mouseClick(window, Qt::LeftButton, {},
                          trust->mapToScene(QPointF(trust->width() / 2, trust->height() / 2)).toPoint());
        QCOMPARE(trustAsked.count(), 1);

        // Another certificate than before: said as that, with both, and the yes no longer the
        // button that stands out.
        shown.certificateBefore =
            u"FF:EE:DD:CC:BB:AA:99:88:77:66:55:44:33:22:11:00:FF:EE:DD:CC:BB:AA:99:88:77:66:55:44:33:22:11:00"_s;
        session.show(shown);
        QTRY_VERIFY(says(window->contentItem(), u"This qKVM shows another certificate than before"_s));
        QVERIFY(before->isVisible());
        QVERIFY(says(window->contentItem(), u"It shows now"_s));
        QVERIFY(says(window->contentItem(), u"It was known by"_s));
        QVERIFY(says(window->contentItem(), u"Trust the new certificate"_s));
        QVERIFY(!trust->property("primary").toBool());
        keepPictureOf(window, u"connect-trust-changed"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(trustAsked.count(), 1);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aPasswordIsNotKeptOnceItWasUsed()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        qkvm::ui::SessionView::Shown shown;
        shown.stage = u"signIn"_s;
        shown.address = u"192.168.1.10:8787"_s;
        session.show(shown);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy signInAsked(&session, &qkvm::ui::SessionView::signInAsked);
        const auto* password = window->findChild<QQuickItem*>(u"password"_s);
        QVERIFY(password != nullptr);

        // With one account the keyboard is in the password's line at once.
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(signInAsked.count(), 1);
        QCOMPARE(signInAsked[0][1].toString(), u"a password"_s);
        // A wrong one stays in its line, to be corrected.
        shown.problem = u"Wrong password"_s;
        session.show(shown);
        QCOMPARE(password->property("text").toString(), u"a password"_s);

        // In, and out again: the line is empty.
        session.show(signedIn());
        QCOMPARE(password->property("text").toString(), QString());
        session.show(shown);
        QCOMPARE(password->property("text").toString(), QString());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theAccountSaysWhoAndSignsOut()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        const QSignalSpy signOutAsked(&session, &qkvm::ui::SessionView::signOutAsked);

        QObject* box = window->findChild<QObject*>(u"accountMenu"_s);
        const QQuickItem* button = theOne(window, u"accountButton"_s);
        QVERIFY(box != nullptr && button != nullptr);
        clickOn(window, button);
        QTRY_VERIFY(box->property("opened").toBool());
        // Who, as the page's drop says it, and where: the program may have more than one server.
        QCOMPARE(theOneSeen(window, u"accountWho"_s)->property("text").toString(), u"anna"_s);
        QCOMPARE(theOneSeen(window, u"accountWhere"_s)->property("text").toString(),
                 u"on the qKVM at 192.168.1.10:8787"_s);
        // With no other source to choose, no saved workspaces and no app lock, it has none of them.
        for (const QString& none : {u"sourceChoice"_s, u"browseSources"_s, u"savedWorkspaces"_s, u"lockRow"_s}) {
            QVERIFY2(seenNamed(window, none) == 0, qPrintable(none));
        }
        // What the server lets them do, under the name, in the page's words; nothing where it has
        // not said.
        QCOMPARE(seenNamed(window, u"accountRole"_s), 0);
        for (const auto& [role, said] :
             {std::pair{u"admin"_s, u"Admin"_s}, std::pair{u"operator"_s, u"Operator"_s},
              std::pair{u"viewer"_s, u"Viewer"_s}, std::pair{u"display"_s, u"A screen on the wall"_s}}) {
            qkvm::ui::SessionView::Shown shown = signedIn();
            shown.role = role;
            session.show(shown);
            QTRY_VERIFY2(theOneSeen(window, u"accountRole"_s) != nullptr, qPrintable(role));
            QCOMPARE(theOneSeen(window, u"accountRole"_s)->property("text").toString(), said);
        }
        keepPictureOf(window, u"account"_s);
        const QQuickItem* signOut = theOneSeen(window, u"signOut"_s);
        QVERIFY(signOut != nullptr);
        QVERIFY(says(signOut, u"Sign out"_s));
        clickOn(window, signOut);
        QCOMPARE(signOutAsked.count(), 1);
        QTRY_VERIFY(!box->property("opened").toBool());

        // Nobody is signed in any more: the drop goes, with the wall.
        clickOn(window, button);
        QTRY_VERIFY(box->property("opened").toBool());
        qkvm::ui::SessionView::Shown out;
        out.stage = u"signIn"_s;
        session.show(out);
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theSettingsBoxSaysWhetherTheProgramStartsWithWindowsAndChangesIt()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        qkvm::ui::PretendedStart& windows = *m_starts.back();
        const auto* box = window->findChild<QObject*>(u"settingsBox"_s);
        QVERIFY(box != nullptr);
        QVERIFY(!box->property("opened").toBool());

        // The bar's button opens it. Nothing is changed by looking. (Its General: for an admin of a
        // server's wall it opens at that wall's export and import, the first it lists.)
        clickOn(window, theOne(window, u"settingsButton"_s));
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(says(window->contentItem(), u"Settings"_s));
        QVERIFY(chooseSection(window, u"general"_s));
        QTRY_VERIFY(theOne(window, u"startsWithWindows"_s) != nullptr);
        const QQuickItem* tick = theOne(window, u"startsWithWindows"_s);
        QVERIFY(tick != nullptr);
        QVERIFY(says(window->contentItem(), u"Start qKVM when I sign in to Windows"_s));
        QCOMPARE(tick->property("checked").toBool(), false);
        QCOMPARE(seenNamed(window, u"settingsProblem"_s), 0);
        QVERIFY(windows.asked.isEmpty());
        keepPictureOf(window, u"settings"_s);

        // A click on the box puts the program on Windows' list.
        clickOn(window, tick);
        QTRY_COMPARE(windows.asked, QList<bool>{true});
        QCOMPARE(tick->property("checked").toBool(), true);
        QCOMPARE(seenNamed(window, u"settingsProblem"_s), 0);

        // Where Windows does not take a change, the tick shows what is so, and the box says why.
        windows.refuses = true;
        clickOn(window, tick);
        QTRY_COMPARE(windows.asked, (QList<bool>{true, false}));
        QCOMPARE(tick->property("checked").toBool(), true);
        QTRY_COMPARE(seenNamed(window, u"settingsProblem"_s), 1);
        QVERIFY(says(window->contentItem(), u"Windows did not take it: qKVM still starts with Windows."_s));
        keepPictureOf(window, u"settings-refused"_s);
        // And again: the tick is not one click behind.
        clickOn(window, tick);
        QTRY_COMPARE(windows.asked.size(), 3);
        QCOMPARE(tick->property("checked").toBool(), true);

        // Closed, and switched off in Windows' own settings meanwhile: opened again, with the
        // keyboard this time, the box shows how things are now and says nothing of before.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!box->property("opened").toBool());
        windows.refuses = false;
        windows.on = false;
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(box->property("opened").toBool());
        QTRY_COMPARE(theOne(window, u"startsWithWindows"_s)->property("checked").toBool(), false);
        QCOMPARE(seenNamed(window, u"settingsProblem"_s), 0);
        QCOMPARE(windows.asked.size(), 3);

        // With the keyboard: the tick is where the keyboard is first, and Space ticks it.
        QVERIFY(tabTo(window->contentItem(), u"startsWithWindows"_s));
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(windows.asked.size(), 4);
        QVERIFY(windows.on);
        QCOMPARE(theOne(window, u"startsWithWindows"_s)->property("checked").toBool(), true);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theSettingsBoxChoosesWhetherTheProgramGoesOnWhenItsWindowIsClosed()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const qkvm::core::Settings& settings = *m_settings.back();
        QVERIFY(!settings.remembered().staysInTray);

        clickOn(window, theOne(window, u"settingsButton"_s));
        QTRY_VERIFY(theOneSeen(window, u"settingsSections"_s) != nullptr);
        QVERIFY(chooseSection(window, u"general"_s));
        QTRY_VERIFY(theOne(window, u"staysInTray"_s) != nullptr);
        const QQuickItem* tick = theOne(window, u"staysInTray"_s);
        QVERIFY(says(window->contentItem(), u"Keep running in the notification area when the window is closed"_s));
        QCOMPARE(tick->property("checked").toBool(), false);
        clickOn(window, tick);
        QTRY_VERIFY(settings.remembered().staysInTray);
        QCOMPARE(tick->property("checked").toBool(), true);
        // It is no business of Windows' list.
        QVERIFY(m_starts.back()->asked.isEmpty());
        keepPictureOf(window, u"settings-stays"_s);
        // Closed and opened again, the box shows what was chosen.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->findChild<QObject*>(u"settingsBox"_s)->property("opened").toBool());
        clickOn(window, theOne(window, u"settingsButton"_s));
        QTRY_VERIFY(window->findChild<QObject*>(u"settingsBox"_s)->property("opened").toBool());
        QCOMPARE(tick->property("checked").toBool(), true);
        // So does it what was chosen while it was open, by whoever else: unticked from elsewhere.
        m_ownSettings.back()->setStaysInTray(false);
        QTRY_COMPARE(tick->property("checked").toBool(), false);
        m_ownSettings.back()->setStaysInTray(true);
        QTRY_COMPARE(tick->property("checked").toBool(), true);
        clickOn(window, tick);
        QTRY_VERIFY(!settings.remembered().staysInTray);
        QCOMPARE(tick->property("checked").toBool(), false);

        // And whether Windows shows a message of the wall while nobody sees it: until somebody
        // unticks it.
        const QQuickItem* news = theOne(window, u"tellsNews"_s);
        QVERIFY(news != nullptr);
        QVERIFY(says(window->contentItem(),
                     u"Tell me when a KVM goes away or comes back while the window is out of sight"_s));
        QVERIFY(settings.remembered().tellsNews);
        QCOMPARE(news->property("checked").toBool(), true);
        clickOn(window, news);
        QTRY_VERIFY(!settings.remembered().tellsNews);
        QCOMPARE(news->property("checked").toBool(), false);
        // The other tick is as it was: each is its own.
        QCOMPARE(tick->property("checked").toBool(), false);
        QVERIFY(!settings.remembered().staysInTray);
        // Chosen elsewhere while the box is open, it shows.
        m_ownSettings.back()->setTellsNews(true);
        QTRY_COMPARE(news->property("checked").toBool(), true);

        // The box is in the window whatever its size: the smallest there is. What its section holds
        // scrolls there, under the section's first line, and each of its controls comes into sight
        // with the keyboard: inside the window, and inside what the section shows.
        QTest::keyClick(window, Qt::Key_Escape);
        window->resize(640, 400);
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(theOne(window, u"staysInTray"_s) != nullptr);
        const QQuickItem* shown = theOne(window, u"sectionContent"_s);
        QVERIFY(shown != nullptr);
        QTRY_VERIFY(isInside(window, shown));
        for (const QString& name : {u"themeChoice"_s, u"staysInTray"_s, u"tellsNews"_s, u"startsWithWindows"_s}) {
            QVERIFY2(tabTo(window->contentItem(), name), qPrintable(name));
            QTRY_VERIFY2(isInside(window, theOne(window, name)), qPrintable(name));
            const QRectF where =
                theOne(window, name)
                    ->mapRectToScene(QRectF(0, 0, theOne(window, name)->width(), theOne(window, name)->height()));
            QVERIFY2(shown->mapRectToScene(QRectF(0, 0, shown->width(), shown->height())).contains(where),
                     qPrintable(name));
        }
        keepPictureOf(window, u"settings-small"_s);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theSettingsBoxChoosesTheTheme()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(signedIn());
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const qkvm::ui::Look& look = *m_looks.back();
        QCOMPARE(look.theme(), u"dark"_s);

        clickOn(window, theOne(window, u"settingsButton"_s));
        QTRY_VERIFY(theOneSeen(window, u"settingsSections"_s) != nullptr);
        QVERIFY(chooseSection(window, u"general"_s));
        QTRY_VERIFY(theOne(window, u"themeChoice"_s) != nullptr);
        // The one that is chosen is the one that is said.
        QVERIFY(says(theOne(window, u"themeChoice"_s), u"Dark"_s));
        clickOn(window, theOne(window, u"themeChoice"_s));
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 3);
        QVERIFY(choicesCanBeRead(window));
        keepPictureOf(window, u"settings-theme"_s);
        // Its last row overlaps the next choice, now the release key. Clicking there
        // must select a theme without opening the control beneath the popup.
        const QQuickItem* asWindows = saying(window->contentItem(), u"As Windows is set"_s);
        QVERIFY(asWindows != nullptr);
        const QQuickItem* row = asWindows->parentItem();
        const QQuickItem* choice = theOne(window, u"themeChoice"_s);
        QVERIFY(asWindows->mapToScene(QPointF(0, 0)).y() > choice->mapToScene(QPointF(0, choice->height())).y() + 40);
        const QQuickItem* nextChoice = theOne(window, u"releaseKeyChoice"_s);
        QVERIFY(nextChoice != nullptr);
        const QPointF onTheNextChoice =
            nextChoice->mapToScene(QPointF(nextChoice->width() / 2, nextChoice->height() / 2));
        QVERIFY(row->mapRectToScene(QRectF(0, 0, row->width(), row->height())).contains(onTheNextChoice));
        const QString releaseKey = m_ownSettings.back()->releaseKey();
        const bool stays = m_ownSettings.back()->staysInTray();
        const bool tells = m_ownSettings.back()->tellsNews();
        clickOn(window, onTheNextChoice.toPoint());
        QTRY_COMPARE(seenNamed(window, u"choice"_s), 0);
        QCOMPARE(look.theme(), u"system"_s);
        QCOMPARE(m_ownSettings.back()->releaseKey(), releaseKey);
        QTRY_VERIFY(says(theOne(window, u"themeChoice"_s), u"As Windows is set"_s));
        // The keyboard is back at the list's button, in the box: what lay under the list was not
        // clicked (no tick of the box's changed, nothing was asked of Windows), and nothing was
        // done to the wall.
        QTRY_VERIFY(theOne(window, u"themeChoice"_s)->hasActiveFocus());
        QCOMPARE(m_ownSettings.back()->staysInTray(), stays);
        QCOMPARE(m_ownSettings.back()->tellsNews(), tells);
        QVERIFY(m_starts.back()->asked.isEmpty());
        QCOMPARE(wall.enlarged(), QString());

        // The bar's own button goes on from there, and the box follows it.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->findChild<QObject*>(u"settingsBox"_s)->property("opened").toBool());
        clickOn(window, theOne(window, u"themeButton"_s));
        QCOMPARE(look.theme(), u"dark"_s);
        clickOn(window, theOne(window, u"settingsButton"_s));
        QTRY_VERIFY(theOne(window, u"themeChoice"_s) != nullptr);
        QVERIFY(says(theOne(window, u"themeChoice"_s), u"Dark"_s));
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }
};

int main(int argc, char* argv[])
{
    return runScreensTests<TestBoxScreens>(argc, argv);
}

#include "test_box_screens.moc"
