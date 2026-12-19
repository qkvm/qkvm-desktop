#pragma once

#include <functional>

#include <QString>

class QObject;

namespace qkvm::core {

// Who besides whoever runs this program may change a file or a folder, as Windows' owner of it and its list of who may
// do what (its DACL) say it.
enum class ChangedBy {
    // Its owner is this user, SYSTEM or the administrators (or TrustedInstaller, Windows' own, which owns a drive's
    // root), and its list lets nobody else write to it, add to it, take from it, or change the list or the owner.
    OnlyYou,
    // Somebody else may: another account, or a group such as Users or Authenticated Users. So does an owner who is
    // none of the three (an owner may change the list), an entry of a kind not read here, and no list at all (everybody
    // may do everything).
    Others,
    // Windows did not say: its rights could not be read (it is not there, or it is held without sharing), or who runs
    // this program is not known. Never taken for OnlyYou.
    NotRead,
};

// Of one file or folder.
ChangedBy changedBy(const QString& path);
// The judgment changedBy makes of what Windows gives for one (a SECURITY_DESCRIPTOR with its owner and its list), for
// whoever runs this program. Null: NotRead.
ChangedBy changedByDescriptor(void* descriptor);
// The judgment of a folder above a copy's folder, of what Windows gives for it: OnlyYou where its owner is trusted (as
// above) and no entry of its own (an inherit-only entry is what is made in it, not it) lets another account take a
// thing in it away (FILE_DELETE_CHILD), change its list or its owner, or (`renamable`: it lies in a folder, as all
// but a drive's root do) take it away or rename it (DELETE): whoever may, may put another folder in its place, with
// other files in it (the outside security review of 0.4.0, F1; Setup judges the folders above its own so too).
ChangedBy aboveChangedByDescriptor(void* descriptor, bool renamable);
// Of one folder above, as it is itself: a junction or a link is judged as the link, not what it points to.
ChangedBy aboveChangedBy(const QString& path);

// A copy's own folder and everything in it, files and folders, and every folder above it up to the drive's root (as
// its path says it, and as Windows resolves it where that is another): OnlyYou where that holds of each; otherwise
// the first of them that others may change, or whose rights could not be read, and its path. `above`: that one is a
// folder above the copy's.
struct ProgramFolder {
    ChangedBy by = ChangedBy::OnlyYou;
    QString path;
    bool above = false;
};
ProgramFolder programFolderChangedBy(const QString& folder);
// Every folder from `folder` up to its drive's root, each as a folder above (aboveChangedBy), as a copy's folders above
// it are walked: OnlyYou where that holds of each; otherwise the first that others may change, or whose rights could
// not be read, and its path (`above`). From the first of them that is there, where `folder` is not yet.
ProgramFolder foldersUpChangedBy(const QString& folder);
// The same, on a thread of its own (it may read many files, the outside review of 0.4.0, F4): `done` is called with
// it on `receiver`'s thread, never before this returns, and never once `receiver` is gone. Nothing waits for it,
// as it only reads: once `receiver` is gone it stops at the next file.
void programFolderChangedByLater(const QString& folder, QObject* receiver, std::function<void(ProgramFolder)> done);

// A new folder in `in`, named `prefix` and six letters or digits, made by this call (never one that was there) with a
// list of its own and nothing taken from the folder it is in: this user, SYSTEM and the administrators, all of it, and
// nobody else; what is made in it takes the same. Made so in the one call that makes it: there is no moment at which
// another account may put a thing in it. Its path; empty where none could be made.
QString newPrivateFolder(const QString& in, const QString& prefix);

// What a copy from the ZIP says as it starts where its folder, a file in it or a folder above it is not only its
// user's to change: that, and how to set it right; empty where it is. (Others could change what it runs as that user:
// the outside security review of 0.3.0, 10-F2. An installed copy is not asked: Setup refuses such a folder.)
QString programFolderNotice(const ProgramFolder& folder);
// The same of the folder a copy runs from, as it starts, where it is a copy from the ZIP (`fromTheZip`: no Setup copy,
// nor one Windows installed from a package), read as programFolderChangedByLater reads it: `tell` is called once with
// the notice, as `done` is there; empty where there is none to say, and for an installed one, which is not asked.
void programFolderNoticeAtStart(bool fromTheZip, const QString& folder, QObject* receiver,
                                std::function<void(const QString&)> tell);

} // namespace qkvm::core
