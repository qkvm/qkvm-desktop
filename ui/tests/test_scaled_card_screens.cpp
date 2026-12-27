#include <optional>

#include <QAccessible>
#include <QScopeGuard>
#include <QScreen>

#include <qkvm/core/jetkvm_device.h>

#include "screens_test.h"
#include "wall_cards.h"

// The wall's cards at every width a card has, at Windows' scales: what each says and its button, whole and in their
// places. (A program of its own beside test_scaled_screens.cpp: each takes about half of what the one took that they
// were.)
class TestScaledCardScreens : public ScreensTest {
    Q_OBJECT

    // A machine of this PC's own wall that says this of itself, as its card has it (cardFor).
    static qkvm::ui::WallTile saysOfItself(const QString& key, const QString& kind, const QString& state,
                                           const QString& code, const QString& sentence)
    {
        qkvm::core::Machine machine;
        machine.id = key;
        machine.name = u"Rack KVM "_s + key;
        machine.host = u"192.168.1.40"_s;
        machine.kind = kind;
        machine.own = true;
        qkvm::core::Status status;
        status.state = state;
        status.errorCode = code;
        status.errorMessage = sentence;
        status.asksItsServer = kind == u"redfish"_s;
        qkvm::ui::WallTile tile = qkvm::ui::cardFor(machine, &status, 0, false);
        tile.openable = true;
        return tile;
    }

    // Every card that has a button, with the sentences there are for each: a code that is needed (as either app says
    // it, KvmdDevice::codeNeeded, and a short one), a login that was refused, a JetKVM in use elsewhere, another
    // JetKVM at its address, another certificate, a JetKVM whose video does not come, and a server that may be another.
    static QList<qkvm::ui::WallTile> everyWayOut()
    {
        const QString code = u"code_needed"_s;
        QList<qkvm::ui::WallTile> tiles{
            saysOfItself(
                u"a"_s, u"kvmd"_s, u"auth"_s, code,
                u"The KVM ended qKVM's session, and asks for a two-factor code to sign in again. It was "
                "restarted, its time limit ran out, or somebody signed out on its own page as the same user."_s),
            saysOfItself(u"b"_s, u"kvmd"_s, u"auth"_s, code,
                         u"This KVM asks for a two-factor code to sign in, and qKVM has no session on it yet: it keeps "
                         "none over a restart of its own."_s),
            saysOfItself(u"c"_s, u"kvmd"_s, u"auth"_s, code, u"This KVM asks for a two-factor code."_s),
            saysOfItself(u"d"_s, u"kvmd"_s, u"auth"_s, u"auth_failed"_s,
                         u"Login rejected - check the username and password, and whether this KVM asks for a "
                         "two-factor code"_s),
            saysOfItself(u"e"_s, u"jetkvm"_s, u"busy"_s, u"in_use"_s, QString()),
            saysOfItself(u"f"_s, u"jetkvm"_s, u"error"_s, u"another_machine"_s,
                         QString::fromStdString(qkvm::core::JetKvmDevice::anotherJetKvm().message)),
            saysOfItself(u"g"_s, u"kvmd"_s, u"error"_s, u"cert_mismatch"_s,
                         u"Certificate does not match the one saved for this device"_s),
            saysOfItself(u"h"_s, u"jetkvm"_s, u"online"_s, u"not_through"_s, QString()),
            saysOfItself(u"i"_s, u"redfish"_s, u"error"_s, u"another_machine"_s,
                         u"The server at this address gives a number of its own now (its UUID), and gave none when "
                         "this card was added. Is it the server you added? Until you answer, nothing but looks goes "
                         "to it: no power command, no key, no console."_s)};
        return tiles;
    }

    // The three longest of them as whoever may not act has them, a viewer or a wall screen: with no button
    // (MergedWall::build takes it off).
    static QList<qkvm::ui::WallTile> withNoWayOut()
    {
        QList<qkvm::ui::WallTile> tiles;
        for (qkvm::ui::WallTile tile : everyWayOut()) {
            if (tile.key == u"a"_s || tile.key == u"f"_s || tile.key == u"i"_s) {
                tile.key += u" to look at"_s;
                tile.name += u" to look at"_s;
                tile.action.clear();
                tiles.append(tile);
            }
        }
        return tiles;
    }

    // The line of text that says this under an item, whether or not it can be seen.
    static const QQuickItem* textOf(const QQuickItem* under, const QString& text)
    {
        if (under->inherits("QQuickText") && under->property("text").toString() == text) {
            return under;
        }
        const QList<QQuickItem*> children = under->childItems();
        for (const QQuickItem* child : children) {
            if (const QQuickItem* found = textOf(child, text)) {
                return found;
            }
        }
        return nullptr;
    }

    // What a screen reader is told of the card of the machine of this name beside its name; none: no such card.
    static std::optional<QString> toldOf(const QAccessibleInterface* under, const QString& name)
    {
        for (int child = 0; under != nullptr && child < under->childCount(); ++child) {
            const QAccessibleInterface* one = under->child(child);
            if (one == nullptr) {
                continue;
            }
            // (The card before the buttons in it, which say its name as well; and no other whose name only begins so.)
            if (one->role() == QAccessible::Button && one->text(QAccessible::Name).startsWith(name + u'.')) {
                return one->text(QAccessible::Description);
            }
            if (std::optional<QString> found = toldOf(one, name)) {
                return found;
            }
        }
        return std::nullopt;
    }

    static QRectF placeOf(const QQuickItem* item)
    {
        return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
    }

    // What is not so of a card, its picture this wide: the picture holds its sign, its heading and the button it may
    // have, whole and one under the other, and under none of the buttons in its corners; its sentence with them where
    // the picture is high enough for all, 8 px over and under them, and else not. Of a code that is needed that is so
    // from 391 px on alone; and from 250 px down there is the heading alone: as the web app's tiles have it (app.css,
    // the two container rules). Empty where all is so.
    static QString whatIsWrongWithAWayOut(const QQuickItem* card, const qkvm::ui::WallTile& tile)
    {
        const QQuickItem* veil = inCard(card, u"veil"_s);
        const QQuickItem* icon = inCard(card, u"veilSign"_s);
        const QQuickItem* button = inCard(card, u"cardAction"_s);
        if (veil == nullptr || !isSeen(veil) || icon == nullptr || button == nullptr) {
            return u"no veil, no sign or no button"_s;
        }
        const QRectF picture = veil->mapRectToScene(QRectF(0, 0, veil->width(), veil->height()));
        const qreal wide = picture.width();
        const QQuickItem* heading = saying(veil, tile.title);
        const QQuickItem* words = saying(veil, tile.text);
        const QQuickItem* sentence = textOf(veil, tile.text);
        const bool small = wide <= 250;
        const bool itsButton = !small && !tile.action.isEmpty();
        if (heading == nullptr || sentence == nullptr || isSeen(icon) == small || isSeen(button) != itsButton) {
            return tile.key + u" %1 px: heading %2, sign %3, button %4"_s.arg(wide)
                                  .arg(heading != nullptr)
                                  .arg(isSeen(icon))
                                  .arg(isSeen(button));
        }
        QList<const QQuickItem*> all{heading};
        if (!small) {
            all = {icon->parentItem(), heading};
            if (words != nullptr) {
                all.append(words);
            }
            if (itsButton) {
                all.append(button);
            }
        }
        qreal under = picture.top();
        for (const QQuickItem* one : std::as_const(all)) {
            const QRectF stands = placeOf(one);
            if (stands.top() < under || stands.bottom() > picture.bottom() || stands.left() < picture.left() ||
                stands.right() > picture.right()) {
                return tile.key + u" %1 px, a picture %2 high: from %3 to %4 there, after %5"_s.arg(wide)
                                      .arg(picture.height())
                                      .arg(stands.top() - picture.top())
                                      .arg(stands.bottom() - picture.top())
                                      .arg(under - picture.top());
            }
            under = stands.bottom();
        }
        const auto* label = button->property("contentItem").value<QQuickItem*>();
        if (itsButton && (label->implicitWidth() > button->width() || !says(button, tile.action))) {
            return tile.key + u" %1 px: its button is not whole"_s.arg(wide);
        }
        for (const QString& corner : {u"cardFavorite"_s, u"cardConsole"_s, u"cardActions"_s}) {
            const QQuickItem* there = inCard(card, corner);
            for (const QQuickItem* one : std::as_const(all)) {
                // (Of a line of text, its letters.)
                const qreal letters =
                    one->inherits("QQuickText") ? one->property("contentWidth").toReal() : one->width();
                const QRectF stands =
                    one->mapRectToScene(QRectF((one->width() - letters) / 2, 0, letters, one->height()));
                if (there == nullptr || (isSeen(there) && placeOf(there).intersects(stands))) {
                    return tile.key + u" %1 px: %2 is over what it says"_s.arg(wide).arg(corner);
                }
            }
        }
        // (Last: where all has its place with the sentence as well, that is still the rule.)
        if (small) {
            return words == nullptr ? QString() : tile.key + u" %1 px: its sentence is there"_s.arg(wide);
        }
        const qreal whole = placeOf(all.constLast()).bottom() - placeOf(all.constFirst()).top() +
                            (words != nullptr ? 0 : 4 + sentence->implicitHeight());
        const bool aCode = tile.tone == u"busy"_s;
        if ((words != nullptr) != (whole <= picture.height() - 16 && (!aCode || wide > 390))) {
            return tile.key + u" %1 px, a picture %2 high: its sentence is %3, all of it is %4 high"_s.arg(wide)
                                  .arg(picture.height())
                                  .arg(words != nullptr ? u"there"_s : u"left out"_s)
                                  .arg(whole);
        }
        return {};
    }

    // What is not so of a machine in the large view: its heading, its sentence and the button it may have are in what
    // is seen of its screen, whole and one under the other. Empty where all is so.
    static QString whatIsWrongInTheLargeView(const QQuickWindow* window, const qkvm::ui::WallTile& tile)
    {
        const QQuickItem* view = theOneSeen(window, u"enlargedView"_s);
        const QQuickItem* large = theOneSeen(window, u"enlargedScreen"_s);
        if (view == nullptr || large == nullptr) {
            return tile.key + u": it is not shown large"_s;
        }
        const QRectF seen = placeOf(view).intersected(QRectF(QPointF(0, 0), QSizeF(window->size())));
        qreal under = seen.top();
        for (const QString& words : {tile.title, tile.text, tile.action}) {
            if (words.isEmpty()) {
                continue;
            }
            const QQuickItem* one = saying(large, words);
            const QRectF stands = one != nullptr ? placeOf(one) : QRectF();
            if (one == nullptr || stands.isEmpty() || stands.top() < under || !seen.contains(stands)) {
                return tile.key +
                       u", in a view of %1 x %2 px: \"%3\" is %4"_s.arg(seen.width())
                           .arg(seen.height())
                           .arg(words,
                                one == nullptr
                                    ? u"left out"_s
                                    : u"at %1 to %2, after %3"_s.arg(stands.top()).arg(stands.bottom()).arg(under));
            }
            under = stands.bottom();
        }
        return {};
    }

private slots:
    // After each test, when its windows are gone: what they were handed goes too.
    void cleanup() { forgetWhatTheWindowsWereHanded(); }

    void aCardIsWholeAtEveryWidth_data()
    {
        QTest::addColumn<int>("percent");
        QTest::newRow("100 %") << 100;
        QTest::newRow("125 %") << 125;
        QTest::newRow("150 %") << 150;
    }

    // Every card with a button, and three without, at every width of its picture from 241 to 420 px and at Windows'
    // scales: the button is in the picture, whole, on every card that is wide enough for more than its heading, and so
    // is all the rest of what a card says, for whoever may only look as well (c-9). (The merged review of 0.6.0,
    // c-1: from about 251 to 310 px the one to the box a two-factor code is typed in was under the line with the KVM's
    // name, wholly or in part, and the sign stood out over the card's edge; and c-8 of its recheck: so were the others,
    // the one of another JetKVM at its address up to 397 px.) A sentence that is left out so is in the large view,
    // whatever the window's size. And whoever cannot see the card is told its heading and its sentence, left out or not
    // (c-10: no reader finds the lines themselves).
    void aCardIsWholeAtEveryWidth()
    {
        QFETCH(int, percent);
        QScreen* screen = screenAt(percent);
        QVERIFY2(screen != nullptr, "no screen at that scale");
        QList<qkvm::ui::WallTile> tiles = everyWayOut();
        for (const qkvm::ui::WallTile& tile : std::as_const(tiles)) {
            QVERIFY2(!tile.title.isEmpty() && !tile.text.isEmpty() && !tile.action.isEmpty(), qPrintable(tile.key));
        }
        tiles += withNoWayOut();
        QCOMPARE(tiles.size(), 12);
        qkvm::ui::AboutModel about;
        qkvm::ui::WallView wall;
        wall.machines()->setTiles(tiles);
        wall.setColumns(3);
        qkvm::ui::SessionView session;
        session.show(signedIn());
        qkvm::ui::ActionsView actions;
        actions.setAllowed(true);
        QQmlApplicationEngine engine;
        QQuickWindow* window = load(engine, about, session, wall, &actions);
        QVERIFY(window != nullptr);
        window->setScreen(screen);
        window->setPosition(screen->geometry().topLeft() + QPoint(40, 40));
        constexpr int high = 1360; // (all four rows of cards)
        window->resize(1200, high);
        QVERIFY(bringUp(window));
        QTRY_COMPARE(window->devicePixelRatio(), percent / 100.0);
        QTRY_COMPARE(window->width(), 1200);
        letTheWallComeToRest(window);
        const auto card = [&](qsizetype which) { return cardOf(window->contentItem(), tiles[which].key); };
        const auto wide = [&] { return static_cast<int>(card(0)->width()) - 2; };
        QVERIFY(card(0) != nullptr && card(2) != nullptr);
        QCOMPARE(card(0)->y(), card(2)->y());
        // (What the window has beside its three cards.)
        const int beside = 1200 - 3 * (wide() + 2);
        QStringList wrong;
        for (int picture = 241; picture <= 420; ++picture) {
            window->resize(3 * (picture + 2) + beside, high);
            QTRY_COMPARE(wide(), picture);
            letTheWallComeToRest(window);
            for (qsizetype which = 0; which < tiles.size(); ++which) {
                QVERIFY2(card(which) != nullptr, qPrintable(tiles[which].key));
                if (const QString said = whatIsWrongWithAWayOut(card(which), tiles[which]); !said.isEmpty()) {
                    wrong.append(said);
                }
            }
            if (picture == 251 || picture == 300 || picture == 390 || picture == 391) {
                keepPictureOf(window, u"cards-with-a-way-out-%1-%2"_s.arg(percent).arg(picture));
            }
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(u"%1 of 2160:\n"_s.arg(wrong.size()) + wrong.mid(0, 12).join(u'\n')));

        // What a card says is told to whoever cannot see it, whether the sentence is drawn on it or left out; and all
        // of it is there on the large view, in the smallest window too.
        QAccessible::setActive(true);
        const auto quiet = qScopeGuard([] { QAccessible::setActive(false); });
        for (const int picture : {245, 251, 420}) {
            window->resize(3 * (picture + 2) + beside, high);
            QTRY_COMPARE(wide(), picture);
            letTheWallComeToRest(window);
            for (const qkvm::ui::WallTile& tile : std::as_const(tiles)) {
                const std::optional<QString> told = toldOf(QAccessible::queryAccessibleInterface(window), tile.name);
                QVERIFY2(told.has_value(), qPrintable(tile.key));
                QCOMPARE(told.value_or(QString()), tile.title + u": "_s + tile.text);
            }
        }
        window->resize(window->minimumSize());
        QTRY_COMPARE(window->size(), window->minimumSize());
        for (const qkvm::ui::WallTile& tile : std::as_const(tiles)) {
            wall.enlarge(tile.key);
            QTRY_VERIFY(theOneSeen(window, u"enlargedScreen"_s) != nullptr);
            letTheWallComeToRest(window);
            keepPictureOf(window, u"large-with-a-way-out-%1-%2"_s.arg(percent).arg(tile.key));
            const QString said = whatIsWrongInTheLargeView(window, tile);
            QVERIFY2(said.isEmpty(), qPrintable(said));
        }
        QVERIFY2(m_complaints.isEmpty(), qPrintable(m_complaints.join(u'\n')));
    }
};

int main(int argc, char* argv[])
{
    // (Beside the one the windows open on, at 100 %: screens at 125 and 150 %.)
    return runScreensTests<TestScaledCardScreens>(argc, argv, {125, 150});
}

#include "test_scaled_card_screens.moc"
