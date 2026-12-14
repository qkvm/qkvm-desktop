#include <qkvm/core/amt_identity.h>

#include <algorithm>
#include <utility>

#include <QJsonValue>
#include <QStringList>

#include <qkvm/core/redfish_answers.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// A listing that never says it is at its end is not followed for ever (the web's MOST_PULLS).
constexpr int mostPulls = 8;
// How long a text of the engine's is kept, as the web keeps it (text_of's limits).
constexpr qsizetype longestEngineVersion = 40;

QByteArray cim(const char* name)
{
    return QByteArray(amt::cimSchema) + name;
}

QLatin1StringView enumeration()
{
    return QLatin1StringView(amt::enumeration);
}

// A class as a sentence names it: its name, without where it is defined.
QString classOf(const QByteArray& resource)
{
    return QString::fromLatin1(resource.mid(resource.lastIndexOf('/') + 1));
}

base::Error badResponse(const QString& said)
{
    return {"bad_response", said.toStdString()};
}

// A property of an instance that is one text (the web's text_of): none where it is not said, or said more than once,
// or is itself a record.
QString textOf(const amt::Node& instance, QStringView name)
{
    QString found;
    int times = 0;
    for (const amt::Node& one : instance.children) {
        if (QStringView(one.name) == name) {
            ++times;
            found = one.children.isEmpty() ? one.text : QString();
        }
    }
    return times == 1 ? found : QString();
}

// A name as a board or a PC says it, where it is one (redfish::named: not what is said where nobody filled it in).
QString nameOf(const QString& said)
{
    return redfish::named({QJsonValue(said)});
}

} // namespace

AmtIdentity::AmtIdentity(AmtAsker::Where where, QString machine, QString password, AmtAsker::Pace pace, QObject* parent)
    : QObject(parent), m_asker(new AmtAsker(std::move(where), std::move(password), std::move(pace), this)),
      m_machine(std::move(machine))
{}

AmtIdentity::~AmtIdentity() = default;

std::optional<QString> AmtIdentity::numberOf(QStringView guid)
{
    // (amt::ownNumber's rule, in one place: 32 hex digits, at least four different ones, and not AMI's placeholder,
    // T9.)
    QString made = amt::ownNumber(guid);
    if (made.isEmpty()) {
        return std::nullopt;
    }
    return made;
}

base::Error AmtIdentity::anotherPc()
{
    return {"another_machine",
            "Another PC answers at this address: its management engine gives another number for its PC "
            "(PlatformGUID) than the PC this tile was added for. Nothing is done to it: no power command, no key, no "
            "session to its screen. If it is this tile's PC now, edit the tile and type its password."};
}

base::Error AmtIdentity::noNumber()
{
    return {"another_machine",
            "The management engine at this address does not say which PC it is (PlatformGUID), and the PC this tile "
            "was added for did. Nothing is done to it: no power command, no key, no session to its screen. If it is "
            "this tile's PC now, edit the tile and type its password."};
}

base::Error AmtIdentity::unreadableNumber()
{
    return {"bad_response", "Which PC answers at this address could not be told: its management engine gives a number "
                            "for its PC (PlatformGUID) that cannot be read"};
}

void AmtIdentity::identify(std::function<void(base::Result<Identity>)> done)
{
    m_done = std::move(done);
    m_found = Identity{};
    m_make.clear();
    readPower();
}

void AmtIdentity::ended(base::Result<Identity> result)
{
    // (Handed over once: whatever of the asker's still comes reaches nothing.)
    if (const std::function<void(base::Result<Identity>)> done = std::exchange(m_done, nullptr)) {
        done(std::move(result));
    }
}

bool AmtIdentity::endedAt(const Read& read)
{
    // (The web's _passing: an answer this does not read is one of the PC's moments, and a fault too; what says the
    // engine is away, or does not let the password in, or shows another certificate, is not.)
    if (read.error && read.error->code != "bad_response") {
        ended(*read.error);
        return true;
    }
    return false;
}

void AmtIdentity::list(QByteArrayView resource, ReadDone done, bool again)
{
    const QByteArray of = resource.toByteArray();
    m_asker->ask(amt::enumerateOf(of), [this, of, again, done = std::move(done)](const base::Result<amt::Soap>& said) {
        if (!said) {
            done(Read{{}, std::nullopt, said.error()});
            return;
        }
        if (said.value().isFault) {
            done(Read{{}, said.value(), std::nullopt});
            return;
        }
        const amt::Node* const response = said.value().body.child(u"EnumerateResponse", enumeration());
        const amt::Node* const context =
            response != nullptr ? response->child(u"EnumerationContext", enumeration()) : nullptr;
        const QString handle = context != nullptr ? context->text : QString();
        if (!amt::isAListingHandle(handle)) {
            done(Read{{},
                      std::nullopt,
                      badResponse(u"The machine began listing %1 without a handle this program can send back"_s.arg(
                          classOf(of)))});
            return;
        }
        pulled(of, handle, 0, {}, done, again);
    });
}

void AmtIdentity::pulled(const QByteArray& resource, const QString& handle, int pulls, QList<amt::Node> found,
                         ReadDone done, bool again)
{
    // (Never asked again by the asker where its line fell after it went: it moves the engine's place in the listing.)
    auto answered = [this, resource, handle, pulls, again, found = std::move(found),
                     done = std::move(done)](const base::Result<amt::Soap>& said) mutable {
        if (!said) {
            if (!again && said.error().code == DeviceAsker::lineFell().code &&
                said.error().message == DeviceAsker::lineFell().message) {
                list(resource, std::move(done), true);
                return;
            }
            done(Read{{}, std::nullopt, said.error()});
            return;
        }
        if (said.value().isFault) {
            done(Read{{}, said.value(), std::nullopt});
            return;
        }
        const amt::Node* const answer = said.value().body.child(u"PullResponse", enumeration());
        if (answer == nullptr) {
            done(Read{{},
                      std::nullopt,
                      badResponse(u"The machine did not answer the listing of %1 as one"_s.arg(classOf(resource)))});
            return;
        }
        if (const amt::Node* const items = answer->child(u"Items", enumeration())) {
            for (const amt::Node& one : items->children) {
                if (found.size() >= amt::mostItems) {
                    break;
                }
                found.append(one);
            }
        }
        if (answer->child(u"EndOfSequence", enumeration()) != nullptr || found.size() >= amt::mostItems) {
            done(Read{std::move(found), std::nullopt, std::nullopt});
            return;
        }
        if (pulls + 1 >= mostPulls) {
            // (The engine never said it was at the end after so many: what was read is not the listing, T5.)
            done(Read{{},
                      std::nullopt,
                      badResponse(u"The machine did not end its listing of %1 within %2 pulls"_s.arg(classOf(resource))
                                      .arg(mostPulls))});
            return;
        }
        const amt::Node* const handed = answer->child(u"EnumerationContext", enumeration());
        const QString next = handed != nullptr ? handed->text : handle;
        if (!amt::isAListingHandle(next)) {
            done(Read{{},
                      std::nullopt,
                      badResponse(u"The machine went on listing %1 with a handle this program cannot send back"_s.arg(
                          classOf(resource)))});
            return;
        }
        pulled(resource, next, pulls + 1, std::move(found), std::move(done), again);
    };
    m_asker->ask(amt::pullOf(resource, handle), std::move(answered), true);
}

void AmtIdentity::get(QByteArrayView resource, ReadDone done)
{
    const QByteArray of = resource.toByteArray();
    m_asker->ask(amt::getOf(of), [of, done = std::move(done)](const base::Result<amt::Soap>& said) {
        if (!said) {
            done(Read{{}, std::nullopt, said.error()});
            return;
        }
        if (said.value().isFault) {
            done(Read{{}, said.value(), std::nullopt});
            return;
        }
        if (said.value().body.children.isEmpty()) {
            done(Read{{}, std::nullopt, badResponse(u"The machine answered %1 with nothing"_s.arg(classOf(of)))});
            return;
        }
        done(Read{{said.value().body.children.constFirst()}, std::nullopt, std::nullopt});
    });
}

void AmtIdentity::readPower()
{
    list(cim("CIM_AssociatedPowerManagementService"), [this](const Read& read) {
        if (read.error) {
            ended(*read.error);
            return;
        }
        if (read.fault) {
            ended(amt::faultSaid(*read.fault));
            return;
        }
        // (A whole number from 1 to 65535, in digits alone: the web's int_of.)
        const QString said = read.instances.isEmpty() ? QString() : textOf(read.instances.constFirst(), u"PowerState");
        const bool digits = !said.isEmpty() && said.size() <= 20 &&
                            std::ranges::all_of(said, [](QChar sign) { return sign >= u'0' && sign <= u'9'; });
        const qint64 power = digits ? said.toLongLong() : 0;
        if (power < 1 || power > 65535) {
            ended(badResponse(u"The machine does not say how its power is"_s));
            return;
        }
        readChassis();
    });
}

void AmtIdentity::readChassis()
{
    list(cim("CIM_Chassis"), [this](const Read& read) {
        if (endedAt(read)) {
            return;
        }
        const amt::Node chassis = read.instances.value(0);
        m_make = nameOf(textOf(chassis, u"Manufacturer"));
        m_found.model = nameOf(textOf(chassis, u"Model"));
        if (m_make.isEmpty() || m_found.model.isEmpty()) {
            readBoard();
            return;
        }
        readFirmware();
    });
}

void AmtIdentity::readBoard()
{
    list(cim("CIM_Card"), [this](const Read& read) {
        if (endedAt(read)) {
            return;
        }
        const amt::Node board = read.instances.value(0);
        if (m_make.isEmpty()) {
            m_make = nameOf(textOf(board, u"Manufacturer"));
        }
        if (m_found.model.isEmpty()) {
            m_found.model = nameOf(textOf(board, u"Model"));
        }
        readFirmware();
    });
}

void AmtIdentity::readFirmware()
{
    // (The make and the model as one, as the web says what a PC is.)
    QStringList said;
    for (const QString& part : {m_make, m_found.model}) {
        if (!part.isEmpty()) {
            said.append(part);
        }
    }
    m_found.model = said.join(u' ');
    list(cim("CIM_SoftwareIdentity"), [this](const Read& read) {
        if (endedAt(read)) {
            return;
        }
        const auto engine = std::ranges::find_if(
            read.instances, [](const amt::Node& one) { return textOf(one, u"InstanceID") == "AMT"_L1; });
        if (engine != read.instances.end()) {
            m_found.version = textOf(*engine, u"VersionString").left(longestEngineVersion);
        }
        readName();
    });
}

void AmtIdentity::readName()
{
    get(amt::generalSettings, [this](const Read& read) {
        if (endedAt(read)) {
            return;
        }
        m_found.hostname = nameOf(textOf(read.instances.value(0), u"HostName"));
        readNumber();
    });
}

void AmtIdentity::readNumber()
{
    list(cim("CIM_ComputerSystemPackage"), [this](const Read& read) {
        // A fault that says this account may not read it, or that the engine has no such thing: a PC that gives no
        // number. Anything else that went wrong: which PC answers could not be told.
        const bool restricted = read.fault && (read.fault->notAllowed() || read.fault->noSuchThing());
        if (read.error || (read.fault && !restricted)) {
            const base::Error why = read.error ? *read.error : amt::faultSaid(*read.fault);
            // Held to a number: as the asking said it (the web's _same_machine). Taking the PC that answers: in the
            // web's sentence, under the code of what went wrong, but where the engine is away or does not let the
            // password in (its _package_taken).
            if (!m_machine.isEmpty() || why.code != "bad_response") {
                ended(why);
                return;
            }
            ended(base::Error{why.code, "Which PC answers at this address could not be told: " + why.message});
            return;
        }
        // Said once, as one text: its number, or none (noughts, nothing at all). Said twice, as a record, in another
        // shape, in a text not as written (cut short, or cleaned of signs that cannot be shown), or otherwise by
        // another instance (another number, or none beside one): which PC answers cannot be told, which is never taken
        // for none, and nothing is added or bound on it (the outside review of AMT steps 1 to 4, M3; T6).
        std::optional<QString> number = QString();
        for (qsizetype at = 0; at < read.instances.size() && number; ++at) {
            QList<QString> said;
            bool unclear = false;
            for (const amt::Node& one : read.instances.at(at).children) {
                if (one.name == u"PlatformGUID"_s) {
                    said.append(one.text);
                    unclear = unclear || !one.children.isEmpty() || !one.exact;
                }
            }
            const std::optional<QString> its = amt::numberSaid(said, unclear);
            number = its && (at == 0 || *its == *number) ? its : std::nullopt;
        }
        if (!number) {
            ended(unreadableNumber());
            return;
        }
        m_found.number = number->isEmpty() ? std::nullopt : number;
        // Held to a number: none said, or another, is not the PC the card was added for (the web's _judge, strictly).
        if (!m_machine.isEmpty() && !m_found.number) {
            ended(noNumber());
            return;
        }
        if (!m_machine.isEmpty() && *m_found.number != m_machine) {
            ended(anotherPc());
            return;
        }
        ended(m_found);
    });
}

} // namespace qkvm::core
