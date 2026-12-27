#include <qkvm/core/own_sign_in.h>

#include <string>
#include <utility>

#include <QPointer>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// (Each held to `at`, the address of its name where it answered the probe, where one is given (an addition, T30);
// null: what answers at its address.)
KvmdDevice::Where asAKvmdHasIt(const OneSignIn::Where& where, const QHostAddress& at = QHostAddress())
{
    return KvmdDevice::Where{where.address, where.user, where.knownByCertificate, where.certificate,
                             QString(),     at,         where.twoFactor};
}

// (A JetKVM has a password and no user name.)
JetKvmDevice::Where asAJetKvmHasIt(const OneSignIn::Where& where, const QHostAddress& at = QHostAddress())
{
    return JetKvmDevice::Where{where.address, where.knownByCertificate, where.certificate, where.machine, at};
}

RedfishDevice::Where asAControllerHasIt(const OneSignIn::Where& where, const QHostAddress& at = QHostAddress())
{
    return RedfishDevice::Where{
        where.address, where.user, where.knownByCertificate, where.certificate, where.machine, where.serverPlace, at};
}

// (A VNC server's address as vnc::addressFrom writes it, which the QUrl holds as it is; no user, no mark.)
VncDevice::Where asAVncServerHasIt(const OneSignIn::Where& where)
{
    return VncDevice::Where{where.address.toString(QUrl::FullyEncoded), where.knownByCertificate, where.certificate};
}

// (Both of the engine's ports: one mark. Held to `at`, the address of its name its engine answered at, where one is
// given (an addition, T30); null: what answers at the card's.)
AmtAsker::Where asAnEngineHasIt(const OneSignIn::Where& where, const QHostAddress& at = QHostAddress())
{
    return AmtAsker::Where{where.address, where.user, where.knownByCertificate, where.certificate, at};
}

ProxmoxDevice::Where asAGuestHasIt(const OneSignIn::Where& where)
{
    // (A sign-in changes no boot order: none is handed to it.)
    return ProxmoxDevice::Where{where.address,     where.node,    where.vmid,  where.user, where.knownByCertificate,
                                where.certificate, where.machine, std::nullopt};
}

} // namespace

DriverPaces DriverPaces::alike(KvmdDevice::Pace kvmd)
{
    DriverPaces paces;
    paces.jetkvm.connectWithinMs = kvmd.connectWithinMs;
    paces.jetkvm.quietMs = kvmd.quietMs;
    paces.jetkvm.transferMs = kvmd.transferMs;
    paces.jetkvm.holdMs = kvmd.holdMs;
    paces.jetkvm.longestHoldMs = kvmd.longestHoldMs;
    paces.jetkvm.refusedHoldMs = kvmd.refusedHoldMs;
    paces.jetkvm.signInRetryMs = kvmd.signInRetryMs;
    paces.jetkvm.freshMs = kvmd.freshMs;
    // (One pacing for the sign-ins of both: what a test keeps of its own, it keeps for both.)
    paces.jetkvm.pacing = kvmd.pacing;
    paces.vnc.pacing = kvmd.pacing;
    // A controller's, by the web's ratios (the header says which).
    RedfishDevice::Pace& server = paces.redfish;
    server.connectWithinMs = kvmd.connectWithinMs;
    server.quietMs = kvmd.quietMs * 5 / 2;
    server.transferMs = kvmd.transferMs;
    server.signInQuietMs = kvmd.quietMs * 5 / 2;
    server.rootUnsignedMs = server.quietMs * 2;
    server.holdMs = kvmd.holdMs;
    server.longestHoldMs = kvmd.longestHoldMs;
    server.refusedHoldMs = kvmd.refusedHoldMs;
    server.signInRetryMs = kvmd.signInRetryMs;
    server.stillThereEveryMs = kvmd.stillThereEveryMs;
    server.pacing = kvmd.pacing;
    server.freshMs = kvmd.freshMs * 4;
    server.retryLookMs = server.freshMs * 2 / 5;
    server.hiccupMs = server.freshMs * 9 / 2;
    server.faultHoldMs = server.freshMs * 30;
    // A guest's sign-ins counted where the kvmd's are, and its times its own (the web's for a guest).
    paces.proxmox.pacing = kvmd.pacing;
    // An engine's, by the web's ratios (the header says which), its sign-ins counted where the kvmd's are.
    AmtAsker::Pace& engine = paces.amt;
    engine.connectWithinMs = kvmd.connectWithinMs;
    engine.quietMs = kvmd.quietMs * 15 / 4;
    engine.signInQuietMs = kvmd.quietMs * 5 / 2;
    engine.transferMs = kvmd.transferMs;
    engine.refusedHoldMs = kvmd.refusedHoldMs;
    engine.signInRetryMs = kvmd.signInRetryMs;
    engine.pacing = kvmd.pacing;
    paces.amtTimes.freshMs = kvmd.freshMs * 4;
    paces.amtTimes.retryLookMs = paces.amtTimes.freshMs * 2 / 5;
    paces.amtTimes.hiccupMs = paces.amtTimes.freshMs * 9 / 2;
    paces.kvmd = std::move(kvmd);
    return paces;
}

OneSignIn::OneSignIn(QString family, Where where) : m_family(std::move(family)), m_where(std::move(where)) {}

OneSignIn::~OneSignIn() = default;

base::Result<std::unique_ptr<OneSignIn>> OneSignIn::of(const QString& family, const Where& where,
                                                       const QString& password, const DriverPaces& paces,
                                                       const JetKvmDevice::TwinCheck& twins, const QHostAddress& at)
{
    // (Made here, where its constructor may be called: there is no sign-in of a family it does not read.)
    std::unique_ptr<OneSignIn> made(new OneSignIn(family, where));
    OwnDevice* driver = nullptr;
    if (family == "kvmd"_L1) {
        made->m_kvmd = std::make_unique<KvmdDevice>(asAKvmdHasIt(where, at), password, paces.kvmd);
        driver = made->m_kvmd.get();
    } else if (family == "jetkvm"_L1) {
        made->m_jetKvm = std::make_unique<JetKvmDevice>(asAJetKvmHasIt(where, at), password, paces.jetkvm);
        driver = made->m_jetKvm.get();
        // (Its HTTPS looked at before its password goes in the clear, as the wall's own driver's is.)
        if (twins) {
            made->m_jetKvm->lookAtItsHttpsBeforeEverySignIn(
                [calls = made->m_calls, twins](const QUrl& from,
                                               const KvmProbe::Found& found) -> std::optional<base::Error> {
                    const CallsOut::Open out(calls);
                    std::optional<base::Error> twin = twins(from, found);
                    // (The wall says aloud what it holds back, and whoever hears it may have let go of this: nothing
                    // is sent from then on.)
                    if (!twin && calls.wasLetGo()) {
                        return base::Error{"given_up", "The sign-in was given up"};
                    }
                    return twin;
                });
        }
    } else if (family == "redfish"_L1) {
        // (No twin check: a server's controller is never one device by its certificate. Which server answers is its
        // driver's own question, by the mark in `where`.)
        made->m_redfish = std::make_unique<RedfishDevice>(asAControllerHasIt(where, at), password, paces.redfish);
        driver = made->m_redfish.get();
    } else if (family == "vnc"_L1) {
        // (A VNC server's: its own connection, held to the certificate in `where` over vncs://.)
        made->m_vnc = std::make_unique<VncDevice>(asAVncServerHasIt(where), password, paces.vnc);
        driver = made->m_vnc.get();
    } else if (family == "proxmox"_L1) {
        // (No twin check: a Proxmox's certificate is every guest's of it. Which virtual machine has the guest's number
        // is its driver's own question, by the number in `where`: rule 30.)
        made->m_proxmox = std::make_unique<ProxmoxDevice>(asAGuestHasIt(where), password, paces.proxmox);
        driver = made->m_proxmox.get();
    } else if (family == "amt"_L1) {
        // (No twin check: what an engine shows over TLS is its own, held to by its asker. Which PC answers is its
        // identity's own question, by the number in `where`. No driver of the wall's: its sign-ins wait for another's
        // without a word, AmtAsker.)
        made->m_amt = std::make_unique<AmtIdentity>(asAnEngineHasIt(where, at), where.machine, password, paces.amt);
    } else {
        return base::Error{"invalid", "This program does not speak to that family of device itself."};
    }
    if (driver != nullptr) {
        connect(driver, &OwnDevice::waitsForAnotherSignIn, made.get(), [one = made.get()] {
            const CallsOut::Open out(one->m_calls);
            emit one->waitsForAnotherSignIn();
        });
    }
    return made;
}

void OneSignIn::tryAfresh(const QString& family, const Where& where, const QString& password, const DriverPaces& paces)
{
    if (family == "kvmd"_L1) {
        KvmdDevice::tryAfresh(asAKvmdHasIt(where), password, paces.kvmd);
    } else if (family == "jetkvm"_L1) {
        JetKvmDevice::tryAfresh(asAJetKvmHasIt(where), password, paces.jetkvm);
    } else if (family == "redfish"_L1) {
        RedfishDevice::tryAfresh(asAControllerHasIt(where), password, paces.redfish);
    } else if (family == "vnc"_L1) {
        VncDevice::tryAfresh(asAVncServerHasIt(where), password, paces.vnc);
    } else if (family == "proxmox"_L1) {
        ProxmoxDevice::tryAfresh(asAGuestHasIt(where), password, paces.proxmox);
    } else if (family == "amt"_L1) {
        AmtAsker::tryAfresh(asAnEngineHasIt(where), password, paces.amt);
    }
}

namespace {

// A box asks once: what a driver says of a sign-in that is asked again shortly (as the wall's card asks) is not said
// there, where nothing asks again.
base::Error askedOnce(base::Error why)
{
    static const std::string again = " It is asked again shortly.";
    if (why.message.ends_with(again)) {
        why.message.erase(why.message.size() - again.size());
    }
    return why;
}

} // namespace

void OneSignIn::withCode(SecretText code, const QUrl& before)
{
    m_codeBefore = before;
    m_code = m_kvmd != nullptr && m_where.twoFactor ? std::move(code) : SecretText();
}

void OneSignIn::letGo(std::unique_ptr<OneSignIn> over)
{
    if (over != nullptr) {
        over->m_code = SecretText();
        const CallsOut calls = over->m_calls;
        calls.letGo(std::move(over));
    }
}

void OneSignIn::identify(std::function<void(base::Result<Said>)> done)
{
    const CallsOut::Open working(m_calls);
    ask([calls = m_calls, done = std::move(done)](base::Result<Said> said) {
        const CallsOut::Open out(calls);
        done(std::move(said));
    });
}

void OneSignIn::ask(std::function<void(base::Result<Said>)> done)
{
    if (m_kvmd != nullptr && !m_code.isEmpty()) {
        // With the code first, once; and then as any other, under the session it brought. (A text of it for the driver,
        // which writes it over.)
        QString typed = m_code.view().toString();
        m_code = SecretText();
        m_kvmd->signInWithCode(
            std::move(typed),
            [here = QPointer<OneSignIn>(this), done = std::move(done)](const base::Result<void>& came) {
                // (What a code came to is told whatever became of the driver it was handed to: the wall's card needs
                // that. Whoever made this sign-in has let go of it by then, and may be gone.)
                if (here == nullptr) {
                    return;
                }
                if (!came) {
                    done(came.error());
                    return;
                }
                here->ask(done);
            },
            m_codeBefore);
        return;
    }
    if (m_kvmd != nullptr) {
        m_kvmd->identify([done = std::move(done)](const base::Result<KvmdDevice::Identity>& who) {
            if (!who) {
                done(askedOnce(who.error()));
                return;
            }
            done(Said{who.value().model, who.value().version, who.value().hostname, std::nullopt, QString(),
                      ServerPlace{}});
        });
        return;
    }
    if (m_redfish != nullptr) {
        // (The mark is the driver's once it has answered: what it was asked by, or what it took.)
        m_redfish->identify(
            [done = std::move(done), driver = m_redfish.get()](const base::Result<RedfishDevice::Identity>& who) {
                if (!who) {
                    done(askedOnce(who.error()));
                    return;
                }
                done(Said{who.value().model, who.value().version, who.value().hostname, who.value().number,
                          driver->machine(), driver->serverPlace()});
            });
        return;
    }
    if (m_vnc != nullptr) {
        m_vnc->identify([done = std::move(done)](const base::Result<VncDevice::Identity>& who) {
            if (!who) {
                done(askedOnce(who.error()));
                return;
            }
            done(Said{who.value().model, who.value().version, who.value().hostname, std::nullopt, QString(),
                      ServerPlace{}});
        });
        return;
    }
    if (m_amt != nullptr) {
        // (Its number is the mark it is known by from now on: OwnKvm::number and OwnKvm::machine alike.)
        m_amt->identify([done = std::move(done)](const base::Result<AmtIdentity::Identity>& who) {
            if (!who) {
                done(askedOnce(who.error()));
                return;
            }
            done(Said{who.value().model, who.value().version, who.value().hostname, who.value().number,
                      who.value().number.value_or(QString()), ServerPlace{}});
        });
        return;
    }
    if (m_proxmox != nullptr) {
        // (The number is the driver's once it has answered: what it was asked by, or what it took.)
        m_proxmox->identify(
            [done = std::move(done), driver = m_proxmox.get()](const base::Result<ProxmoxDevice::Identity>& who) {
                if (!who) {
                    done(askedOnce(who.error()));
                    return;
                }
                done(Said{who.value().model, who.value().version, who.value().hostname, who.value().number,
                          driver->machine(), ServerPlace{}});
            });
        return;
    }
    m_jetKvm->identify([done = std::move(done)](const base::Result<JetKvmDevice::Identity>& who) {
        if (!who) {
            done(askedOnce(who.error()));
            return;
        }
        done(Said{who.value().model, who.value().version, QString(), who.value().number, QString(), ServerPlace{}});
    });
}

} // namespace qkvm::core
