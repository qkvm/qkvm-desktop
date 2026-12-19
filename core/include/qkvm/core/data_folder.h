#pragma once

#include <QString>
#include <QStringList>

namespace qkvm::core {

// Whether the program's data can be read, before anything of it is read or written: the folder of `settingsFile`, the
// list of what is in it, and the file. Empty where they can be read, or are plainly not there (Windows says the file
// or the path is not found: a first start). Otherwise what the person is told: that qKVM cannot read its data, where,
// and Windows' own words; the program then ends, writing nothing. A folder that cannot be read for any other reason
// (a list that shuts the person out, a junction this start may not cross, error 448 under a mitigation it inherited)
// is never taken for an empty one, and never starts a first start.
QString whyDataCannotBeRead(const QString& settingsFile);

// `path` moved to the first of `names`, in their order, under which nothing stands, and never over what does: Windows
// moves it only where the name is free, in the one call (MoveFileExW without MOVEFILE_REPLACE_EXISTING), so that what
// is made under a name in the instant after a look is never written over (030e-N3: std::filesystem::rename replaced
// it, as MSVC's does), and a name taken is passed for the next. A plain move, which Windows refuses for a file that
// something holds (Qt's own would copy the file then), and nothing more is tried after any other refusal. The name it
// went to; empty where it went nowhere. (What the program could not read is put aside so: its settings, the counts of
// wrong passwords, the servers whose BIOS setup may be started, a history of screens.)
QString movedAside(const QString& path, const QStringList& names);

// What stands at `path`, as Windows says: nothing (no such file, or no such folder on the way to it), a file, a
// folder, or what it could not tell: it did not answer so (a share gone for a moment, a folder this user may not look
// into, a file whose own list shuts them out). Only where Windows says there is nothing is a file of the program's
// taken for none; one it could not tell of is taken for one that could not be read, and is never written over (the
// outside code review of 0.4.0, F1: Qt's look says "not there" for all of these alike). As Qt looks, a file whose
// attributes cannot be read is looked for in its folder's list too.
enum class StandsAt { Nothing, File, Folder, Untold };
StandsAt whatStandsAt(const QString& path);

} // namespace qkvm::core
