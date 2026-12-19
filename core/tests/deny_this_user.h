#pragma once

#include <vector>

#include <QDir>
#include <QString>

#include <qt_windows.h>

#include <aclapi.h>

// (Windows' RPC headers, which aclapi.h brings in, define "small" as another word for char; the tests that take this
// in use it as a name.)
#undef small

namespace qkvm::core::testing {

// Denies this user `what` of a file or folder while it lives (an entry that denies, first in its list); what was there
// before is put back after.
class DenyThisUser {
public:
    DenyThisUser(const QString& path, DWORD what) : m_path(QDir::toNativeSeparators(path).toStdWString())
    {
        PACL entries = nullptr;
        HANDLE token = nullptr;
        if (GetNamedSecurityInfoW(m_path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &entries,
                                  nullptr, &m_kept) != ERROR_SUCCESS ||
            OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
            return;
        }
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<unsigned char> user(size);
        const bool told = size > 0 && GetTokenInformation(token, TokenUser, user.data(), size, &size) != FALSE;
        CloseHandle(token);
        EXPLICIT_ACCESS_W deny{};
        deny.grfAccessPermissions = what;
        deny.grfAccessMode = DENY_ACCESS;
        deny.grfInheritance = NO_INHERITANCE;
        deny.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        deny.Trustee.ptstrName =
            told ? static_cast<LPWSTR>(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid) : nullptr;
        PACL denied = nullptr;
        m_ok = told && SetEntriesInAclW(1, &deny, entries, &denied) == ERROR_SUCCESS &&
               SetNamedSecurityInfoW(m_path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, denied,
                                     nullptr) == ERROR_SUCCESS;
        LocalFree(denied);
    }
    DenyThisUser(const DenyThisUser&) = delete;
    DenyThisUser& operator=(const DenyThisUser&) = delete;
    DenyThisUser(DenyThisUser&&) = delete;
    DenyThisUser& operator=(DenyThisUser&&) = delete;
    ~DenyThisUser()
    {
        if (m_kept != nullptr) {
            BOOL present = FALSE;
            BOOL defaulted = FALSE;
            PACL entries = nullptr;
            if (GetSecurityDescriptorDacl(m_kept, &present, &entries, &defaulted) != FALSE) {
                SetNamedSecurityInfoW(m_path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                      entries, nullptr);
            }
            LocalFree(m_kept);
        }
    }
    bool ok() const { return m_ok; }

private:
    std::wstring m_path;
    PSECURITY_DESCRIPTOR m_kept = nullptr;
    bool m_ok = false;
};

} // namespace qkvm::core::testing
