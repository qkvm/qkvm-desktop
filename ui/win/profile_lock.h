#pragma once

#include <chrono>

#include <QString>

namespace qkvm::ui {

// The one copy of the program that writes a profile, in whichever Windows session of its account it runs (outside
// review of 0.1.2, C3): a lock that Windows holds on a file beside the settings (core::profile::runningFile) for as
// long as this copy keeps it, and lets go of when the copy ends, however it ends. A mutex of "Local\" is one session's
// alone, and an account signed in twice (at the PC and by Remote Desktop) has one profile: SingleInstance settles which
// copy of this account is the first in this session, and this which one writes the profile.
//
// Nor is it let go of while a file of this copy's is still being written as it ends (base::WriteUnderWay, on a disk
// that is slow or asleep: ui::LastEnd gives that half a minute): it stays with the process then, and the file's second
// byte is locked beside it, which says that this copy is ending. A copy started meanwhile waits for it, and so reads
// what was written: the wrong passwords counted last, for one (the recheck of last-changes, N1).
//
// The file holds nothing (SPEC.md section 11.2): it is there to be locked, and stays when the copy ends. Another copy
// may open it, as it must to ask for the lock; nobody may delete it while it is held.
class ProfileLock {
public:
    // `file`: the file beside the settings; its folder is made where it is not there yet (a first start).
    // `forOneThatEnds`: how long a copy that is ending, and still writes, is waited for. One that runs never is.
    explicit ProfileLock(const QString& file, std::chrono::milliseconds forOneThatEnds = {});
    // (At the end of main, with all that writes over or left to Qt's end.)
    ~ProfileLock();

    ProfileLock(const ProfileLock&) = delete;
    ProfileLock& operator=(const ProfileLock&) = delete;
    ProfileLock(ProfileLock&&) = delete;
    ProfileLock& operator=(ProfileLock&&) = delete;

    // This copy holds the lock: it is the one that writes the profile.
    bool taken() const { return m_file != nullptr; }
    // Another copy holds it: one of this account in another Windows session (or a setup at work that holds it), or one
    // that is ending and wrote for longer than it was waited for.
    bool heldElsewhere() const { return m_held; }
    // Where it is not taken, why, in plain words (with Windows' number where Windows refused); empty where it is.
    QString whyNot() const;

private:
    // Windows' own handle of the file, kept open with the lock; nothing where it is not taken.
    void* m_file = nullptr;
    bool m_held = false;
    bool m_ending = false; // ...by a copy that is ending
    unsigned long m_error = 0;
    // The folder the file is in, as Windows writes it: what is said where it could not be taken.
    QString m_folder;
};

} // namespace qkvm::ui
