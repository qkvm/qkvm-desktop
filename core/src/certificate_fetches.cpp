#include <qkvm/core/certificate_fetches.h>

#include <QLatin1StringView>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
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

// What is known of the place Windows' list of roots is at: whether it answers, and since when that is known; or that
// it is being asked, and since when.
struct Place {
    std::mutex mutex;
    std::condition_variable told;
    bool asked = false; // (ever)
    bool asking = false;
    std::chrono::steady_clock::time_point since;
    std::chrono::steady_clock::duration holdsFor{}; // for how long after that it is not asked again
    DWORD why = ERROR_SUCCESS;                      // why it did not answer, as Windows says it
};

struct Hook {
    QMutex mutex;
    std::shared_ptr<std::function<void(const QString&)>> what;
    std::shared_ptr<std::function<bool(const QString&, unsigned long, const void*)>> instead;
    std::atomic<bool> set{false};
    // (Made anew with each stand-in: what one said of the place is not taken for another's word.)
    std::shared_ptr<Place> place = std::make_shared<Place>();
};

// (Never let go of: a line's thread that Windows holds may ask here while the process ends, line_threads.h.)
Hook& theHook()
{
    static auto* const made = new Hook; // NOLINT(cppcoreguidelines-owning-memory): never let go of, as above
    return *made;
}

// Windows' own word for why a fetch failed, which is never that it did not.
DWORD whyItFailed()
{
    const DWORD why = GetLastError();
    return why != ERROR_SUCCESS ? why : static_cast<DWORD>(CRYPT_E_NOT_FOUND);
}

// Asks for one address of Windows' list of roots and lets go of what comes: only whether something does is wanted.
DWORD whyNothingCame(Fetcher windows, const std::wstring& address, DWORD flags, DWORD timeoutMs)
{
    CRYPT_BLOB_ARRAY object{};
    PFN_FREE_ENCODED_OBJECT_FUNC freeObject = nullptr;
    LPVOID freeContext = nullptr;
    if (windows(address.c_str(), nullptr, flags, timeoutMs, &object, &freeObject, &freeContext, nullptr, nullptr,
                nullptr) == FALSE) {
        return whyItFailed();
    }
    if (freeObject != nullptr) {
        freeObject(nullptr, &object, freeContext);
    }
    return ERROR_SUCCESS;
}

// Whether the place of Windows' list of roots answers just now: ERROR_SUCCESS, or why it does not. It is asked
// (`ask`, whyNothingCame) on a thread of its own, one at a time, and nobody waits past rootListWithinMs after it was
// asked; whoever comes later is told at once that it does not answer, until it does. What it said holds for a minute;
// for an hour where it answered, but later than a line waits: asked anew each minute, it would be late each time, and
// Windows would have no list from it at all.
DWORD whyNoListOfRoots(const std::shared_ptr<Place>& place, std::function<DWORD()> ask)
{
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds within{rootListWithinMs};
    std::unique_lock locked(place->mutex);
    if (!place->asking && (!place->asked || Clock::now() - place->since >= place->holdsFor)) {
        try {
            std::thread([place, ask = std::move(ask)] {
                const DWORD why = ask();
                const std::lock_guard telling(place->mutex);
                const auto now = Clock::now();
                place->asking = false;
                place->holdsFor = std::chrono::minutes(1);
                if (why == ERROR_SUCCESS && now - place->since >= within) {
                    place->holdsFor = std::chrono::hours(1);
                }
                place->since = now;
                place->why = why;
                place->told.notify_all();
            }).detach();
        } catch (const std::system_error&) { // (Windows gives no thread: nobody waits for it instead)
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        place->asked = true;
        place->asking = true;
        place->since = Clock::now();
    }
    if (place->asking && !place->told.wait_until(locked, place->since + within, [&place] { return !place->asking; })) {
        return ERROR_TIMEOUT;
    }
    return place->why;
}

// What was passed on to the place, which had answered, failed after all: nobody else is passed on for a minute.
void failedAfterAll(Place& place, DWORD why)
{
    const std::lock_guard locked(place.mutex);
    if (!place.asking) {
        place.since = std::chrono::steady_clock::now();
        place.holdsFor = std::chrono::minutes(1);
        place.why = why;
    }
}

// The program's fetcher, for every kind of address: Windows' list of roots goes on to Windows' own fetcher where its
// place answers (whyNoListOfRoots), with signing on forbidden (and no sign-on of anybody's handed along), or to a
// test's stand-in for it; everything else is refused, as an address where nothing is, and nothing goes anywhere.
BOOL WINAPI fetchNothing(LPCWSTR address, LPCSTR objectKind, DWORD flags, DWORD timeoutMs, PCRYPT_BLOB_ARRAY object,
                         PFN_FREE_ENCODED_OBJECT_FUNC* freeObject, LPVOID* freeContext, HCRYPTASYNC async,
                         PCRYPT_CREDENTIALS /*credentials*/, PCRYPT_RETRIEVE_AUX_INFO more)
{
    const QStringView named = address == nullptr ? QStringView() : QStringView(address);
    Hook& hook = theHook();
    std::shared_ptr<std::function<void(const QString&)>> refusing;
    std::shared_ptr<std::function<bool(const QString&, unsigned long, const void*)>> instead;
    if (hook.set.load(std::memory_order_relaxed)) {
        const QMutexLocker locked(&hook.mutex);
        refusing = hook.what;
        instead = hook.instead;
    }
    if (isWindowsRootList(named)) {
        // Signing on forbidden, whatever Windows asked for; and nobody's sign-on handed along.
        const DWORD forwarded = flags | CRYPT_NO_AUTH_RETRIEVAL;
        const PCRYPT_CREDENTIALS handedOn = nullptr;
        std::shared_ptr<Place> place;
        {
            const QMutexLocker locked(&hook.mutex);
            place = hook.place;
        }
        if (instead != nullptr) {
            const DWORD why = whyNoListOfRoots(place, [instead, at = named.toString(), forwarded]() -> DWORD {
                return (*instead)(at, forwarded, nullptr) ? ERROR_SUCCESS : static_cast<DWORD>(CRYPT_E_NOT_FOUND);
            });
            if (why != ERROR_SUCCESS) {
                SetLastError(why);
                return FALSE;
            }
            if (!(*instead)(named.toString(), forwarded, handedOn)) {
                failedAfterAll(*place, static_cast<DWORD>(CRYPT_E_NOT_FOUND));
            }
        } else if (const Fetcher windows = windowsOwnHttp().load(); windows != nullptr) {
            const DWORD why =
                whyNoListOfRoots(place, [windows, at = std::wstring(address), forwarded, timeoutMs]() -> DWORD {
                    return whyNothingCame(windows, at, forwarded, timeoutMs);
                });
            if (why != ERROR_SUCCESS) {
                SetLastError(why);
                return FALSE;
            }
            const BOOL fetched = windows(address, objectKind, forwarded, timeoutMs, object, freeObject, freeContext,
                                         async, handedOn, more);
            if (fetched == FALSE) {
                const DWORD itself = whyItFailed();
                failedAfterAll(*place, itself);
                SetLastError(itself);
            }
            return fetched;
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

void insteadOfWindows(std::function<bool(const QString& address, unsigned long flags, const void* credentials)> hook)
{
    Hook& one = theHook();
    const QMutexLocker locked(&one.mutex);
    one.instead =
        hook ? std::make_shared<std::function<bool(const QString&, unsigned long, const void*)>>(std::move(hook))
             : nullptr;
    one.place = std::make_shared<Place>();
    one.set.store(one.what != nullptr || one.instead != nullptr);
}

} // namespace fetches

} // namespace qkvm::core
