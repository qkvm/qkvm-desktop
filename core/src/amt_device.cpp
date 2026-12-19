#include <qkvm/core/amt_device.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <QDateTime>
#include <QMetaObject>
#include <QRegularExpression>
#include <QTimer>

#include <qkvm/core/amt_answers.h>

#include "amt_inside.h"

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

using Fields = amt::Fields;

// What the engine says the PC's power is, and what may be asked of it (Intel's class reference, the web's).
constexpr int on = 2;
constexpr int cycle = 5;
constexpr int offHard = 6;
constexpr int hibernating = 7;
constexpr int off = 8;
constexpr int reset = 10;
constexpr int offGraceful = 12;
// Questions a command, or a read it is decided by, asks which PC answers before it goes (the web's MOST_ASKED).
constexpr int mostAsked = 3;
// A listing is not followed for ever (the web's MOST_PULLS).
constexpr int mostPulls = 8;
// The size of a certificate's SHA-256, as a card keeps it.
constexpr qsizetype sha256Bytes = 32;
// A fault that says this account may not read a class, or there is no such class here: no answer of what it is. Never
// said as a code of its own: a look says it as "bad_response".
constexpr char restricted[] = "amt_restricted";

bool running(int state)
{
    return state == on || state == 3 || state == 4; // (a PC asleep is there, and wakes by itself)
}

bool notRunning(int state)
{
    return state == offHard || state == hibernating || state == off;
}

QString powerWord(int state)
{
    static const QHash<int, QString> words{
        {1, u"Other"_s},
        {on, u"On"_s},
        {3, u"Sleeping"_s},
        {4, u"Sleeping"_s},
        {cycle, u"Power cycling"_s},
        {offHard, u"Off"_s},
        {hibernating, u"Hibernating"_s},
        {off, u"Off"_s},
        {9, u"Power cycling"_s},
        {reset, u"Resetting"_s},
        {11, u"Interrupted"_s},
        {offGraceful, u"Shutting down"_s},
        {13, u"Shutting down"_s},
        {14, u"Restarting"_s},
        {15, u"Restarting"_s},
        {16, u"Restarting"_s},
        {17, u"Interrupted"_s},
    };
    return words.value(state, u"Unknown (%1)"_s.arg(state));
}

// What a power command answered (ReturnValue), from the class reference.
QString returnedWords(qint64 value)
{
    static const QHash<qint64, QString> words{
        {1, u"not supported"_s},
        {2, u"unknown error"_s},
        {3, u"it could not be completed in time"_s},
        {4, u"failed"_s},
        {5, u"invalid parameter"_s},
        {6, u"in use"_s},
        {9, u"not a change the PC can make from the state it is in"_s},
        {10, u"the timeout parameter is not supported"_s},
        {11, u"busy"_s},
        {4097, u"not a change the PC can make from the state it is in"_s},
        {4099, u"busy"_s},
    };
    return words.value(value, u"it answered %1"_s.arg(value));
}

// What a button that goes by the PC's power says where that is neither running nor off: nothing was done.
base::Error betweenStates(int state)
{
    constexpr int mostNamed = 17; // (every state from 1 to this has its word)
    const bool named = state >= 1 && state <= mostNamed;
    const QString said =
        named && state != 1
            ? u"changing its state just now (%1)"_s.arg(powerWord(state))
            : u"in a power state qKVM does not know (%1)"_s.arg(named ? powerWord(state) : QString::number(state));
    return {"action_failed", u"Nothing was done: the PC is %1. Try again in a moment."_s.arg(said).toStdString()};
}

QString shutdownUnderWay()
{
    return u"a shutdown is under way, and the engine offers no power cut until it is done (a real one did not while "
           u"Windows shut down). If the PC is still on in a few minutes, press Hold power button again."_s;
}

QString shutdownLate(int lateMs)
{
    return u"It was asked to shut down more than %1 minutes ago and is still on: Windows may be installing updates, or "
           u"the operating system did not take the request (Intel's management service is needed there). Hold power "
           u"button cuts the power."_s.arg(std::max(1, static_cast<int>(std::lround(lateMs / 60'000.0))));
}

QByteArray cim(const char* name)
{
    return QByteArray(amt::cimSchema) + name;
}

QString localOf(const QByteArray& resource)
{
    return QString::fromLatin1(resource.mid(resource.lastIndexOf('/') + 1));
}

// An instance, by the texts of its properties: only the first few hundred (an instance of more is not read whole), and
// of each what stands in it as text (a property that is itself a record, a reference to another instance, says none).
Fields fieldsOf(const amt::Node& instance)
{
    constexpr qsizetype mostProperties = 256;
    Fields found;
    found.whole = instance.children.size() <= mostProperties;
    for (qsizetype at = 0; at < std::min(mostProperties, instance.children.size()); ++at) {
        const amt::Node& one = instance.children.at(at);
        if (one.children.isEmpty()) {
            found.texts[one.name].append(one.text);
            if (!one.exact) {
                found.altered.insert(one.name);
            }
        } else {
            found.records.insert(one.name);
            // (The class it refers to, as written; none where it says none, or not as written.)
            const amt::Node* const parameters = one.child(u"ReferenceParameters", QLatin1StringView(amt::addressing));
            const amt::Node* const uri = parameters != nullptr
                                             ? parameters->child(u"ResourceURI", QLatin1StringView(amt::wsmanNamespace))
                                             : nullptr;
            const QString named = uri != nullptr && uri->exact ? uri->text.trimmed() : QString();
            found.refersTo[one.name].append(named.mid(named.lastIndexOf(u'/') + 1));
        }
    }
    return found;
}

// A property that is one text, cut short at a whole sign (never between the two halves of one past the first 65,536,
// 1-N2); none where it is not said, said empty, more than once, or as a record.
QString textOf(const Fields& fields, const QString& name, qsizetype most)
{
    const QStringList said = fields.texts.value(name);
    if (said.size() != 1 || fields.records.contains(name)) {
        return {};
    }
    QString text = said.first().trimmed();
    if (text.size() > most) {
        text.truncate(text.at(most).isLowSurrogate() && text.at(most - 1).isHighSurrogate() ? most - 1 : most);
    }
    return text;
}

bool isWhole(const QString& text, qint64 low, qint64 high, qint64* number)
{
    static const QRegularExpression whole(u"\\A-?[0-9]{1,18}\\z"_s);
    if (!whole.match(text.trimmed()).hasMatch()) {
        return false;
    }
    const qint64 value = text.trimmed().toLongLong();
    if (value < low || value > high) {
        return false;
    }
    *number = value;
    return true;
}

// A property that is one whole number within `low` and `high`; none for anything else, for one not as written (cut
// short, or cleaned of signs that cannot be shown), and for any of an instance too long to be read whole, where it may
// be said again among what was not read (3-F6 of the outside security review of 0.3.0).
std::optional<qint64> wholeOf(const Fields& fields, const QString& name, qint64 low, qint64 high)
{
    const QStringList said = fields.texts.value(name);
    qint64 value = 0;
    if (said.size() != 1 || fields.records.contains(name) || fields.altered.contains(name) || !fields.whole ||
        !isWhole(said.first(), low, high, &value)) {
        return std::nullopt;
    }
    return value;
}

// What a CIM_Processor instance says the processor is, in a few plain words (the web's family_of).
QString familyOf(const Fields& fields)
{
    static const QHash<qint64, QString> families{
        {11, u"Intel Pentium"_s},
        {12, u"Pentium Pro"_s},
        {13, u"Pentium II"_s},
        {14, u"Pentium with MMX"_s},
        {15, u"Intel Celeron"_s},
        {16, u"Pentium II Xeon"_s},
        {17, u"Pentium III"_s},
        {20, u"Intel Celeron M"_s},
        {21, u"Intel Pentium 4 HT"_s},
        {22, u"Intel processor"_s},
        {40, u"Intel Core Duo"_s},
        {41, u"Intel Core Duo mobile"_s},
        {42, u"Intel Core Solo mobile"_s},
        {43, u"Intel Atom"_s},
        {44, u"Intel Core M"_s},
        {45, u"Intel Core m3"_s},
        {46, u"Intel Core m5"_s},
        {47, u"Intel Core m7"_s},
        {107, u"AMD Zen"_s},
        {131, u"AMD Athlon 64"_s},
        {132, u"AMD Opteron"_s},
        {133, u"AMD Sempron"_s},
        {176, u"Pentium III Xeon"_s},
        {178, u"Pentium III with SpeedStep"_s},
        {180, u"Pentium 4"_s},
        {181, u"Intel Xeon"_s},
        {183, u"Intel Xeon MP"_s},
        {187, u"Intel Pentium M"_s},
        {188, u"Intel Celeron D"_s},
        {189, u"Intel Pentium D"_s},
        {190, u"Intel Pentium Extreme Edition"_s},
        {191, u"Intel Core Solo"_s},
        {193, u"Intel Core 2 Duo"_s},
        {194, u"Intel Core 2 Solo"_s},
        {195, u"Intel Core 2 Extreme"_s},
        {196, u"Intel Core 2 Quad"_s},
        {197, u"Intel Core 2 Extreme mobile"_s},
        {198, u"Intel Core 2 Duo mobile"_s},
        {199, u"Intel Core 2 Solo mobile"_s},
        {200, u"Intel Core i7"_s},
        {201, u"Dual-Core Intel Celeron"_s},
        {205, u"Intel Core i5"_s},
        {206, u"Intel Core i3"_s},
        {207, u"Intel Core i9"_s},
        {214, u"Multi-Core Intel Xeon"_s},
        {215, u"Dual-Core Intel Xeon 3xxx"_s},
        {216, u"Quad-Core Intel Xeon 3xxx"_s},
        {218, u"Dual-Core Intel Xeon 5xxx"_s},
        {219, u"Quad-Core Intel Xeon 5xxx"_s},
        {221, u"Dual-Core Intel Xeon 7xxx"_s},
        {222, u"Quad-Core Intel Xeon 7xxx"_s},
        {223, u"Multi-Core Intel Xeon 7xxx"_s},
        {224, u"Multi-Core Intel Xeon 3400"_s},
    };
    const std::optional<qint64> family = wholeOf(fields, u"Family"_s, 1, 65535);
    QString name;
    if (family == std::optional<qint64>(1)) {
        name = textOf(fields, u"OtherFamilyDescription"_s, 60);
    } else if (family) {
        name = families.value(*family, u"processor family %1"_s.arg(*family));
    }
    const std::optional<qint64> speed = wholeOf(fields, u"MaxClockSpeed"_s, 1, 100'000);
    if (!name.isEmpty() && speed) {
        constexpr qint64 mhzInAGhz = 1000;
        return *speed >= mhzInAGhz ? u"%1, %2 GHz"_s.arg(name).arg(static_cast<double>(*speed) / 1000.0, 0, 'f', 1)
                                   : u"%1, %2 MHz"_s.arg(name).arg(*speed);
    }
    return name;
}

// Whether an error at a detail of a look is one of the PC's moments (it answered, and said nothing of that), and not
// one that ends the look (away, not let in, another certificate).
bool passing(const base::Error& why)
{
    return why.code == restricted || why.code == "bad_response";
}

// What a listing of CIM_ComputerSystemPackage says of the PC's number (amt::numberSaid); of none, none. It cannot be
// read where an instance was not read whole (another PlatformGUID may stand past what was read), where its text is not
// as written (cut short, or cleaned of signs that cannot be shown), or where its instances do not all say the same, one
// none among them: which of them is the PC's is not known (T6).
std::optional<QString> numberIn(const QList<Fields>& listed)
{
    const QString name = u"PlatformGUID"_s;
    std::optional<QString> number = QString();
    for (qsizetype at = 0; at < listed.size(); ++at) {
        const Fields& one = listed.at(at);
        if (!one.whole) {
            return std::nullopt;
        }
        const std::optional<QString> said =
            amt::numberSaid(one.texts.value(name), one.records.contains(name) || one.altered.contains(name));
        if (!said || (at > 0 && *said != *number)) {
            return std::nullopt;
        }
        number = said;
    }
    return number;
}

// A fault, as what a read came to.
base::Error faultOf(const amt::Soap& fault)
{
    base::Error said = amt::faultSaid(fault);
    if (fault.notAllowed() || fault.noSuchThing()) {
        said.code = restricted;
    }
    return said;
}

// What a method answered, from its own output alone (amt_inside.h; T12).
std::optional<qint64> returnedBy(const amt::Soap& answer, QStringView method, QByteArrayView resource)
{
    if (answer.isFault) {
        return std::nullopt;
    }
    const amt::Node* const output =
        answer.body.child(method.toString() + u"_OUTPUT"_s, QString::fromLatin1(resource.data(), resource.size()));
    return output == nullptr ? std::nullopt : wholeOf(fieldsOf(*output), u"ReturnValue"_s, 0, qint64{1} << 32);
}

// A card that knows no number for its PC, and is not held to its engine's own certificate: nothing tells its PC from
// another that answers at its address with the same account, and it is asked nothing at all (T24, R1).
bool heldToNoPc(const AmtDevice::Where& where)
{
    return where.machine.isEmpty() &&
           !AmtDevice::heldToItsOwnCertificate(where.address, where.knownByCertificate, where.certificate);
}

} // namespace

struct AmtDevice::Pressing {
    QString kind;
    std::function<void(base::Result<Done>)> done;
    int reasked = 0;   // how often which PC answers was asked again for its command (the web's MOST_ASKED)
    bool sent = false; // the command went out once, and was refused with a fresh challenge
    int state = 0;     // the power asked for
    // Its screen's session let go of for it, and no other opened until it is answered; its offers read again until.
    bool screenHeld = false;
    qint64 offerUntil = 0;
    // Its wait to see it carried out (carriedOut): answered at its time by a timer (T11); a read of its power out;
    // and whether the last read saw the PC still as it was before the command (T10).
    bool timed = false;
    bool readOut = false;
    bool sawItStill = false;
    // The asker and the era (AmtAsker::era) which PC answers was last asked under for it: a read answered under
    // another is no word on this PC (T14).
    const AmtAsker* askedBy = nullptr;
    quint64 era = 0;
};

AmtDevice::AmtDevice(Where where, QString password, AmtAsker::Pace asking, Times times, QObject* parent)
    : OwnDevice(parent), m_where(std::move(where)), m_times(std::move(times)), m_pace(asking)
{
    m_clock.start();
    QString forItsScreen(password.constData(), password.size()); // (a copy of its own, written over as it is taken)
    m_password = SecretText::takenFrom(forItsScreen);
    makeItsScreen();
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this driver's
    m_asker = new AmtAsker(
        AmtAsker::Where{m_where.address, m_where.user, m_where.knownByCertificate, m_where.certificate, QHostAddress()},
        std::move(password), std::move(asking), this);
    connect(m_asker, &AmtAsker::showedItsCertificate, this, &OwnDevice::showedItsCertificate);
}

base::Error AmtDevice::notYet()
{
    return {"missing_driver",
            "This build of qKVM Desktop does not do that on a PC with Intel AMT yet: nothing was sent for that."};
}

bool AmtDevice::mayHaveBeenDone(const base::Error& error)
{
    // (A command whose answer did not come back, or could not be read: AmtAsker::perhapsDone, unreadableAnswer.)
    return error.code == "timeout";
}

QString AmtDevice::anotherPc()
{
    return u"Another PC answers at this address: its management engine gives another number for its PC "
           u"(PlatformGUID) than the PC this card was added for. Nothing is done to it: no power command, no key, no "
           u"session to its screen. If it is this card's PC now, edit the card and type its password."_s;
}

QString AmtDevice::noNumber()
{
    return u"The management engine at this address does not say which PC it is (PlatformGUID), and the PC this card "
           u"was added for did. Nothing is done to it: no power command, no key, no session to its screen. If it is "
           u"this "
           u"card's PC now, edit the card and type its password."_s;
}

QString AmtDevice::unreadableNumber()
{
    return u"The management engine at this address gives a number for its PC (PlatformGUID) that cannot be read, so "
           u"which PC answers cannot be told. Nothing is done to it: no power command, no key, no session to its "
           u"screen."_s;
}

bool AmtDevice::heldToItsOwnCertificate(const QUrl& address, bool knownByCertificate, const QByteArray& certificate)
{
    return address.scheme() == "https"_L1 && knownByCertificate && certificate.size() == sha256Bytes;
}

QString AmtDevice::notHeldToAPc()
{
    return u"This card knows no number for its PC (PlatformGUID), and it is not held to its management engine's own "
           u"certificate, so which PC answers at its address cannot be told. Nothing is done to it: no power command, "
           u"no key, no session to its screen. Remove it and add it again with an account that may read the PC's "
           u"number, or edit it to TLS with the engine's own certificate."_s;
}

QString AmtDevice::notAddedUnheld()
{
    return u"The management engine at this address gives this account no number for its PC (PlatformGUID), and the "
           u"card would not be held to the engine's own certificate (it answers over plain HTTP, or with a "
           u"certificate Windows trusts), so qKVM could not tell later which PC answers there. It was not added. Add "
           u"it with an account that may read the PC's number, or over TLS with the engine's own certificate."_s;
}

QString AmtDevice::notTakenUnheld()
{
    return u"The file names no number for this PC (PlatformGUID), and its card would not be held to the engine's own "
           u"certificate (the file has it over plain HTTP, or names no certificate of its own for it), so qKVM could "
           u"not tell later which PC answers there. Nothing was asked of it, and it was not taken. Add it by hand "
           u"instead: with an account that may read the PC's number, or over TLS with the engine's own certificate."_s;
}

QString AmtDevice::givenAwayOverPlainHttp()
{
    return u"Over plain HTTP, anything on the way can make its engine do whatever its account may (switch the PC on or "
           u"off, change how it starts, change the engine's own accounts), type into its screen while that is open, "
           u"and work out a weak password from what it sees."_s;
}

qint64 AmtDevice::now() const
{
    return m_times.steadyMs ? m_times.steadyMs() : m_clock.elapsed();
}

void AmtDevice::later(std::function<void()> what)
{
    QTimer::singleShot(0, this, std::move(what));
}

// --- one question at a time ---------------------------------------------------------------------------------

void AmtDevice::takeTurn(bool command, std::function<void()> go)
{
    if (!m_turnHeld && m_turns.isEmpty()) {
        m_turnHeld = true;
        go();
        return;
    }
    // (A command after the commands that wait, before every read.)
    if (command) {
        m_turns.insert(m_commandsWaiting++, std::move(go));
    } else {
        m_turns.append(std::move(go));
    }
}

void AmtDevice::giveTurn()
{
    m_turnHeld = false;
    if (m_turns.isEmpty()) {
        return;
    }
    m_turnHeld = true;
    m_commandsWaiting = std::max<qsizetype>(0, m_commandsWaiting - 1);
    later([go = m_turns.takeFirst()] { go(); });
}

// --- reading -------------------------------------------------------------------------------------------------

struct AmtDevice::Listing {
    QByteArray resource;
    AmtAsker* through = nullptr;
    std::function<void(Listed)> then;
    QList<Fields> found;
    int pulls = 0;
    QByteArray under;   // the nonce its first page came under (T4)
    bool again = false; // begun again from its start once (T4, T5)
    // The instances kept (listOnly); none: every one.
    std::function<bool(const Fields&)> keep;
};

void AmtDevice::listOf(const QByteArray& resource, std::function<void(Listed)> then, AmtAsker* through)
{
    auto listing = std::make_shared<Listing>();
    listing->resource = resource;
    listing->through = through != nullptr ? through : m_asker;
    listing->then = std::move(then);
    enumerate(listing);
}

void AmtDevice::listOnly(const QByteArray& resource, std::function<bool(const Fields&)> keep,
                         std::function<void(Listed)> then)
{
    auto listing = std::make_shared<Listing>();
    listing->resource = resource;
    listing->through = m_asker;
    listing->then = std::move(then);
    listing->keep = std::move(keep);
    enumerate(listing);
}

void AmtDevice::enumerate(const std::shared_ptr<Listing>& listing)
{
    listing->through->ask(amt::enumerateOf(listing->resource), [this, listing](const base::Result<amt::Soap>& came) {
        if (!came) {
            listing->then(came.error());
            return;
        }
        if (came.value().isFault) {
            listing->then(faultOf(came.value()));
            return;
        }
        const QLatin1StringView enumeration(amt::enumeration);
        const amt::Node* const response = came.value().body.child(u"EnumerateResponse", enumeration);
        const amt::Node* const context =
            response != nullptr ? response->child(u"EnumerationContext", enumeration) : nullptr;
        const QString handle = context != nullptr ? context->text.trimmed() : QString();
        if (!amt::isAListingHandle(handle)) {
            listing->then(base::Error{"bad_response",
                                      u"The machine began listing %1 without a handle this program can send back"_s
                                          .arg(localOf(listing->resource))
                                          .toStdString()});
            return;
        }
        pull(listing, handle);
    });
}

void AmtDevice::pull(const std::shared_ptr<Listing>& listing, const QString& handle)
{
    // (Never asked again by the asker where its line fell after it went: it moves the engine's place in the listing.)
    listing->through->ask(
        amt::pullOf(listing->resource, handle),
        [this, listing, handle](const base::Result<amt::Soap>& came) {
            if (!came) {
                if (came.error().code == DeviceAsker::lineFell().code &&
                    came.error().message == DeviceAsker::lineFell().message) {
                    listAgain(listing, came.error());
                    return;
                }
                listing->then(came.error());
                return;
            }
            const QByteArray under = listing->through->answeredUnder();
            if (listing->pulls == 0) {
                listing->under = under;
            } else if (under != listing->under) {
                listAgain(listing, base::Error{"bad_response", u"The machine handed out new nonces while it listed %1"_s
                                                                   .arg(localOf(listing->resource))
                                                                   .toStdString()});
                return;
            }
            if (came.value().isFault) {
                listing->then(faultOf(came.value()));
                return;
            }
            const QLatin1StringView enumeration(amt::enumeration);
            const amt::Node* const answer = came.value().body.child(u"PullResponse", enumeration);
            if (answer == nullptr) {
                listing->then(base::Error{"bad_response", u"The machine did not answer the listing of %1 as one"_s
                                                              .arg(localOf(listing->resource))
                                                              .toStdString()});
                return;
            }
            if (const amt::Node* const items = answer->child(u"Items", enumeration)) {
                for (const amt::Node& item : items->children) {
                    if (listing->found.size() >= amt::mostItems) {
                        break;
                    }
                    Fields one = fieldsOf(item);
                    if (!listing->keep || listing->keep(one)) {
                        listing->found.append(std::move(one));
                    }
                }
            }
            if (answer->child(u"EndOfSequence", enumeration) != nullptr || listing->found.size() >= amt::mostItems) {
                listing->then(listing->found);
                return;
            }
            if (++listing->pulls >= mostPulls) {
                // (An engine that does not say it is at the end: what was read is not the listing, T5.)
                listing->then(base::Error{"bad_response", u"The machine did not end its listing of %1 within %2 pulls"_s
                                                              .arg(localOf(listing->resource))
                                                              .arg(mostPulls)
                                                              .toStdString()});
                return;
            }
            const amt::Node* const handed = answer->child(u"EnumerationContext", enumeration);
            const QString next = handed != nullptr ? handed->text.trimmed() : handle;
            if (!amt::isAListingHandle(next)) {
                const QString said = u"The machine went on listing %1 with a handle this program cannot send back"_s;
                listing->then(base::Error{"bad_response", said.arg(localOf(listing->resource)).toStdString()});
                return;
            }
            pull(listing, next);
        },
        true);
}

void AmtDevice::listAgain(const std::shared_ptr<Listing>& listing, const base::Error& why)
{
    if (listing->again) {
        listing->then(why);
        return;
    }
    listing->again = true;
    listing->found.clear();
    listing->pulls = 0;
    listing->under.clear();
    enumerate(listing);
}

void AmtDevice::details(const std::shared_ptr<QList<QByteArray>>& left,
                        const std::shared_ptr<QList<QList<Fields>>>& found,
                        std::function<void(base::Result<QList<QList<Fields>>>)> then)
{
    if (left->isEmpty()) {
        then(*found);
        return;
    }
    const QByteArray resource = left->takeFirst();
    takeTurn(false, [this, resource, left, found, then = std::move(then)]() mutable {
        listOf(resource, [this, left, found, then = std::move(then)](const Listed& listed) mutable {
            giveTurn();
            if (!listed && !passing(listed.error())) {
                then(listed.error());
                return;
            }
            found->append(listed ? listed.value() : QList<Fields>());
            details(left, found, std::move(then));
        });
    });
}

base::Result<AmtDevice::Power> AmtDevice::powerOf(const QList<Fields>& listed)
{
    const base::Error unsaid{"bad_response", "The machine does not say how its power is"};
    if (listed.isEmpty()) {
        return unsaid;
    }
    const Fields& said = listed.first();
    const std::optional<qint64> state = wholeOf(said, u"PowerState"_s, 1, 65535);
    if (!state) {
        return unsaid;
    }
    Power power;
    power.state = static_cast<int>(*state);
    const QString offered = u"AvailableRequestedPowerStates"_s;
    const QStringList offers = said.texts.value(offered);
    // (Said as a record, not as written, or perhaps among what was not read of an instance too long: what it offers is
    // not known, which is not "nothing said" either. L10, 3-F6. Nor where it offers more than are read: one past them
    // may be the one asked for, or one that is not a number, T7.)
    power.offersUnreadable = said.records.contains(offered) || said.altered.contains(offered) || !said.whole ||
                             offers.size() > amt::mostItems;
    for (qsizetype at = 0; at < std::min<qsizetype>(offers.size(), amt::mostItems); ++at) {
        qint64 one = 0;
        if (isWhole(offers.at(at), 1, 65535, &one)) {
            power.offered.append(static_cast<int>(one));
        } else {
            // (Said, and not as a number: what it offers is not known, which is not "nothing said". M3.)
            power.offersUnreadable = true;
        }
    }
    return power;
}

// --- which PC answers ----------------------------------------------------------------------------------------

void AmtDevice::whichPc(bool strict, std::function<void(std::optional<base::Error>)> then)
{
    if (heldToNoPc(m_where)) {
        // Refused before anything is asked, signed or not (T24, R1): every press, start into BIOS setup and switch of
        // its KVM asks this first. A turn of the loop later, as what came of an asking.
        later([this, then = std::move(then)] { then(another(notHeldToAPc())); });
        return;
    }
    // (A challenge in another realm since the last time: this is that asking. One more during it is asked at the next.)
    m_unsure = m_unsure || m_asker->realmChanged();
    m_asker->looked();
    m_checkedNonce.clear();
    listOf(cim("CIM_ComputerSystemPackage"), [this, strict, then = std::move(then)](const Listed& found) mutable {
        // (The nonce the answer with the number came under: nothing else was asked since.)
        const QByteArray nonce = m_asker->answeredUnder();
        std::optional<QString> seen = QString();
        if (!found) {
            // An account not let read it, or an engine without it, says no number (its fault came under a nonce too);
            // anything else is an asking that came to nothing, and nothing is judged.
            if (found.error().code != restricted) {
                then(found.error());
                return;
            }
        } else {
            seen = numberIn(found.value());
        }
        if (std::optional<base::Error> refused = judge(seen, strict)) {
            then(std::move(refused));
            return;
        }
        m_checkedNonce = nonce;
        m_confirmedEra = m_asker->era();
        if (!m_asker->realmChanged()) {
            m_unsure = false;
        }
        then(std::nullopt);
    });
}

std::optional<base::Error> AmtDevice::judge(const std::optional<QString>& seen, bool strict)
{
    // A card that knows no number for its PC, and is not held to its engine's own certificate, has nothing to tell its
    // PC from another that answers at its address with the same account. It is sent nothing, a look's reading included
    // (T24): look(), whichPc() and screenAllowed() refuse it before any request (R1). Should anything of it be read all
    // the same, nothing of it is taken here.
    if (heldToNoPc(m_where)) {
        return another(notHeldToAPc());
    }
    if (!seen) {
        // Said, and in a way that cannot be read: which PC answers is not known, whether one is remembered or not, and
        // nothing of it is taken (M3). Refused before something is sent; a look that read it in passing judges nothing.
        if (strict) {
            return another(unreadableNumber());
        }
        return std::nullopt;
    }
    if (seen->isEmpty()) {
        // Nothing to go by: before something is sent, refused where one is remembered; a look that read none in passing
        // judges nothing.
        if (!strict) {
            return std::nullopt;
        }
        if (!m_where.machine.isEmpty()) {
            return another(noNumber());
        }
        m_other.reset(); // (none remembered and none said: nothing stands against it, an unreadable one before it gone)
        return std::nullopt;
    }
    if (m_where.machine.isEmpty()) {
        // None remembered, and held to its engine's own certificate: the first one seen from now on, as that
        // certificate was taken on first use; and kept with the card (the design's section 1).
        m_where.machine = *seen;
        m_other.reset();
        later([this, number = *seen] { emit knownAs(QString(), number); });
        return std::nullopt;
    }
    if (*seen != m_where.machine) {
        return another(anotherPc());
    }
    m_other.reset();
    return std::nullopt;
}

base::Error AmtDevice::another(const QString& words)
{
    base::Error why{"another_machine", words.toStdString()};
    m_other = why;
    // What was read of it is another PC's: none of it is kept, nor its power taken for this one's, and what this one's
    // card last said is not said again for a look that fails meanwhile. The card says it at its next look.
    m_about.reset();
    m_good.reset();
    m_checkedNonce.clear();
    m_statusAt = std::numeric_limits<qint64>::min() / 2;
    screenForgets(why);
    return why;
}

bool AmtDevice::answersUnderAnotherEra() const
{
    return m_asker->era() != m_confirmedEra;
}

// --- the look ------------------------------------------------------------------------------------------------

Status AmtDevice::status() const
{
    Status status = m_status.value_or(Status{});
    status.hasPicture = false;
    screenSaid(status); // (as its screen stands now: a refusal of a moment ago, its view)
    if (m_lastOkAt) {
        const qint64 ago = std::clamp<qint64>(QDateTime::currentSecsSinceEpoch() - *m_lastOkAt, 0, 2'000'000'000);
        status.lastSeenSecondsAgo = static_cast<int>(ago);
    }
    sayTheSetupLeft(status);
    return status;
}

bool AmtDevice::isStale() const
{
    if (!m_followUpAt.isEmpty() && now() >= m_followUpAt.first()) {
        return true;
    }
    return !m_status || now() - m_statusAt > (m_hiccup ? m_times.retryLookMs : m_times.freshMs);
}

void AmtDevice::look()
{
    if (m_looking) {
        return;
    }
    m_looking = true;
    while (!m_followUpAt.isEmpty() && now() >= m_followUpAt.first()) {
        m_followUpAt.removeFirst();
    }
    if (heldToNoPc(m_where)) {
        // Asked nothing, signed or not, and its name not looked up (T24, R1): its card says why, and what to change, a
        // turn of the loop later.
        later([this] { lookFailed(another(notHeldToAPc()), m_commanded); });
        return;
    }
    lookAgain(0);
}

void AmtDevice::lookAgain(int tries)
{
    if (m_walk && QHostAddress(m_where.address.host()).isNull()) {
        // Where its card says a name, and none of its addresses said it is this card's PC since a look failed (or
        // ever): found first, out of its turn.
        addressesOf([this, tries](const QList<QHostAddress>& found) {
            if (found.isEmpty()) {
                lookFailed(DeviceAsker::unreachable(), m_commanded);
                return;
            }
            lookAgain(tries, found);
        });
        return;
    }
    lookAgain(tries, {});
}

void AmtDevice::lookAgain(int tries, const QList<QHostAddress>& found)
{
    const quint64 commanded = m_commanded;
    // Its power, and where another PC answered, a challenge came in another realm or it signed in anew since which PC
    // answers was taken (m_unsure), which PC answers, strictly: one read, held alone (a command waits for it, and for
    // no more of the look).
    takeTurn(false, [this, tries, commanded, found] {
        const auto power = [this, tries, commanded] {
            listOf(amt::powerState, [this, tries, commanded](const Listed& listed) {
                if (m_asker->realmChanged()) {
                    // A challenge in another realm came while it read: another engine may have the address now, and
                    // what it read be another PC's. Not taken: which PC answers is asked first, and it is read again.
                    giveTurn();
                    lookOnceMore(tries);
                    return;
                }
                if (answersUnderAnotherEra() && m_about && now() - m_aboutAt < m_times.aboutMs) {
                    // Signed in anew since its PC last said it is this card's, while it read or before (a new line, or
                    // a sign-in again after a plain no: another engine may have the address now, in the same realm,
                    // T14), and nothing else of this look reads which PC answers (what it is was read lately): not
                    // taken for the card's power until which PC answers is asked again, as a press's confirmation
                    // holds it (X6, N1). Asked first, and it is read again.
                    m_unsure = true;
                    giveTurn();
                    lookOnceMore(tries);
                    return;
                }
                const base::Result<Power> read = listed ? powerOf(listed.value()) : base::Result<Power>(listed.error());
                // Noted at once, in the same hold, where its PC said it is this card's under the sign-in it was read
                // under (a look that went on to read more once said a PC was on after a power cut had been seen). Else
                // only once this look's read of what the PC is has said so (below): another PC's power is not taken
                // for this one's, its "off" never ending a shutdown of this card's that is under way (A2).
                const bool noted = read && !answersUnderAnotherEra();
                if (noted) {
                    sawPower(read.value().state);
                }
                giveTurn();
                if (!read) {
                    lookFailed(read.error(), commanded);
                    return;
                }
                readAboutAndKvm([this, tries, commanded, seen = read.value(), noted](std::optional<base::Error> why) {
                    if (why) {
                        lookFailed(*why, commanded);
                        return;
                    }
                    if (m_commanded != commanded) {
                        // A command went out while it read: what it read before is not what the card goes on saying.
                        lookOnceMore(tries);
                        return;
                    }
                    if (m_other) {
                        // (Found meanwhile, by a press: what this look read may be the other PC's.)
                        lookFailed(*m_other, commanded);
                        return;
                    }
                    if (answersUnderAnotherEra()) {
                        // Signed in anew during one of its reads after its PC said it is this card's (how its KVM is
                        // set up, say: another engine may have the address now, in the same realm, T14): nothing it
                        // read is shown as the card's until which PC answers is asked again (X6, N1). Asked first, and
                        // it is read again.
                        m_unsure = true;
                        lookOnceMore(tries);
                        return;
                    }
                    if (!noted) {
                        sawPower(seen.state); // (its PC said it is this card's since: noted now, A2)
                    }
                    Status said = statusOf(seen);
                    m_good = said;
                    m_goodAt = now();
                    m_goodCommanded = commanded;
                    m_lastOkAt = QDateTime::currentSecsSinceEpoch();
                    lookOver(std::move(said), false);
                });
            });
        };
        if (!found.isEmpty()) {
            // Each address of its name in turn, as for its screen (the one at which its PC last said it is this card's
            // first), by an asker held to it, which PC answers asked there before anything else (H1). One where nothing
            // answers is passed over, within the bound of its screen's walk; the first that answers is the one,
            // whatever it says. In one turn: a command waits for where it goes (N1).
            lookAt(found, 0, now() + m_times.screen.limits.beforeWithinMs, commanded, power);
            return;
        }
        if (!m_other && !m_unsure && !m_asker->realmChanged()) {
            power();
            return;
        }
        whichPc(true, [this, commanded, power](std::optional<base::Error> why) {
            if (why) {
                giveTurn();
                lookFailed(*why, commanded);
                return;
            }
            power();
        });
    });
}

void AmtDevice::lookAt(const QList<QHostAddress>& found, qsizetype index, qint64 until, quint64 commanded,
                       const std::function<void()>& then)
{
    const QHostAddress& at = found.at(index);
    if (m_askerAt != at) {
        holdAskerTo(at);
    }
    whichPc(true, [this, found, index, until, commanded, then, at](std::optional<base::Error> why) {
        const bool nobody = why && (why->code == "unreachable" || why->code == "offline" || why->code == "timeout");
        if (nobody && index + 1 < found.size() && now() < until) {
            lookAt(found, index + 1, until, commanded, then);
            return;
        }
        if (why) {
            giveTurn();
            lookFailed(*why, commanded);
            return;
        }
        m_walk = false;
        m_answeredAt = at;
        then();
    });
}

void AmtDevice::holdAskerTo(const QHostAddress& at)
{
    // An asker of its own for each address an identity answer may come from (H1), held to it before its first
    // question, as its screen's.
    m_asker->deleteLater();
    QString password(m_password.view().data(), m_password.view().size());
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this driver's
    m_asker = new AmtAsker(
        AmtAsker::Where{m_where.address, m_where.user, m_where.knownByCertificate, m_where.certificate, at},
        std::move(password), m_pace, this);
    m_askerAt = at;
    m_confirmedEra.reset(); // (its eras are its own: which PC answers is asked there before anything is taken)
    connect(m_asker, &AmtAsker::showedItsCertificate, this, &OwnDevice::showedItsCertificate);
}

void AmtDevice::lookOnceMore(int tries)
{
    if (tries < 2) {
        lookAgain(tries + 1);
        return;
    }
    // (Nothing new said: the card stays as it was, and is looked at again at its next turn.)
    m_looking = false;
    m_statusAt = std::numeric_limits<qint64>::min() / 2;
    emit looked();
}

void AmtDevice::readAbout(std::function<void(std::optional<base::Error>)> then)
{
    if (m_about && now() - m_aboutAt < m_times.aboutMs) {
        then(std::nullopt);
        return;
    }
    auto left = std::make_shared<QList<QByteArray>>(
        QList<QByteArray>{cim("CIM_Chassis"), cim("CIM_Card"), cim("CIM_Processor"), cim("CIM_PhysicalMemory"),
                          cim("CIM_SoftwareIdentity"), cim("CIM_ComputerSystemPackage")});
    details(left, std::make_shared<QList<QList<Fields>>>(),
            [this, then = std::move(then)](const base::Result<QList<QList<Fields>>>& read) {
                if (!read) {
                    then(read.error());
                    return;
                }
                const QList<QList<Fields>>& found = read.value();
                const auto first = [&found](qsizetype at) { return found.value(at).value(0); };
                About about;
                about.make = textOf(first(0), u"Manufacturer"_s, 60);
                about.model = textOf(first(0), u"Model"_s, 60);
                if (about.make.isEmpty() || about.model.isEmpty()) {
                    about.make = about.make.isEmpty() ? textOf(first(1), u"Manufacturer"_s, 60) : about.make;
                    about.model = about.model.isEmpty() ? textOf(first(1), u"Model"_s, 60) : about.model;
                }
                for (const Fields& one : found.value(2)) {
                    if (about.processor.isEmpty()) {
                        about.processor = familyOf(one);
                    }
                }
                about.processors = static_cast<int>(found.value(2).size());
                // (A bank that says no Capacity, an empty slot's, counts nothing, as the web's; one said in a way that
                // cannot be read leaves no total said, as the sum of the others would be said for the PC's: 1-F13. So
                // does one not read whole, whose Capacity may stand past what was read: 3-F6.)
                qint64 bytes = 0;
                bool unread = false;
                for (const Fields& one : found.value(3)) {
                    const std::optional<qint64> capacity = wholeOf(one, u"Capacity"_s, 0, qint64{1} << 50);
                    unread = unread || !one.whole ||
                             (!capacity && (one.texts.contains(u"Capacity"_s) || one.records.contains(u"Capacity"_s)));
                    bytes += capacity.value_or(0);
                }
                if (bytes > 0 && !unread) {
                    about.memoryGib = std::round(static_cast<double>(bytes) / double(qint64{1} << 30) * 10.0) / 10.0;
                }
                for (const Fields& one : found.value(4)) {
                    if (about.version.isEmpty() && textOf(one, u"InstanceID"_s, 40) == u"AMT"_s) {
                        about.version = textOf(one, u"VersionString"_s, 40);
                    }
                }
                m_about = about;
                m_aboutAt = now();
                // Which PC it is, read anew with what it is: a look judges it, but not strictly (none said is nothing
                // to go by in passing). Taken, it is taken under the era its number was read in (X6, N1); but only as
                // which PC answers takes it, strictly: a number said that can be read (and is the card's), or none
                // said to a card that knows none (held to its engine's own certificate). None said to a card that knows
                // one, or one that cannot be read, confirms nothing (Z3).
                const std::optional<QString> seen = numberIn(found.value(5));
                std::optional<base::Error> refused = judge(seen, false);
                if (!refused && seen && (!seen->isEmpty() || m_where.machine.isEmpty())) {
                    m_confirmedEra = m_asker->era();
                }
                then(std::move(refused));
            });
}

void AmtDevice::sawPower(int state)
{
    screenSawPower(state);
    if (notRunning(state)) {
        m_shutdownAt.reset(); // (seen off: a shutdown under way is done)
    }
}

QString AmtDevice::shuttingDown()
{
    if (!m_shutdownAt) {
        return {};
    }
    const qint64 since = now() - *m_shutdownAt;
    if (since >= m_times.shutdownSaidMs) {
        m_shutdownAt.reset(); // (somebody at the PC may have cancelled it)
        return {};
    }
    return since >= m_times.shutdownLateMs ? u"late"_s : u"under_way"_s;
}

Status AmtDevice::statusOf(const Power& power) const
{
    const int state = power.state;
    const std::optional<bool> isOn = running(state)      ? std::optional<bool>(true)
                                     : notRunning(state) ? std::optional<bool>(false)
                                                         : std::nullopt;
    const About about = m_about.value_or(About{});
    Status said;
    said.state = isOn == std::optional<bool>(false) ? u"no_signal"_s : u"online"_s;
    said.hasPicture = false;
    said.hasScreen = false;
    said.signal = isOn;
    said.powerIsKnown = true;
    said.power = isOn;
    said.model = QStringList{about.make, about.model}.join(u' ').trimmed();
    said.version = about.version;
    ServerReadings readings;
    readings.processor = about.processor;
    readings.processors = about.processors;
    readings.memoryGib = about.memoryGib;
    // A shutdown of this card's under way, which the engine says nothing of (it reads "on" until the PC is off).
    QString shutting;
    if (m_shutdownAt && isOn != std::optional<bool>(false)) {
        const qint64 since = now() - *m_shutdownAt;
        shutting = since >= m_times.shutdownSaidMs   ? QString()
                   : since >= m_times.shutdownLateMs ? u"late"_s
                                                     : u"under_way"_s;
    }
    readings.powerWord = !shutting.isEmpty()                               ? u"Shutting down"_s
                         : state == on || state == offHard || state == off ? QString()
                                                                           : powerWord(state);
    readings.powerLate = shutting == u"late"_s ? shutdownLate(m_times.shutdownLateMs) : QString();
    said.server = readings;
    said.capabilities = QStringList{u"power"_s, u"reset"_s, u"power_state"_s};
    if (about.offersSetup) {
        said.capabilities->append(u"bios_setup"_s);
    }
    return said;
}

void AmtDevice::lookFailed(const base::Error& why, quint64 commanded)
{
    m_walk = true; // (where its card says a name, its addresses are walked again at its next look)
    Status status;
    status.errorCode = QString::fromStdString(why.code == restricted ? "bad_response" : why.code);
    status.errorMessage = QString::fromStdString(why.message);
    if (why.code == "another_machine") {
        // Said at once, and not as one of its moments: nothing of the other PC's is shown as this one's.
        status.state = u"error"_s;
        lookOver(status, false);
        return;
    }
    if (why.code == "auth_failed" || why.code == "no_password") {
        status.state = u"auth"_s;
    } else if (why.code == "cert_mismatch" || why.code == "cert_invalid" || why.code == "bad_response" ||
               why.code == restricted || why.code == "no_sign_in" || why.code == "invalid" ||
               why.code == DeviceAsker::heldToNoneCode) {
        status.state = u"error"_s;
    } else {
        status.state = u"offline"_s;
    }
    // Not being let in, and not being who it was, are said at once. The rest may be one of its moments: the last good
    // look stands for it a while, but not where a command went out since that look began (it said the PC as it was
    // before the command).
    const bool passes = status.state != u"auth"_s && why.code != "cert_mismatch" && why.code != "cert_invalid";
    if (!passes) {
        // (And the good look before it stands no more: a failure after it that may be one of its moments does not
        // bring that look back, 030c-1-F6.)
        m_good.reset();
    }
    if (passes && m_good && now() - m_goodAt < m_times.hiccupMs && m_goodCommanded == m_commanded &&
        commanded == m_commanded) {
        lookOver(*m_good, true);
        return;
    }
    lookOver(status, false);
}

void AmtDevice::lookOver(Status status, bool hiccup)
{
    m_hiccup = hiccup;
    status.hasPicture = false;
    m_status = std::move(status);
    m_statusAt = now();
    m_looking = false;
    emit looked();
}

void AmtDevice::afterLook(int withinMs, std::function<void(bool stillLooking)> then)
{
    if (!m_looking) {
        later([then = std::move(then)] { then(false); });
        return;
    }
    // Whichever of the two comes first, and that one alone.
    auto over = std::make_shared<bool>(false);
    auto heard = std::make_shared<QMetaObject::Connection>();
    const auto run = [this, over, heard, then = std::move(then)] {
        if (std::exchange(*over, true)) {
            return;
        }
        disconnect(*heard);
        then(m_looking);
    };
    *heard = connect(this, &AmtDevice::looked, this, run);
    QTimer::singleShot(withinMs, this, run);
}

void AmtDevice::followUp()
{
    // The engine says "done" before the PC has moved: its card is out of date now, and it is looked at again at these
    // moments, instead of saying the old thing until its next turn comes round.
    m_statusAt = std::numeric_limits<qint64>::min() / 2;
    m_followUpAt.clear();
    for (const int after : std::as_const(m_times.followUpMs)) {
        m_followUpAt.append(now() + after);
    }
}

// --- the power buttons ---------------------------------------------------------------------------------------

void AmtDevice::act(const Action& what, std::function<void(base::Result<Done>)> done)
{
    static const QStringList buttons{u"power_on"_s, u"power_off"_s, u"atx_power"_s, u"atx_power_long"_s,
                                     u"atx_reset"_s};
    static const QStringList comeLater{u"custom"_s};
    static const QStringList throughItsKvm{u"keys"_s, u"text"_s, u"ctrl_alt_del"_s};
    if (what.kind == "bios_setup"_L1) {
        startIntoSetup(what.askedOn, std::move(done)); // (amt_setup.cpp)
        return;
    }
    if (throughItsKvm.contains(what.kind)) {
        typeOnTheScreen(what, std::move(done));
        return;
    }
    if (what.kind == "kvm_on"_L1 || what.kind == "kvm_off"_L1) {
        switchKvm(what.kind == "kvm_on"_L1, std::move(done));
        return;
    }
    std::optional<base::Error> refused;
    if (what.kind == "reboot"_L1) {
        refused = base::Error{"invalid", "The management engine of a PC with Intel AMT is not restarted from here"};
    } else if (comeLater.contains(what.kind)) {
        refused = notYet();
    } else if (!buttons.contains(what.kind)) {
        refused = base::Error{"invalid", "A PC with Intel AMT cannot do that"};
    }
    if (refused) {
        // (Said before anything is sent, a turn of the loop later, as what came of a press.)
        later([done = std::move(done), why = *refused] { done(why); });
        return;
    }
    auto pressing = std::make_shared<Pressing>();
    pressing->kind = what.kind;
    pressing->done = std::move(done);
    takeTurn(true, [this, pressing] { beforeACommand(pressing); });
}

base::Error AmtDevice::nothingSent(const base::Error& why, bool sent)
{
    if (why.code == "another_machine") {
        return why;
    }
    QString said = QString::fromStdString(why.message);
    if (!said.isEmpty()) {
        said[0] = said[0].toLower();
    }
    return {"action_failed", u"%1: %2"_s.arg(sent ? u"It was not done"_s : u"Nothing was sent"_s, said).toStdString()};
}

void AmtDevice::pressed(const std::shared_ptr<Pressing>& pressing, base::Result<Done> result)
{
    screenFreed(pressing->screenHeld);
    if (pressing->done) {
        std::exchange(pressing->done, {})(std::move(result));
    }
}

void AmtDevice::beforeACommand(const std::shared_ptr<Pressing>& pressing)
{
    // Which PC answers, asked afresh right before (its card's number against what its engine gives): another one, or
    // one that says none where its card remembers one, is sent nothing.
    whichPc(true, [this, pressing](std::optional<base::Error> why) {
        if (why) {
            giveTurn();
            pressed(pressing, nothingSent(*why));
            return;
        }
        boundPower(pressing, 1);
    });
}

void AmtDevice::boundPower(const std::shared_ptr<Pressing>& pressing, int reads)
{
    // Its power, and what it offers, read right before the command, under the nonce under which the engine just said it
    // is this card's PC; or which PC answers asked again under the read's own (the engine that handed it out answered
    // both); else read again. Else what it would tell might be another PC's (that it is on already, say).
    listOf(amt::powerState, [this, pressing, reads](const Listed& listed) {
        const QByteArray under = m_asker->answeredUnder();
        const base::Result<Power> power = listed ? powerOf(listed.value()) : base::Result<Power>(listed.error());
        if (!power) {
            giveTurn();
            pressed(pressing, nothingSent(power.error()));
            return;
        }
        if (!under.isEmpty() && under == m_checkedNonce) {
            sawPower(power.value().state);
            decide(pressing, power.value());
            return;
        }
        if (reads >= mostAsked) {
            giveTurn();
            pressed(pressing,
                    base::Error{"action_failed", "Nothing was sent: the engine at this address handed out new "
                                                 "nonces while it was asked which PC it is. Try again."});
            return;
        }
        whichPc(true, [this, pressing, reads, under, read = power.value()](std::optional<base::Error> why) {
            if (why) {
                giveTurn();
                pressed(pressing, nothingSent(*why));
                return;
            }
            if (!under.isEmpty() && m_checkedNonce == under) {
                sawPower(read.state);
                decide(pressing, read);
                return;
            }
            boundPower(pressing, reads + 1);
        });
    });
}

void AmtDevice::decide(const std::shared_ptr<Pressing>& pressing, const Power& power)
{
    const QString& kind = pressing->kind;
    const int state = power.state;
    const bool isRunning = running(state);
    const QString shutting = shuttingDown();
    const auto refuse = [this, pressing](base::Result<Done> said) {
        giveTurn();
        pressed(pressing, std::move(said));
    };
    if ((kind == "power_off"_L1 || kind == "atx_power"_L1) && shutting == u"under_way"_s) {
        // Asked to shut down a moment ago, and the operating system is at it (the engine says "on" meanwhile). Not
        // asked again until it is late: then it may not have been taken, and is sent again.
        refuse(Done{u"already shutting down"_s});
        return;
    }
    if ((kind == "power_on"_L1 || kind == "power_off"_L1 || kind == "atx_power"_L1) && !isRunning &&
        !notRunning(state)) {
        // Neither running nor off (a reset, a shutdown, a power cycle under way, or a state that says nothing): what
        // these go by is not there to go by.
        refuse(betweenStates(state));
        return;
    }
    if ((kind == "power_on"_L1 && isRunning) || (kind == "power_off"_L1 && notRunning(state))) {
        // By what is wanted, not by which button: nothing sent.
        refuse(Done{isRunning ? u"already on"_s : u"already off"_s});
        return;
    }
    if (kind == "atx_reset"_L1 && notRunning(state)) {
        refuse(base::Error{"action_failed", "The PC is off: there is nothing to reset"});
        return;
    }
    const QList<int> wanted = kind == "power_on"_L1         ? QList<int>{on}
                              : kind == "power_off"_L1      ? QList<int>{offGraceful}
                              : kind == "atx_power"_L1      ? QList<int>{isRunning ? offGraceful : on}
                              : kind == "atx_power_long"_L1 ? QList<int>{off}
                                                            : QList<int>{reset, cycle};
    if (power.offersUnreadable) {
        // What it offers was said, and cannot be read: not taken for "anything" (M3).
        refuse(base::Error{"action_failed",
                           "Nothing was sent: the machine's list of the power changes it offers could not be read"});
        return;
    }
    const auto chosen = std::ranges::find_if(
        wanted, [&power](int one) { return power.offered.isEmpty() || power.offered.contains(one); });
    if (chosen == wanted.end()) {
        const QString what = powerWord(wanted.first()).toLower();
        if (kind == "atx_power_long"_L1 && shutting == u"under_way"_s) {
            // A real engine offered no power cut while the operating system shut down: this program's own session is
            // kept (letting it go would not bring the cut).
            refuse(base::Error{"action_failed", u"Nothing was sent: %1"_s.arg(shutdownUnderWay()).toStdString()});
            return;
        }
        if (isRunning && (wanted.contains(cycle) || wanted.contains(off)) &&
            letsItsSessionGo(pressing->screenHeld, pressing->offerUntil)) {
            // (This program's own session closed for it: its offers read again in a moment, the turn held. Also where
            // a shutdown is late, which the operating system may never have taken: its card says Hold power button
            // cuts the power then, 030c-1-F2.)
            QTimer::singleShot(m_times.screen.offerEveryMs, this, [this, pressing] { boundPower(pressing, 1); });
            return;
        }
        if (kind == "atx_power_long"_L1 && !shutting.isEmpty()) {
            // Late, and no power cut offered with no session of this program's holding it back (none open, or one let
            // go of and its offers read again until their time): the engine says the shutdown is still under way.
            refuse(base::Error{"action_failed", u"Nothing was sent: %1"_s.arg(shutdownUnderWay()).toStdString()});
            return;
        }
        if (isRunning && (wanted.contains(cycle) || wanted.contains(off))) {
            // A real engine neither offers nor does a power cut or a power cycle while a KVM session or a serial
            // console is open: never turned into another command.
            refuse(
                base::Error{"action_failed",
                            u"This machine does not offer %1 (%2) just now. Intel AMT offers neither a power cut nor a "
                            u"power cycle while somebody has its KVM or its serial console open (Intel's own tools, "
                            u"say)."_s.arg(what)
                                .arg(wanted.first())
                                .toStdString()});
            return;
        }
        // ("Shut down nicely" not on offer: pulling the plug is no substitute.)
        refuse(base::Error{"action_failed", u"This machine does not offer %1 (%2) from the state it is in"_s.arg(what)
                                                .arg(wanted.first())
                                                .toStdString()});
        return;
    }
    pressing->state = *chosen;
    command(pressing);
}

void AmtDevice::command(const std::shared_ptr<Pressing>& pressing)
{
    ++m_commanded; // (a look under way meanwhile looks again)
    m_asker->command(
        amt::powerChangeOf(pressing->state), m_checkedNonce, [this, pressing](const base::Result<amt::Soap>& came) {
            const std::string code = came ? std::string() : came.error().code;
            if (code == AmtAsker::notBoundCode || code == AmtAsker::refusedBoundCode) {
                // Not sent under another nonce than the one that said which PC this is, or refused under
                // that one: which PC answers is asked again, and the same command goes under its answer's
                // nonce (at most three times). (Its power is not read again, as on the web: identity, both
                // reads of power and the command would not fit under one nonce of an engine whose nonces
                // last three uses, and it would never be sent one.)
                pressing->sent = pressing->sent || code == AmtAsker::refusedBoundCode;
                if (++pressing->reasked > mostAsked) {
                    giveTurn();
                    pressed(pressing,
                            base::Error{"action_failed",
                                        u"%1: the engine at this address handed out new nonces while it "
                                        u"was asked which PC it is, or refused the command. Try again."_s
                                            .arg(pressing->sent ? u"It was not done"_s : u"Nothing was sent"_s)
                                            .toStdString()});
                    return;
                }
                whichPc(true, [this, pressing](std::optional<base::Error> why) {
                    if (why) {
                        giveTurn();
                        pressed(pressing, nothingSent(*why, pressing->sent));
                        return;
                    }
                    command(pressing);
                });
                return;
            }
            giveTurn();
            if (!came) {
                pressed(pressing, came.error());
                return;
            }
            if (came.value().isFault && came.value().faultElement) {
                pressed(pressing, base::Error{"action_failed",
                                              u"The machine refused the power command: %1"_s
                                                  .arg(QString::fromStdString(amt::faultSaid(came.value()).message))
                                                  .toStdString()});
                return;
            }
            const std::optional<qint64> returned =
                returnedBy(came.value(), u"RequestPowerStateChange", QByteArrayView(amt::powerService));
            if (!returned) {
                // Taken in, and answered with what says neither yes nor no (a status other than 200 without a Fault,
                // another output than the command's own, none that can be read: T12): it may have been done, never
                // "failed" (which a run's "Retry failed" would press again).
                pressed(pressing, AmtAsker::unreadableAnswer());
                return;
            }
            constexpr qint64 started = 4096;
            if (*returned != 0 && *returned != started) {
                pressed(
                    pressing,
                    base::Error{
                        "action_failed",
                        u"The machine refused the power command: %1"_s.arg(returnedWords(*returned)).toStdString()});
                return;
            }
            afterTheCommand(pressing);
        });
}

void AmtDevice::afterTheCommand(const std::shared_ptr<Pressing>& pressing)
{
    // A shutdown is said from now until the PC is seen off; any other command goes before one under way.
    m_shutdownAt = pressing->state == offGraceful ? std::optional<qint64>(now()) : std::nullopt;
    followUp();
    if (pressing->state == on || pressing->state == reset || pressing->state == cycle) {
        screenStarting(); // (its redirection port is quiet while it starts)
    }
    if (pressing->state == on || pressing->state == off) {
        // Switching on and cutting the power are seen: waited for.
        carriedOut(pressing, pressing->state == on, now() + m_times.confirmWithinMs);
        return;
    }
    // A reset, a power cycle and a shutdown are done when taken (H2): a real engine reads "on" all through them, so
    // seeing it "on" says nothing of whether it was carried out.
    pressed(pressing, Done{});
}

void AmtDevice::carriedOut(const std::shared_ptr<Pressing>& pressing, bool isOn, qint64 until)
{
    if (!std::exchange(pressing->timed, true)) {
        // (Its command went under the sign-in which PC answers was asked under: the command is bound to it.)
        pressing->askedBy = m_asker;
        pressing->era = m_asker->era();
        // Answered at `until`, whatever read waits for its turn then; a read out then is given one spacing of reads
        // more to come back, and no longer (T11).
        QTimer::singleShot(std::chrono::milliseconds(std::max<qint64>(0, until - now())), this, [this, pressing, isOn] {
            if (!pressing->readOut) {
                notSeenWithin(pressing, isOn);
                return;
            }
            QTimer::singleShot(m_times.confirmEveryMs, this, [this, pressing, isOn] { notSeenWithin(pressing, isOn); });
        });
    }
    if (m_turnHeld || !m_turns.isEmpty()) {
        // Its read waits for its turn behind another's (a look's, whose read may take long): what the read before it
        // saw is no word on the PC once its wait ends meanwhile (030c-1-F1).
        pressing->sawItStill = false;
    }
    takeTurn(false, [this, pressing, isOn, until] {
        if (!pressing->done || now() >= until) {
            // Its time is over (answered meanwhile, or now): no read begins after it (T11).
            giveTurn();
            notSeenWithin(pressing, isOn);
            return;
        }
        pressing->readOut = true;
        pressing->sawItStill = false; // (from here, what this turn's read sees says it: 030c-1-F1)
        if (m_unsure || m_asker->realmChanged() || pressing->askedBy != m_asker || pressing->era != m_asker->era()) {
            // A read before this one came under another sign-in, line or realm than which PC answers was asked under
            // (another PC may have the address now, in the same realm: T14): asked again, strictly, before its power
            // is read. Another PC there is read no more; the press is answered at its time.
            whichPc(true, [this, pressing, isOn, until](std::optional<base::Error> why) {
                if (why) {
                    giveTurn();
                    pressing->readOut = false;
                    pressing->sawItStill = false;
                    if (why->code != "another_machine") {
                        QTimer::singleShot(m_times.confirmEveryMs, this,
                                           [this, pressing, isOn, until] { carriedOut(pressing, isOn, until); });
                    }
                    return;
                }
                pressing->askedBy = m_asker;
                pressing->era = m_asker->era();
                if (!pressing->done || now() >= until) {
                    // Its time ended while which PC answers was asked (answered meanwhile, or now): no read begins
                    // after it (T11; A3).
                    giveTurn();
                    pressing->readOut = false;
                    notSeenWithin(pressing, isOn);
                    return;
                }
                readWhetherCarriedOut(pressing, isOn, until);
            });
            return;
        }
        readWhetherCarriedOut(pressing, isOn, until);
    });
}

void AmtDevice::readWhetherCarriedOut(const std::shared_ptr<Pressing>& pressing, bool isOn, qint64 until)
{
    listOf(amt::powerState, [this, pressing, isOn, until](const Listed& listed) {
        giveTurn();
        pressing->readOut = false;
        if (!pressing->done) {
            return; // (answered at its time while this was out: what it read goes nowhere, T11)
        }
        const base::Result<Power> power = listed ? powerOf(listed.value()) : base::Result<Power>(listed.error());
        // What this read says, and only this one (T10): a read that failed, one taken while a challenge in another
        // realm came (what it read may be another PC's, as for a look), one answered under another sign-in or line
        // than which PC answers was asked under (T14: asked again before the next), and a state in between say
        // nothing of whether it was carried out, whatever a read before it saw.
        pressing->sawItStill = false;
        const bool asAsked = pressing->askedBy == m_asker && pressing->era == m_asker->era();
        if (!asAsked) {
            m_unsure = true;
        }
        if (power && asAsked && !m_asker->realmChanged()) {
            const int state = power.value().state;
            sawPower(state);
            if (isOn ? running(state) : notRunning(state)) {
                pressed(pressing, Done{});
                return;
            }
            // (Seen as it was: off, waiting to be switched on; on, waiting for the power cut.)
            pressing->sawItStill = isOn ? notRunning(state) : running(state);
        }
        if (now() >= until) {
            notSeenWithin(pressing, isOn);
            return;
        }
        QTimer::singleShot(m_times.confirmEveryMs, this,
                           [this, pressing, isOn, until] { carriedOut(pressing, isOn, until); });
    });
}

void AmtDevice::notSeenWithin(const std::shared_ptr<Pressing>& pressing, bool isOn)
{
    if (!pressing->done) {
        return; // (seen, or said already)
    }
    if (!pressing->sawItStill || pressing->readOut) {
        // The last read did not see its power as it was, or a read is still out: whether it was carried out was not
        // seen, which is "it may have been done", never "it was not" (the outside review of AMT steps 1 to 4, L1; T10:
        // a PC seen off early that then started, its reads failing meanwhile; T11).
        pressed(pressing, base::Error{"timeout", "The machine took the command, but the PC's power could not be read "
                                                 "at the end of the wait: it may have been done. Look at the PC before "
                                                 "trying again."});
        return;
    }
    pressed(pressing,
            base::Error{"action_failed", u"The machine took the command, but the PC is still %1. It was not carried "
                                         u"out."_s.arg(isOn ? u"off"_s : u"on"_s)
                                             .toStdString()});
}

// --- the rest ------------------------------------------------------------------------------------------------

void AmtDevice::askWakeTargets(std::function<void(base::Result<QList<WakeTarget>>)> done)
{
    later([done = std::move(done)] { done(QList<WakeTarget>()); });
}

// --- what the start into BIOS setup shares (amt_setup.cpp, amt_inside.h) -------------------------------------

void AmtDevice::seenOnWithin(std::function<void(base::Result<Done>)> done)
{
    auto pressing = std::make_shared<Pressing>();
    pressing->kind = u"bios_setup"_s;
    pressing->state = on;
    pressing->done = std::move(done);
    carriedOut(pressing, true, now() + m_times.confirmWithinMs);
}

namespace amt_inside {

int mostAsked()
{
    return core::mostAsked;
}
bool running(int state)
{
    return core::running(state);
}
bool notRunning(int state)
{
    return core::notRunning(state);
}
QString returnedWords(qint64 value)
{
    return core::returnedWords(value);
}
std::optional<qint64> returnedBy(const amt::Soap& answer, QStringView method, QByteArrayView resource)
{
    return core::returnedBy(answer, method, resource);
}
base::Error betweenStates(int state)
{
    return core::betweenStates(state);
}
amt::Fields fieldsOf(const amt::Node& instance)
{
    return core::fieldsOf(instance);
}
std::optional<QString> numberIn(const QList<amt::Fields>& listed)
{
    return core::numberIn(listed);
}
std::optional<qint64> wholeOf(const amt::Fields& fields, const QString& name, qint64 low, qint64 high)
{
    return core::wholeOf(fields, name, low, high);
}
base::Error faultOf(const amt::Soap& fault)
{
    return core::faultOf(fault);
}
bool passing(const base::Error& why)
{
    return core::passing(why);
}
QString localOf(const QByteArray& resource)
{
    return core::localOf(resource);
}

} // namespace amt_inside

} // namespace qkvm::core
