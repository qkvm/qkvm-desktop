#include "screens_test.h"

#include <QByteArrayView>
#include <QCoreApplication>
#include <QScopeGuard>
#include <QTranslator>

#include <utility>

namespace {

// One of the program's sentences three times over, while it is installed (a translation's longer words).
class ThreeTimesAsLong final : public QTranslator {
public:
    explicit ThreeTimesAsLong(QByteArray source) : m_source(std::move(source)) {}
    bool isEmpty() const override { return false; }
    QString translate(const char* context, const char* source, const char* disambiguation, int n) const override
    {
        static_cast<void>(context);
        static_cast<void>(disambiguation);
        static_cast<void>(n);
        if (QByteArrayView(source) != m_source) {
            return {};
        }
        const QString once = QString::fromUtf8(m_source);
        return once + u' ' + once + u' ' + once;
    }

private:
    QByteArray m_source;
};

} // namespace

// The boxes that add a KVM to this PC's own wall and change one: what is typed there and what is said of it, a
// certificate that is shown and said yes to, a two-factor code, and the sizes they hold.
class TestKvmBoxScreens : public ScreensTest {
    Q_OBJECT

private slots:
    // After each test, when its windows are gone: what they were handed goes too.
    void cleanup() { forgetWhatTheWindowsWereHanded(); }

    // (0.6.0) The box that adds a KVM: a switch says that it asks for a two-factor code, and the code's line comes in
    // the place of the switch's hint, so that nothing in the box moves for it. The two go with the asking they were
    // typed for; the code is typed anew for the next one, and stands only where nothing was sent it yet.
    void theBoxThatAddsAKvmTakesItsTwoFactorCode()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        auto* what = window->findChild<QQuickItem*>(u"kvmWhat"_s);
        const auto* asks = window->findChild<QQuickItem*>(u"kvmTwoFactor"_s);
        auto* code = window->findChild<QQuickItem*>(u"kvmCode"_s);
        QVERIFY(what != nullptr && asks != nullptr && code != nullptr);
        QCOMPARE(asks->property("text").toString(), u"This KVM asks for a two-factor code"_s);
        QVERIFY(says(window->contentItem(),
                     u"For a KVM with two-factor login switched on. qKVM then never sends the password alone: somebody "
                     "types the code from the authenticator app when one is needed."_s));
        QVERIFY(!code->isVisible());
        // What goes with each asking, as whoever adds takes it.
        QStringList went;
        connect(&m_adding, &qkvm::ui::AddKvmView::addAsked, box, [this, &went](const QString& address) {
            went.append(address + (m_adding.asksForACode() ? u" with "_s : u" without "_s) + m_adding.takeCode());
        });
        const auto standing = [window, box] {
            QList<QRectF> places{QRectF(box->property("x").toReal(), box->property("y").toReal(),
                                        box->property("width").toReal(), box->property("height").toReal())};
            for (const QString& name :
                 {u"kvmPassword"_s, u"kvmTwoFactor"_s, u"kvmGroup"_s, u"kvmClose"_s, u"kvmAdd"_s}) {
                const auto* one = window->findChild<QQuickItem*>(name);
                places.append(one->mapRectToScene(QRectF(0, 0, one->width(), one->height())));
            }
            return places;
        };
        type(window, u"192.168.1.20"_s);
        letTheWallComeToRest(window);
        const QList<QRectF> before = standing();

        // Not ticked: added as before.
        clickOn(window, theOne(window, u"kvmAdd"_s));
        QCOMPARE(went, QStringList{u"192.168.1.20 without "_s});
        // Ticked: the keyboard is in the code's line, which has come where the hint stood.
        clickOn(window, asks);
        QTRY_VERIFY(code->property("hasKeyboard").toBool());
        QVERIFY(says(window->contentItem(), u"Six digits from the authenticator app. Used once, and not kept."_s));
        letTheWallComeToRest(window);
        QCOMPARE(standing(), before);
        keepPictureOf(window, u"add-kvm-code"_s);
        type(window, u"481 516"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(went.size(), 2);
        QCOMPARE(went.constLast(), u"192.168.1.20 with 481 516"_s);
        // Refused for its code: it is said, the line is empty, and the keyboard is in it wherever it was.
        m_adding.began();
        QTRY_VERIFY(!code->isEnabled());
        m_adding.refused(u"The KVM did not take it."_s, false, {}, true);
        QTRY_VERIFY(says(window->contentItem(), u"The KVM did not take it."_s));
        QCOMPARE(code->property("text").toString(), QString());
        QTRY_VERIFY(code->property("hasKeyboard").toBool());
        // Another address is offered, and nothing was sent yet: the code stands, and goes with it.
        type(window, u"481517"_s);
        m_adding.began();
        m_adding.refused(u"This KVM answers on HTTPS."_s, false, u"https://192.168.1.20"_s);
        auto* use = window->findChild<QQuickItem*>(u"kvmUseInstead"_s);
        QTRY_VERIFY(use->isVisible());
        QCOMPARE(code->property("text").toString(), u"481517"_s);
        QVERIFY(QMetaObject::invokeMethod(use, "clicked"));
        QTRY_COMPARE(went.size(), 3);
        QCOMPARE(went.constLast(), u"https://192.168.1.20 with 481517"_s);
        // What nobody took is not there to be taken later.
        QCOMPARE(m_adding.takeCode(), QString());
        QVERIFY(!m_adding.asksForACode());
        // Sent on to HTTPS after the code went: that one is spent, and does not stand to go there a second time.
        m_adding.began();
        m_adding.refused(u"The code may have been used: type the next one."_s, false, u"https://192.168.1.20:8443"_s,
                         true);
        QTRY_VERIFY(use->isVisible());
        QCOMPARE(code->property("text").toString(), QString());
        QTRY_VERIFY(code->property("hasKeyboard").toBool());
        // One that stands was typed for the address that was asked: with another KVM's typed there it is gone, and is
        // not back with the first's.
        type(window, u"481520"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(went.size(), 4);
        m_adding.began();
        m_adding.refused(u"This KVM answers on HTTPS."_s, false, u"https://192.168.1.20:8443"_s);
        QTRY_COMPARE(code->property("text").toString(), u"481520"_s);
        auto* address = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        const QString asked = address->property("text").toString();
        QVERIFY(address->setProperty("text", u"192.168.1.30"_s));
        QVERIFY(!use->isVisible());
        QCOMPARE(code->property("text").toString(), QString());
        QVERIFY(QMetaObject::invokeMethod(box, "useInstead"));
        QCOMPARE(went.size(), 4);
        QVERIFY(address->setProperty("text", asked));
        QVERIFY(use->isVisible());
        QCOMPARE(code->property("text").toString(), QString());
        // Typed before its address is, and nothing asked in between: it stands.
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(went.size(), 5);
        m_adding.began();
        m_adding.refused(u"Device is unreachable"_s);
        QVERIFY(code->setProperty("text", u"481521"_s));
        QVERIFY(address->setProperty("text", u"192.168.1.31"_s));
        QCOMPARE(code->property("text").toString(), u"481521"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(went.constLast(), u"192.168.1.31 with 481521"_s);
        went.resize(3);
        m_adding.began();
        m_adding.took(u"\"Rack\" added"_s, QString());
        QTRY_COMPARE(code->property("text").toString(), QString());

        // Of what no kvmd runs on nothing is asked, and nothing goes: a VNC server, a Proxmox's guests.
        type(window, u"192.168.1.21"_s);
        clickOn(window, code->findChild<QQuickItem*>(u"line"_s));
        type(window, u"481518"_s);
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"vnc"_s))));
        QTRY_VERIFY(!asks->isEnabled());
        QVERIFY(!code->isVisible());
        letTheWallComeToRest(window);
        QCOMPARE(standing(), before);
        clickOn(window, theOne(window, u"kvmAdd"_s));
        QTRY_COMPARE(went.size(), 4);
        QVERIFY2(went.constLast().endsWith(u" without "_s), qPrintable(went.constLast()));

        // The box is left: neither stands in it when it is opened again.
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"auto"_s))));
        QTRY_VERIFY(asks->property("checked").toBool() && asks->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY(!asks->property("checked").toBool());
        QCOMPARE(code->property("text").toString(), QString());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // (0.6.0) The box that changes a KVM: the switch as the KVM has it, and the code that a change may need; of a KVM
    // no kvmd runs on neither is there, and nothing is said of it.
    void theBoxThatChangesAKvmTakesItsTwoFactorCode()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* asks = window->findChild<QQuickItem*>(u"editTwoFactor"_s);
        auto* code = window->findChild<QQuickItem*>(u"editCode"_s);
        QVERIFY(box != nullptr && asks != nullptr && code != nullptr);
        QStringList went;
        connect(&m_editing, &qkvm::ui::EditKvmView::saveAsked, box, [this, &went] {
            const std::optional<bool> said = m_editing.typedTwoFactor();
            went.append((!said ? u"unsaid "_s : *said ? u"asks "_s : u"asks not "_s) + m_editing.takeCode());
        });
        const auto standing = [window, box] {
            QList<QRectF> places{QRectF(box->property("x").toReal(), box->property("y").toReal(),
                                        box->property("width").toReal(), box->property("height").toReal())};
            for (const QString& name : {u"editTwoFactor"_s, u"editGroup"_s, u"editCancel"_s, u"editSave"_s}) {
                const auto* one = window->findChild<QQuickItem*>(name);
                places.append(one->mapRectToScene(QRectF(0, 0, one->width(), one->height())));
            }
            return places;
        };

        // One that asks for none: the switch is off, and saved so.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(asks->isVisible() && !asks->property("checked").toBool());
        clickOn(window, theOne(window, u"editSave"_s));
        QCOMPARE(went, QStringList{u"asks not "_s});
        // Ticked: something is changed, the code's line has come, and nothing has moved.
        letTheWallComeToRest(window);
        const QList<QRectF> before = standing();
        QCOMPARE(window->property("unsavedEdit").toString(), QString());
        clickOn(window, asks);
        QTRY_VERIFY(code->property("hasKeyboard").toBool());
        QVERIFY(window->property("unsavedEdit").toString() != QString());
        QVERIFY(says(window->contentItem(),
                     u"Six digits from the authenticator app, needed only where qKVM has to sign in "
                     "again. Used once, and not kept."_s));
        letTheWallComeToRest(window);
        QCOMPARE(standing(), before);
        keepPictureOf(window, u"edit-kvm-code"_s);
        // One is needed, and none was typed: the box goes to its line.
        clickOn(window, theOne(window, u"editSave"_s));
        QCOMPARE(went.constLast(), u"asks "_s);
        m_editing.began(u"saving"_s);
        m_editing.refused(u"This KVM asks for a two-factor code to sign in."_s, false, {}, true);
        QTRY_VERIFY(code->property("hasKeyboard").toBool());
        type(window, u"481516"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(went.constLast(), u"asks 481516"_s);
        QCOMPARE(m_editing.takeCode(), QString());
        // A certificate is to be looked at first, nothing having been sent: the code stands, and goes with the yes.
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30:8443"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QTRY_VERIFY(trust->isVisible() && trust->isEnabled());
        clickOn(window, trust);
        QTRY_COMPARE(went.size(), 4);
        QCOMPARE(went.constLast(), u"asks 481516"_s);
        // Its HTTPS address is offered, and nothing was sent yet: the code stands there too, and not with a third.
        QVERIFY(code->setProperty("text", u"481517"_s));
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(went.constLast(), u"asks 481517"_s);
        m_editing.began(u"saving"_s);
        m_editing.refused(u"This KVM answers on HTTPS."_s, false, u"https://192.168.1.30:8443"_s);
        QTRY_COMPARE(code->property("text").toString(), u"481517"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "useInstead"));
        QCOMPARE(code->property("text").toString(), u"481517"_s);
        QVERIFY(window->findChild<QQuickItem*>(u"editAddress"_s)->setProperty("text", u"192.168.1.31"_s));
        QCOMPARE(code->property("text").toString(), QString());
        // Any other refusal: it may have been used, and the next is typed.
        m_editing.began(u"saving"_s);
        m_editing.refused(u"The KVM did not answer."_s);
        QTRY_COMPARE(code->property("text").toString(), QString());
        QVERIFY(asks->property("checked").toBool());
        m_editing.close();
        QTRY_VERIFY(!box->property("opened").toBool());

        // One whose switch is on, as it is on the wall; and one of another family, which has none.
        qkvm::ui::EditKvmView::Shown asking = aKvmOfTheWall();
        asking.twoFactor = true;
        m_editing.show(asking, false);
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(asks->property("checked").toBool() && code->isVisible());
        QCOMPARE(window->property("unsavedEdit").toString(), QString());
        m_editing.close();
        QTRY_VERIFY(!box->property("opened").toBool());
        qkvm::ui::EditKvmView::Shown jet = aKvmOfTheWall();
        jet.family = u"jetkvm"_s;
        m_editing.show(jet, false);
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(!asks->isVisible() && !code->isVisible());
        clickOn(window, theOne(window, u"editSave"_s));
        QTRY_COMPARE(went.size(), 6);
        QCOMPARE(went.constLast(), u"unsaid "_s);
        m_editing.close();
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aKvmIsAddedFromItsBox()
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
        const QSignalSpy pageAsked(&session, &qkvm::ui::SessionView::pageAsked);

        // The bar's button opens the box here, and no page of a server's.
        const auto* button = window->findChild<QQuickItem*>(u"addButton"_s);
        QVERIFY(button != nullptr);
        QVERIFY(button->isVisible());
        clickOn(window, button);
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QTRY_VERIFY(box->property("opened").toBool());
        QCOMPARE(pageAsked.count(), 0);
        QVERIFY(says(window->contentItem(), u"Add a KVM"_s));
        const auto* address = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        const auto* user = window->findChild<QQuickItem*>(u"kvmUser"_s);
        const auto* password = window->findChild<QQuickItem*>(u"kvmPassword"_s);
        const auto* group = window->findChild<QQuickItem*>(u"kvmGroup"_s);
        const auto* add = window->findChild<QQuickItem*>(u"kvmAdd"_s);
        const auto* close = window->findChild<QQuickItem*>(u"kvmClose"_s);
        QVERIFY(address != nullptr && user != nullptr && password != nullptr && group != nullptr);
        QVERIFY(add != nullptr && close != nullptr);
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        keepPictureOf(window, u"add-kvm"_s);

        // The keyboard is in the address's line; Enter there goes on to the password, and Enter
        // there asks: with what was typed, and with nothing where nothing was.
        type(window, u"192.168.1.20"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(asked.count(), 0);
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        // What is typed there is not read off the screen.
        QVERIFY(password->property("secret").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(asked.count(), 1);
        QCOMPARE(asked[0][0].toString(), u"192.168.1.20"_s);
        QCOMPARE(asked[0][1].toString(), QString());
        QCOMPARE(asked[0][2].toString(), u"a password"_s);
        QCOMPARE(asked[0][3].toString(), QString());

        // While the KVM is asked: said so, nothing more is asked, and the box is not left by a slip
        // of the hand.
        const QSignalSpy giveUpAsked(&m_adding, &qkvm::ui::AddKvmView::giveUpAsked);
        m_adding.began();
        QTRY_VERIFY(says(window->contentItem(), u"Checking…"_s));
        QVERIFY(!add->isEnabled());
        QVERIFY(!address->isEnabled());
        // (Neither by Esc or a click beside it, nor by the way out in its corner.)
        QVERIFY(!box->property("closesBeside").toBool());
        QVERIFY(!box->property("canClose").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(asked.count(), 1);
        QVERIFY(box->property("opened").toBool());
        keepPictureOf(window, u"add-kvm-checking"_s);
        // It is given up with the button that says so, which does not close the box: a KVM that
        // answers a byte at a time is not waited for to the end.
        QVERIFY(close->isEnabled());
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        clickOn(window, close);
        QCOMPARE(giveUpAsked.count(), 1);
        QVERIFY(box->property("opened").toBool());
        m_adding.gaveUp();
        QTRY_VERIFY(!says(window->contentItem(), u"Checking…"_s));
        // What was typed for it stands, to be tried again, and the keyboard is back in the line it
        // was in (the click on the button took it away).
        QCOMPARE(address->property("text").toString(), u"192.168.1.20"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        QVERIFY(add->isEnabled());
        QTRY_VERIFY(password->property("hasKeyboard").toBool());
        m_adding.began();

        // It was not added: why, and what was typed stands as it was, to be put right.
        m_adding.refused(u"The KVM refused this user name and password."_s);
        QTRY_VERIFY(says(window->contentItem(), u"The KVM refused this user name and password."_s));
        QVERIFY(!says(window->contentItem(), u"Checking…"_s));
        QVERIFY(add->isEnabled());
        QCOMPARE(address->property("text").toString(), u"192.168.1.20"_s);
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        keepPictureOf(window, u"add-kvm-refused"_s);

        // A user name and a group, where they are typed, go along.
        QVERIFY(password->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Backtab);
        QVERIFY(user->property("hasKeyboard").toBool());
        type(window, u"operator"_s);
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(password->property("hasKeyboard").toBool());
        // (Between the password and the group: whether it asks for a two-factor code, 0.6.0.)
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(window->findChild<QQuickItem*>(u"kvmTwoFactor"_s)->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(group->property("hasKeyboard").toBool());
        type(window, u"Rack 1"_s);
        clickOn(window, add);
        QCOMPARE(asked.count(), 2);
        QCOMPARE(asked[1][0].toString(), u"192.168.1.20"_s);
        QCOMPARE(asked[1][1].toString(), u"operator"_s);
        QCOMPARE(asked[1][2].toString(), u"a password"_s);
        QCOMPARE(asked[1][3].toString(), u"Rack 1"_s);

        // It is on the wall: said, the complaint is gone, and the box is ready for the next one,
        // which is signed in to as this one was: the address's line is empty and has the keyboard.
        m_adding.began();
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        m_adding.took(u"Build server added"_s, u"AB:CD:EF"_s);
        QTRY_VERIFY(says(window->contentItem(), u"Build server added"_s));
        QVERIFY(!says(window->contentItem(), u"The KVM refused this user name and password."_s));
        // And what it is known by from now on, to be compared with what the KVM says of itself.
        QVERIFY(says(window->contentItem(), u"Remembered SHA-256: AB:CD:EF"_s));
        QCOMPARE(address->property("text").toString(), QString());
        QCOMPARE(user->property("text").toString(), u"operator"_s);
        QCOMPARE(close->property("text").toString(), u"Done"_s);
        keepPictureOf(window, u"add-kvm-added"_s);
        type(window, u"192.168.1.21"_s);
        QCOMPARE(address->property("text").toString(), u"192.168.1.21"_s);
        // That one is refused: its complaint stands alone, and not beside the last one's success;
        // and what was typed for it stands. (While it is asked, the way out is the giving up.)
        m_adding.began();
        QTRY_COMPARE(close->property("text").toString(), u"Cancel"_s);
        m_adding.refused(u"Device is unreachable"_s);
        QTRY_VERIFY(says(window->contentItem(), u"Device is unreachable"_s));
        QVERIFY(!says(window->contentItem(), u"Build server added"_s));
        QVERIFY(!says(window->contentItem(), u"Remembered SHA-256: AB:CD:EF"_s));
        QCOMPARE(address->property("text").toString(), u"192.168.1.21"_s);
        QCOMPARE(close->property("text").toString(), u"Done"_s);

        // The box is left: nothing that was typed is kept, the password least of all.
        clickOn(window, close);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(address->property("text").toString(), QString());
        QCOMPARE(user->property("text").toString(), QString());
        QCOMPARE(group->property("text").toString(), QString());
        QCOMPARE(m_adding.added(), QString());
        QCOMPARE(m_adding.count(), 0);
        QCOMPARE(asked.count(), 2);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aVncServerIsAddedFromTheKvmBoxAsThePageAddsOne()
    {
        // The page's "What to add": a VNC server's address goes as one (vnc:// where nothing says otherwise) with no
        // user name, and the box says a VNC server's words; and it holds still while that is chosen, at the narrowest
        // the window may be too: the address's hint stands in a place as high as the tallest of its words (and
        // theAddressHintHoldsStillWhateverTheHeightOfItsWords makes one taller), and the user name's line stays where
        // it stood, not typed into.
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        window->resize(window->minimumWidth(), window->height());
        QVERIFY(bringUp(window));
        const QSignalSpy asked(&m_adding, &qkvm::ui::AddKvmView::addAsked);
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        auto* what = window->findChild<QQuickItem*>(u"kvmWhat"_s);
        auto* address = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        auto* user = window->findChild<QQuickItem*>(u"kvmUser"_s);
        const auto* password = window->findChild<QQuickItem*>(u"kvmPassword"_s);
        const auto* group = window->findChild<QQuickItem*>(u"kvmGroup"_s);
        const auto* hint = window->findChild<QQuickItem*>(u"kvmAddressHint"_s);
        QVERIFY(what != nullptr && address != nullptr && user != nullptr && password != nullptr && group != nullptr);
        QVERIFY(hint != nullptr);
        QCOMPARE(what->property("value").toString(), u"auto"_s);
        QVERIFY(says(window->contentItem(), u"KVMs and servers (told apart automatically)"_s));
        QVERIFY(hint->property("text").toString().startsWith(u"IP address or name of the KVM"_s));
        QVERIFY(user->isEnabled());
        letTheWallComeToRest(window);
        const QPointF userWasAt = user->mapToScene({0, 0});
        const QPointF passwordWasAt = password->mapToScene({0, 0});
        const QPointF groupWasAt = group->mapToScene({0, 0});

        // VNC servers chosen: their words, and no user name.
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"vnc"_s))));
        QTRY_COMPARE(what->property("value").toString(), u"vnc"_s);
        QTRY_VERIFY(hint->property("text").toString().startsWith(u"IP address or name of the VNC server"_s));
        QVERIFY(says(window->contentItem(),
                     u"IP address or name of the VNC server, with its port after a colon where it "
                     "is not 5900 (192.168.1.20:5901). The password below is the VNC password; "
                     "the user name is not used."_s));
        QVERIFY(user->isVisible());
        QVERIFY(!user->isEnabled());
        letTheWallComeToRest(window);
        QCOMPARE(user->mapToScene({0, 0}), userWasAt);
        QCOMPARE(password->mapToScene({0, 0}), passwordWasAt);
        QCOMPARE(group->mapToScene({0, 0}), groupWasAt);
        keepPictureOf(window, u"add-vnc-server"_s);
        QVERIFY(address->property("hasKeyboard").toBool());
        type(window, u"192.168.1.30:5901"_s);
        QTest::keyClick(window, Qt::Key_Return);
        type(window, u"a password"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(asked.count(), 1);
        QCOMPARE(asked[0][0].toString(), u"vnc://192.168.1.30:5901"_s);
        QCOMPARE(asked[0][1].toString(), QString());
        QCOMPARE(asked[0][2].toString(), u"a password"_s);

        // Told apart automatically, one at a vncs:// address is a VNC server all the same: as it was typed, and with
        // no user name, whatever stands in that line.
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"auto"_s))));
        QTRY_VERIFY(hint->property("text").toString().startsWith(u"IP address or name of the KVM"_s));
        QVERIFY(user->isEnabled());
        user->setProperty("text", u"operator"_s);
        address->setProperty("text", u"vncs://192.168.1.31"_s);
        QTRY_VERIFY(hint->property("text").toString().startsWith(u"IP address or name of the VNC server"_s));
        QVERIFY(!user->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(asked.count(), 2);
        QCOMPARE(asked[1][0].toString(), u"vncs://192.168.1.31"_s);
        QCOMPARE(asked[1][1].toString(), QString());
        // And a KVM's address goes as it was typed, with its user name.
        address->setProperty("text", u"192.168.1.32"_s);
        QTRY_VERIFY(user->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(asked.count(), 3);
        QCOMPARE(asked[2][0].toString(), u"192.168.1.32"_s);
        QCOMPARE(asked[2][1].toString(), u"operator"_s);

        // Proxmox's guests chosen (the third choice, after the rebase onto the VNC servers): what is typed is a
        // Proxmox's address, whatever it begins with, and its guests are asked for, as the page asks them; a vnc://
        // one among them, which the listing refuses (test_ui_own_wall_proxmox). The user name's line is the API
        // token's ID, and typed into; the hint the Proxmox's.
        const QSignalSpy listAsked(&m_adding, &qkvm::ui::AddKvmView::listGuestsAsked);
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"proxmox"_s))));
        QTRY_COMPARE(what->property("value").toString(), u"proxmox"_s);
        address->setProperty("text", u"vnc://192.168.1.33"_s);
        QTRY_VERIFY(hint->property("text").toString().startsWith(u"The address of a Proxmox VE host"_s));
        QVERIFY(user->isEnabled());
        QCOMPARE(user->property("label").toString(), u"API token ID"_s);
        user->setProperty("text", u"qkvm@pve!wall"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(asked.count(), 3);
        QCOMPARE(listAsked.count(), 1);
        QCOMPARE(listAsked[0][0].toString(), u"vnc://192.168.1.33"_s);
        QCOMPARE(listAsked[0][1].toString(), u"qkvm@pve!wall"_s);

        // Closed, the box is for KVMs and servers again the next time.
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"vnc"_s))));
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(what->property("value").toString(), u"auto"_s);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aVncSchemeWrittenAmissGoesAsItWasTypedWhateverIsChosen()
    {
        // Outside review c9a-3, L1: "vncs:/10.0.0.6:5901", "vncs//box" and "vnc:/box" (in any case) are not made into
        // vnc://vncs:/... by the box where VNC servers are chosen, which the program would read as a VNC server at a
        // host called "vncs". With either choice they go as they were typed, and the program refuses them
        // (vnc::schemeAmiss, by both rules for an address: test_core_vnc_device, test_core_kvm_probe).
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy asked(&m_adding, &qkvm::ui::AddKvmView::addAsked);
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        auto* what = window->findChild<QQuickItem*>(u"kvmWhat"_s);
        auto* address = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        QVERIFY(what != nullptr && address != nullptr);
        const QStringList amiss{u"vncs:/10.0.0.6:5901"_s, u"vncs//box.lan"_s, u"vnc:/box.lan"_s,
                                u"VNCS:/10.0.0.6:5901"_s, u"Vnc:/box.lan"_s,  u"vNcS//box.lan"_s};
        for (const QString& choice : {u"vnc"_s, u"auto"_s}) {
            QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(choice))));
            QTRY_COMPARE(what->property("value").toString(), choice);
            for (const QString& typed : amiss) {
                address->setProperty("text", typed);
                const qsizetype before = asked.count();
                QVERIFY(QMetaObject::invokeMethod(box, "submit"));
                QCOMPARE(asked.count(), before + 1);
                QCOMPARE(asked.last().at(0).toString(), typed);
            }
        }
        // (One without a scheme, VNC servers chosen, is a vnc:// one still.)
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"vnc"_s))));
        QTRY_COMPARE(what->property("value").toString(), u"vnc"_s);
        address->setProperty("text", u"vncbox.lan:5901"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(asked.last().at(0).toString(), u"vnc://vncbox.lan:5901"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theAddressHintHoldsStillWhateverTheHeightOfItsWords_data()
    {
        QTest::addColumn<QByteArray>("longer");
        QTest::newRow("a VNC server's hint three times as long")
            << QByteArray("IP address or name of the VNC server, with its port after a colon where it is not 5900 "
                          "(192.168.1.20:5901). The password below is the VNC password; the user name is not used.");
        QTest::newRow("a KVM's hint three times as long")
            << QByteArray("IP address or name of the KVM, of a server's management controller (BMC), or of a PC "
                          "with Intel AMT. GL.iNet Comet, PiKVM, JetKVM, Redfish controllers and Intel AMT are "
                          "spoken to by this program itself.");
        // (After the rebase onto the VNC servers: the third choice's hint, a Proxmox's, measured with the others.)
        QTest::newRow("a Proxmox's hint three times as long")
            << QByteArray("The address of a Proxmox VE host (its port after a colon where it is not 8006). The "
                          "virtual machines the API token may see are listed to pick from; to add one at once, put "
                          "its ID after the address (192.168.1.5/100).");
    }

    void theAddressHintHoldsStillWhateverTheHeightOfItsWords()
    {
        // The second reading of c9a, difference 5 (boxes hold still): one of the address's hints taller than the
        // other (a translation, a font, or another choice's hint: the page's Proxmox one is twice as long). The
        // choice changes which stands, and the lines under it, the box and its buttons stay where they are.
        QFETCH(QByteArray, longer);
        ThreeTimesAsLong translation(longer);
        QVERIFY(QCoreApplication::installTranslator(&translation));
        const auto untranslated = qScopeGuard([&translation] { QCoreApplication::removeTranslator(&translation); });
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        window->resize(window->minimumWidth(), window->height());
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        auto* what = window->findChild<QQuickItem*>(u"kvmWhat"_s);
        const auto* hint = window->findChild<QQuickItem*>(u"kvmAddressHint"_s);
        QVERIFY(what != nullptr && hint != nullptr);
        QVERIFY(
            hint->property("text").toString().contains(QString::fromUtf8(longer) + u' ' + QString::fromUtf8(longer)) ==
            longer.startsWith("IP address or name of the KVM"));
        QList<const QQuickItem*> held;
        for (const QString& name :
             {u"kvmUser"_s, u"kvmPassword"_s, u"kvmGroup"_s, u"kvmLines"_s, u"kvmClose"_s, u"kvmAdd"_s}) {
            const auto* one = window->findChild<QQuickItem*>(name);
            QVERIFY2(one != nullptr, qPrintable(name));
            held.append(one);
        }
        const auto standing = [&held, box] {
            QList<QRectF> places;
            for (const QQuickItem* one : std::as_const(held)) {
                places.append(one->mapRectToScene(QRectF(0, 0, one->width(), one->height())));
            }
            places.append(QRectF(box->property("x").toReal(), box->property("y").toReal(),
                                 box->property("width").toReal(), box->property("height").toReal()));
            return places;
        };
        // And the place is as high as the tallest of its hints at its width, and no higher; and the hint that stands is
        // as high as its own measure. A place too tall, or measured at another width or before its words came, holds
        // still as well, and is no place for the hint (outside review c9a-3, L3).
        const auto* place = window->findChild<QQuickItem*>(u"kvmAddressHintPlace"_s);
        QVERIFY(place != nullptr);
        const auto fitsItsTallest = [place, hint]() -> QString {
            qreal tallest = 0;
            int measures = 0;
            for (const QQuickItem* one : place->childItems()) {
                if (one->objectName() != u"kvmAddressHintMeasure"_s) {
                    continue;
                }
                ++measures;
                tallest = std::max(tallest, one->implicitHeight());
                if (one->property("text") == hint->property("text") &&
                    !qFuzzyCompare(one->implicitHeight(), hint->implicitHeight())) {
                    return u"the hint that stands is %1 high, and its measure %2"_s.arg(hint->implicitHeight())
                        .arg(one->implicitHeight());
                }
            }
            if (measures != 3) {
                return u"%1 measures"_s.arg(measures);
            }
            return qFuzzyCompare(place->height(), tallest)
                       ? QString()
                       : u"the place is %1 high, and the tallest hint %2"_s.arg(place->height()).arg(tallest);
        };
        letTheWallComeToRest(window);
        const QList<QRectF> before = standing();
        QString fits = fitsItsTallest();
        QVERIFY2(fits.isEmpty(), qPrintable(fits));
        for (const QString& choice : {u"vnc"_s, u"auto"_s, u"vnc"_s}) {
            QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(choice))));
            QTRY_COMPARE(what->property("value").toString(), choice);
            letTheWallComeToRest(window);
            QCOMPARE(standing(), before);
            fits = fitsItsTallest();
            QVERIFY2(fits.isEmpty(), qPrintable(choice + u": "_s + fits));
        }
        // Proxmox's guests chosen: their list comes below the box's lines, and the lines themselves hold still: the
        // hint's place is as high as before, and the user name's line stands as far under the address.
        const auto* address = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        const auto* user = window->findChild<QQuickItem*>(u"kvmUser"_s);
        QVERIFY(address != nullptr && user != nullptr);
        const qreal placeWas = place->height();
        const QPointF userUnderAddress = user->mapToItem(address, QPointF(0, 0));
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"proxmox"_s))));
        QTRY_COMPARE(what->property("value").toString(), u"proxmox"_s);
        letTheWallComeToRest(window);
        QVERIFY(hint->property("text").toString().startsWith(u"The address of a Proxmox VE host"_s));
        QCOMPARE(place->height(), placeWas);
        QCOMPARE(user->mapToItem(address, QPointF(0, 0)), userUnderAddress);
        // (And since the box keeps one size whichever is chosen, review c9b-4 L7: the box, its buttons and every line
        // in it, all but the height of the lines' own place, which of a Proxmox leaves room for its guests below and
        // scrolls in what is left.)
        static constexpr qsizetype linesAt = 3;
        QCOMPARE(held.at(linesAt)->objectName(), u"kvmLines"_s);
        const auto butTheLinesHeight = [](QList<QRectF> places) {
            places[linesAt].setHeight(0);
            return places;
        };
        QCOMPARE(butTheLinesHeight(standing()), butTheLinesHeight(before));
        fits = fitsItsTallest();
        QVERIFY2(fits.isEmpty(), qPrintable(u"proxmox: "_s + fits));
        // And where the box is narrower than it was when its hints were measured (as a font of Windows', changed while
        // the program runs, makes every line longer), the place is as high as the tallest hint at its new width: each
        // measure that grows says so (outside review c9a-4, L4). Then it holds still again whichever of the three is
        // chosen: the box and every line in it, and of Proxmox's guests the hint's place, the user name's line, and
        // all but the lines' own height as above (after the rebase of the Proxmox VE guests onto the VNC servers: the
        // narrower check over all three choices).
        QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(u"vnc"_s))));
        QTRY_COMPARE(what->property("value").toString(), u"vnc"_s);
        box->setProperty("width", 300);
        letTheWallComeToRest(window);
        fits = fitsItsTallest();
        QVERIFY2(fits.isEmpty(), qPrintable(u"narrower: "_s + fits));
        const QList<QRectF> narrower = standing();
        const qreal placeNarrower = place->height();
        const QPointF userUnderAddressNarrower = user->mapToItem(address, QPointF(0, 0));
        for (const QString& choice : {u"auto"_s, u"vnc"_s, u"proxmox"_s, u"auto"_s}) {
            QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(choice))));
            QTRY_COMPARE(what->property("value").toString(), choice);
            letTheWallComeToRest(window);
            if (choice == u"proxmox"_s) {
                QCOMPARE(place->height(), placeNarrower);
                QCOMPARE(user->mapToItem(address, QPointF(0, 0)), userUnderAddressNarrower);
                QCOMPARE(butTheLinesHeight(standing()), butTheLinesHeight(narrower));
            } else {
                QCOMPARE(standing(), narrower);
            }
            fits = fitsItsTallest();
            QVERIFY2(fits.isEmpty(), qPrintable(u"narrower, "_s + choice + u": "_s + fits));
        }
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // Review c9b-4, L7, the boxes-hold-still rule: whichever is chosen under "What to add", and whatever comes of an
    // adding, the box that adds keeps one size and one place, and so do the choice just used under the hand, the
    // search in its title and its buttons, all in the window; in the window's size and in the smallest.
    void theBoxThatAddsHoldsStillWhicheverIsChosen_data()
    {
        QTest::addColumn<bool>("smallest");
        QTest::newRow("as it opens") << false;
        QTest::newRow("in the smallest window") << true;
    }

    void theBoxThatAddsHoldsStillWhicheverIsChosen()
    {
        QFETCH(bool, smallest);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        if (smallest) {
            window->resize(window->minimumWidth(), window->minimumHeight());
        }
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        auto* what = window->findChild<QQuickItem*>(u"kvmWhat"_s);
        QVERIFY(what != nullptr);
        QList<const QQuickItem*> held;
        for (const QString& name : {u"kvmWhat"_s, u"discoverKvmOpen"_s, u"kvmClose"_s, u"kvmAdd"_s}) {
            const auto* one = window->findChild<QQuickItem*>(name);
            QVERIFY2(one != nullptr, qPrintable(name));
            held.append(one);
        }
        const auto standing = [&held, box] {
            QList<QRectF> places;
            for (const QQuickItem* one : std::as_const(held)) {
                places.append(one->mapRectToScene(QRectF(0, 0, one->width(), one->height())));
            }
            places.append(QRectF(box->property("x").toReal(), box->property("y").toReal(),
                                 box->property("width").toReal(), box->property("height").toReal()));
            return places;
        };
        const QRectF inside(0, 0, window->width(), window->height());
        letTheWallComeToRest(window);
        const QList<QRectF> before = standing();
        for (qsizetype at = 0; at + 1 < before.size(); ++at) {
            QVERIFY2(inside.contains(before.at(at)), qPrintable(held.at(at)->objectName()));
        }
        for (const QString& choice : {u"proxmox"_s, u"vnc"_s, u"proxmox"_s, u"auto"_s}) {
            QVERIFY(QMetaObject::invokeMethod(what, "picked", Q_ARG(QVariant, QVariant(choice))));
            QTRY_COMPARE(what->property("value").toString(), choice);
            letTheWallComeToRest(window);
            QCOMPARE(standing(), before);
        }
        // What came of an adding said, of a KVM: refused in many words, asked, and added.
        const auto* problem = window->findChild<QQuickItem*>(u"kvmProblem"_s);
        const auto* added = window->findChild<QQuickItem*>(u"kvmAdded"_s);
        QVERIFY(problem != nullptr && added != nullptr);
        m_adding.refused(u"This KVM shows a certificate that nobody has vouched for and that is not the one this PC "
                         "remembers for it. Nothing was sent to it. Compare the two before you go on."_s);
        letTheWallComeToRest(window);
        QVERIFY(problem->isVisible());
        QCOMPARE(standing(), before);
        // A KVM whose plain address sends everybody on to HTTPS (web 0.3.2): that address offered, as on the page,
        // the box holding still; taken only when it is chosen, and then added there.
        auto* use = window->findChild<QQuickItem*>(u"kvmUseInstead"_s);
        QVERIFY(use != nullptr && !use->isVisible());
        m_adding.began();
        m_adding.refused(u"This KVM answers on HTTPS: its plain address sends everybody to https://192.168.1.20:8443. "
                         "To use it there, type https://192.168.1.20:8443"_s,
                         false, u"https://192.168.1.20:8443"_s);
        letTheWallComeToRest(window);
        QVERIFY(problem->isVisible() && use->isVisible());
        QCOMPARE(use->property("text").toString(), u"Use https://192.168.1.20:8443"_s);
        QCOMPARE(standing(), before);
        const QSignalSpy asked(&m_adding, &qkvm::ui::AddKvmView::addAsked);
        // (Not with the next KVM typed meanwhile, whose password would go to this one: the offer is of the address it
        // was made for, and is back with that. The same for "Keep both".)
        auto* address = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        QVERIFY(address != nullptr && address->setProperty("text", u"192.168.1.30"_s));
        QVERIFY(!use->isVisible());
        QVERIFY(QMetaObject::invokeMethod(box, "useInstead"));
        QCOMPARE(address->property("text").toString(), u"192.168.1.30"_s);
        QVERIFY(address->setProperty("text", QString()));
        QVERIFY(use->isVisible());
        const auto* keep = window->findChild<QQuickItem*>(u"kvmKeepBoth"_s);
        QVERIFY(keep != nullptr);
        m_adding.began();
        m_adding.refused(u"It says by its number that it is \"Rack\", which is on this wall"_s, true);
        QVERIFY(keep->isVisible());
        QVERIFY(address->setProperty("text", u"192.168.1.30"_s));
        QVERIFY(!keep->isVisible());
        QVERIFY(QMetaObject::invokeMethod(box, "keepBoth"));
        QVERIFY(address->setProperty("text", QString()));
        QVERIFY(keep->isVisible());
        QCOMPARE(asked.count(), 0);
        m_adding.began();
        m_adding.refused(u"This KVM answers on HTTPS"_s, false, u"https://192.168.1.20:8443"_s);
        letTheWallComeToRest(window);
        QVERIFY(use->isVisible());
        // (Its click, as the button says it: the outcome's lines scroll, and it may lie below what is in sight.)
        QVERIFY(QMetaObject::invokeMethod(use, "clicked"));
        QTRY_COMPARE(asked.count(), 1);
        QCOMPARE(asked.constFirst().constFirst().toString(), u"https://192.168.1.20:8443"_s);
        m_adding.began();
        letTheWallComeToRest(window);
        QVERIFY(!use->isVisible());
        QVERIFY(added->isVisible());
        QCOMPARE(standing(), before);
        m_adding.took(u"\"Rack\" added"_s, u"AB:CD:EF"_s);
        letTheWallComeToRest(window);
        QVERIFY(added->isVisible());
        QCOMPARE(standing(), before);
        keepPictureOf(window, smallest ? u"add-holds-still-smallest"_s : u"add-holds-still"_s);
        m_adding.reset();
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxThatAddsAKvmGoesWithThisPcsOwnWall()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        const auto* password = window->findChild<QQuickItem*>(u"kvmPassword"_s);
        QVERIFY(box != nullptr && password != nullptr);
        const QSignalSpy giveUpAsked(&m_adding, &qkvm::ui::AddKvmView::giveUpAsked);

        // Another window went on to a server, and this one shows that server's wall now: the box
        // is not left open over it, with a password typed into it.
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        type(window, u"192.168.1.20"_s);
        QTest::keyClick(window, Qt::Key_Return);
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        session.show(signedIn());
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(giveUpAsked.count(), 0);

        // Nor over the screen that asks for a server; and a KVM that was being asked is given up.
        session.show(atItsOwnWall());
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        m_adding.began();
        session.show({});
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(giveUpAsked.count(), 1);
        m_adding.gaveUp();
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // Review c9b-1, M4 and L3: a Proxmox's guests are in a list of one height of their own from the moment the box is
    // for a Proxmox on. With forty of them only that list scrolls: the box holds still, its buttons where they were and
    // in sight, in the window's size and in the smallest. Before anything is listed it says what comes there, and a
    // list with none says why that may be.
    void theBoxThatAddsAProxmoxsGuestsHoldsStill_data()
    {
        QTest::addColumn<bool>("smallest");
        QTest::newRow("as it opens") << false;
        QTest::newRow("in the smallest window") << true;
    }

    void theBoxThatAddsAProxmoxsGuestsHoldsStill()
    {
        QFETCH(bool, smallest);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        if (smallest) {
            window->resize(window->minimumWidth(), window->minimumHeight());
        }
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(box->setProperty("what", u"proxmox"_s));
        letTheWallComeToRest(window);
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        const QStringList holdStill{u"kvmClose"_s, u"kvmAdd"_s, u"kvmAddTicked"_s, u"kvmGuests"_s, u"kvmGuestsSaid"_s};
        QHash<QString, QRectF> before;
        for (const QString& name : holdStill) {
            const auto* item = window->findChild<QQuickItem*>(name);
            QVERIFY2(item != nullptr && item->isVisible(), qPrintable(name));
            before.insert(name, placeOf(item));
        }
        const auto* said = window->findChild<QQuickItem*>(u"kvmGuestsSaid"_s);
        QVERIFY(said->property("text").toString().contains(u"List its virtual machines"_s));
        QVariantList guests;
        for (int vmid = 100; vmid < 140; ++vmid) {
            guests.append(QVariantMap{{u"vmid"_s, vmid},
                                      {u"node"_s, u"pve1"_s},
                                      {u"name"_s, u"vm%1"_s.arg(vmid)},
                                      {u"status"_s, u"running"_s},
                                      {u"taken"_s, QString()}});
        }
        m_adding.listed(guests, 2);
        auto* list = window->findChild<QQuickItem*>(u"kvmGuests"_s);
        QTRY_COMPARE(list->property("count").toInt(), 40);
        letTheWallComeToRest(window);
        const QRectF inside(0, 0, window->width(), window->height());
        for (const QString& name : holdStill) {
            const auto* item = window->findChild<QQuickItem*>(name);
            QCOMPARE(placeOf(item), before.value(name));
            QVERIFY2(inside.contains(placeOf(item)), qPrintable(name));
        }
        QVERIFY(said->property("text").toString().contains(u"40"_s));
        QVERIFY(said->property("text").toString().contains(u"2 containers"_s));
        // Only the list scrolls: its last guest is reached in it, and stays inside it.
        QVERIFY(list->property("contentHeight").toReal() > list->height());
        QVERIFY(QMetaObject::invokeMethod(list, "positionViewAtEnd"));
        // (A list's lines are its content's items, not the window's children.)
        const auto guestIn = [list](const QString& name) -> QQuickItem* {
            const auto* content = list->property("contentItem").value<QQuickItem*>();
            const QList<QQuickItem*> lines = content != nullptr ? content->childItems() : QList<QQuickItem*>();
            const auto found =
                std::ranges::find_if(lines, [&name](const QQuickItem* one) { return one->objectName() == name; });
            return found == lines.end() ? nullptr : *found;
        };
        QTRY_VERIFY(guestIn(u"kvmGuest139"_s) != nullptr);
        QTRY_VERIFY(placeOf(list).adjusted(0, -1, 0, 1).contains(placeOf(guestIn(u"kvmGuest139"_s))));
        // Review c9b-3, L3: that there are more guests than are seen, by the house's mark at the list's edge.
        // (The mark at the right edge of what it marks, from inside it: at the end of a long list it may stand out
        // below by its least height, as ScrollMark is everywhere.)
        const auto markedIn = [&placeOf](const QQuickItem* mark, const QQuickItem* marked) {
            const QRectF at = placeOf(mark);
            const QRectF in = placeOf(marked).adjusted(0, -1, 0, 1);
            return mark->isVisible() && in.contains(at.topLeft()) && at.right() >= in.right() - 1 &&
                   at.right() <= in.right() + 1;
        };
        const auto* guestsMark = window->findChild<QQuickItem*>(u"kvmGuestsMark"_s);
        QVERIFY(guestsMark != nullptr);
        QVERIFY(markedIn(guestsMark, list));
        keepPictureOf(window, smallest ? u"add-proxmox-guests-smallest"_s : u"add-proxmox-guests"_s);
        // Review c9b-2, M2: a run of thirty adds, one of them refused, and what it says while it goes and after: in a
        // place of one height of its own, which alone scrolls; the buttons, the list and its line where they were,
        // and every added line and the refused one said together.
        auto* outcome = window->findChild<QQuickItem*>(u"kvmOutcome"_s);
        const auto* checking = window->findChild<QQuickItem*>(u"kvmChecking"_s);
        QVERIFY(outcome != nullptr && outcome->isVisible());
        QVERIFY(checking != nullptr && checking->isVisible());
        const QRectF outcomeWas = placeOf(outcome);
        QVERIFY(inside.contains(outcomeWas));
        const QRectF checkingWas = placeOf(checking);
        // (A run before it, whose lines go when this one begins: review c9b-3, L3.)
        m_adding.beganARun();
        m_adding.tookGuest(u"\"vm99\" added (VM 99 on pve1 Proxmox VE 9.2.21)"_s, u"AB:CD:EF"_s);
        m_adding.guestsDone();
        m_adding.beganARun();
        letTheWallComeToRest(window);
        QCOMPARE(checking->property("text").toString(), u"Checking"_s + QChar(0x2026));
        const QRectF seen = placeOf(outcome).adjusted(0, -1, 0, 1);
        const auto* problem = window->findChild<QQuickItem*>(u"kvmProblem"_s);
        const auto* added = window->findChild<QQuickItem*>(u"kvmAdded"_s);
        for (int vmid = 100; vmid < 130; ++vmid) {
            if (vmid == 114) {
                m_adding.refusedGuest(u"This device is already on the wall"_s);
            } else {
                m_adding.tookGuest(u"\"vm%1\" added (VM %1 on pve1 Proxmox VE 9.2.21)"_s.arg(vmid), u"AB:CD:EF"_s);
            }
            letTheWallComeToRest(window);
            for (const QString& name : holdStill) {
                QCOMPARE(placeOf(window->findChild<QQuickItem*>(name)), before.value(name));
            }
            QCOMPARE(placeOf(outcome), outcomeWas);
            QCOMPARE(placeOf(checking), checkingWas);
            // (Its newest line in sight while it goes.)
            QVERIFY2(seen.contains(placeOf(added).bottomLeft() - QPointF(0, 4)), qPrintable(QString::number(vmid)));
        }
        // (While it goes, what it came to so far is said, both kinds: of this run alone, and that there is more.)
        QVERIFY(problem->isVisible() && added->isVisible());
        QCOMPARE(added->property("text").toString().count(u" added (VM "_s), 29);
        QVERIFY(!added->property("text").toString().contains(u"VM 99 "_s));
        const auto* outcomeMark = window->findChild<QQuickItem*>(u"kvmOutcomeMark"_s);
        QVERIFY(outcomeMark != nullptr);
        QVERIFY(markedIn(outcomeMark, outcome));
        m_adding.guestsDone();
        letTheWallComeToRest(window);
        QVERIFY(checking->property("text").toString().isEmpty());
        for (const QString& name : holdStill) {
            const auto* item = window->findChild<QQuickItem*>(name);
            QCOMPARE(placeOf(item), before.value(name));
            QVERIFY2(inside.contains(placeOf(item)), qPrintable(name));
        }
        QCOMPARE(placeOf(outcome), outcomeWas);
        QVERIFY(problem->isVisible() && added->isVisible());
        QCOMPARE(problem->property("text").toString(), u"This device is already on the wall"_s);
        QCOMPARE(added->property("text").toString().count(u" added (VM "_s), 29);
        // The refusal and the first of those added in sight at once when it is over, the rest reached by scrolling that
        // place alone.
        QVERIFY(seen.contains(placeOf(problem)));
        QVERIFY(seen.contains(placeOf(added).topLeft() + QPointF(0, 4)));
        QVERIFY(outcome->property("contentHeight").toReal() > outcome->height());
        QVERIFY(outcome->setProperty("contentY", outcome->property("contentHeight").toReal() - outcome->height()));
        letTheWallComeToRest(window);
        QVERIFY(seen.contains(placeOf(added).bottomLeft() - QPointF(0, 4)));
        for (const QString& name : holdStill) {
            QCOMPARE(placeOf(window->findChild<QQuickItem*>(name)), before.value(name));
        }
        keepPictureOf(window, smallest ? u"add-proxmox-run-smallest"_s : u"add-proxmox-run"_s);
        // A list with none says why that may be.
        m_adding.listed({}, 0);
        QTRY_VERIFY(said->property("text").toString().contains(u"VM.Audit"_s));
        for (const QString& name : holdStill) {
            QCOMPARE(placeOf(window->findChild<QQuickItem*>(name)), before.value(name));
        }
        m_adding.reset();
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxThatAddsAKvmFitsTheSmallestWindow()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        window->resize(window->minimumWidth(), window->minimumHeight());
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        // With the longest it ever says: a complaint of several lines.
        m_adding.refused(u"This KVM shows a certificate that nobody has vouched for and that is not the one this PC "
                         "remembers for it. Nothing was sent to it. Compare the two before you go on."_s);
        QTRY_VERIFY(says(window->contentItem(), m_adding.problem()));
        letTheWallComeToRest(window);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        // What came of it and the buttons are in sight whatever the window's size.
        for (const QString& name : {u"kvmProblem"_s, u"kvmClose"_s, u"kvmAdd"_s, u"kvmLines"_s}) {
            const auto* item = window->findChild<QQuickItem*>(name);
            QVERIFY2(item != nullptr, qPrintable(name));
            QVERIFY2(item->isVisible(), qPrintable(name));
            QVERIFY2(inside.contains(placeOf(item)), qPrintable(name));
        }
        // The lines to type into are scrolled where there is no room for all: each is in sight when
        // the keyboard comes to it, forwards and back.
        const auto* lines = window->findChild<QQuickItem*>(u"kvmLines"_s);
        QVERIFY(lines->property("contentHeight").toReal() > lines->height());
        const QStringList inTurn{u"kvmAddress"_s, u"kvmUser"_s, u"kvmPassword"_s, u"kvmTwoFactor"_s, u"kvmGroup"_s};
        for (int at = 0; at < inTurn.size() * 2 - 1; ++at) {
            const QString& name = inTurn.at(at < inTurn.size() ? at : inTurn.size() * 2 - 2 - at);
            const auto* line = window->findChild<QQuickItem*>(name);
            QVERIFY2(line != nullptr, qPrintable(name));
            // (A switch has the keyboard itself, a line in what is typed into.)
            QTRY_VERIFY2(line->property("hasKeyboard").toBool() || line->hasActiveFocus(), qPrintable(name));
            QTRY_VERIFY2(placeOf(lines).adjusted(0, -1, 0, 1).contains(placeOf(line)), qPrintable(name));
            QTest::keyClick(window, at < inTurn.size() - 1 ? Qt::Key_Tab : Qt::Key_Backtab);
        }
        keepPictureOf(window, u"add-kvm-smallest"_s);
        m_adding.reset();
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aKvmIsChangedFromItsBox()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy chosen(&actions, &qkvm::ui::ActionsView::chosen);
        const QSignalSpy openAsked(&m_editing, &qkvm::ui::EditKvmView::openAsked);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QSignalSpy giveUpAsked(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked);
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        QVERIFY(!box->property("opened").toBool());

        // The menu of a KVM of this PC's own wall has the row that leads to the box, among those
        // that lead elsewhere; chosen, the program is told which.
        qkvm::ui::MenuOf of;
        of.machine.id = u"0a1b2c3d"_s;
        of.machine.name = u"NAS"_s;
        of.machine.host = u"192.168.1.22"_s;
        of.machine.kind = u"kvmd"_s;
        of.machine.own = true;
        of.status = qkvm::core::Status{};
        of.status->state = u"online"_s;
        actions.showMenu(qkvm::ui::shown(qkvm::ui::menuFor(of)));
        const QObject* menu = window->findChild<QObject*>(u"machineMenu"_s);
        QTRY_VERIFY(menu->property("opened").toBool());
        const QQuickItem* row = theOne(window, u"row:edit"_s);
        QVERIFY(row != nullptr);
        QVERIFY(saying(window->contentItem(), u"Edit…"_s) != nullptr);
        keepPictureOf(window, u"machine-menu-own"_s);
        clickOn(window, row);
        QTRY_COMPARE(chosen.count(), 1);
        QCOMPARE(chosen[0][0].toString(), u"edit"_s);
        // The program closes the menu and asks for the box; the window passes that to its own
        // box's view, and the program fills the box and opens it.
        actions.showMenu({});
        emit actions.editAsked(u"0a1b2c3d"_s, false);
        QCOMPARE(openAsked.count(), 1);
        QCOMPARE(openAsked[0][0].toString(), u"0a1b2c3d"_s);
        QCOMPARE(openAsked[0][1].toBool(), false);
        QVERIFY(!box->property("opened").toBool());
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        QTRY_VERIFY(!menu->property("opened").toBool());

        // The KVM as it is on the wall stands in its lines; no password does, and the line for
        // one says that an empty one changes nothing.
        QVERIFY(says(window->contentItem(), u"Edit \"NAS\""_s));
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* address = window->findChild<QQuickItem*>(u"editAddress"_s);
        const auto* user = window->findChild<QQuickItem*>(u"editUser"_s);
        const auto* password = window->findChild<QQuickItem*>(u"editPassword"_s);
        const auto* group = window->findChild<QQuickItem*>(u"editGroup"_s);
        const auto* remove = window->findChild<QQuickItem*>(u"editRemove"_s);
        const auto* review = window->findChild<QQuickItem*>(u"editReview"_s);
        const auto* cancel = window->findChild<QQuickItem*>(u"editCancel"_s);
        const auto* save = window->findChild<QQuickItem*>(u"editSave"_s);
        QVERIFY(name != nullptr && address != nullptr && user != nullptr && password != nullptr && group != nullptr);
        QVERIFY(remove != nullptr && review != nullptr && cancel != nullptr && save != nullptr);
        QCOMPARE(name->property("text").toString(), u"NAS"_s);
        QCOMPARE(address->property("text").toString(), u"192.168.1.22"_s);
        QCOMPARE(user->property("text").toString(), u"admin"_s);
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(password->property("placeholder").toString(), u"Unchanged"_s);
        QVERIFY(password->property("secret").toBool());
        QCOMPARE(group->property("text").toString(), u"Rack A"_s);
        for (const QString& text :
             {u"Name"_s, u"Address"_s, u"Type: GL.iNet Comet / PiKVM"_s, u"User name"_s, u"Password"_s,
              u"Leave empty to keep the saved one."_s, u"Group"_s, u"Remembered SHA-256: "_s + writtenOne()}) {
            QVERIFY2(says(window->contentItem(), text), qPrintable(text));
        }
        // Its buttons, all of one height: the way off the wall at the left, the one that saves at
        // the right.
        QVERIFY(remove->isVisible() && review->isVisible() && cancel->isVisible() && save->isVisible());
        QCOMPARE(remove->property("text").toString(), u"Remove"_s);
        QCOMPARE(review->property("text").toString(), u"Review certificate"_s);
        QCOMPARE(cancel->property("text").toString(), u"Cancel"_s);
        QCOMPARE(save->property("text").toString(), u"Save"_s);
        QVERIFY(remove->property("danger").toBool());
        QVERIFY(save->property("primary").toBool());
        QVERIFY(!review->property("primary").toBool() && !cancel->property("primary").toBool());
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        letTheWallComeToRest(window);
        QVERIFY(placeOf(remove).right() < placeOf(review).left());
        QVERIFY(placeOf(review).right() < placeOf(cancel).left());
        QVERIFY(placeOf(cancel).right() < placeOf(save).left());
        for (const QQuickItem* button : {remove, review, cancel, save}) {
            QCOMPARE(placeOf(button).top(), placeOf(save).top());
            QCOMPARE(button->height(), save->height());
        }
        keepPictureOf(window, u"edit-kvm"_s);

        // The keyboard is in the name's line. Another name is typed over the one that stands
        // there, and Enter saves: with what stands in the lines, and no password.
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        type(window, u"Storage"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(saveAsked.count(), 1);
        QCOMPARE(saveAsked[0][0].toString(), u"0a1b2c3d"_s);
        QCOMPARE(saveAsked[0][1].toString(), u"Storage"_s);
        QCOMPARE(saveAsked[0][2].toString(), u"192.168.1.22"_s);
        QCOMPARE(saveAsked[0][3].toString(), u"admin"_s);
        QCOMPARE(saveAsked[0][4].toString(), QString());
        QCOMPARE(saveAsked[0][5].toString(), u"Rack A"_s);

        // While the KVM is asked: said so at the button that asked, nothing more is asked, and the
        // box is not left by a slip of the hand. The buttons stay where they are.
        const QRectF cancelWas = placeOf(cancel);
        const QRectF saveWas = placeOf(save);
        m_editing.began(u"saving"_s);
        QTRY_COMPARE(save->property("text").toString(), u"Checking…"_s);
        QCOMPARE(review->property("text").toString(), u"Review certificate"_s);
        QVERIFY(!save->isEnabled() && !review->isEnabled() && !remove->isEnabled());
        QVERIFY(!name->isEnabled() && !password->isEnabled());
        QVERIFY(!box->property("closesBeside").toBool());
        QVERIFY(!box->property("canClose").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(saveAsked.count(), 1);
        QVERIFY(box->property("opened").toBool());
        letTheWallComeToRest(window);
        QCOMPARE(placeOf(cancel), cancelWas);
        QCOMPARE(placeOf(save), saveWas);
        // (The pacing's third reading.) Its sign-in waits for an earlier one to that KVM to be answered: said plainly,
        // in the window's corner, once a saving, and nothing of the box moves for it.
        const QString checking = save->property("text").toString();
        m_editing.signInWaits();
        m_editing.signInWaits();
        QTRY_COMPARE(toldBy(actions).size(), 1);
        QVERIFY2(toldBy(actions).constFirst().endsWith(
                     u": Waiting for an earlier sign-in to this KVM to be answered before this one is sent."_s),
                 qPrintable(toldBy(actions).constFirst()));
        QVERIFY(m_editing.waitsForAnotherSignIn());
        letTheWallComeToRest(window);
        QCOMPARE(save->property("text").toString(), checking);
        QCOMPARE(placeOf(cancel), cancelWas);
        QCOMPARE(placeOf(save), saveWas);
        keepPictureOf(window, u"edit-kvm-checking"_s);
        // It is given up with the button that says so, which does not close the box.
        QVERIFY(cancel->isEnabled());
        clickOn(window, cancel);
        QCOMPARE(giveUpAsked.count(), 1);
        QVERIFY(box->property("opened").toBool());
        m_editing.gaveUp();
        QTRY_COMPARE(save->property("text").toString(), u"Save"_s);
        // What was typed stands, and the keyboard is back in the line it was in (the click on the
        // button took it away).
        QCOMPARE(name->property("text").toString(), u"Storage"_s);
        QTRY_VERIFY(name->property("hasKeyboard").toBool());

        // A password is typed with it, and refused: why is said, and what was typed stands as it
        // was, to be put right, with the keyboard in the line it was typed in.
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(password->property("hasKeyboard").toBool());
        type(window, u"not it"_s);
        clickOn(window, save);
        QCOMPARE(saveAsked.count(), 2);
        QCOMPARE(saveAsked[1][4].toString(), u"not it"_s);
        m_editing.began(u"saving"_s);
        m_editing.refused(u"Login rejected - check the username and password"_s);
        // (Looked for in the box: a card of the wall behind it says the same of its own KVM.)
        const auto* problem = window->findChild<QQuickItem*>(u"editProblem"_s);
        QVERIFY(problem != nullptr);
        QTRY_VERIFY(isSeen(problem));
        QCOMPARE(problem->property("text").toString(), u"Login rejected - check the username and password"_s);
        QCOMPARE(save->property("text").toString(), u"Save"_s);
        QVERIFY(save->isEnabled());
        QCOMPARE(name->property("text").toString(), u"Storage"_s);
        QCOMPARE(password->property("text").toString(), u"not it"_s);
        QTRY_VERIFY(password->property("hasKeyboard").toBool());
        QVERIFY(box->property("opened").toBool());
        keepPictureOf(window, u"edit-kvm-refused"_s);

        // The next try says nothing of the last one. It is saved: the box closes, that is told in
        // the window's corner as the page tells it, and nothing that was typed is kept, the
        // password least of all.
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        type(window, u"secret"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(saveAsked.count(), 3);
        QCOMPARE(saveAsked[2][4].toString(), u"secret"_s);
        m_editing.began(u"saving"_s);
        QTRY_VERIFY(!isSeen(problem));
        m_editing.saved(u"Storage"_s);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(toldBy(actions).filter(u"ok: "_s), QStringList{u"ok: Storage saved"_s});
        QTRY_VERIFY(saying(window->contentItem(), u"Storage saved"_s) != nullptr);
        for (const QQuickItem* line : {name, address, user, password, group}) {
            QCOMPARE(line->property("text").toString(), QString());
        }
        QCOMPARE(m_editing.machine(), QString());
        QCOMPARE(m_editing.name(), QString());
        QCOMPARE(m_editing.certificate(), QString());
        QVERIFY(!m_editing.busy());
        QCOMPARE(giveUpAsked.count(), 1);
        keepPictureOf(window, u"edit-kvm-saved"_s);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void removingAGuestStartedFromAnImageSaysWhatBecomesOfItsBootOrder()
    {
        // The outside review of the wave 2 desktop, 6.4: a guest started from an image "until unmounted" keeps the boot
        // order it had beside its card alone. Removing the card forgot it, and no box said so: added again, an unmount
        // had nothing to put back, and the guest kept its CD-ROM drive first. The question says so before the yes.
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        qkvm::ui::EditKvmView::Shown guest = aKvmOfTheWall();
        guest.family = u"proxmox"_s;
        guest.address = u"pve.lan/pve1/100"_s;
        guest.bootOrderWas = u"scsi0;net0"_s;
        guest.bootOrderWritten = u"ide2;scsi0;net0"_s;
        m_editing.show(guest, false);
        QTRY_VERIFY(box->property("opened").toBool());
        const auto* remove = window->findChild<QQuickItem*>(u"editRemove"_s);
        const auto* no = window->findChild<QQuickItem*>(u"removeNo"_s);
        const auto* said = window->findChild<QQuickItem*>(u"removeBootOrder"_s);
        QVERIFY(remove != nullptr && no != nullptr && said != nullptr);
        QVERIFY(!said->isVisible());
        clickOn(window, remove);
        QTRY_VERIFY(says(window->contentItem(), u"Remove \"NAS\"?"_s));
        QVERIFY(said->isVisible());
        QCOMPARE(
            said->property("text").toString(),
            u"qKVM changed this guest's boot order to ide2;scsi0;net0 to start it from an image, and has not put "
            "back the order it had, scsi0;net0. Removing the card forgets that order: the guest keeps the one it "
            "has now. To have it put back, take the image out first; or set it on Proxmox (Options, Boot Order)."_s);
        keepPictureOf(window, u"edit-guest-remove-boot-order"_s);
        clickOn(window, no);
        QTRY_VERIFY(!said->isVisible());
        // A guest with no boot order from before, and any other card: nothing of one is said.
        m_editing.closed();
        guest.bootOrderWas.clear();
        guest.bootOrderWritten.clear();
        m_editing.show(guest, false);
        QTRY_VERIFY(box->property("opened").toBool());
        clickOn(window, remove);
        QTRY_VERIFY(says(window->contentItem(), u"Remove \"NAS\"?"_s));
        QVERIFY(!said->isVisible());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aKvmIsTakenOffTheWallFromItsBoxOnceThatWasAskedAbout()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy removeAsked(&m_editing, &qkvm::ui::EditKvmView::removeAsked);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);

        // A KVM that is spoken to over plain HTTP: its address is typed back with that before it,
        // and the box says what that means, in the place of a certificate. It has none to review.
        qkvm::ui::EditKvmView::Shown plain = aKvmOfTheWall();
        plain.address = u"http://192.168.1.22:8080"_s;
        plain.certificate.clear();
        plain.https = false;
        plain.overPlainHttp = true;
        plain.group.clear();
        m_editing.show(plain, false);
        QTRY_VERIFY(box->property("opened").toBool());
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* address = window->findChild<QQuickItem*>(u"editAddress"_s);
        const auto* password = window->findChild<QQuickItem*>(u"editPassword"_s);
        const auto* group = window->findChild<QQuickItem*>(u"editGroup"_s);
        const auto* lines = window->findChild<QQuickItem*>(u"editLines"_s);
        const auto* remove = window->findChild<QQuickItem*>(u"editRemove"_s);
        const auto* review = window->findChild<QQuickItem*>(u"editReview"_s);
        const auto* cancel = window->findChild<QQuickItem*>(u"editCancel"_s);
        const auto* save = window->findChild<QQuickItem*>(u"editSave"_s);
        const auto* no = window->findChild<QQuickItem*>(u"removeNo"_s);
        const auto* yes = window->findChild<QQuickItem*>(u"removeYes"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"removeWarning"_s);
        const auto* isPlain = window->findChild<QQuickItem*>(u"editPlain"_s);
        const auto* certificate = window->findChild<QQuickItem*>(u"editCertificate"_s);
        QVERIFY(name != nullptr && address != nullptr && password != nullptr && group != nullptr && lines != nullptr);
        QVERIFY(remove != nullptr && review != nullptr && cancel != nullptr && save != nullptr);
        QVERIFY(no != nullptr && yes != nullptr && warning != nullptr && isPlain != nullptr && certificate != nullptr);
        QCOMPARE(address->property("text").toString(), u"http://192.168.1.22:8080"_s);
        QCOMPARE(group->property("text").toString(), QString());
        QCOMPARE(group->property("placeholder").toString(), u"None"_s);
        QVERIFY(isPlain->isVisible());
        QCOMPARE(isPlain->property("text").toString(),
                 u"This KVM is spoken to over plain HTTP: its password, and what is seen and typed there, can be "
                 "read on the way."_s);
        QVERIFY(!certificate->isVisible());
        QVERIFY(!review->isVisible());
        QVERIFY(remove->isVisible() && cancel->isVisible() && save->isVisible());
        QVERIFY(!no->isVisible() && !yes->isVisible() && !warning->isVisible());
        keepPictureOf(window, u"edit-kvm-plain"_s);

        // Something is typed, and then "Remove": it is asked about first, in the box itself, in
        // the place of the lines. The keyboard is at the no.
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        type(window, u"Storage"_s);
        clickOn(window, remove);
        QTRY_VERIFY(says(window->contentItem(), u"Remove \"NAS\"?"_s));
        QVERIFY(!says(window->contentItem(), u"Edit \"NAS\""_s));
        QVERIFY(warning->isVisible());
        QCOMPARE(warning->property("text").toString(), u"The KVM disappears from the wall and its saved password is "
                                                       "erased. The KVM itself is not touched."_s);
        QVERIFY(!isSeen(name) && !isSeen(password) && !isSeen(isPlain));
        QVERIFY(no->isVisible() && yes->isVisible());
        QVERIFY(!remove->isVisible() && !cancel->isVisible() && !save->isVisible() && !review->isVisible());
        QCOMPARE(no->property("text").toString(), u"Cancel"_s);
        QCOMPARE(yes->property("text").toString(), u"Remove"_s);
        QVERIFY(yes->property("danger").toBool());
        QTRY_VERIFY(no->hasActiveFocus());
        QCOMPARE(removeAsked.count(), 0);
        keepPictureOf(window, u"edit-kvm-remove"_s);
        // Enter is no yes, and what is typed goes nowhere.
        QTest::keyClick(window, Qt::Key_Return);
        type(window, u"yes"_s);
        QCOMPARE(removeAsked.count(), 0);
        QCOMPARE(saveAsked.count(), 0);

        // The no leads back to the lines, as they were typed into.
        clickOn(window, no);
        QTRY_VERIFY(says(window->contentItem(), u"Edit \"NAS\""_s));
        QVERIFY(isSeen(name) && !warning->isVisible() && !yes->isVisible());
        QCOMPARE(name->property("text").toString(), u"Storage"_s);
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QCOMPARE(removeAsked.count(), 0);

        // The yes asks the program. Where it is refused, that is said under the question.
        clickOn(window, remove);
        QTRY_VERIFY(yes->isVisible());
        clickOn(window, yes);
        QCOMPARE(removeAsked.count(), 1);
        QCOMPARE(removeAsked[0][0].toString(), u"0a1b2c3d"_s);
        m_editing.began(u"removing"_s);
        m_editing.refused(u"Something else is being done to NAS at this moment. Wait for it to finish."_s);
        QTRY_VERIFY(says(window->contentItem(),
                         u"Something else is being done to NAS at this moment. Wait for it to finish."_s));
        QVERIFY(says(window->contentItem(), u"Remove \"NAS\"?"_s));
        QVERIFY(box->property("opened").toBool());
        keepPictureOf(window, u"edit-kvm-remove-refused"_s);
        // Taken off: the box closes. Nothing is told for it (the KVM is seen to be gone), and
        // nothing of it is kept.
        clickOn(window, yes);
        QCOMPARE(removeAsked.count(), 2);
        m_editing.began(u"removing"_s);
        m_editing.removed(u"NAS"_s);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(actions.notices()->count(), 0);
        QCOMPARE(name->property("text").toString(), QString());
        QCOMPARE(address->property("text").toString(), QString());
        QCOMPARE(m_editing.machine(), QString());
        QCOMPARE(m_editing.problem(), QString());

        // Opened again, for another KVM, it begins at its lines, with that one in them.
        qkvm::ui::EditKvmView::Shown other = aKvmOfTheWall();
        other.id = u"11223344"_s;
        other.called = u"192.168.1.30"_s;
        other.inASentence = u"192.168.1.30"_s;
        other.name.clear();
        other.address = u"192.168.1.30"_s;
        m_editing.show(other, false);
        QTRY_VERIFY(box->property("opened").toBool());
        // (One that has no name is called by where it is, in the title and in the empty line.)
        QVERIFY(says(window->contentItem(), u"Edit 192.168.1.30"_s));
        QVERIFY(isSeen(name) && !warning->isVisible());
        QCOMPARE(name->property("text").toString(), QString());
        QCOMPARE(name->property("placeholder").toString(), u"192.168.1.30"_s);
        QCOMPARE(address->property("text").toString(), u"192.168.1.30"_s);
        QVERIFY(review->isVisible());
        QVERIFY(certificate->isVisible());
        QVERIFY(!isPlain->isVisible());

        // The question, and then the box's own way out: nothing was asked, and nothing is kept.
        type(window, u"a name"_s);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        clickOn(window, remove);
        QTRY_VERIFY(yes->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(removeAsked.count(), 2);
        QCOMPARE(saveAsked.count(), 0);
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(name->property("text").toString(), QString());
        QCOMPARE(m_editing.machine(), QString());
        // And "Cancel" under the lines closes it as well.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(isSeen(name) && !yes->isVisible());
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        type(window, u"a password"_s);
        clickOn(window, cancel);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(m_editing.machine(), QString());
        QCOMPARE(saveAsked.count(), 0);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theCertificateOfAKvmIsLookedAtInItsBoxAndSaidYesToWithAClickOnItsButton_data()
    {
        QTest::addColumn<bool>("pendingLayout");
        QTest::newRow("initial layout") << false;
        QTest::newRow("pending window layout") << true;
    }

    void theCertificateOfAKvmIsLookedAtInItsBoxAndSaidYesToWithAClickOnItsButton()
    {
        QFETCH(bool, pendingLayout);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy reviewAsked(&m_editing, &qkvm::ui::EditKvmView::reviewAsked);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QSignalSpy removeAsked(&m_editing, &qkvm::ui::EditKvmView::removeAsked);
        const QSignalSpy giveUpAsked(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked);
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* review = window->findChild<QQuickItem*>(u"editReview"_s);
        const auto* save = window->findChild<QQuickItem*>(u"editSave"_s);
        const auto* certificates = window->findChild<QQuickItem*>(u"certificates"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* match = window->findChild<QQuickItem*>(u"certificatesMatch"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(name != nullptr && review != nullptr && save != nullptr && certificates != nullptr);
        QVERIFY(remembered != nullptr && presented != nullptr && match != nullptr && warning != nullptr);
        QVERIFY(close != nullptr && trust != nullptr);
        QVERIFY(!certificates->isVisible() && !close->isVisible() && !trust->isVisible());
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };

        // Something is typed, and then "Review certificate": the program is asked, the button
        // says so meanwhile and keeps its place, and the lines stay until the two are there.
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        type(window, u"Storage"_s);
        if (pendingLayout) {
            window->resize(window->width() - 262, window->height() + 46);
        }
        // Both positions describe rendered layouts. clickOn() also waits for a
        // frame; comparing an unpolished baseline with that frame races resize.
        letTheWallComeToRest(window);
        const QRectF reviewWas = placeOf(review);
        clickOn(window, review);
        QCOMPARE(reviewAsked.count(), 1);
        QCOMPARE(reviewAsked[0][0].toString(), u"0a1b2c3d"_s);
        m_editing.began(u"looking"_s);
        QTRY_COMPARE(review->property("text").toString(), u"Checking…"_s);
        QCOMPARE(save->property("text").toString(), u"Save"_s);
        QVERIFY(!review->isEnabled() && !save->isEnabled());
        QVERIFY(isSeen(name) && !certificates->isVisible());
        letTheWallComeToRest(window);
        QCOMPARE(placeOf(review), reviewWas);

        // The same KVM as before: the two certificates in the place of the lines, each whole, in
        // lines of eight; that they match; and the way back, which is no yes to anything.
        m_editing.reviewed(oneCertificate(), oneCertificate());
        QTRY_VERIFY(certificates->isVisible());
        QVERIFY(says(window->contentItem(), u"\"NAS\" certificate"_s));
        QVERIFY(!says(window->contentItem(), u"Edit \"NAS\""_s));
        QVERIFY(!isSeen(name) && !review->isVisible() && !save->isVisible());
        QVERIFY(says(remembered, u"Remembered by qKVM:"_s));
        QVERIFY(says(remembered, oneInLines()));
        QVERIFY(says(presented, u"Presented by the device right now:"_s));
        QVERIFY(says(presented, oneInLines()));
        QVERIFY(match->isVisible());
        QCOMPARE(match->property("text").toString(), u"They match. qKVM is talking to the same KVM as before."_s);
        QVERIFY(!warning->isVisible());
        QVERIFY(close->isVisible());
        QCOMPARE(close->property("text").toString(), u"Close"_s);
        QVERIFY(!trust->isVisible());
        // Side by side, to be compared line by line; and not cut: every letter of each has its
        // room, inside its own half of the box.
        letTheWallComeToRest(window);
        QCOMPARE(placeOf(remembered).bottom(), placeOf(presented).bottom());
        QVERIFY(placeOf(remembered).right() < placeOf(presented).left());
        QCOMPARE(remembered->width(), presented->width());
        for (const QQuickItem* one : {remembered, presented}) {
            QList<const QQuickItem*> written;
            lines(one, written);
            written.removeIf([](const QQuickItem* line) { return !line->isVisible(); });
            QCOMPARE(written.size(), 2);
            for (const QQuickItem* line : std::as_const(written)) {
                QVERIFY(line->width() >= line->implicitWidth() - 0.5);
                QVERIFY(line->height() >= line->implicitHeight() - 0.5);
                QVERIFY(placeOf(one).adjusted(-0.5, -0.5, 0.5, 0.5).contains(placeOf(line)));
            }
        }
        keepPictureOf(window, u"edit-kvm-review-match"_s);
        clickOn(window, close);
        QTRY_VERIFY(says(window->contentItem(), u"Edit \"NAS\""_s));
        QVERIFY(isSeen(name) && !certificates->isVisible());
        // What was typed into the lines stands, and the two are forgotten.
        QCOMPARE(name->property("text").toString(), u"Storage"_s);
        QVERIFY(!m_editing.isReviewed());
        QCOMPARE(trustAsked.count(), 0);
        QVERIFY(box->property("opened").toBool());

        // It shows another one: both, the page's warning, and the yes, which does not stand out.
        clickOn(window, review);
        QCOMPARE(reviewAsked.count(), 2);
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(certificates->isVisible());
        QVERIFY(says(remembered, oneInLines()));
        QVERIFY(says(presented, anotherInLines()));
        QVERIFY(!match->isVisible());
        QVERIFY(warning->isVisible());
        QCOMPARE(warning->property("text").toString(),
                 u"A KVM gets a new certificate after a factory reset or some firmware updates. If neither happened, "
                 "something else may be answering at this address: do not trust it."_s);
        QVERIFY(close->isVisible() && trust->isVisible());
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        QCOMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QVERIFY(!trust->property("primary").toBool());
        // The yes is not in the row of the way back, where every other state of the box has its
        // buttons: it stands in the line of the title, above the two it is said to.
        letTheWallComeToRest(window);
        QVERIFY(placeOf(trust).bottom() < placeOf(certificates).top());
        QVERIFY(placeOf(certificates).bottom() < placeOf(close).top());
        QCOMPARE(trust->height(), close->height());
        keepPictureOf(window, u"edit-kvm-review-another"_s);

        // Enter, the space bar and what is typed do nothing here: a yes is a click on its button.
        // The keyboard is at neither button. (Tried once the button takes a click: a key that
        // did nothing before that would show nothing.)
        QTRY_VERIFY(trust->isEnabled());
        QTRY_VERIFY(certificates->hasActiveFocus());
        QVERIFY(!trust->hasActiveFocus() && !close->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Enter);
        QTest::keyClick(window, Qt::Key_Space);
        type(window, u"yes"_s);
        QCOMPARE(trustAsked.count(), 0);
        QCOMPARE(saveAsked.count(), 0);
        QCOMPARE(removeAsked.count(), 0);
        QVERIFY(certificates->isVisible());
        QVERIFY(box->property("opened").toBool());

        // The click: the program is asked to have the KVM known by exactly what the box shows.
        const QRectF closeWas = placeOf(close);
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 1);
        QCOMPARE(trustAsked[0][0].toString(), u"0a1b2c3d"_s);
        QCOMPARE(trustAsked[0][1].toByteArray(), anotherCertificate());
        m_editing.began(u"trusting"_s);
        QTRY_COMPARE(trust->property("text").toString(), u"Checking…"_s);
        QVERIFY(!trust->isEnabled());
        QVERIFY(!box->property("canClose").toBool());
        letTheWallComeToRest(window);
        QCOMPARE(placeOf(close), closeWas);
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(box->property("opened").toBool());
        // The KVM shows yet another by now: said, nothing is trusted, and the two stay as they
        // were shown. The keyboard is not left on the button that was clicked.
        m_editing.refused(u"The device now presents a different certificate than the one shown"_s);
        QTRY_VERIFY(
            says(window->contentItem(), u"The device now presents a different certificate than the one shown"_s));
        QVERIFY(certificates->isVisible());
        QVERIFY(says(presented, anotherInLines()));
        QCOMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QTRY_VERIFY(certificates->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Enter);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(trustAsked.count(), 1);
        keepPictureOf(window, u"edit-kvm-review-refused"_s);

        // A yes that is being asked is given up with "Cancel", and the two stay to be looked at.
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 2);
        m_editing.began(u"trusting"_s);
        QTRY_COMPARE(trust->property("text").toString(), u"Checking…"_s);
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        clickOn(window, close);
        QCOMPARE(giveUpAsked.count(), 1);
        m_editing.gaveUp();
        QTRY_COMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QVERIFY(certificates->isVisible());
        QVERIFY(box->property("opened").toBool());
        QTRY_VERIFY(certificates->hasActiveFocus());

        // Said yes to, and trusted: the box closes, and that is told as the page tells it.
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 3);
        QCOMPARE(trustAsked[2][1].toByteArray(), anotherCertificate());
        m_editing.began(u"trusting"_s);
        m_editing.trusted(u"NAS"_s);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(toldBy(actions), QStringList{u"ok: NAS: certificate trusted"_s});
        QCOMPARE(m_editing.presented(), QString());
        QVERIFY(!m_editing.isReviewed());
        QCOMPARE(name->property("text").toString(), QString());

        // A KVM that is known by no certificate yet (Windows vouched for it): that is said in the
        // place of one, and the one it shows can be said yes to.
        qkvm::ui::EditKvmView::Shown vouchedFor = aKvmOfTheWall();
        vouchedFor.certificate.clear();
        m_editing.show(vouchedFor, false);
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(says(window->contentItem(), u"No certificate remembered yet."_s));
        QVERIFY(isSeen(name) && !certificates->isVisible());
        clickOn(window, review);
        m_editing.began(u"looking"_s);
        m_editing.reviewed({}, oneCertificate());
        QTRY_VERIFY(certificates->isVisible());
        QVERIFY(says(remembered, u"none yet"_s));
        QVERIFY(says(presented, oneInLines()));
        QVERIFY(warning->isVisible() && trust->isVisible());
        keepPictureOf(window, u"edit-kvm-review-none-yet"_s);
        // "Cancel" leads back to the lines, and nothing was trusted.
        clickOn(window, close);
        QTRY_VERIFY(isSeen(name));
        QCOMPARE(trustAsked.count(), 3);
        // What shows the certificate of another card of the wall: named, and no yes; where that is by what a VNC
        // server's certificate says (two displays behind one TLS proxy may be both), the road there is (review cx6-2,
        // L2: the box said that each needs a certificate of its own).
        for (const bool saysSo : {true, false}) {
            clickOn(window, review);
            m_editing.began(u"looking"_s);
            m_editing.reviewed(oneCertificate(), anotherCertificate(), u"\"Display one\""_s, saysSo);
            QTRY_VERIFY(certificates->isVisible());
            QVERIFY(m_editing.presentedSaysSo() == saysSo);
            const QString said = warning->property("text").toString();
            QVERIFY2(said.startsWith(u"What answers at this address shows the certificate of \"Display one\", which is "
                                     "on this wall."_s),
                     qPrintable(said));
            QVERIFY2(said.endsWith(saysSo ? u"then remove this card and add it again, with Keep both."_s
                                          : u"then each needs one of its own before both can be on the wall."_s),
                     qPrintable(said));
            QVERIFY(!m_editing.mayTrust());
            clickOn(window, close);
            QTRY_VERIFY(isSeen(name));
        }
        QCOMPARE(trustAsked.count(), 3);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theButtonOnACardOpensTheBoxForItsKvm()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        // Two KVMs with a button on their cards: one that refused the sign-in, and one that shows
        // another certificate than it is known by.
        QList<qkvm::ui::WallTile> tiles = qkvm::ui::pretendWall();
        const auto refused = std::ranges::find_if(
            tiles, [](const qkvm::ui::WallTile& tile) { return tile.action == u"Update login"_s; });
        QVERIFY(refused != tiles.end());
        const QString refusedKey = refused->key;
        const auto offline =
            std::ranges::find_if(tiles, [](const qkvm::ui::WallTile& tile) { return tile.state == u"offline"_s; });
        QVERIFY(offline != tiles.end());
        offline->state = u"error"_s;
        offline->label = u"Problem"_s;
        offline->title = u"Problem"_s;
        offline->text = u"Certificate does not match the one saved for this device"_s;
        offline->action = u"Review certificate"_s;
        const QString anotherKey = offline->key;
        wall.machines()->setTiles(tiles);
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy cardActionAsked(&actions, &qkvm::ui::ActionsView::cardActionAsked);
        const QSignalSpy openAsked(&m_editing, &qkvm::ui::EditKvmView::openAsked);
        const QSignalSpy reviewAsked(&m_editing, &qkvm::ui::EditKvmView::reviewAsked);
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        // Two cards have a button, and no other.
        QTRY_COMPARE(seenNamed(window, u"cardAction"_s), 2);
        keepPictureOf(window, u"own-wall-card-buttons"_s);

        // "Update login": the program is told whose card it was.
        const QQuickItem* update = inCard(cardOf(window->contentItem(), refusedKey), u"cardAction"_s);
        QVERIFY(update != nullptr);
        QCOMPARE(update->property("text").toString(), u"Update login"_s);
        clickOn(window, update);
        QCOMPARE(cardActionAsked.count(), 1);
        QCOMPARE(cardActionAsked[0][0].toString(), refusedKey);
        // (A click on the button is not a click on the card: the machine is not shown large.)
        QCOMPARE(wall.enlarged(), QString());
        // The program asks for the box, the window passes that to its own box's view, and the
        // program opens the box at its lines.
        emit actions.editAsked(refusedKey, false);
        QCOMPARE(openAsked.count(), 1);
        QCOMPARE(openAsked[0][0].toString(), refusedKey);
        QCOMPARE(openAsked[0][1].toBool(), false);
        qkvm::ui::EditKvmView::Shown kvm = aKvmOfTheWall();
        kvm.id = refusedKey;
        kvm.called = u"Backup box"_s;
        kvm.inASentence = u"\"Backup box\""_s;
        kvm.name = u"Backup box"_s;
        m_editing.show(kvm, false);
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(says(window->contentItem(), u"Edit \"Backup box\""_s));
        QCOMPARE(reviewAsked.count(), 0);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // "Review certificate": the box is opened for the certificate alone. It shows the one the
        // KVM is known by at once, and that the one it shows now is being read.
        const QQuickItem* look = inCard(cardOf(window->contentItem(), anotherKey), u"cardAction"_s);
        QVERIFY(look != nullptr);
        QCOMPARE(look->property("text").toString(), u"Review certificate"_s);
        clickOn(window, look);
        QCOMPARE(cardActionAsked.count(), 2);
        QCOMPARE(cardActionAsked[1][0].toString(), anotherKey);
        emit actions.editAsked(anotherKey, true);
        QCOMPARE(openAsked.count(), 2);
        QCOMPARE(openAsked[1][0].toString(), anotherKey);
        QCOMPARE(openAsked[1][1].toBool(), true);
        kvm.id = anotherKey;
        kvm.called = u"Old server"_s;
        kvm.inASentence = u"\"Old server\""_s;
        kvm.name = u"Old server"_s;
        m_editing.show(kvm, true);
        QTRY_VERIFY(box->property("opened").toBool());
        QCOMPARE(reviewAsked.count(), 1);
        QCOMPARE(reviewAsked[0][0].toString(), anotherKey);
        m_editing.began(u"looking"_s);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* certificates = window->findChild<QQuickItem*>(u"certificates"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        const auto* remove = window->findChild<QQuickItem*>(u"editRemove"_s);
        QVERIFY(name != nullptr && certificates != nullptr && remembered != nullptr && presented != nullptr);
        QVERIFY(close != nullptr && trust != nullptr && remove != nullptr);
        QVERIFY(says(window->contentItem(), u"\"Old server\" certificate"_s));
        QTRY_VERIFY(certificates->isVisible());
        QVERIFY(!isSeen(name) && !remove->isVisible());
        QVERIFY(says(remembered, oneInLines()));
        QTRY_VERIFY(says(presented, u"Checking…"_s));
        QVERIFY(!trust->isVisible());
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        keepPictureOf(window, u"edit-kvm-review-reading"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(says(presented, anotherInLines()));
        QVERIFY(trust->isVisible());
        QTRY_VERIFY(certificates->hasActiveFocus());
        // Its "Cancel" leaves the box: there are no lines to go back to. Nothing was trusted.
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        clickOn(window, close);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(trustAsked.count(), 0);
        QCOMPARE(m_editing.machine(), QString());

        // Where the certificate could not be read, that is said in the same place, and the box
        // has only its way out.
        m_editing.show(kvm, true);
        QTRY_VERIFY(box->property("opened").toBool());
        QCOMPARE(reviewAsked.count(), 2);
        m_editing.began(u"looking"_s);
        m_editing.refused(u"Device is unreachable"_s);
        const auto* problem = window->findChild<QQuickItem*>(u"editProblem"_s);
        QVERIFY(problem != nullptr);
        QTRY_VERIFY(isSeen(problem));
        QCOMPARE(problem->property("text").toString(), u"Device is unreachable"_s);
        QVERIFY(certificates->isVisible());
        QVERIFY(!presented->isVisible() && !trust->isVisible() && !isSeen(name));
        QCOMPARE(close->property("text").toString(), u"Close"_s);
        keepPictureOf(window, u"edit-kvm-review-unreachable"_s);
        clickOn(window, close);
        QTRY_VERIFY(!box->property("opened").toBool());

        // A machine that is shown large has the same button, and it leads the same way.
        wall.enlarge(refusedKey);
        QTRY_VERIFY(window->findChild<QQuickItem*>(u"enlargedScreen"_s) != nullptr);
        const QQuickItem* large = inCard(window->findChild<QQuickItem*>(u"enlargedScreen"_s), u"cardAction"_s);
        QVERIFY(large != nullptr);
        QTRY_VERIFY(isSeen(large));
        clickOn(window, large);
        QCOMPARE(cardActionAsked.count(), 3);
        QCOMPARE(cardActionAsked[2][0].toString(), refusedKey);
        wall.closeEnlarged();

        // At a server's wall nobody is led to this box, whatever asks.
        session.show(signedIn());
        emit actions.editAsked(refusedKey, false);
        emit actions.editAsked(anotherKey, true);
        QCOMPARE(openAsked.count(), 2);
        QVERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    // While machines are picked, or the wall's order is made, nothing on a card does anything else: the button of what
    // it says and the numbers of a KVM's computers take no key and no focus then. Tab came to them under what lies over
    // the card, and Enter or Space opened a box in the middle of it, or changed the KVM to another computer.
    // (last-changes, 4)
    void aCardsOwnButtonsRestWhileCardsArePickedOrMoved()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        const QList<qkvm::ui::WallTile> tiles = qkvm::ui::pretendWall();
        const auto refused = std::ranges::find_if(
            tiles, [](const qkvm::ui::WallTile& tile) { return tile.action == u"Update login"_s; });
        const auto rack =
            std::ranges::find_if(tiles, [](const qkvm::ui::WallTile& tile) { return tile.ports.size() > 1; });
        QVERIFY(refused != tiles.end() && rack != tiles.end());
        wall.machines()->setTiles(tiles);
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy cardActionAsked(&actions, &qkvm::ui::ActionsView::cardActionAsked);
        const QSignalSpy portAsked(&actions, &qkvm::ui::ActionsView::portAsked);
        QTRY_COMPARE(seenNamed(window, u"cardAction"_s), 1);

        // What the keyboard comes to by Tab, once around the window.
        const auto byTab = [window] {
            QStringList names;
            const QQuickItem* first = nullptr;
            for (int step = 0; step < 500; ++step) {
                QTest::keyClick(window, Qt::Key_Tab);
                const QQuickItem* at = window->activeFocusItem();
                if (at == nullptr || at == first) {
                    break;
                }
                first = first == nullptr ? at : first;
                names.append(at->objectName());
            }
            return names;
        };
        QStringList reached = byTab();
        QVERIFY(reached.contains(u"cardAction"_s) && reached.contains(u"port"_s));
        wall.setSelecting(true);
        reached = byTab();
        QVERIFY(reached.size() >= tiles.size()); // (each card, which is what is picked)
        QVERIFY(!reached.contains(u"cardAction"_s) && !reached.contains(u"port"_s));
        wall.setSelecting(false);
        wall.arrange();
        QTRY_VERIFY(wall.arranging());
        reached = byTab();
        QVERIFY(reached.contains(u"placeField"_s));
        QVERIFY(!reached.contains(u"cardAction"_s) && !reached.contains(u"port"_s));
        wall.stopArranging();
        QTRY_VERIFY(!wall.arranging());

        // Picking begun with S, the keyboard on one of them: Enter and Space pick its card, as with the keyboard on the
        // card. Once it is over, the button is worked with the keyboard as before.
        const auto theKeyboardComesTo = [window](const QQuickItem* one) {
            for (int step = 0; step < 500 && window->activeFocusItem() != one; ++step) {
                QTest::keyClick(window, Qt::Key_Tab);
            }
            return window->activeFocusItem() == one;
        };
        const QQuickItem* update = inCard(cardOf(window->contentItem(), refused->key), u"cardAction"_s);
        QVERIFY(update != nullptr);
        QList<const QQuickItem*> numbers;
        named(cardOf(window->contentItem(), rack->key), u"port"_s, numbers);
        QCOMPARE(numbers.size(), rack->ports.size());
        int cardActions = 0;
        int ports = 0;
        for (const auto& [button, key] : {std::pair(update, refused->key), std::pair(numbers.at(1), rack->key)}) {
            QVERIFY(theKeyboardComesTo(button));
            QTest::keyClick(window, Qt::Key_S);
            QTRY_VERIFY(wall.selecting());
            QTest::keyClick(window, Qt::Key_Return);
            QCOMPARE(wall.pickedMachines(), QStringList{key});
            QTest::keyClick(window, Qt::Key_Space);
            QVERIFY(wall.pickedMachines().isEmpty());
            QCOMPARE(cardActionAsked.count(), cardActions);
            QCOMPARE(portAsked.count(), ports);
            QTest::keyClick(window, Qt::Key_S);
            QTRY_VERIFY(!wall.selecting());
            QVERIFY(theKeyboardComesTo(button));
            QTest::keyClick(window, Qt::Key_Space);
            (button == update ? cardActions : ports) += 1;
            QCOMPARE(cardActionAsked.count(), cardActions);
            QCOMPARE(portAsked.count(), ports);
        }
        QCOMPARE(cardActionAsked.at(0).at(0).toString(), refused->key);
        QCOMPARE(portAsked.at(0).at(0).toString(), rack->key);
        QCOMPARE(portAsked.at(0).at(1).toInt(), 1);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxThatChangesAKvmFitsTheSmallestWindow()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        window->resize(window->minimumWidth(), window->minimumHeight());
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        // With the longest it ever says: a complaint of several lines.
        const QString complaint =
            u"This device is on the wall over HTTPS. It is not changed to plain HTTP at the same address, where its "
            "password would travel unencrypted. To use it that way, remove it from the wall and add it again."_s;
        m_editing.began(u"saving"_s);
        m_editing.refused(complaint);
        QTRY_VERIFY(says(window->contentItem(), complaint));
        letTheWallComeToRest(window);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        const auto isInSight = [&](const QString& name) {
            const auto* item = window->findChild<QQuickItem*>(name);
            return item != nullptr && isSeen(item) && inside.contains(placeOf(item));
        };
        // What came of it and the buttons are in sight whatever the window's size.
        for (const QString& name :
             {u"editProblem"_s, u"editRemove"_s, u"editReview"_s, u"editCancel"_s, u"editSave"_s, u"editLines"_s}) {
            QVERIFY2(isInSight(name), qPrintable(name));
        }
        // The lines to type into are scrolled where there is no room for all, and a mark says so:
        // each is in sight when the keyboard comes to it, forwards and back.
        const auto* lines = window->findChild<QQuickItem*>(u"editLines"_s);
        const auto* mark = window->findChild<QQuickItem*>(u"editScrollMark"_s);
        QVERIFY(lines->property("contentHeight").toReal() > lines->height());
        QVERIFY(mark != nullptr && mark->isVisible());
        // (Beside the lines, in the box's margin: over none of them.)
        QVERIFY(placeOf(mark).left() >= placeOf(lines).right());
        QVERIFY(inside.contains(placeOf(mark)));
        const QStringList inTurn{u"editName"_s,     u"editAddress"_s,   u"editUser"_s,
                                 u"editPassword"_s, u"editTwoFactor"_s, u"editGroup"_s};
        for (int at = 0; at < inTurn.size() * 2 - 1; ++at) {
            const QString& name = inTurn.at(at < inTurn.size() ? at : inTurn.size() * 2 - 2 - at);
            const auto* line = window->findChild<QQuickItem*>(name);
            QVERIFY2(line != nullptr, qPrintable(name));
            // (A switch has the keyboard itself, a line in what is typed into.)
            QTRY_VERIFY2(line->property("hasKeyboard").toBool() || line->hasActiveFocus(), qPrintable(name));
            QTRY_VERIFY2(placeOf(lines).adjusted(0, -1, 0, 1).contains(placeOf(line)), qPrintable(name));
            QTest::keyClick(window, at < inTurn.size() - 1 ? Qt::Key_Tab : Qt::Key_Backtab);
        }
        keepPictureOf(window, u"edit-kvm-smallest"_s);

        // A KVM whose plain address sends everybody on to HTTPS (web 0.3.2): that address offered, in sight with the
        // buttons. Chosen, it goes into the address line and the keyboard to the password, as on the page; nothing is
        // saved by itself.
        m_editing.began(u"saving"_s);
        m_editing.refused(u"This KVM answers on HTTPS: its plain address sends everybody to https://192.168.1.20:8443. "
                          "To use it there, type https://192.168.1.20:8443"_s,
                          false, u"https://192.168.1.20:8443"_s);
        QTRY_VERIFY(isInSight(u"editUseInstead"_s));
        for (const QString& name : {u"editProblem"_s, u"editCancel"_s, u"editSave"_s}) {
            QVERIFY2(isInSight(name), qPrintable(name));
        }
        auto* use = window->findChild<QQuickItem*>(u"editUseInstead"_s);
        QCOMPARE(use->property("text").toString(), u"Use https://192.168.1.20:8443"_s);
        const QSignalSpy savedAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        clickOn(window, use);
        const auto* address = window->findChild<QQuickItem*>(u"editAddress"_s);
        QTRY_COMPARE(address->property("text").toString(), u"https://192.168.1.20:8443"_s);
        QTRY_VERIFY(window->findChild<QQuickItem*>(u"editPassword"_s)->property("hasKeyboard").toBool());
        QTRY_VERIFY(!use->isVisible());
        QCOMPARE(savedAsked.count(), 0);
        m_editing.began(u"saving"_s);
        m_editing.refused(complaint);
        QTRY_VERIFY(says(window->contentItem(), complaint));

        // The question before the KVM is taken off: all of it, and its two buttons. What was
        // complained of under the lines is not said under the question: it is not about that.
        clickOn(window, window->findChild<QQuickItem*>(u"editRemove"_s));
        QTRY_VERIFY(isInSight(u"removeWarning"_s));
        for (const QString& name : {u"removeNo"_s, u"removeYes"_s}) {
            QVERIFY2(isInSight(name), qPrintable(name));
        }
        QVERIFY(!says(window->contentItem(), complaint));
        letTheWallComeToRest(window);
        QVERIFY(!mark->isVisible());
        keepPictureOf(window, u"edit-kvm-remove-smallest"_s);
        clickOn(window, window->findChild<QQuickItem*>(u"removeNo"_s));
        QTRY_VERIFY(isInSight(u"editSave"_s));
        QVERIFY(says(window->contentItem(), complaint));

        // And the two certificates, with the warning and a complaint under them: all of it is in
        // sight at once, so that nobody says yes with the warning out of sight.
        clickOn(window, window->findChild<QQuickItem*>(u"editReview"_s));
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isInSight(u"reviewTrust"_s));
        QVERIFY(!says(window->contentItem(), complaint));
        QTRY_VERIFY_WITH_TIMEOUT(window->findChild<QQuickItem*>(u"reviewTrust"_s)->isEnabled(), 5000);
        clickOn(window, window->findChild<QQuickItem*>(u"reviewTrust"_s));
        m_editing.began(u"trusting"_s);
        m_editing.refused(u"The device now presents a different certificate than the one shown"_s);
        QTRY_VERIFY(
            says(window->contentItem(), u"The device now presents a different certificate than the one shown"_s));
        letTheWallComeToRest(window);
        for (const QString& name : {u"certificateRemembered"_s, u"certificatePresented"_s, u"certificateWarning"_s,
                                    u"editProblem"_s, u"reviewClose"_s, u"reviewTrust"_s, u"editLines"_s}) {
            QVERIFY2(isInSight(name), qPrintable(name));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        QVERIFY(!mark->isVisible());
        keepPictureOf(window, u"edit-kvm-review-smallest"_s);

        // So with the two of a saving that was refused over what is shown at the address that
        // was typed, where what stands over the second takes a line more.
        clickOn(window, window->findChild<QQuickItem*>(u"reviewClose"_s));
        QTRY_VERIFY(isInSight(u"editSave"_s));
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30:8443"_s);
        QTRY_VERIFY(isInSight(u"reviewTrust"_s));
        letTheWallComeToRest(window);
        for (const QString& name : {u"certificateRemembered"_s, u"certificatePresented"_s, u"certificateWarning"_s,
                                    u"reviewClose"_s, u"reviewTrust"_s, u"editLines"_s}) {
            QVERIFY2(isInSight(name), qPrintable(name));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        QVERIFY(!mark->isVisible());
        keepPictureOf(window, u"edit-kvm-another-at-a-new-address-smallest"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxThatChangesAKvmGoesWithThisPcsOwnWall()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* password = window->findChild<QQuickItem*>(u"editPassword"_s);
        QVERIFY(box != nullptr && name != nullptr && password != nullptr);
        const QSignalSpy giveUpAsked(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked);

        // Another window went on to a server, and this one shows that server's wall now: the box
        // is not left open over it, with a password typed into it and a KVM of another wall in it.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        session.show(signedIn());
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(name->property("text").toString(), QString());
        QCOMPARE(m_editing.machine(), QString());
        QCOMPARE(giveUpAsked.count(), 0);

        // Nor over the screen that asks for a server; and what was being asked is given up.
        session.show(atItsOwnWall());
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        session.show({});
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(giveUpAsked.count(), 1);
        QVERIFY(!m_editing.busy());
        QCOMPARE(m_editing.machine(), QString());

        // So with the two certificates on show, and a yes to one of them on its way.
        session.show(atItsOwnWall());
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        m_editing.trust();
        m_editing.began(u"trusting"_s);
        session.show(signedIn());
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(giveUpAsked.count(), 2);
        QVERIFY(!m_editing.isReviewed());
        QCOMPARE(m_editing.presented(), QString());
        // What comes for it afterwards is nobody's: nothing is told, and the box stays closed.
        m_editing.trusted(u"NAS"_s);
        QTest::qWait(100);
        QVERIFY(!box->property("opened").toBool());
        QCOMPARE(m_noActions.back()->notices()->count(), 0);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatIsShownAtAnAddressThatWasTypedIsLookedAtInTheBoxBeforeThePasswordGoesThere()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const QSignalSpy giveUpAsked(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked);
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* address = window->findChild<QQuickItem*>(u"editAddress"_s);
        const auto* password = window->findChild<QQuickItem*>(u"editPassword"_s);
        const auto* cancel = window->findChild<QQuickItem*>(u"editCancel"_s);
        const auto* save = window->findChild<QQuickItem*>(u"editSave"_s);
        const auto* certificates = window->findChild<QQuickItem*>(u"certificates"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* match = window->findChild<QQuickItem*>(u"certificatesMatch"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        const auto* problem = window->findChild<QQuickItem*>(u"editProblem"_s);
        const auto* saved = window->findChild<QQuickItem*>(u"editSaved"_s);
        const auto* savedCertificate = window->findChild<QQuickItem*>(u"editSavedCertificate"_s);
        QVERIFY(name != nullptr && address != nullptr && password != nullptr && cancel != nullptr && save != nullptr);
        QVERIFY(certificates != nullptr && remembered != nullptr && presented != nullptr && match != nullptr);
        QVERIFY(warning != nullptr && close != nullptr && trust != nullptr && problem != nullptr);
        QVERIFY(saved != nullptr && savedCertificate != nullptr);
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };

        // Another address is typed over the one that stands there, and its password with it.
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(address->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        type(window, u"192.168.1.30"_s);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(password->property("hasKeyboard").toBool());
        type(window, u"secret"_s);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(saveAsked.count(), 1);
        QCOMPARE(saveAsked[0][2].toString(), u"192.168.1.30"_s);
        QCOMPARE(saveAsked[0][4].toString(), u"secret"_s);
        QCOMPARE(saveAsked[0][6].toByteArray(), QByteArray());
        m_editing.began(u"saving"_s);
        QTRY_COMPARE(save->property("text").toString(), u"Checking…"_s);
        QVERIFY(!trust->isVisible());

        // What answers there shows another certificate than the KVM is known by: the two in the
        // place of the lines, as a look at its certificate shows them, the second under what
        // says where it was shown; the page's warning; the way back; and the yes.
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30"_s);
        QTRY_VERIFY(certificates->isVisible());
        QVERIFY(says(window->contentItem(), u"\"NAS\" certificate"_s));
        QVERIFY(!says(window->contentItem(), u"Edit \"NAS\""_s));
        QVERIFY(!isSeen(name) && !isSeen(password) && !save->isVisible() && !cancel->isVisible());
        QVERIFY(says(remembered, u"Remembered by qKVM:"_s));
        QVERIFY(says(remembered, oneInLines()));
        QVERIFY(says(presented, u"Presented right now at the new address, 192.168.1.30:"_s));
        QVERIFY(says(presented, anotherInLines()));
        QVERIFY(!says(presented, u"Presented by the device right now:"_s));
        QVERIFY(!match->isVisible());
        QVERIFY(warning->isVisible());
        QCOMPARE(warning->property("text").toString(),
                 u"A KVM gets a new certificate after a factory reset or some firmware updates. If neither happened, "
                 "something else may be answering at this address: do not trust it."_s);
        QVERIFY(!isSeen(problem));
        QVERIFY(close->isVisible() && trust->isVisible());
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        QCOMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QVERIFY(!trust->property("primary").toBool());
        // Side by side, each whole in its own half, though what stands over the second is longer.
        letTheWallComeToRest(window);
        QCOMPARE(placeOf(remembered).bottom(), placeOf(presented).bottom());
        QVERIFY(placeOf(remembered).right() < placeOf(presented).left());
        for (const QQuickItem* one : {remembered, presented}) {
            QList<const QQuickItem*> written;
            lines(one, written);
            written.removeIf([](const QQuickItem* line) { return !line->isVisible(); });
            QCOMPARE(written.size(), 2);
            for (const QQuickItem* line : std::as_const(written)) {
                // (What says where it was shown takes a second line, and is whole on the two.)
                QVERIFY(line->property("contentWidth").toReal() <= line->width() + 0.5);
                QVERIFY(line->height() >= line->implicitHeight() - 0.5);
                QVERIFY(placeOf(one).adjusted(-0.5, -0.5, 0.5, 0.5).contains(placeOf(line)));
            }
        }
        keepPictureOf(window, u"edit-kvm-another-at-a-new-address"_s);
        // The keyboard is at neither button, and no key is a yes.
        QTRY_VERIFY(trust->isEnabled());
        QTRY_VERIFY(certificates->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Enter);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(saveAsked.count(), 1);
        QCOMPARE(trustAsked.count(), 0);

        // The way back: the lines as they were typed into, the password too. Nothing was asked.
        clickOn(window, close);
        QTRY_VERIFY(isSeen(name));
        QVERIFY(says(window->contentItem(), u"Edit \"NAS\""_s));
        QVERIFY(!certificates->isVisible() && !trust->isVisible());
        QCOMPARE(address->property("text").toString(), u"192.168.1.30"_s);
        QCOMPARE(password->property("text").toString(), u"secret"_s);
        QCOMPARE(saveAsked.count(), 1);
        QVERIFY(!m_editing.differs());
        QVERIFY(box->property("opened").toBool());

        // Saved again, it is shown again; and the yes is a click on its button, once it takes
        // one. It asks for the saving of what stands in the lines, and the program hands the
        // certificate that is shown on with it.
        clickOn(window, save);
        QCOMPARE(saveAsked.count(), 2);
        QCOMPARE(saveAsked[1][6].toByteArray(), QByteArray());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30"_s);
        QTRY_VERIFY(isSeen(trust));
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 3);
        QCOMPARE(saveAsked[2][0].toString(), u"0a1b2c3d"_s);
        QCOMPARE(saveAsked[2][1].toString(), u"NAS"_s);
        QCOMPARE(saveAsked[2][2].toString(), u"192.168.1.30"_s);
        QCOMPARE(saveAsked[2][3].toString(), u"admin"_s);
        QCOMPARE(saveAsked[2][4].toString(), u"secret"_s);
        QCOMPARE(saveAsked[2][5].toString(), u"Rack A"_s);
        QCOMPARE(saveAsked[2][6].toByteArray(), anotherCertificate());
        QCOMPARE(trustAsked.count(), 0);
        // While it is asked: said at the button, and "Cancel" gives it up; the two stay.
        m_editing.began(u"saving"_s);
        QTRY_COMPARE(trust->property("text").toString(), u"Checking…"_s);
        QVERIFY(!trust->isEnabled());
        QVERIFY(!box->property("canClose").toBool());
        clickOn(window, close);
        QCOMPARE(giveUpAsked.count(), 1);
        QCOMPARE(giveUpAsked[0][0].toBool(), false);
        m_editing.gaveUp();
        QTRY_COMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QVERIFY(certificates->isVisible());

        // A yes that is refused (the password is not the KVM's): said at the lines, where it is
        // put right. What was typed stands, and the two are shown no longer.
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 4);
        m_editing.began(u"saving"_s);
        m_editing.refused(u"Login rejected - check the username and password"_s);
        QTRY_VERIFY(isSeen(name));
        QVERIFY(!certificates->isVisible() && !trust->isVisible());
        QTRY_VERIFY(isSeen(problem));
        QCOMPARE(problem->property("text").toString(), u"Login rejected - check the username and password"_s);
        QCOMPARE(password->property("text").toString(), u"secret"_s);
        QCOMPARE(address->property("text").toString(), u"192.168.1.30"_s);

        // And one that is taken: the box does not close. It says that the KVM was saved, and
        // shows what it is known by from now on, whole; its lines are the KVM as it is now, and
        // the password that was typed is gone.
        clickOn(window, save);
        QCOMPARE(saveAsked.count(), 5);
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30"_s);
        QTRY_VERIFY(isSeen(trust));
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 6);
        QCOMPARE(saveAsked[5][6].toByteArray(), anotherCertificate());
        m_editing.began(u"saving"_s);
        qkvm::ui::EditKvmView::Shown now = movedKvm(false);
        now.address = u"192.168.1.30"_s;
        m_editing.savedAndStays(now);
        QTRY_VERIFY(isSeen(saved));
        QVERIFY(box->property("opened").toBool());
        QVERIFY(isSeen(name) && !certificates->isVisible() && !trust->isVisible() && !isSeen(problem));
        QCOMPARE(saved->property("text").toString(), u"\"NAS\" saved"_s);
        QVERIFY(isSeen(savedCertificate));
        QCOMPARE(savedCertificate->property("text").toString(), u"Remembered SHA-256: "_s + writtenAnother());
        QVERIFY(savedCertificate->height() >= savedCertificate->implicitHeight() - 0.5);
        QCOMPARE(address->property("text").toString(), u"192.168.1.30"_s);
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(cancel->property("text").toString(), u"Done"_s);
        QCOMPARE(actions.notices()->count(), 0);
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        keepPictureOf(window, u"edit-kvm-saved-known-by-another"_s);
        // Its way out closes it, and nothing of it is kept.
        clickOn(window, cancel);
        QTRY_VERIFY(!box->property("opened").toBool());
        QCOMPARE(m_editing.savedAs(), QString());
        QCOMPARE(m_editing.machine(), QString());
        QCOMPARE(giveUpAsked.count(), 1);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatASavingChangedOfHowAKvmIsKnownOrSpokenToIsInSightInTheBoxThatStays_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void whatASavingChangedOfHowAKvmIsKnownOrSpokenToIsInSightInTheBoxThatStays()
    {
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* address = window->findChild<QQuickItem*>(u"editAddress"_s);
        const auto* password = window->findChild<QQuickItem*>(u"editPassword"_s);
        const auto* group = window->findChild<QQuickItem*>(u"editGroup"_s);
        const auto* saved = window->findChild<QQuickItem*>(u"editSaved"_s);
        const auto* savedPlain = window->findChild<QQuickItem*>(u"editSavedPlain"_s);
        const auto* savedCertificate = window->findChild<QQuickItem*>(u"editSavedCertificate"_s);
        const auto* problem = window->findChild<QQuickItem*>(u"editProblem"_s);
        const auto* cancel = window->findChild<QQuickItem*>(u"editCancel"_s);
        QVERIFY(name != nullptr && address != nullptr && password != nullptr && group != nullptr);
        QVERIFY(saved != nullptr && savedPlain != nullptr && savedCertificate != nullptr && problem != nullptr);
        QVERIFY(cancel != nullptr);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto isInSight = [&](const QQuickItem* item) {
            return isSeen(item) && inside.contains(item->mapRectToScene(QRectF(0, 0, item->width(), item->height())));
        };
        const QString sizes = u"-%1x%2"_s.arg(size.width()).arg(size.height());
        QVERIFY(!isSeen(saved) && !isSeen(savedPlain) && !isSeen(savedCertificate));

        // Saved at another address, where it is known by another certificate: the box stays, and
        // says so under its lines, where it is in sight whatever the window's size. The
        // certificate is there whole, to be compared with what the KVM says of itself.
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        type(window, u"secret"_s);
        m_editing.began(u"saving"_s);
        m_editing.savedAndStays(movedKvm(false));
        QTRY_VERIFY(isSeen(saved));
        letTheWallComeToRest(window);
        QVERIFY(isInSight(saved) && isInSight(savedCertificate) && isInSight(cancel));
        QVERIFY(!isSeen(savedPlain) && !isSeen(problem));
        QCOMPARE(saved->property("text").toString(), u"\"NAS\" saved"_s);
        QCOMPARE(savedCertificate->property("text").toString(), u"Remembered SHA-256: "_s + writtenAnother());
        QVERIFY(savedCertificate->height() >= savedCertificate->implicitHeight() - 0.5);
        QVERIFY(savedCertificate->width() >= savedCertificate->property("contentWidth").toReal() - 0.5);
        QCOMPARE(cancel->property("text").toString(), u"Done"_s);
        // The lines are the KVM as it is now, and no password.
        QCOMPARE(address->property("text").toString(), u"192.168.1.30:8443"_s);
        QCOMPARE(password->property("text").toString(), QString());
        QVERIFY(box->property("opened").toBool());
        keepPictureOf(window, u"edit-kvm-saved-known-by-another"_s + sizes);

        // The next thing that is asked says nothing of the last. Saved to where it is spoken to
        // in the clear: that is said as what it is, and no certificate is.
        m_editing.began(u"saving"_s);
        QTRY_VERIFY(!isSeen(saved));
        QCOMPARE(cancel->property("text").toString(), u"Cancel"_s);
        m_editing.savedAndStays(movedKvm(true));
        QTRY_VERIFY(isSeen(savedPlain));
        letTheWallComeToRest(window);
        QVERIFY(isInSight(saved) && isInSight(savedPlain) && isInSight(cancel));
        QVERIFY(!isSeen(savedCertificate));
        QCOMPARE(savedPlain->property("text").toString(),
                 u"This KVM is spoken to over plain HTTP: its password, and what is seen and typed there, can be "
                 "read on the way."_s);
        QVERIFY(savedPlain->property("text").toString().contains(u"over plain HTTP"_s));
        QCOMPARE(address->property("text").toString(), u"http://192.168.1.30:8080"_s);
        keepPictureOf(window, u"edit-kvm-saved-in-the-clear"_s + sizes);

        // And one that Windows vouches for from now on is known by no certificate: said so.
        qkvm::ui::EditKvmView::Shown vouchedFor = movedKvm(false);
        vouchedFor.certificate.clear();
        m_editing.began(u"saving"_s);
        m_editing.savedAndStays(vouchedFor);
        QTRY_VERIFY(isSeen(savedCertificate));
        QCOMPARE(savedCertificate->property("text").toString(), u"No certificate remembered yet."_s);
        // And a JetKVM that answers over HTTPS now, at its own host, which it was saved over: said so,
        // above the certificate it is known by from here on; and of nothing else.
        const auto* savedOverHttps = window->findChild<QQuickItem*>(u"editSavedOverHttps"_s);
        QVERIFY(savedOverHttps != nullptr);
        QVERIFY(!isSeen(savedOverHttps));
        m_editing.began(u"saving"_s);
        m_editing.savedAndStays(movedKvm(false), true);
        QTRY_VERIFY(isSeen(savedOverHttps));
        letTheWallComeToRest(window);
        QCOMPARE(savedOverHttps->property("text").toString(), u"It answers over HTTPS now."_s);
        QVERIFY(isInSight(savedOverHttps) && isInSight(savedCertificate));
        QVERIFY(savedOverHttps->mapToScene(QPointF(0, 0)).y() < savedCertificate->mapToScene(QPointF(0, 0)).y());
        m_editing.began(u"saving"_s);
        m_editing.savedAndStays(vouchedFor);
        QTRY_VERIFY(isSeen(savedCertificate));
        QVERIFY(!isSeen(savedOverHttps));
        // Where the address that was asked is another than the one typed (a JetKVM asked both ways), the line
        // says that one from here on.
        m_editing.retype(u"http://192.168.1.31"_s);
        QTRY_COMPARE(address->property("text").toString(), u"http://192.168.1.31"_s);

        // A KVM that another window changed meanwhile: why it was not saved is said, the lines
        // are filled anew with it as it is, and what was typed is gone, the password too.
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        type(window, u"Typed"_s);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        type(window, u"secret"_s);
        QCOMPARE(name->property("text").toString(), u"Typed"_s);
        QCOMPARE(password->property("text").toString(), u"secret"_s);
        const QString changedMeanwhile =
            u"This device was changed meanwhile. Look at it again. The fields were filled in again with what is saved "
            "now."_s;
        qkvm::ui::EditKvmView::Shown renamed = aKvmOfTheWall();
        renamed.called = u"Storage"_s;
        renamed.inASentence = u"\"Storage\""_s;
        renamed.name = u"Storage"_s;
        renamed.group = u"Rack B"_s;
        m_editing.began(u"saving"_s);
        m_editing.refusedOver(renamed, changedMeanwhile);
        QTRY_VERIFY(isSeen(problem));
        letTheWallComeToRest(window);
        QVERIFY(isInSight(problem) && isInSight(cancel));
        QCOMPARE(problem->property("text").toString(), changedMeanwhile);
        QVERIFY(!isSeen(saved));
        QVERIFY(says(window->contentItem(), u"Edit \"Storage\""_s));
        QCOMPARE(name->property("text").toString(), u"Storage"_s);
        QCOMPARE(address->property("text").toString(), u"192.168.1.22"_s);
        QCOMPARE(group->property("text").toString(), u"Rack B"_s);
        QCOMPARE(password->property("text").toString(), QString());
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        keepPictureOf(window, u"edit-kvm-changed-meanwhile"_s + sizes);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aBoxIsClosedFromOutsideWithNothingKeptOfWhatWasTyped()
    {
        // Whoever keeps the windows closes the boxes of a window that is out of sight (behind
        // the program's icon): what was typed into them is emptied, the password least of all
        // left in a line nobody sees.
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_editing.closed();
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* editBox = window->findChild<QObject*>(u"editKvm"_s);
        QObject* addBox = window->findChild<QObject*>(u"addKvm"_s);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* password = window->findChild<QQuickItem*>(u"editPassword"_s);
        const auto* newAddress = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        const auto* newPassword = window->findChild<QQuickItem*>(u"kvmPassword"_s);
        QVERIFY(editBox != nullptr && addBox != nullptr && name != nullptr && password != nullptr);
        QVERIFY(newAddress != nullptr && newPassword != nullptr);
        const QSignalSpy giveUpAsked(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked);
        const QSignalSpy givingUpAnAdding(&m_adding, &qkvm::ui::AddKvmView::giveUpAsked);

        // The box that changes a KVM, with a password typed into it.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(editBox->property("opened").toBool());
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        m_editing.close();
        QTRY_VERIFY(!editBox->property("opened").toBool());
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(name->property("text").toString(), QString());
        QCOMPARE(m_editing.machine(), QString());
        QCOMPARE(giveUpAsked.count(), 0);
        // And with a saving under way, and the two certificates of one that was refused: given
        // up, by a box that hears nothing of it any more.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(editBox->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30"_s);
        m_editing.began(u"saving"_s);
        m_editing.close();
        QTRY_VERIFY(!editBox->property("opened").toBool());
        QCOMPARE(giveUpAsked.count(), 1);
        QCOMPARE(giveUpAsked[0][0].toBool(), true);
        QVERIFY(!m_editing.busy());
        QVERIFY(!m_editing.differs());
        QCOMPARE(m_editing.presented(), QString());

        // The box that adds one, with an address and a password typed into it.
        QVERIFY(QMetaObject::invokeMethod(addBox, "open"));
        QTRY_VERIFY(addBox->property("opened").toBool());
        type(window, u"192.168.1.20"_s);
        QTest::keyClick(window, Qt::Key_Return);
        type(window, u"a password"_s);
        QCOMPARE(newPassword->property("text").toString(), u"a password"_s);
        m_adding.close();
        QTRY_VERIFY(!addBox->property("opened").toBool());
        QCOMPARE(newPassword->property("text").toString(), QString());
        QCOMPARE(newAddress->property("text").toString(), QString());
        QCOMPARE(givingUpAnAdding.count(), 0);
        // And with a KVM that is being asked: given up.
        QVERIFY(QMetaObject::invokeMethod(addBox, "open"));
        QTRY_VERIFY(addBox->property("opened").toBool());
        m_adding.began();
        m_adding.close();
        QTRY_VERIFY(!addBox->property("opened").toBool());
        QVERIFY(givingUpAnAdding.count() >= 1);
        m_adding.gaveUp();
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theYesToACertificateStandsWhereNoOtherButtonOfTheBoxEverStands_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void theYesToACertificateStandsWhereNoOtherButtonOfTheBoxEverStands()
    {
        // The two certificates arrive when whatever answers at the KVM's address has answered: a
        // click that was on its way to the button that stood there a moment before is no yes.
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        QCOMPARE(window->size(), size);
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        QVERIFY(box != nullptr);
        const QQuickItem* all = box->property("contentItem").value<QQuickItem*>()->parentItem();
        QVERIFY(all != nullptr);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* certificates = window->findChild<QQuickItem*>(u"certificates"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(name != nullptr && certificates != nullptr && trust != nullptr);

        // Where every button of the box stood in each of its states, the yes apart from the rest.
        // (And a picture of each state, for whoever wants to look at them.)
        QList<Stood> yes;
        QList<Stood> others;
        const auto look = [&](const QString& state) {
            letTheWallComeToRest(window);
            QList<Stood> seen;
            buttonsUnder(all, state, seen);
            for (const Stood& one : std::as_const(seen)) {
                (one.button == u"reviewTrust"_s ? yes : others).append(one);
            }
            QString file = state;
            keepPictureOf(window, u"edit-kvm-%1x%2-"_s.arg(size.width()).arg(size.height()) +
                                      file.replace(u", "_s, u"-"_s).replace(u' ', u'-'));
        };
        const QString complaint =
            u"This device is on the wall over HTTPS. It is not changed to plain HTTP at the same address, where its "
            "password would travel unencrypted. To use it that way, remove it from the wall and add it again."_s;
        const QString shownAnother = u"The device now presents a different certificate than the one shown"_s;

        // A box that was opened from the lines: the lines, the question before the KVM is taken
        // off, and the two certificates, each while something is asked and after it was refused.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        QTRY_VERIFY(isSeen(name));
        look(u"the lines"_s);
        m_editing.began(u"saving"_s);
        look(u"the lines, saving"_s);
        m_editing.refused(complaint);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editProblem"_s)));
        look(u"the lines, refused"_s);
        clickOn(window, window->findChild<QQuickItem*>(u"editRemove"_s));
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"removeYes"_s)));
        look(u"the question"_s);
        m_editing.began(u"removing"_s);
        m_editing.refused(u"Something else is being done to NAS at this moment. Wait for it to finish."_s);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editProblem"_s)));
        look(u"the question, refused"_s);
        clickOn(window, window->findChild<QQuickItem*>(u"removeNo"_s));
        QTRY_VERIFY(isSeen(name));
        m_editing.began(u"looking"_s);
        look(u"the lines, looking"_s);
        m_editing.reviewed(oneCertificate(), oneCertificate());
        QTRY_VERIFY(isSeen(certificates));
        look(u"two that match"_s);
        clickOn(window, window->findChild<QQuickItem*>(u"reviewClose"_s));
        QTRY_VERIFY(isSeen(name));
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isSeen(trust));
        look(u"two that differ"_s);
        m_editing.began(u"trusting"_s);
        look(u"two that differ, trusting"_s);
        m_editing.refused(shownAnother);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editProblem"_s)));
        look(u"two that differ, refused"_s);
        // A saving that is refused over what is shown at the address that was typed, the yes
        // to that, and the box that stays open on what was saved; and on a KVM that another
        // window changed meanwhile.
        clickOn(window, window->findChild<QQuickItem*>(u"reviewClose"_s));
        QTRY_VERIFY(isSeen(name));
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30:8443"_s);
        QTRY_VERIFY(isSeen(trust));
        look(u"another at a new address"_s);
        QVERIFY(!trust->isEnabled());
        QTRY_VERIFY(trust->isEnabled());
        look(u"another at a new address, after a moment"_s);
        m_editing.began(u"saving"_s);
        look(u"another at a new address, saving"_s);
        m_editing.savedAndStays(movedKvm(false));
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editSaved"_s)));
        look(u"saved, known by another"_s);
        m_editing.began(u"saving"_s);
        m_editing.savedAndStays(movedKvm(true));
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editSavedPlain"_s)));
        look(u"saved, in the clear"_s);
        m_editing.began(u"saving"_s);
        m_editing.refusedOver(aKvmOfTheWall(), u"This device was changed meanwhile. Look at it again. The fields were "
                                               "filled in again with what is saved now."_s);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editProblem"_s)));
        look(u"changed meanwhile"_s);
        // What is shown at the address that was typed has taken the place of what was said yes
        // to; and Windows vouches there, so that it is its word a yes is given to.
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30:8443"_s);
        QTRY_VERIFY(isSeen(trust) && trust->isEnabled());
        clickOn(window, trust);
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), QByteArray(32, 'c'), u"192.168.1.30:8443"_s);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"certificateAnotherNow"_s)));
        look(u"another than was said yes to"_s);
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30:8443"_s, true);
        QTRY_COMPARE(trust->property("text").toString(), u"Trust Windows' word"_s);
        look(u"the word of Windows at a new address"_s);
        m_editing.began(u"saving"_s);
        look(u"the word of Windows at a new address, saving"_s);
        m_editing.gaveUp();
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // And one that was opened from a card, for the certificate alone.
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        QTRY_VERIFY(isSeen(certificates));
        look(u"from a card, reading"_s);
        m_editing.refused(u"Device is unreachable"_s);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editProblem"_s)));
        look(u"from a card, unreachable"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isSeen(trust));
        look(u"from a card, two that differ"_s);
        m_editing.began(u"trusting"_s);
        look(u"from a card, two that differ, trusting"_s);
        m_editing.refused(shownAnother);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"editProblem"_s)));
        look(u"from a card, two that differ, refused"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        // And where what is shown is the certificate of another KVM of the wall: no yes there.
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate(), u"Build server"_s);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"certificateWarning"_s)));
        look(u"from a card, the certificate of another KVM"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // The yes was there, whole inside the window; and where it stood, nothing else ever did.
        QVERIFY(yes.size() >= 9);
        QVERIFY(others.size() > yes.size());
        const QRectF inside(0, 0, window->width(), window->height());
        for (const Stood& one : std::as_const(yes)) {
            QVERIFY2(inside.contains(one.where), qPrintable(whereStood(one)));
            for (const Stood& other : std::as_const(others)) {
                QVERIFY2(!one.where.intersects(other.where),
                         qPrintable(whereStood(one) + u" is where there was "_s + whereStood(other)));
            }
        }
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theYesToACertificateTakesNoClickForAMomentAfterItHasAppeared()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        QVERIFY(box != nullptr && name != nullptr && trust != nullptr && close != nullptr);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const auto clickAtOnce = [&](const QQuickItem* item) {
            // (Once the window has drawn the button, and no later: its place is laid out with a frame.)
            letTheWallComeToRest(window);
            QTest::mouseClick(window, Qt::LeftButton, {},
                              item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        };

        // The two arrive, and they differ: the button for the yes is there, and a click that
        // comes at once is no yes. The button looks as one that takes none.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isSeen(trust));
        clickAtOnce(trust);
        QCOMPARE(trustAsked.count(), 0);
        QVERIFY(!trust->isEnabled());
        QVERIFY(trust->opacity() < 1);
        // A moment later it takes one, for exactly what is shown.
        QTRY_VERIFY(trust->isEnabled());
        QCOMPARE(trust->opacity(), 1.0);
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 1);
        QCOMPARE(trustAsked[0][1].toByteArray(), anotherCertificate());
        m_editing.began(u"trusting"_s);
        m_editing.gaveUp();
        QTRY_VERIFY(trust->isEnabled());

        // What it would say yes to changes: the two are read again, and it shows a third one by
        // now. The moment begins anew.
        const QByteArray third =
            QByteArray::fromHex("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        clickOn(window, close);
        QTRY_VERIFY(isSeen(name));
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), third);
        QTRY_VERIFY(isSeen(trust));
        clickAtOnce(trust);
        QCOMPARE(trustAsked.count(), 1);
        QVERIFY(!trust->isEnabled());
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 2);
        QCOMPARE(trustAsked[1][1].toByteArray(), third);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theYesToACertificateIsNotReachedByTheKeyboard()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && trust != nullptr);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QString shownAnother = u"The device now presents a different certificate than the one shown"_s;

        // Every state of the box in which the button for the yes is there.
        const QList<std::pair<QString, std::function<void()>>> states{
            {u"looked at from the lines"_s,
             [&] {
                 m_editing.show(aKvmOfTheWall(), false);
                 m_editing.began(u"looking"_s);
                 m_editing.reviewed(oneCertificate(), anotherCertificate());
             }},
            {u"looked at from a card"_s,
             [&] {
                 m_editing.show(aKvmOfTheWall(), true);
                 m_editing.began(u"looking"_s);
                 m_editing.reviewed(oneCertificate(), anotherCertificate());
             }},
            {u"after a yes that was refused"_s,
             [&] {
                 m_editing.show(aKvmOfTheWall(), false);
                 m_editing.began(u"looking"_s);
                 m_editing.reviewed(oneCertificate(), anotherCertificate());
                 m_editing.began(u"trusting"_s);
                 m_editing.refused(shownAnother);
             }},
            {u"shown for an address that was typed"_s,
             [&] {
                 m_editing.show(aKvmOfTheWall(), false);
                 m_editing.began(u"saving"_s);
                 m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30"_s);
             }},
        };
        // Tab as many times as there are things to stop at in the box, and some more, which
        // comes round to each a second time: it never stops at that button. And wherever it has
        // stopped, the space bar, Return and Enter are no yes.
        const int mostStops = 5;
        for (const auto& [state, make] : states) {
            for (int stops = 0; stops <= mostStops; ++stops) {
                const QByteArray where = (state + u", Tab %1 times"_s.arg(stops)).toUtf8();
                if (box->property("opened").toBool()) {
                    QVERIFY(QMetaObject::invokeMethod(box, "close"));
                }
                QTRY_VERIFY2(!box->property("opened").toBool(), where.constData());
                make();
                QTRY_VERIFY2(box->property("opened").toBool(), where.constData());
                // (Once it takes a click: a key that did nothing before that would show nothing.)
                QTRY_VERIFY2(isSeen(trust) && trust->isEnabled(), where.constData());
                letTheWallComeToRest(window);
                for (int stop = 0; stop < stops; ++stop) {
                    QTest::keyClick(window, Qt::Key_Tab);
                    QVERIFY2(!trust->hasActiveFocus(), where.constData());
                }
                for (const Qt::Key key : {Qt::Key_Space, Qt::Key_Return, Qt::Key_Enter}) {
                    // (The way back is a button the keyboard does reach: pressed there, the two
                    // are gone, and the button for the yes with them.)
                    if (isSeen(trust)) {
                        QTest::keyClick(window, key);
                    }
                    QVERIFY2(trustAsked.isEmpty(), where.constData());
                    // (Back at the lines, Return saves what stands in them: with no yes to
                    // anything.)
                    for (const QList<QVariant>& saving : saveAsked) {
                        QVERIFY2(saving.at(6).toByteArray().isEmpty(), where.constData());
                    }
                }
                for (int stop = 0; isSeen(trust) && stop <= stops; ++stop) {
                    QTest::keyClick(window, Qt::Key_Backtab);
                    QVERIFY2(!trust->hasActiveFocus(), where.constData());
                }
            }
        }
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatTookThePlaceOfWhatWasSaidYesToIsSaidInTheBoxAndMarkedAndTheYesRestsForLonger_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void whatTookThePlaceOfWhatWasSaidYesToIsSaidInTheBoxAndMarkedAndTheYesRestsForLonger()
    {
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* lines = window->findChild<QQuickItem*>(u"editLines"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* another = window->findChild<QQuickItem*>(u"certificateAnotherNow"_s);
        const auto* plain = window->findChild<QQuickItem*>(u"editPlain"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && lines != nullptr && remembered != nullptr && presented != nullptr);
        QVERIFY(warning != nullptr && plain != nullptr && close != nullptr && trust != nullptr);
        QVERIFY2(another != nullptr, "the box has nothing that says so");
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto isInSight = [&](const QQuickItem* item) {
            return isSeen(item) && inside.contains(item->mapRectToScene(QRectF(0, 0, item->width(), item->height())));
        };
        const auto clickAtOnce = [&](const QQuickItem* item) {
            letTheWallComeToRest(window);
            QTest::mouseClick(window, Qt::LeftButton, {},
                              item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        };
        const QString sizes = u"-%1x%2"_s.arg(size.width()).arg(size.height());
        const QString saysSo =
            u"What answers at that address shows another certificate now than the one that was just said yes to."_s;
        const QByteArray third =
            QByteArray::fromHex("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        const QString thirdInLines =
            u"01:23:45:67:89:AB:CD:EF\n01:23:45:67:89:AB:CD:EF\n01:23:45:67:89:AB:CD:EF\n01:23:45:67:89:AB:CD:EF"_s;

        // A saving is refused over the certificate shown at the address that was typed; the two
        // are looked at, and the yes is clicked. Nothing says that anything changed, so far.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30:8443"_s);
        QTRY_VERIFY(isSeen(trust));
        QVERIFY(!isSeen(another));
        QVERIFY(!presented->property("marked").toBool());
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 1);
        QCOMPARE(saveAsked[0][6].toByteArray(), anotherCertificate());
        m_editing.began(u"saving"_s);

        // What answers there shows a third one by then. The box says so, in the warning's
        // colour, in the place of the note that was read before; the one that changed is marked
        // as changed, and the other is not.
        QElapsedTimer since;
        since.start();
        m_editing.differing(oneCertificate(), third, u"192.168.1.30:8443"_s);
        QTRY_VERIFY(isSeen(another));
        QCOMPARE(another->property("text").toString(), saysSo);
        QCOMPARE(another->property("color").value<QColor>(), plain->property("color").value<QColor>());
        QVERIFY(another->property("font").value<QFont>().weight() >= QFont::DemiBold);
        QVERIFY(!warning->isVisible());
        QVERIFY(says(remembered, oneInLines()));
        QVERIFY(says(presented, thirdInLines));
        QVERIFY(presented->property("marked").toBool());
        QVERIFY(!remembered->property("marked").toBool());
        QVERIFY(says(presented, u"Changed. Presented right now at the new address, 192.168.1.30:8443:"_s));
        QVERIFY(says(remembered, u"Remembered by qKVM:"_s));
        // All of it is in sight at once, whatever the window's size.
        letTheWallComeToRest(window);
        for (const QQuickItem* item : {another, remembered, presented, close, trust}) {
            QVERIFY2(isInSight(item), qPrintable(item->objectName()));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        QVERIFY(another->height() >= another->implicitHeight() - 0.5);
        keepPictureOf(window, u"edit-kvm-another-than-said-yes-to"_s + sizes);
        // The yes takes no click, and looks so: not at once, and not after its usual moment.
        QVERIFY(isSeen(trust) && !trust->isEnabled());
        clickAtOnce(trust);
        QTest::qWait(qkvm::ui::EditKvmView::trustRestsMs + 300);
        QVERIFY(!trust->isEnabled());
        QVERIFY(trust->opacity() < 1);
        clickAtOnce(trust);
        QCOMPARE(saveAsked.count(), 1);
        // Only after three times as long; and then it is a yes to the third.
        QTRY_VERIFY(trust->isEnabled());
        QVERIFY2(since.elapsed() >= qkvm::ui::EditKvmView::trustRestsAnewMs - 100,
                 qPrintable(QString::number(since.elapsed())));
        QVERIFY(isSeen(another));
        keepPictureOf(window, u"edit-kvm-another-than-said-yes-to-after-its-rest"_s + sizes);
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 2);
        QCOMPARE(saveAsked[1][6].toByteArray(), third);
        m_editing.began(u"saving"_s);
        m_editing.gaveUp();
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // So where a certificate is looked at, at the address the KVM has: the yes is to one
        // that it shows no longer.
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isSeen(trust));
        QVERIFY(!isSeen(another));
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 1);
        m_editing.began(u"trusting"_s);
        since.restart();
        m_editing.reviewed(oneCertificate(), third);
        QTRY_VERIFY(isSeen(another));
        QCOMPARE(another->property("text").toString(), saysSo);
        QVERIFY(!warning->isVisible());
        QVERIFY(says(presented, thirdInLines));
        QVERIFY(presented->property("marked").toBool());
        QVERIFY(says(presented, u"Changed. Presented by the device right now:"_s));
        QVERIFY(!isSeen(window->findChild<QQuickItem*>(u"editProblem"_s)));
        letTheWallComeToRest(window);
        for (const QQuickItem* item : {another, remembered, presented, close, trust}) {
            QVERIFY2(isInSight(item), qPrintable(item->objectName()));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        keepPictureOf(window, u"edit-kvm-review-another-than-said-yes-to"_s + sizes);
        QVERIFY(!trust->isEnabled());
        clickAtOnce(trust);
        QTest::qWait(qkvm::ui::EditKvmView::trustRestsMs + 300);
        QVERIFY(!trust->isEnabled());
        clickAtOnce(trust);
        QCOMPARE(trustAsked.count(), 1);
        QTRY_VERIFY(trust->isEnabled());
        QVERIFY2(since.elapsed() >= qkvm::ui::EditKvmView::trustRestsAnewMs - 100,
                 qPrintable(QString::number(since.elapsed())));
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 2);
        QCOMPARE(trustAsked[1][1].toByteArray(), third);
        m_editing.began(u"trusting"_s);
        m_editing.gaveUp();
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatAKvmWouldBeKnownByAtAnAddressThatWasTypedIsShownBesideWhatItIsKnownByNow_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void whatAKvmWouldBeKnownByAtAnAddressThatWasTypedIsShownBesideWhatItIsKnownByNow()
    {
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* lines = window->findChild<QQuickItem*>(u"editLines"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && lines != nullptr && remembered != nullptr && presented != nullptr);
        QVERIFY(warning != nullptr && close != nullptr && trust != nullptr);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        // Everything that says what a yes would be given to is in sight at once, and whole.
        const auto allInSight = [&] {
            letTheWallComeToRest(window);
            for (const QQuickItem* item : {remembered, presented, warning, close, trust}) {
                if (!isSeen(item) || !inside.contains(placeOf(item))) {
                    return false;
                }
            }
            for (const QQuickItem* one : {remembered, presented}) {
                QList<const QQuickItem*> written;
                this->lines(one, written);
                for (const QQuickItem* line : std::as_const(written)) {
                    if (line->isVisible() && (line->property("contentWidth").toReal() > line->width() + 0.5 ||
                                              line->height() < line->implicitHeight() - 0.5 ||
                                              !placeOf(one).adjusted(-0.5, -0.5, 0.5, 0.5).contains(placeOf(line)))) {
                        return false;
                    }
                }
            }
            return lines->property("contentHeight").toReal() <= lines->height() + 1;
        };
        const QString sizes = u"-%1x%2"_s.arg(size.width()).arg(size.height());
        const QString windowsTrusts = u"Windows trusts what is shown there for this name"_s;
        qkvm::ui::EditKvmView::Shown inTheClear = aKvmOfTheWall();
        inTheClear.address = u"http://192.168.1.22:8080"_s;
        inTheClear.certificate.clear();
        inTheClear.https = false;
        inTheClear.overPlainHttp = true;

        // A KVM that is known by none yet (it is spoken to in the clear), and a certificate is
        // shown at the address that was typed for it: "none yet" beside that certificate, and
        // what a yes to it means.
        m_editing.show(inTheClear, false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing({}, oneCertificate(), u"192.168.1.30"_s);
        QTRY_VERIFY(isSeen(trust));
        QVERIFY(says(remembered, u"Remembered by qKVM:"_s));
        QVERIFY(says(remembered, u"none yet"_s));
        QVERIFY(says(presented, u"Presented right now at the new address, 192.168.1.30:"_s));
        QVERIFY(says(presented, oneInLines()));
        QCOMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QVERIFY(warning->isVisible());
        QCOMPARE(warning->property("text").toString(),
                 u"This KVM is known by no certificate yet, so there is none here to compare this one with: compare "
                 "it with what the KVM's own page shows. Saying yes sends the password to what shows it, and the KVM "
                 "is known by it from then on."_s);
        QVERIFY(allInSight());
        keepPictureOf(window, u"edit-kvm-known-by-none-and-a-certificate-there"_s + sizes);
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 1);
        QCOMPARE(saveAsked[0][6].toByteArray(), oneCertificate());
        m_editing.began(u"saving"_s);
        m_editing.gaveUp();
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // A KVM that is known by a certificate, and Windows trusts what is shown at the address
        // that was typed: the certificate beside that, said in the place of a second one, and
        // that a yes means it is known by Windows' word from then on and no longer by its
        // certificate.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"kvm.example.com"_s, true);
        QTRY_VERIFY(isSeen(trust));
        QVERIFY(says(remembered, oneInLines()));
        QVERIFY(says(presented, u"Presented right now at the new address, kvm.example.com:"_s));
        QVERIFY(says(presented, windowsTrusts));
        QVERIFY(!says(presented, anotherInLines()));
        // (No certificate stands there to say yes to: the button says what the yes is to.)
        QCOMPARE(trust->property("text").toString(), u"Trust Windows' word"_s);
        QVERIFY(warning->isVisible());
        QCOMPARE(warning->property("text").toString(),
                 u"Saying yes means that this KVM is known by Windows' word from then on, and no longer by its "
                 "certificate."_s);
        QVERIFY(allInSight());
        keepPictureOf(window, u"edit-kvm-known-by-a-certificate-and-windows-word-there"_s + sizes);
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 2);
        // (The certificate that was shown there goes with the yes; that it is Windows' word
        // for it that was said yes to, the program knows from what it told the box to show.)
        QCOMPARE(saveAsked[1][6].toByteArray(), anotherCertificate());
        m_editing.began(u"saving"_s);
        // What answers there by then shows another certificate, which Windows trusts as well:
        // said, together with what a yes means, and all of it in sight.
        const QByteArray third =
            QByteArray::fromHex("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        m_editing.differing(oneCertificate(), third, u"kvm.example.com"_s, true);
        const auto* another = window->findChild<QQuickItem*>(u"certificateAnotherNow"_s);
        QVERIFY(another != nullptr);
        QTRY_VERIFY(isSeen(another));
        // (This said "shows another certificate now than the one that was just said yes to":
        // none was shown, and it was Windows' word that was said yes to. Turned round.)
        QCOMPARE(another->property("text").toString(),
                 u"What answers at that address is not what it was when Windows' word for it was said yes to. "
                 "Windows trusts what it shows now, too. Saying yes means that this KVM is known by Windows' word "
                 "from then on, and no longer by its certificate."_s);
        QVERIFY(says(presented, windowsTrusts));
        QVERIFY(presented->property("marked").toBool());
        QVERIFY(!trust->isEnabled());
        letTheWallComeToRest(window);
        for (const QQuickItem* item : {another, remembered, presented, close, trust}) {
            QVERIFY2(isSeen(item) && inside.contains(placeOf(item)), qPrintable(item->objectName()));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        keepPictureOf(window, u"edit-kvm-windows-word-in-the-place-of-what-was-said-yes-to"_s + sizes);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // And one that is spoken to in the clear, where Windows trusts what is shown there:
        // "none yet" beside that, and it has no certificate to give up.
        m_editing.show(inTheClear, false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing({}, anotherCertificate(), u"kvm.example.com"_s, true);
        QTRY_VERIFY(isSeen(trust));
        QVERIFY(says(remembered, u"none yet"_s));
        QVERIFY(says(presented, windowsTrusts));
        QCOMPARE(warning->property("text").toString(),
                 u"Saying yes means that this KVM is known by Windows' word from then on."_s);
        QVERIFY(allInSight());
        keepPictureOf(window, u"edit-kvm-known-by-none-and-windows-word-there"_s + sizes);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aKvmThatIsKnownByWindowsWordIsShownAsThatBesideTheCertificateThatWouldTakeItsPlace()
    {
        // Spoken to over HTTPS and known by no certificate of its own: Windows vouches for it. At
        // the address that was typed a certificate is shown that Windows does not trust. What the
        // KVM is known by now stands beside it, and what a yes gives up is said. (This said "none
        // yet" and "known by no certificate yet", as of a KVM that is spoken to in the clear: a
        // yes then dropped Windows' word without a word of it.)
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(640, 400);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && remembered != nullptr && presented != nullptr && warning != nullptr);
        QVERIFY(trust != nullptr);
        qkvm::ui::EditKvmView::Shown onWindowsWord = aKvmOfTheWall();
        onWindowsWord.address = u"kvm.example.com"_s;
        onWindowsWord.certificate.clear();

        m_editing.show(onWindowsWord, false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing({}, oneCertificate(), u"192.168.1.30"_s);
        QTRY_VERIFY(isSeen(trust));
        QVERIFY(says(remembered, u"Remembered by qKVM:"_s));
        QVERIFY(says(remembered, u"Windows' word for the certificate it shows"_s));
        QVERIFY(!says(remembered, u"none yet"_s));
        QVERIFY(says(presented, u"Presented right now at the new address, 192.168.1.30:"_s));
        QVERIFY(says(presented, oneInLines()));
        QCOMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QVERIFY(warning->isVisible());
        QCOMPARE(warning->property("text").toString(),
                 u"This KVM is known by Windows' word and by no certificate of its own, so there is none here to "
                 "compare this one with: compare it with what the KVM's own page shows. Saying yes sends the password "
                 "to what shows it, and the KVM is known by this certificate from then on, and no longer by Windows' "
                 "word."_s);
        letTheWallComeToRest(window);
        keepPictureOf(window, u"edit-kvm-known-by-windows-word-and-a-certificate-there-640x400"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aVncServerToBeKnownByWindowsWordIsSaidSoInItsFamilysWords()
    {
        // Outside review c9a-3, L3 (c9a-4, L3): a vncs:// server at an address where Windows trusts what is shown, in
        // the box that changes it, was said to be "this KVM" from then on known by Windows' word. In its family's
        // words, as everything else of its box is, whether it is known by a certificate now or by none; a KVM's stay.
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(1280, 800);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && warning != nullptr && trust != nullptr);
        qkvm::ui::EditKvmView::Shown server = aKvmOfTheWall();
        server.family = u"vnc"_s;
        server.address = u"vncs://192.168.1.22:5901"_s;
        server.user.clear();
        qkvm::ui::EditKvmView::Shown known = server;
        known.certificate.clear();
        const QString at = u"vncs://console.example.com:5901"_s;
        const QString notItsCertificate = u"Saying yes means that this VNC server is known by Windows' word from then "
                                          "on, and no longer by its certificate."_s;
        const QString fromThenOn = u"Saying yes means that this VNC server is known by Windows' word from then on."_s;
        const auto saidOf = [&](const qkvm::ui::EditKvmView::Shown& shown, const QByteArray& remembered) -> QString {
            m_editing.show(shown, false);
            if (!QTest::qWaitFor([box] { return box->property("opened").toBool(); })) {
                return u"(not opened)"_s;
            }
            m_editing.began(u"saving"_s);
            m_editing.differing(remembered, anotherCertificate(), at, true);
            if (!QTest::qWaitFor([trust] { return isSeen(trust); })) {
                return u"(no yes)"_s;
            }
            const QString said = trust->property("text").toString() + u" | "_s +
                                 (warning->isVisible() ? warning->property("text").toString() : u"(hidden)"_s);
            static_cast<void>(QMetaObject::invokeMethod(box, "close"));
            static_cast<void>(QTest::qWaitFor([box] { return !box->property("opened").toBool(); }));
            return said;
        };
        QCOMPARE(saidOf(server, oneCertificate()), u"Trust Windows' word | "_s + notItsCertificate);
        QCOMPARE(saidOf(known, QByteArray()), u"Trust Windows' word | "_s + fromThenOn);
        QTRY_VERIFY(!box->property("opened").toBool());
        // (A KVM's, as they were.)
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"kvm.example.com"_s, true);
        QTRY_VERIFY(isSeen(trust));
        QCOMPARE(warning->property("text").toString(),
                 u"Saying yes means that this KVM is known by Windows' word from then on, and no longer by its "
                 "certificate."_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theYesToACertificateRestsWhileItsWindowIsNotTheActiveOne()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && trust != nullptr);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const auto clickAtOnce = [&](const QQuickItem* item) {
            QTest::mouseClick(window, Qt::LeftButton, {},
                              item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        };

        // Somebody saves, and goes to another program while the KVM is asked: another window
        // is the active one when the two certificates arrive.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        QWindow elsewhere;
        elsewhere.resize(200, 100);
        elsewhere.show();
        elsewhere.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&elsewhere));
        QVERIFY(!window->isActive());
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30"_s);
        QTRY_VERIFY(isSeen(trust));
        // The moment does not pass with nobody looking: however long the two are there, the
        // button takes no click, and a yes is not passed on.
        letTheWallComeToRest(window);
        QTest::qWait(qkvm::ui::EditKvmView::trustRestsMs + 500);
        QVERIFY(!m_editing.isLookedAt());
        QVERIFY(!m_editing.mayTrust());
        QVERIFY(!trust->isEnabled());
        clickAtOnce(trust);
        QCOMPARE(saveAsked.count(), 0);
        // The window is the active one again: the moment begins then. The click that brought
        // it back, landing on the button, is no yes.
        QElapsedTimer since;
        since.start();
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_VERIFY(m_editing.isLookedAt());
        QVERIFY(!trust->isEnabled());
        clickAtOnce(trust);
        QCOMPARE(saveAsked.count(), 0);
        QTRY_VERIFY(trust->isEnabled());
        QVERIFY2(since.elapsed() >= qkvm::ui::EditKvmView::trustRestsMs - 100,
                 qPrintable(QString::number(since.elapsed())));
        // Away again, and back: from the beginning. (The program takes no yes from the moment
        // it is told; the button looks so a turn of the loop later.)
        elsewhere.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&elsewhere));
        QTRY_VERIFY(!m_editing.isLookedAt());
        QVERIFY(!m_editing.mayTrust());
        clickAtOnce(trust);
        QCOMPARE(saveAsked.count(), 0);
        QTRY_VERIFY(!trust->isEnabled());
        since.restart();
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QVERIFY(!m_editing.mayTrust());
        QVERIFY(!trust->isEnabled());
        clickAtOnce(trust);
        QCOMPARE(saveAsked.count(), 0);
        QTRY_VERIFY(trust->isEnabled());
        QVERIFY2(since.elapsed() >= qkvm::ui::EditKvmView::trustRestsMs - 100,
                 qPrintable(QString::number(since.elapsed())));
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 1);
        QCOMPARE(saveAsked[0][6].toByteArray(), anotherCertificate());
        m_editing.began(u"saving"_s);
        m_editing.gaveUp();
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        // A box that is closed is looked at by nobody.
        QVERIFY(!m_editing.isLookedAt());

        // So with a look at its certificate, in a box that was opened for that alone.
        elsewhere.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&elsewhere));
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isSeen(trust));
        QTest::qWait(qkvm::ui::EditKvmView::trustRestsMs + 500);
        QVERIFY(!trust->isEnabled());
        clickAtOnce(trust);
        QCOMPARE(trustAsked.count(), 0);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        QCOMPARE(trustAsked.count(), 1);
        m_editing.began(u"trusting"_s);
        m_editing.gaveUp();
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatShowsTheCertificateOfAnotherKvmOfTheWallIsSaidInTheBoxWhichHasNoYesForIt_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void whatShowsTheCertificateOfAnotherKvmOfTheWallIsSaidInTheBoxWhichHasNoYesForIt()
    {
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* lines = window->findChild<QQuickItem*>(u"editLines"_s);
        const auto* certificates = window->findChild<QQuickItem*>(u"certificates"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && lines != nullptr && certificates != nullptr && remembered != nullptr);
        QVERIFY(presented != nullptr && warning != nullptr && close != nullptr && trust != nullptr);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto isInSight = [&](const QQuickItem* item) {
            return isSeen(item) && inside.contains(item->mapRectToScene(QRectF(0, 0, item->width(), item->height())));
        };

        // Its card says that the certificate does not match. What answers at its address shows
        // the certificate another KVM of the wall is known by: said beside the two, before
        // anybody compares them, with what is to be done about it.
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate(), u"Build server"_s);
        QTRY_VERIFY(isSeen(warning));
        QVERIFY(says(remembered, oneInLines()));
        QVERIFY(says(presented, anotherInLines()));
        QCOMPARE(warning->property("text").toString(),
                 u"What answers at this address shows the certificate of Build server, which is on this wall. Either "
                 "that KVM answers here now, or the two were given the same certificate: then each needs one of its "
                 "own before both can be on the wall."_s);
        // There is no yes to it: the button is not there, however long the two are looked at,
        // and the way out says that it closes, not that it gives something up.
        QTest::qWait(qkvm::ui::EditKvmView::trustRestsMs + 300);
        QVERIFY(!isSeen(trust));
        QVERIFY(!m_editing.mayTrust());
        QCOMPARE(close->property("text").toString(), u"Close"_s);
        QTRY_VERIFY(certificates->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(trustAsked.count(), 0);
        letTheWallComeToRest(window);
        for (const QQuickItem* item : {remembered, presented, warning, close}) {
            QVERIFY2(isInSight(item), qPrintable(item->objectName()));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        keepPictureOf(window, u"edit-kvm-review-another-kvms-certificate-%1x%2"_s.arg(size.width()).arg(size.height()));
        clickOn(window, close);
        QTRY_VERIFY(!box->property("opened").toBool());

        // A certificate that is nobody else's has its yes, as ever.
        m_editing.show(aKvmOfTheWall(), true);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isSeen(trust));
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void theBoxesOfAWindowThatIsReallyOutOfSightAreClosedAndEmptied()
    {
        // The real screens, in a window that is really hidden, as the last window is behind the
        // program's icon. Whoever keeps the windows closes its boxes then (WallWindows, whose
        // part is taken here by the test): the screens close them and empty what was typed,
        // though nobody sees them do it.
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        m_editing.closed();
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* editBox = window->findChild<QObject*>(u"editKvm"_s);
        QObject* addBox = window->findChild<QObject*>(u"addKvm"_s);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* password = window->findChild<QQuickItem*>(u"editPassword"_s);
        const auto* newAddress = window->findChild<QQuickItem*>(u"kvmAddress"_s);
        const auto* newPassword = window->findChild<QQuickItem*>(u"kvmPassword"_s);
        QVERIFY(editBox != nullptr && addBox != nullptr && name != nullptr && password != nullptr);
        QVERIFY(newAddress != nullptr && newPassword != nullptr);
        const QSignalSpy giveUpAsked(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const auto outOfSight = connect(window, &QWindow::visibleChanged, this, [this](bool isVisible) {
            if (!isVisible) {
                m_adding.close();
                m_editing.close();
            }
        });

        // The box that changes a KVM, with a password typed into it and a saving under way.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(editBox->property("opened").toBool());
        QTRY_VERIFY(name->property("hasKeyboard").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        type(window, u"a password"_s);
        QCOMPARE(password->property("text").toString(), u"a password"_s);
        m_editing.began(u"saving"_s);
        window->hide();
        QVERIFY(!window->isVisible());
        QTRY_VERIFY(!editBox->property("opened").toBool());
        QCOMPARE(password->property("text").toString(), QString());
        QCOMPARE(name->property("text").toString(), QString());
        QCOMPARE(m_editing.machine(), QString());
        QVERIFY(!m_editing.busy());
        QCOMPARE(giveUpAsked.count(), 1);
        QCOMPARE(giveUpAsked[0][0].toBool(), true);
        // What comes for it afterwards is nobody's; and brought back, the window shows no box.
        m_editing.saved(u"NAS"_s);
        QVERIFY(bringUp(window));
        QTest::qWait(100);
        QVERIFY(!editBox->property("opened").toBool());
        QCOMPARE(password->property("text").toString(), QString());

        // The two certificates of a saving that was refused over them, in a window that goes
        // out of sight: gone, and no yes is taken afterwards.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(editBox->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30"_s);
        QTRY_VERIFY(isSeen(window->findChild<QQuickItem*>(u"reviewTrust"_s)));
        window->hide();
        QTRY_VERIFY(!editBox->property("opened").toBool());
        QVERIFY(!m_editing.differs());
        QCOMPARE(m_editing.presented(), QString());
        m_editing.saveKnownByWhatIsShown(u"NAS"_s, u"192.168.1.30"_s, u"admin"_s, u"secret"_s, QString());
        QCOMPARE(saveAsked.count(), 0);
        QVERIFY(bringUp(window));

        // The box that adds one, with an address and a password typed into it.
        QVERIFY(QMetaObject::invokeMethod(addBox, "open"));
        QTRY_VERIFY(addBox->property("opened").toBool());
        type(window, u"192.168.1.20"_s);
        QTest::keyClick(window, Qt::Key_Return);
        type(window, u"a password"_s);
        QCOMPARE(newPassword->property("text").toString(), u"a password"_s);
        window->hide();
        QTRY_VERIFY(!addBox->property("opened").toBool());
        QCOMPARE(newPassword->property("text").toString(), QString());
        QCOMPARE(newAddress->property("text").toString(), QString());
        QVERIFY(bringUp(window));
        QTest::qWait(100);
        QVERIFY(!addBox->property("opened").toBool());
        disconnect(outOfSight);
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatABoxHadDoneAsItsWindowWentOutOfSightIsToldWhenTheWindowIsBack()
    {
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        m_adding.reset();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        QVERIFY(bringUp(window));
        QObject* editBox = window->findChild<QObject*>(u"editKvm"_s);
        QObject* addBox = window->findChild<QObject*>(u"addKvm"_s);
        QVERIFY(editBox != nullptr && addBox != nullptr);
        // Whoever keeps the windows (WallWindows, whose part the test takes): a window that goes
        // out of sight has its boxes closed, and what is told for when it is seen waits.
        const auto outOfSight = connect(window, &QWindow::visibleChanged, this, [this, &actions](bool isVisible) {
            actions.notices()->setSeen(isVisible);
            if (!isVisible) {
                m_adding.close();
                m_editing.close();
            }
        });
        // And whoever changes the KVM (OwnWall, likewise): it had saved it in that very turn,
        // at another address, where it is known by another certificate; and says so to the box
        // as the box closes over it.
        const auto asItCloses = connect(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked, this, [this](bool closing) {
            if (closing) {
                m_editing.savedAsItClosed(u"Storage"_s, true, writtenAnother(), false);
            }
        });
        const QString savedAndKnownBy = u"Storage saved. Remembered SHA-256: "_s + writtenAnother();

        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(editBox->property("opened").toBool());
        m_editing.began(u"saving"_s);
        window->hide();
        QVERIFY(!window->isVisible());
        QTRY_VERIFY(!editBox->property("opened").toBool());
        // Said, as a notice of that window, in the page's words: that it was saved, and what
        // the box would have stayed open to show.
        QCOMPARE(toldBy(actions), QStringList{u"ok: "_s + savedAndKnownBy});
        // It is there when the window is back, and is drawn whole in its notice.
        QTest::qWait(300);
        QVERIFY(bringUp(window));
        // (Drawn with the certificate in lines of eight pairs, as its box shows one: this
        // looked for the sentence as it was told, which was broken wherever its line ended.)
        const QString drawn = u"Storage saved. Remembered SHA-256:\n"_s + anotherInLines();
        QTRY_VERIFY(saying(window->contentItem(), drawn) != nullptr);
        const QQuickItem* told = saying(window->contentItem(), drawn);
        QVERIFY(told != nullptr);
        letTheWallComeToRest(window);
        QVERIFY(told->property("contentWidth").toReal() <= told->width() + 0.5);
        QVERIFY(isInside(window, told->parentItem()));
        QVERIFY(told->parentItem()->height() >= told->height());
        QVERIFY(!editBox->property("opened").toBool());
        keepPictureOf(window, u"edit-kvm-saved-as-its-window-went"_s);
        disconnect(asItCloses);
        actions.notices()->clear();

        // Saved to where it is spoken to in the clear; saved with nothing to be seen of it; and
        // a certificate that was trusted.
        const auto tellsWhenClosedOver = [&](const std::function<void()>& done) {
            m_editing.show(aKvmOfTheWall(), false);
            if (!QTest::qWaitFor([&] { return editBox->property("opened").toBool(); })) {
                return QStringList{u"the box did not open"_s};
            }
            m_editing.began(u"saving"_s);
            const auto closing = connect(&m_editing, &qkvm::ui::EditKvmView::giveUpAsked, this, done);
            window->hide();
            disconnect(closing);
            const QStringList told = toldBy(actions);
            actions.notices()->clear();
            return bringUp(window) ? told : QStringList{u"the window did not come back"_s};
        };
        QCOMPARE(tellsWhenClosedOver([this] { m_editing.savedAsItClosed(u"Storage"_s, true, QString(), true); }),
                 QStringList{u"ok: Storage saved. This KVM is spoken to over plain HTTP: its password, and what is "
                             "seen and typed there, can be read on the way."_s});
        QCOMPARE(tellsWhenClosedOver([this] { m_editing.savedAsItClosed(u"Storage"_s, true, QString(), false); }),
                 QStringList{u"ok: Storage saved. No certificate remembered yet."_s});
        QCOMPARE(tellsWhenClosedOver([this] { m_editing.savedAsItClosed(u"Storage"_s, false, QString(), false); }),
                 QStringList{u"ok: Storage saved"_s});
        QCOMPARE(tellsWhenClosedOver([this] { m_editing.trustedAsItClosed(u"NAS"_s); }),
                 QStringList{u"ok: NAS: certificate trusted"_s});
        // (A name is told as it is, whatever is in it.)
        QCOMPARE(tellsWhenClosedOver([this] { m_editing.savedAsItClosed(u"Rack %2 %1"_s, true, QString(), false); }),
                 QStringList{u"ok: Rack %2 %1 saved. No certificate remembered yet."_s});

        // A KVM that was added as the window went: what the box would have said, and the
        // certificate it would have shown.
        QVERIFY(QMetaObject::invokeMethod(addBox, "open"));
        QTRY_VERIFY(addBox->property("opened").toBool());
        m_adding.began();
        window->hide();
        QTRY_VERIFY(!addBox->property("opened").toBool());
        m_adding.took(u"192.168.1.20 added"_s, writtenOne());
        const QString addedAndKnownBy = u"192.168.1.20 added. Remembered SHA-256: "_s + writtenOne();
        QCOMPARE(toldBy(actions), QStringList{u"ok: "_s + addedAndKnownBy});
        QCOMPARE(m_adding.count(), 0);
        QTest::qWait(300);
        QVERIFY(bringUp(window));
        QTRY_VERIFY(saying(window->contentItem(), u"192.168.1.20 added. Remembered SHA-256:\n"_s + oneInLines()) !=
                    nullptr);
        QVERIFY(!addBox->property("opened").toBool());
        keepPictureOf(window, u"add-kvm-added-as-its-window-went"_s);
        actions.notices()->clear();
        // And one that is spoken to in the clear shows none: what the box would have said.
        QVERIFY(QMetaObject::invokeMethod(addBox, "open"));
        QTRY_VERIFY(addBox->property("opened").toBool());
        m_adding.began();
        window->hide();
        m_adding.took(u"192.168.1.20 added"_s);
        QCOMPARE(toldBy(actions), QStringList{u"ok: 192.168.1.20 added"_s});
        QVERIFY(bringUp(window));
        disconnect(outOfSight);
        actions.notices()->clear();
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatIsGivenUpAtAPlainHttpAddressIsShownBesideWhatTheKvmIsKnownByAndTakesAYesOfItsOwn_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void whatIsGivenUpAtAPlainHttpAddressIsShownBesideWhatTheKvmIsKnownByAndTakesAYesOfItsOwn()
    {
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* lines = window->findChild<QQuickItem*>(u"editLines"_s);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* certificates = window->findChild<QQuickItem*>(u"certificates"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* another = window->findChild<QQuickItem*>(u"certificateAnotherNow"_s);
        const auto* plain = window->findChild<QQuickItem*>(u"editPlain"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && lines != nullptr && name != nullptr && certificates != nullptr);
        QVERIFY(remembered != nullptr && presented != nullptr && warning != nullptr && another != nullptr);
        QVERIFY(plain != nullptr && close != nullptr && trust != nullptr);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QSignalSpy trustAsked(&m_editing, &qkvm::ui::EditKvmView::trustAsked);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto placeOf = [](const QQuickItem* item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        // The sentence that stands where a certificate would, as it is drawn: null where it is
        // not there, or is not whole in its frame.
        const auto wholeIn = [&](const QQuickItem* half, const QString& sentence) -> const QQuickItem* {
            const QQuickItem* line = saying(half, sentence);
            const bool whole = line != nullptr && line->property("contentWidth").toReal() <= line->width() + 0.5 &&
                               line->height() >= line->implicitHeight() - 0.5 &&
                               placeOf(half).adjusted(-0.5, -0.5, 0.5, 0.5).contains(placeOf(line));
            return whole ? line : nullptr;
        };
        const QString sizes = u"-%1x%2"_s.arg(size.width()).arg(size.height());
        const QString givenUp = u"Plain HTTP at 192.168.1.30:8080: nothing shows who answers there, and its "
                                "password, and what is seen and typed, can be read on the way"_s;

        // A KVM that is known by a certificate, and the address that was typed for it is plain
        // HTTP: the certificate beside what is given up there, in the warning's colour, with
        // nothing over it that says something was presented; and the yes says what it is to.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.givingUpHttps(oneCertificate(), u"192.168.1.30:8080"_s);
        QTRY_VERIFY(isSeen(trust));
        QVERIFY(says(window->contentItem(), u"\"NAS\" certificate"_s));
        QVERIFY(!isSeen(name));
        QVERIFY(says(remembered, u"Remembered by qKVM:"_s));
        QVERIFY(says(remembered, oneInLines()));
        letTheWallComeToRest(window);
        const QQuickItem* sentence = wholeIn(presented, givenUp);
        QVERIFY2(sentence != nullptr, "what is given up is not said, or not whole");
        QCOMPARE(sentence->property("color").value<QColor>(), plain->property("color").value<QColor>());
        QVERIFY(!says(presented, u"Presented right now at the new address, 192.168.1.30:8080:"_s));
        QVERIFY(!presented->property("marked").toBool());
        QCOMPARE(trust->property("text").toString(), u"Use plain HTTP"_s);
        QVERIFY(!trust->property("primary").toBool());
        QCOMPARE(close->property("text").toString(), u"Cancel"_s);
        QVERIFY(!warning->isVisible() && !isSeen(another));
        // All of it in sight at once, whatever the window's size.
        for (const QQuickItem* item : {remembered, presented, close, trust}) {
            QVERIFY2(isSeen(item) && inside.contains(placeOf(item)), qPrintable(item->objectName()));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        QCOMPARE(placeOf(remembered).bottom(), placeOf(presented).bottom());
        QVERIFY(placeOf(remembered).right() < placeOf(presented).left());
        keepPictureOf(window, u"edit-kvm-plain-http-there"_s + sizes);
        // The yes rests as the others do, and no key is one: a click on its button, once it
        // takes one, asks for the saving of what stands in the lines, with no certificate.
        QVERIFY(!trust->isEnabled());
        QTest::mouseClick(window, Qt::LeftButton, {},
                          trust->mapToScene(QPointF(trust->width() / 2, trust->height() / 2)).toPoint());
        QTRY_VERIFY(certificates->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(saveAsked.count(), 0);
        QTRY_VERIFY(trust->isEnabled());
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(saveAsked.count(), 0);
        clickOn(window, trust);
        QCOMPARE(saveAsked.count(), 1);
        QCOMPARE(saveAsked[0][0].toString(), u"0a1b2c3d"_s);
        QCOMPARE(saveAsked[0][6].toByteArray(), QByteArray());
        QCOMPARE(trustAsked.count(), 0);
        m_editing.began(u"saving"_s);
        QTRY_COMPARE(trust->property("text").toString(), u"Checking…"_s);
        m_editing.gaveUp();
        QTRY_COMPARE(trust->property("text").toString(), u"Use plain HTTP"_s);
        // The way back leads to the lines, and nothing was asked.
        clickOn(window, close);
        QTRY_VERIFY(isSeen(name));
        QVERIFY(!certificates->isVisible() && !trust->isVisible());
        QVERIFY(!m_editing.differs());
        QCOMPARE(saveAsked.count(), 1);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // One that is known by Windows' word, and by no certificate: that is what stands
        // beside what is given up, and it is not "none yet".
        qkvm::ui::EditKvmView::Shown vouchedFor = aKvmOfTheWall();
        vouchedFor.certificate.clear();
        m_editing.show(vouchedFor, false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.givingUpHttps({}, u"192.168.1.30:8080"_s);
        QTRY_VERIFY(isSeen(trust));
        letTheWallComeToRest(window);
        QVERIFY(wholeIn(remembered, u"Windows' word for the certificate it shows"_s) != nullptr);
        QVERIFY(!says(remembered, u"none yet"_s));
        QVERIFY(wholeIn(presented, givenUp) != nullptr);
        QCOMPARE(trust->property("text").toString(), u"Use plain HTTP"_s);
        QVERIFY(!warning->isVisible());
        for (const QQuickItem* item : {remembered, presented, close, trust}) {
            QVERIFY2(isSeen(item) && inside.contains(placeOf(item)), qPrintable(item->objectName()));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        keepPictureOf(window, u"edit-kvm-plain-http-there-from-windows-word"_s + sizes);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // An address that has no blank to be broken at, and is longer than its half of the
        // box: whole all the same.
        const QString longAddress = u"kvm-in-the-second-rack-of-the-third-room.lab.example.com:8080"_s;
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.givingUpHttps(oneCertificate(), longAddress);
        QTRY_VERIFY(isSeen(trust));
        letTheWallComeToRest(window);
        QVERIFY(wholeIn(presented, u"Plain HTTP at %1: nothing shows who answers there, and its password, and what is "
                                   "seen and typed, can be read on the way"_s.arg(longAddress)) != nullptr);
        for (const QQuickItem* item : {remembered, presented, close, trust}) {
            QVERIFY2(isSeen(item) && inside.contains(placeOf(item)), qPrintable(item->objectName()));
        }
        QVERIFY(lines->property("contentHeight").toReal() <= lines->height() + 1);
        keepPictureOf(window, u"edit-kvm-plain-http-there-long-address"_s + sizes);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void whatIsShownAtALaterSavingIsHeldAgainstTheYesThatWasGivenForThatAddress_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void whatIsShownAtALaterSavingIsHeldAgainstTheYesThatWasGivenForThatAddress()
    {
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(qkvm::ui::pretendWall());
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        m_editing.closed();
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        QObject* box = window->findChild<QObject*>(u"editKvm"_s);
        const auto* lines = window->findChild<QQuickItem*>(u"editLines"_s);
        const auto* name = window->findChild<QQuickItem*>(u"editName"_s);
        const auto* save = window->findChild<QQuickItem*>(u"editSave"_s);
        const auto* problem = window->findChild<QQuickItem*>(u"editProblem"_s);
        const auto* remembered = window->findChild<QQuickItem*>(u"certificateRemembered"_s);
        const auto* presented = window->findChild<QQuickItem*>(u"certificatePresented"_s);
        const auto* warning = window->findChild<QQuickItem*>(u"certificateWarning"_s);
        const auto* another = window->findChild<QQuickItem*>(u"certificateAnotherNow"_s);
        const auto* close = window->findChild<QQuickItem*>(u"reviewClose"_s);
        const auto* trust = window->findChild<QQuickItem*>(u"reviewTrust"_s);
        QVERIFY(box != nullptr && lines != nullptr && name != nullptr && save != nullptr && problem != nullptr);
        QVERIFY(remembered != nullptr && presented != nullptr && warning != nullptr && another != nullptr);
        QVERIFY(close != nullptr && trust != nullptr);
        const QSignalSpy saveAsked(&m_editing, &qkvm::ui::EditKvmView::saveAsked);
        const QRectF inside(0, 0, window->width(), window->height());
        const auto allInSight = [&] {
            letTheWallComeToRest(window);
            for (const QQuickItem* item : {another, remembered, presented, close, trust}) {
                if (!isSeen(item) ||
                    !inside.contains(item->mapRectToScene(QRectF(0, 0, item->width(), item->height())))) {
                    return false;
                }
            }
            return lines->property("contentHeight").toReal() <= lines->height() + 1 &&
                   another->height() >= another->implicitHeight() - 0.5;
        };
        const QString sizes = u"-%1x%2"_s.arg(size.width()).arg(size.height());
        const QString atTheSignIn = u"The device now presents a different certificate than the one shown"_s;
        const QString windowsTrusts = u"Windows trusts what is shown there for this name"_s;
        const QByteArray third =
            QByteArray::fromHex("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        const QString thirdInLines =
            u"01:23:45:67:89:AB:CD:EF\n01:23:45:67:89:AB:CD:EF\n01:23:45:67:89:AB:CD:EF\n01:23:45:67:89:AB:CD:EF"_s;
        // A yes is clicked to what is shown; the sign-in is refused, and the box is back at its
        // lines, where it says why.
        const auto yesThenRefusedAtTheSignIn = [&] {
            if (!QTest::qWaitFor([&] { return isSeen(trust) && trust->isEnabled(); })) {
                return false;
            }
            const qsizetype asked = saveAsked.count();
            clickOn(window, trust);
            if (saveAsked.count() != asked + 1) {
                return false;
            }
            m_editing.began(u"saving"_s);
            m_editing.refused(atTheSignIn);
            return QTest::qWaitFor([&] { return isSeen(name) && isSeen(problem); });
        };

        // A certificate was said yes to for an address; what answered the sign-in showed
        // another. Saved again, that other one is shown: marked, said in the words of a yes
        // that met another, and the yes rests for longer than its usual moment.
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"192.168.1.30:8443"_s);
        QVERIFY(yesThenRefusedAtTheSignIn());
        QCOMPARE(problem->property("text").toString(), atTheSignIn);
        clickOn(window, save);
        m_editing.began(u"saving"_s);
        QElapsedTimer since;
        since.start();
        m_editing.differing(oneCertificate(), third, u"192.168.1.30:8443"_s);
        QTRY_VERIFY(isSeen(another));
        QCOMPARE(another->property("text").toString(),
                 u"What answers at that address shows another certificate now than the one that was just said yes "
                 "to."_s);
        QVERIFY(!warning->isVisible());
        QVERIFY(presented->property("marked").toBool());
        QVERIFY(says(presented, u"Changed. Presented right now at the new address, 192.168.1.30:8443:"_s));
        QVERIFY(says(presented, thirdInLines));
        QVERIFY(allInSight());
        keepPictureOf(window, u"edit-kvm-another-at-the-next-saving"_s + sizes);
        QTest::qWait(qkvm::ui::EditKvmView::trustRestsMs + 300);
        QVERIFY(!trust->isEnabled());
        QTRY_VERIFY(trust->isEnabled());
        QVERIFY2(since.elapsed() >= qkvm::ui::EditKvmView::trustRestsAnewMs - 100,
                 qPrintable(QString::number(since.elapsed())));
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // Windows' word was said yes to for an address, and no certificate stood there. What
        // is shown there at the next saving is one that Windows does not trust: said as that,
        // and not as "another certificate than the one that was said yes to".
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), anotherCertificate(), u"kvm.example.com"_s, true);
        QVERIFY(yesThenRefusedAtTheSignIn());
        clickOn(window, save);
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), third, u"kvm.example.com"_s);
        QTRY_VERIFY(isSeen(another));
        QCOMPARE(another->property("text").toString(),
                 u"Windows' word was said yes to for that address, and Windows does not trust what answers there "
                 "now. It shows this certificate."_s);
        QVERIFY(!warning->isVisible());
        QVERIFY(presented->property("marked").toBool());
        QVERIFY(says(presented, thirdInLines));
        QCOMPARE(trust->property("text").toString(), u"Trust this certificate"_s);
        QVERIFY(!trust->isEnabled());
        QVERIFY(allInSight());
        keepPictureOf(window, u"edit-kvm-after-windows-word-not-trusted"_s + sizes);
        // And where Windows trusts what is shown there now, which is another than it trusted
        // then: said as that, with what a yes means.
        clickOn(window, close);
        QTRY_VERIFY(isSeen(name));
        clickOn(window, save);
        m_editing.began(u"saving"_s);
        m_editing.differing(oneCertificate(), third, u"kvm.example.com"_s, true);
        QTRY_VERIFY(isSeen(another));
        QCOMPARE(another->property("text").toString(),
                 u"What answers at that address is not what it was when Windows' word for it was said yes to. "
                 "Windows trusts what it shows now, too. Saying yes means that this KVM is known by Windows' word "
                 "from then on, and no longer by its certificate."_s);
        QVERIFY(says(presented, windowsTrusts));
        QVERIFY(presented->property("marked").toBool());
        QCOMPARE(trust->property("text").toString(), u"Trust Windows' word"_s);
        QVERIFY(allInSight());
        keepPictureOf(window, u"edit-kvm-after-windows-word-another-trusted"_s + sizes);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());

        // A yes to a certificate that the KVM shows where it is, refused because the KVM is not
        // what the box was filled with any more: the box is back at its lines, filled anew, and
        // says why there.
        const QString changedMeanwhile =
            u"This device was changed meanwhile. Look at it again. The fields were filled in again with what is saved "
            "now."_s;
        qkvm::ui::EditKvmView::Shown renamed = aKvmOfTheWall();
        renamed.called = u"Storage"_s;
        renamed.inASentence = u"\"Storage\""_s;
        renamed.name = u"Storage"_s;
        m_editing.show(aKvmOfTheWall(), false);
        QTRY_VERIFY(box->property("opened").toBool());
        m_editing.began(u"looking"_s);
        m_editing.reviewed(oneCertificate(), anotherCertificate());
        QTRY_VERIFY(isSeen(trust));
        QTRY_VERIFY(trust->isEnabled());
        clickOn(window, trust);
        m_editing.began(u"trusting"_s);
        m_editing.refusedOver(renamed, changedMeanwhile);
        QTRY_VERIFY(isSeen(name));
        QTRY_VERIFY(isSeen(problem));
        QCOMPARE(problem->property("text").toString(), changedMeanwhile);
        QCOMPARE(name->property("text").toString(), u"Storage"_s);
        QVERIFY(!isSeen(trust));
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }

    void aCertificateInANoticeStandsInLinesOfEightPairsAndIsBrokenInsideNone_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("in the smallest window") << QSize(640, 400);
        QTest::newRow("in a large window") << QSize(1280, 800);
    }

    void aCertificateInANoticeStandsInLinesOfEightPairsAndIsBrokenInsideNone()
    {
        QFETCH(QSize, size);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        qkvm::ui::SessionView session;
        session.show(atItsOwnWall());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->resize(size);
        QVERIFY(bringUp(window));
        const QString sizes = u"-%1x%2"_s.arg(size.width()).arg(size.height());
        const QString saved = u"Storage saved. Remembered SHA-256: "_s + writtenAnother();
        const QString woken = u"NAS: wake 00:11:22:33:44:55 sent"_s;

        // What a box says as its window goes, with the certificate the KVM is known by now. It
        // is told as one sentence, and drawn with the certificate in four lines of eight
        // pairs, as its box shows one: whole, and not one pair broken where a line ends.
        actions.tellWhenSeen(saved, true);
        actions.tell(woken, true);
        QCOMPARE(toldBy(actions), (QStringList{u"ok: "_s + saved, u"ok: "_s + woken}));
        const QString inLines = u"Storage saved. Remembered SHA-256:\n"_s + anotherInLines();
        QTRY_VERIFY2(saying(window->contentItem(), inLines) != nullptr,
                     "the certificate does not stand in lines of eight pairs");
        const QQuickItem* drawn = saying(window->contentItem(), inLines);
        letTheWallComeToRest(window);
        QCOMPARE(drawn->property("lineCount").toInt(), 5);
        QVERIFY(drawn->property("contentWidth").toReal() <= drawn->width() + 0.5);
        QVERIFY(isInside(window, drawn->parentItem()));
        QVERIFY(drawn->parentItem()->height() >= drawn->height());
        // What only looks a little like one is drawn as it was told.
        QVERIFY(saying(window->contentItem(), woken) != nullptr);
        keepPictureOf(window, u"notice-certificate-in-lines"_s + sizes);
        actions.notices()->clear();
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }
};

int main(int argc, char* argv[])
{
    return runScreensTests<TestKvmBoxScreens>(argc, argv);
}

#include "test_kvm_box_screens.moc"
