#pragma once

// Windows' rights of files and folders, set by hand for a test: a list of who may do what written in Windows' text
// form (SDDL), "%1" standing for whoever runs the test.

#include <string>
#include <vector>

#include <QDir>
#include <QProcess>
#include <QString>

#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

namespace qkvm::core::testing {

// Whoever runs this test, as Windows writes a SID; empty where it does not say.
inline QString me()
{
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
        return {};
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> user(size);
    QString said;
    wchar_t* text = nullptr;
    if (size >= sizeof(TOKEN_USER) && GetTokenInformation(token, TokenUser, user.data(), size, &size) != FALSE &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &text) != FALSE) {
        said = QString::fromWCharArray(text);
        LocalFree(text);
    }
    CloseHandle(token);
    return said;
}

// A descriptor so written; freed with LocalFree.
inline PSECURITY_DESCRIPTOR descriptorOf(const QString& written)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const std::wstring text = QString(written).replace(QStringLiteral("%1"), me()).toStdWString();
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(), SDDL_REVISION_1, &descriptor, nullptr) ==
        FALSE) {
        return nullptr;
    }
    return descriptor;
}

// Gives a file or folder the list of who may do what of a descriptor so written, and nothing from the folder above
// (a protected list).
inline bool setList(const QString& path, const QString& written)
{
    PSECURITY_DESCRIPTOR descriptor = descriptorOf(written);
    BOOL listed = FALSE;
    BOOL defaulted = FALSE;
    PACL entries = nullptr;
    bool set = descriptor != nullptr && GetSecurityDescriptorDacl(descriptor, &listed, &entries, &defaulted) != FALSE &&
               listed != FALSE;
    if (set) {
        std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        set = SetNamedSecurityInfoW(native.data(), SE_FILE_OBJECT,
                                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                    entries, nullptr) == ERROR_SUCCESS;
    }
    LocalFree(descriptor);
    return set;
}

// A junction at `link` to the folder `target`, as `mklink /J` makes one; taken away again with QDir().rmdir(link),
// which leaves its target as it is.
inline bool junction(const QString& link, const QString& target)
{
    QProcess made;
    made.start(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                                           QDir::toNativeSeparators(link), QDir::toNativeSeparators(target)});
    return made.waitForFinished(10000) && made.exitStatus() == QProcess::NormalExit && made.exitCode() == 0;
}

// The list of a folder that is only its user's: this user, SYSTEM and the administrators, all of it, and what is made
// in it takes the same.
inline const QString onlyYours = QStringLiteral("D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;%1)");

} // namespace qkvm::core::testing
