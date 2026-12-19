#pragma once

#include <chrono>
#include <functional>
#include <memory>

#include <QByteArray>
#include <QString>

#include <qkvm/base/result.h>

class QObject;

namespace qkvm::ui {

// How long the place a file is kept is given to read or write it whole before whoever asked is told that it did not
// answer (1-F2: a file on a share that stopped answering held the whole window, with no end). A minute: Windows itself
// gives up on a file server that does not answer after about as long (its client's session timeout is 60 s), and on
// a link that moves anything at all a wall's file is written or read well within it (a wall of a hundred machines is
// a few hundred kilobytes; what this program reads of a file stops a little past what it ever writes).
inline constexpr std::chrono::milliseconds onTheDiskWithin{60'000};

// How many files are read or written beside the window at a time in the whole program, at the most (F10 of the second
// outside code review of 0.4.0: each place that did not answer held a thread, and the file's bytes, for as long as it
// did not, and a person who tried again and again started one more each time). Each holds one file: a wall's of up to
// a few megabytes, or a screenshot with its picture, up to some tens of megabytes for the largest screen. Four lets a
// person who meets a place that does not answer try another a few times, and holds no more than four such files
// beside the window. Past that, nothing more is started until one of them has really ended, and that is said.
inline constexpr int mostFileWorks = 4;

// How a file that is written is put in place: in the place of what stands under its name (that is what was asked:
// Windows' own box asked whether to write over a file of that name, MayReplace); or only where nothing stands under
// it (WhereNothingIs: a name nobody was asked about, which the program gave the file to say what it is, F2 of the
// second outside code review of 0.4.0). The second is the move of Windows that refuses a name that is taken, made at
// the moment the file is put in place: a file made under that name meanwhile is not written over.
enum class Placing { MayReplace, WhereNothingIs };

// What the boxes for a wall as a file share, whoever makes the file and reads it (a QKVM server:
// files_view.h; the program itself: own_files_view.h): how somebody says where a file is kept
// and which one is opened, and the file itself on the disk, read whole up to a limit and written
// whole or not at all.

// How a file is chosen on this PC: Windows' own boxes in the program (win/file_dialogs.h), a
// test's own in a test. Each gives the file's whole name; nothing where whoever was asked said
// no; and why not, where they could not be asked. The program goes on while they are asked.
// Where a file is saved, the name that is suggested says which of the two kinds of file it is,
// by its ending, and only that kind is offered.
//
// And how the file itself is read and written once it is chosen, beside the interface thread (readBeside, writeBeside):
// by readChosenFile and writeWholeFile where nothing else is given (in the program), by a test's own in a test; and
// how long that is given (`within`).
struct FileDoor {
    std::function<base::Result<QString>(const QString& suggested)> whereToSave;
    std::function<base::Result<QString>()> whichToOpen;
    std::function<base::Result<QByteArray>(const QString& path, qsizetype atMostBytes)> read{};
    std::function<base::Result<void>(const QString& path, const QByteArray& text, Placing placing)> write{};
    std::chrono::milliseconds within = onTheDiskWithin;
};

// The name a file of the wall is offered to be kept under, as the page names one: "qkvm-" and
// the day, and ".qkvm" for one that is encrypted, ".json" for a plain one.
QString suggestedFileName(bool encrypted);

// A name as Windows takes it: without the dots and blanks at its end, which Windows drops of the
// last part of a name before it looks for a file of that name, or makes one. So "wall.qkvm." and
// "wall.qkvm . " name the file "wall.qkvm". (That is what Windows' own reckoning of a name,
// GetFullPathNameW, makes of them, which a test shows. That Windows' Save box, where it asked
// whether to write over a file of the name it hands back, asked it of that file, is taken from
// how Windows looks for a file: no test here shows the box itself, nor what it hands back for a
// name that was typed with a dot or a blank at its end.)
QString asWindowsTakesIt(const QString& path);

// The name a file of the wall is kept under, made to say what the file is, whatever was chosen
// or typed in Windows' box: it ends in ".qkvm" where the file is encrypted, and in ".json" where
// it is plain. It is taken as Windows takes it first (asWindowsTakesIt). A name that ends so then
// is handed back so. One that ends in the other of the two has that taken off (and what stood
// before it is looked at again: "wall.qkvm.json", encrypted, is "wall.qkvm"); one that ends in
// anything else, or in nothing, is given the right ending after what it has. (An ending is
// looked at without regard to large and small letters, as Windows looks at a name.)
QString namedAsWhatItIs(const QString& path, bool encrypted);

// A file that was chosen, read whole: its bytes as they are. Refused, each with a sentence to
// show: one that cannot be opened, or that opens and then cannot be read whole (a part of it
// locked by another program, a share that went away while it was read: F12 of the second outside
// code review of 0.4.0, which took what came, or nothing, for the file), "unreadable"; and one
// that has more than `atMostBytes` ("too_large": never more than that and one byte is read of
// it, so that a film, a disk image or something that only calls itself a file and has no end is
// not read in).
base::Result<QByteArray> readChosenFile(const QString& path, qsizetype atMostBytes);

// Writes a file whole, or not at all: a file with half a wall in it is worse than none. What
// stood under that name stays as it was where the writing fails ("unwritten", with a sentence).
// Put in place as `placing` says: WhereNothingIs refuses a name that is taken at that moment,
// "file_there" or "folder_there" (with no sentence: whoever asked says it, with the name).
base::Result<void> writeWholeFile(const QString& path, const QByteArray& text, Placing placing = Placing::MayReplace);

// How many files are being read or written beside the window in the whole program just now
// (mostFileWorks at the most).
int fileWorksUnderWay();

// One file read beside the interface thread, which goes on meanwhile (1-F2). What came of it is
// told once, on the interface thread, through `context` (and not at all where that is gone
// first): what the reading gave; or, where it has not ended within the door's `within`, that the
// place the file is kept did not answer ("not_answered", with a sentence). Its time is kept on
// the steady clock, by the thread that reads, and looked at again as what came is taken: what
// comes after it is dropped, however late the window comes to it (F8 of the second outside code
// review of 0.4.0: a window held across the time took a late file as chosen). From then on what
// it comes to is told to nobody. (What Windows is doing with the file meanwhile is not cut short:
// it ends when Windows ends it, on a thread of its own that holds nothing of the window's.)
class FileWork {
public:
    struct State;
    explicit FileWork(std::shared_ptr<State> state) : m_state(std::move(state)) {}
    // Waited for no more: told to nobody.
    void giveUp();

private:
    std::shared_ptr<State> m_state;
};

// A chosen file read whole (readChosenFile, or the door's own `read`). Refused there and then,
// and nothing started, where mostFileWorks are under way ("files_busy", with a sentence).
base::Result<std::shared_ptr<FileWork>> readBeside(const FileDoor& door, QObject* context, const QString& path,
                                                   qsizetype atMostBytes,
                                                   std::function<void(const base::Result<QByteArray>&)> done);

// One file written beside the interface thread (1-F2): what is to be in it is made there too
// (`bytes`: a screenshot's picture is made a PNG there, F13 of the second outside code review of
// 0.4.0), and written whole or not at all (writeWholeFile, or the door's own `write`), put in
// place as `placing` says. A write is never given up: a place that has not answered within the
// door's `within` may still put the file in place, and saying then that it was not kept would be
// untrue (F1 of that review). So `overdue` is told at that time, once, where it has not ended by
// then; and `ended` is told what came of it when it has really ended, however late. Both through
// `context`, on the interface thread, and not at all where that is gone first.
struct FileWriting {
    std::function<base::Result<QByteArray>()> bytes;
    Placing placing = Placing::MayReplace;
    std::function<void()> overdue;
    std::function<void(const base::Result<void>&)> ended;
};
// Refused there and then, and nothing started: where a file is still being written under the same
// name, by any window ("place_busy"), or mostFileWorks are under way ("files_busy"), each with a
// sentence. The name and the count are given back only once the thread that wrote has ended.
base::Result<void> writeBeside(const FileDoor& door, QObject* context, const QString& path, FileWriting writing);

// What a box says of its file whose place has not answered within the door's time (FileWriting's
// `overdue`): that the file may still be kept, and that what comes of it is told in its window's
// corner.
QString saidOfAPlaceThatHasNotAnswered();

// What a window's corner says of a file that was kept, in the page's words: that an encrypted
// one opens with its passphrase only; or that a plain one is without passwords. With the name it
// was written under, where whoever wrote it says it ("Exported to wall.qkvm"): this PC's box
// does, as the name may be another than Windows' box was given.
QString saidOfAFileThatWasKept(bool encrypted, const QString& name = {});

} // namespace qkvm::ui
