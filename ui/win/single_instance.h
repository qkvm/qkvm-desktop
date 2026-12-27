#pragma once

#include <optional>

#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QString>

namespace qkvm::ui {

// One running copy of the program for whoever is signed in to Windows. Started a second time, the
// program does not run twice: the second copy tells the first to bring its window to the front,
// and ends. A program that can go on out of sight behind its icon would otherwise be started again
// by whoever does not see it, and two copies would write the same settings.
//
// Which copy is the first is settled by something of Windows' that only one can make: a mutex of
// this name and the Windows account's SID (ownName), in the session of whoever is signed in, which
// only that account may use (from 0.2.0: each account in a session its own copy, outside review of
// 0.1.2, C3). The mutex of the name alone is made beside it, for Setup and older versions, which
// look for it. The telling goes over a pipe of the account's name that only the same user may
// open, and all that anybody can say over it is "show yourself"; it is said only to a first copy
// whose pipe Windows says this user owns, and that runs as this user, which alone is let come to the
// front. Which copy writes the
// profile, in whatever session of the account it runs, is ProfileLock's (win/profile_lock.h).
//
// On the interface thread.
class SingleInstance : public QObject {
    Q_OBJECT

public:
    // Whether the copy at the other end of a pipe runs as this user: its process's number, or 0 (serverOfThisUser).
    using ServerCheck = unsigned long (*)(void* pipe);

    // `name`: what the copies know each other by. A test names its own, and may say who serves a pipe (`ofThisUser`).
    explicit SingleInstance(const QString& name, QObject* parent = nullptr);
    SingleInstance(const QString& name, ServerCheck ofThisUser, QObject* parent = nullptr);
    ~SingleInstance() override;

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;
    SingleInstance(SingleInstance&&) = delete;
    SingleInstance& operator=(SingleInstance&&) = delete;

    // True: this is the only copy of this account in this session, and it listens for later ones.
    // False: another runs already (of this account, or of a version before 0.2.0 of this account,
    // which holds the name alone), and has been told to show itself, or this cannot tell (below); this
    // one has nothing left to do.
    bool isFirst() const { return m_first; }
    // From now on the names are there for as long as the process is: this object's end leaves them to Windows, which
    // takes them away with the process. For a program that has handed over to Setup (ui::handOverToSetup): Setup waits
    // for the name to go, takes that for the program's end, and then gives the program's files two seconds to be free.
    // A file that is still being written after main's own end (ui::LastEnd) keeps them in use for longer. Not for a
    // plain quit: a start in the next moment would meet a name whose owner answers no more, and could only say so.
    void keepToTheProcessEnd() { m_toTheProcessEnd = true; }
    // Windows did not make this account's mutex, nor let this copy at the one there is (one made under
    // its name by somebody who lets nobody else at it). This copy cannot tell whether another runs, so
    // it is never the first, which would let two copies write one profile; it neither listens nor
    // tells, and the program ends, saying why (whyNot: in plain words, with Windows' number; outside
    // review of 0.1.2, C3). The name alone is still made: Setup and qKVM 0.1.0 to 0.1.2 look for it.
    // The same where a name was there already and no copy of this account was told at its pipe: one
    // made first by another account that lets everybody at it, or a pipe served by another user, said
    // so; or nothing that answered within the wait (a copy of this account that does not listen, is
    // hung or is ending), said as that, with what to do (the second security review of 0.3.0, 10-C1:
    // such a start ended without a word).
    bool cannotTell() const { return m_cannotTell; }
    QString whyNot() const;

    // The name of this Windows account's own copies: `name`, a dash and the account's SID (empty where Windows did
    // not say it).
    static QString ownName(const QString& name);
    // The number of the process at the other end of a pipe this copy connected to (a HANDLE), where Windows says that
    // this copy's user owns the pipe and runs that process (serverIfThisUsers); 0 otherwise, and where that cannot be
    // told. What a later copy tells, and lets come to the front, is only that.
    static unsigned long serverOfThisUser(void* pipe);
    // Who owns a pipe or a mutex (a HANDLE that may read it): its SID, as text; empty where Windows did not say. A
    // pipe's is that of whoever made its first instance: a copy's, its user (as Qt's UserAccessOption makes it, even
    // where the copy runs as administrator). Nobody but a privileged program makes one whose owner is another user.
    static QString ownerOf(void* object);
    // What a later copy makes of what Windows said of the pipe it connected to: the number of the process at the
    // other end (`server`), the pipe's owner (`owner`, ownerOf) and that process's user (`runsAs`; nothing where
    // Windows did not let this copy read its token), against this copy's user (`user`). `server` where the owner is
    // this user and so is the process's, or Windows did not show this copy that (a copy of this account started as
    // administrator may not); 0 otherwise.
    static unsigned long serverIfThisUsers(unsigned long server, const QString& owner,
                                           const std::optional<QString>& runsAs, const QString& user);

signals:
    // A later copy was started: whoever started it wants to see the program.
    void askedToShow();

private:
    void listen(const QString& pipe);
    // Takes what a caller has said so far, if that is a whole line or too much to be one.
    void hear(QLocalSocket* caller);
    // What came of telling the first copy: a copy of this user (`ofThisUser`) answered at the pipe within the wait, and
    // was told; nothing answered there within it; or something answered that is not this user's.
    enum class Answer { Told, None, NotThisUsers };
    static Answer tellTheFirst(const QString& pipe, ServerCheck ofThisUser);

    // Windows' own handle for this account's mutex; nothing where it could not be made.
    void* m_mutex = nullptr;
    // And for the name every version makes, which Setup looks for; nothing where another account's holds it.
    void* m_shared = nullptr;
    bool m_first = false;
    bool m_toTheProcessEnd = false;
    bool m_cannotTell = false;
    // Why it cannot, where it cannot: nothing answered at the pipe (Answer::None); or as of somebody else's (a pipe
    // that is not this user's answered, or Windows let this copy at no mutex).
    Answer m_why = Answer::NotThisUsers;
    // What Windows said where it made no mutex.
    unsigned long m_error = 0;
    QLocalServer m_server;
};

} // namespace qkvm::ui
