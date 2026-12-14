#pragma once

#include <optional>

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QStringView>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_device.h>

// What the AMT driver's reading and words are, shared by its files: amt_device.cpp, which defines these, amt_setup.cpp
// (the start into BIOS setup) and amt_screen.cpp (its KVM switch), which read and say as it does. Nothing else
// includes this.
namespace qkvm::core::amt_inside {

// Questions a command, or a read it is decided by, asks which PC answers before it goes (the web's MOST_ASKED).
int mostAsked();
// Whether the engine's PowerState says the PC is running (on, or asleep), or not (off, hibernating).
bool running(int state);
bool notRunning(int state);
// What a method of the engine answered (ReturnValue), in words.
QString returnedWords(qint64 value);
// What a method of the engine answered (ReturnValue), read from its own output alone: `method`_OUTPUT in the namespace
// of `resource`, the class it was asked of. None where the answer is a fault, is another output, or says none that can
// be read (T12): it may have been done.
std::optional<qint64> returnedBy(const amt::Soap& answer, QStringView method, QByteArrayView resource);
// What a button that goes by the PC's power says where that is neither running nor off: nothing was done.
base::Error betweenStates(int state);
// An instance, by the texts of its properties; a property that is one whole number within `low` and `high`.
amt::Fields fieldsOf(const amt::Node& instance);
// What a listing of CIM_ComputerSystemPackage says of the PC's number (amt::numberSaid): none where it says none, and
// nothing where it cannot be read (an instance not read whole, a text not as written, instances that differ: T6).
std::optional<QString> numberIn(const QList<amt::Fields>& listed);
std::optional<qint64> wholeOf(const amt::Fields& fields, const QString& name, qint64 low, qint64 high);
// A fault, as what a read came to; and whether an error at a detail of a look is one of the PC's moments.
base::Error faultOf(const amt::Soap& fault);
bool passing(const base::Error& why);
// A class's name, without where it is.
QString localOf(const QByteArray& resource);

} // namespace qkvm::core::amt_inside
