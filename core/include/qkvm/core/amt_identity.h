#pragma once

#include <functional>
#include <optional>

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringView>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>

namespace qkvm::core {

// What a PC's Intel AMT engine says it is, asked once with the password typed for it by the box that adds its card or
// changes it (kvm_adding.h, kvm_editing.h, through OneSignIn), as the web's identify asks it (docs/amt-design.md
// section 5, step 4):
// 1. Its power (CIM_AssociatedPowerManagementService): the one question every account may ask, and the proof that an
//    engine with a PC behind it answers. One that does not say how its power is, is refused ("bad_response").
// 2. What it is: its make and model (CIM_Chassis, or CIM_Card where the chassis says neither), its engine's firmware
//    (CIM_SoftwareIdentity "AMT") and its PC's name (AMT_GeneralSettings). Each a detail: one that answers with a
//    fault, or with what this does not read, is none, and the rest goes on.
// 3. Its PC's number (CIM_ComputerSystemPackage's PlatformGUID, numberOf). Where no number is held to (`machine`
//    empty: an addition, a change with the password typed), the PC that answers is taken: one whose number cannot be
//    read refuses the identity, under the code of what went wrong and the web's sentence, unless the fault says that
//    this account may not read it, or that the engine has no such thing (a PC that gives no number). Where one is
//    held to: none said, or another, is refused ("another_machine", the web's NO_NUMBER and ANOTHER_PC); a fault that
//    says this account may not read it is none said. Either way a number said in a way that cannot be read (twice, as
//    a record, in another shape: amt::numberSaid) is refused, and never taken for none (unreadableNumber).
// What goes wrong on the way (the engine does not let the password in, does not answer, shows another certificate)
// passes through as the asker says it. The web reads beside these what a look shows (processors, memory, the BIOS),
// which the identity does not hand on: they are not asked here.
//
// Its questions go by one AmtAsker of its own, which signs in with the password and holds TLS to `where`'s
// certificate. On the interface thread. identify() comes back at once; the answer is handed to `done` later, exactly
// once, unless this is gone by then.
class AmtIdentity : public QObject {
    Q_OBJECT

public:
    struct Identity {
        QString model;    // its make and model; empty where it says neither
        QString version;  // its engine's firmware; empty where it says none
        QString hostname; // its PC's name as the engine knows it; empty where it says none
        // Its PC's number (numberOf); none where it gives none worth the name, or this account may not read it.
        std::optional<QString> number;
    };

    // `machine`: the number the card is held to (OwnKvm::machine); empty: none, and the PC that answers is taken. The
    // password is handed to its asker, which writes it over when it goes, as every driver's (T18).
    AmtIdentity(AmtAsker::Where where, QString machine, QString password, AmtAsker::Pace pace,
                QObject* parent = nullptr);
    ~AmtIdentity() override;
    AmtIdentity(const AmtIdentity&) = delete;
    AmtIdentity& operator=(const AmtIdentity&) = delete;
    AmtIdentity(AmtIdentity&&) = delete;
    AmtIdentity& operator=(AmtIdentity&&) = delete;

    void identify(std::function<void(base::Result<Identity>)> done);

    // The number a PC is known by from its PlatformGUID (the web's own_number): "amt:" and the first 32 small hex
    // digits of the SHA-256 of the GUID in small letters; none where the GUID is no 32 hex digits, or has fewer than
    // four different ones (all noughts, "0", what a PC that has none was seen to give), or is AMI's placeholder UUID
    // in either byte order (T9: boards whose maker left it in would all be one PC).
    static std::optional<QString> numberOf(QStringView guid);
    // The web's words for an engine at the card's address that is another PC's, or that says no number where the PC
    // the card was added for did ("another_machine").
    static base::Error anotherPc();
    static base::Error noNumber();
    // A number said in a way that cannot be read (twice, as a record, in another shape): refused, whether a number is
    // held to or not, and never taken for none ("bad_response").
    static base::Error unreadableNumber();

private:
    // What a question that lists every instance of a class (Enumerate and Pull), or asks its one (Get), came to: the
    // instances, or the fault the engine answered with, or why there is no answer.
    struct Read {
        QList<amt::Node> instances;
        std::optional<amt::Soap> fault;
        std::optional<base::Error> error;
    };
    using ReadDone = std::function<void(Read)>;

    // A listing not at its end after the pulls it is given is "bad_response"; a pull whose line fell after it went (it
    // may have moved the engine's place in the listing) begins it again from its start, once (`again`: begun so). T5.
    void list(QByteArrayView resource, ReadDone done, bool again = false);
    void pulled(const QByteArray& resource, const QString& handle, int pulls, QList<amt::Node> found, ReadDone done,
                bool again);
    void get(QByteArrayView resource, ReadDone done);
    void ended(base::Result<Identity> result);

    void readPower();
    void readChassis();
    void readBoard();
    void readFirmware();
    void readName();
    void readNumber();

    // A detail that did not come: on with the rest where it is one of the PC's moments (a fault, an answer this does
    // not read); the identity ends with why where it is not (the engine is away, or does not let the password in).
    bool endedAt(const Read& read);

    AmtAsker* m_asker = nullptr;
    QString m_machine;
    std::function<void(base::Result<Identity>)> m_done;
    Identity m_found;
    QString m_make;
};

} // namespace qkvm::core
