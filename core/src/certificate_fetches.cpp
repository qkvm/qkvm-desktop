#include <qkvm/core/certificate_fetches.h>

#include <QLatin1StringView>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <memory>
#include <utility>

#include <windows.h>
// (After windows.h.)
#include <wincrypt.h>

namespace qkvm::core {

namespace {

// How Windows asks a fetcher of one kind of address for what is there (cryptnet's SchemeDllRetrieveEncodedObjectW).
using Fetcher = BOOL(WINAPI*)(LPCWSTR address, LPCSTR objectKind, DWORD flags, DWORD timeoutMs,
                              PCRYPT_BLOB_ARRAY object, PFN_FREE_ENCODED_OBJECT_FUNC* freeObject, LPVOID* freeContext,
                              HCRYPTASYNC async, PCRYPT_CREDENTIALS credentials, PCRYPT_RETRIEVE_AUX_INFO more);

// Windows' own fetcher of http addresses, as it was before this program's was put before it: none where there was
// none.
std::atomic<Fetcher>& windowsOwnHttp()
{
    static std::atomic<Fetcher> one{nullptr};
    return one;
}

struct Hook {
    QMutex mutex;
    std::shared_ptr<std::function<void(const QString&)>> what;
    std::shared_ptr<std::function<void(const QString&, unsigned long, const void*)>> instead;
    std::atomic<bool> set{false};
};

Hook& theHook()
{
    static Hook one;
    return one;
}

// The program's fetcher, for every kind of address: Windows' list of roots goes on to Windows' own fetcher with
// signing on forbidden (and no sign-on of anybody's handed along), or to a test's stand-in for it; everything else is
// refused, as an address where nothing is, and nothing goes anywhere.
BOOL WINAPI fetchNothing(LPCWSTR address, LPCSTR objectKind, DWORD flags, DWORD timeoutMs, PCRYPT_BLOB_ARRAY object,
                         PFN_FREE_ENCODED_OBJECT_FUNC* freeObject, LPVOID* freeContext, HCRYPTASYNC async,
                         PCRYPT_CREDENTIALS /*credentials*/, PCRYPT_RETRIEVE_AUX_INFO more)
{
    const QStringView named = address == nullptr ? QStringView() : QStringView(address);
    Hook& hook = theHook();
    std::shared_ptr<std::function<void(const QString&)>> refusing;
    std::shared_ptr<std::function<void(const QString&, unsigned long, const void*)>> instead;
    if (hook.set.load(std::memory_order_relaxed)) {
        const QMutexLocker locked(&hook.mutex);
        refusing = hook.what;
        instead = hook.instead;
    }
    if (isWindowsRootList(named)) {
        // Signing on forbidden, whatever Windows asked for; and nobody's sign-on handed along.
        const DWORD forwarded = flags | CRYPT_NO_AUTH_RETRIEVAL;
        const PCRYPT_CREDENTIALS handedOn = nullptr;
        if (instead != nullptr) {
            (*instead)(named.toString(), forwarded, handedOn);
        } else if (const Fetcher windows = windowsOwnHttp().load(); windows != nullptr) {
            return windows(address, objectKind, forwarded, timeoutMs, object, freeObject, freeContext, async, handedOn,
                           more);
        }
    } else if (refusing != nullptr) {
        (*refusing)(named.toString());
    }
    SetLastError(static_cast<DWORD>(CRYPT_E_NOT_FOUND));
    return FALSE;
}

} // namespace

bool refuseCertificateFetches()
{
    static const bool holds = [] {
        // Windows' own fetcher of http addresses first, before the program's is put before it: Windows' list of roots
        // goes on there. Its library puts Windows' fetchers in place as it is loaded, and is loaded from Windows' own
        // folder alone; it stays loaded for the process.
        if (LoadLibraryExW(L"cryptnet.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr) {
            if (const HCRYPTOIDFUNCSET fetchers = CryptInitOIDFunctionSet(SCHEME_OID_RETRIEVE_ENCODED_OBJECTW_FUNC, 0);
                fetchers != nullptr) {
                void* found = nullptr;
                HCRYPTOIDFUNCADDR handle = nullptr;
                if (CryptGetOIDFunctionAddress(fetchers, X509_ASN_ENCODING, "http", 0, &found, &handle) != FALSE) {
                    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows hands a function as bytes
                    windowsOwnHttp().store(reinterpret_cast<Fetcher>(found));
                    CryptFreeOIDFunctionAddress(handle, 0);
                }
            }
        }
        // For every kind of address Windows has a fetcher of (cryptnet's: measured, it has none other), under the
        // encoding its own are under, before them.
        // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): Windows takes each function as bytes
        static const CRYPT_OID_FUNC_ENTRY kinds[] = {
            {"http", reinterpret_cast<void*>(&fetchNothing)},
            {"https", reinterpret_cast<void*>(&fetchNothing)},
            {"ldap", reinterpret_cast<void*>(&fetchNothing)},
            {"file", reinterpret_cast<void*>(&fetchNothing)},
        };
        // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
        return CryptInstallOIDFunctionAddress(nullptr, X509_ASN_ENCODING, SCHEME_OID_RETRIEVE_ENCODED_OBJECTW_FUNC,
                                              static_cast<DWORD>(std::size(kinds)), kinds,
                                              CRYPT_INSTALL_OID_FUNC_BEFORE_FLAG) != FALSE;
    }();
    return holds;
}

bool isWindowsRootList(QStringView address)
{
    static constexpr QLatin1StringView place("http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/");
    if (!address.startsWith(place, Qt::CaseInsensitive)) {
        return false;
    }
    const QStringView name = address.sliced(place.size());
    // Its three lists, by their names.
    static constexpr QLatin1StringView lists[] = {QLatin1StringView("authrootstl.cab"),
                                                  QLatin1StringView("disallowedcertstl.cab"),
                                                  QLatin1StringView("pinrulesstl.cab")};
    if (std::any_of(std::begin(lists), std::end(lists),
                    [name](QLatin1StringView list) { return name.compare(list, Qt::CaseInsensitive) == 0; })) {
        return true;
    }
    // A root of it: its SHA-1 in hex, and ".crt".
    static constexpr QLatin1StringView ending(".crt");
    static constexpr qsizetype digits = 40;
    const auto hex = [](QChar one) {
        return (one >= u'0' && one <= u'9') || (one >= u'a' && one <= u'f') || (one >= u'A' && one <= u'F');
    };
    return name.size() == digits + ending.size() && name.endsWith(ending, Qt::CaseInsensitive) &&
           std::all_of(name.begin(), name.begin() + digits, hex);
}

namespace fetches {

void whileRefusing(std::function<void(const QString& address)> hook)
{
    Hook& one = theHook();
    const QMutexLocker locked(&one.mutex);
    one.what = hook ? std::make_shared<std::function<void(const QString&)>>(std::move(hook)) : nullptr;
    one.set.store(one.what != nullptr || one.instead != nullptr);
}

void insteadOfWindows(std::function<void(const QString& address, unsigned long flags, const void* credentials)> hook)
{
    Hook& one = theHook();
    const QMutexLocker locked(&one.mutex);
    one.instead =
        hook ? std::make_shared<std::function<void(const QString&, unsigned long, const void*)>>(std::move(hook))
             : nullptr;
    one.set.store(one.what != nullptr || one.instead != nullptr);
}

} // namespace fetches

} // namespace qkvm::core
