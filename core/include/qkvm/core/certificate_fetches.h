#pragma once

#include <QString>
#include <QStringView>

#include <functional>

// What Windows fetches from inside this program for a certificate it is shown (the second security review of 0.3.0,
// 2-C1).
//
// On every line over TLS (Windows' own, tls.h) Windows builds the chain of the certificate the far end shows, on the
// thread that speaks that line's TLS and before the program's own look at it: on a line known by its certificate
// alone as well, and at the first look at an address nothing is known about (Find devices, a probe). Where that
// certificate names where its signer is to be had (its AIA: an http, ldap or file address) and the far end did not
// send the signer, Windows fetched it from there, from inside this program and through Windows' proxy. Measured: at an
// http address of this PC's own that asks who fetches (401, Negotiate and NTLM), it signed on there as the person at
// the PC (NTLM); at the PC's address on its network, and at a name with no dot, it did not; at an ldap address it
// searched, and did not bind. So a device chose an address this PC sent a request to, with the person's sign-on where
// it was asked for. And of a chain to a root this PC trusts, Windows fetched the revocation list and the OCSP answer
// the certificate names the same way, and signed on at either where it was asked to.
//
// refuseCertificateFetches puts a fetcher of the program's own before Windows' own, for the whole process, for every
// kind of address Windows has a fetcher of (http, https, ldap and file: measured, it has none other): it fetches
// nothing, and Windows' chain stops at the last certificate the far end sent. So:
// - a device or a qKVM server known by its certificate is let in by that, as before (kvm::objectedTo);
// - one known by Windows' word whose chain, as sent, stops short of a root this PC has is refused, and said so
//   (kvm::Objected::ChainNotSent): it is to send its whole chain, or be known by its certificate;
// - a revocation list or an OCSP answer a chain names is not fetched either (measured: Windows asks this fetcher for
//   both); Windows then says it could not learn whether the certificate was revoked, which Qt passes over, so one
//   revoked since is let in on Windows' word unless Windows has the answer kept from before. The program asks for the
//   list itself, on a thread that no line waits for, and refuses what it names (certificate_revocation.h).
// One kind of address alone goes on to Windows' own fetcher, with signing on forbidden there
// (CRYPT_NO_AUTH_RETRIEVAL): Windows' list of roots at Microsoft's fixed address (isWindowsRootList), from where
// Windows takes a root that it trusts and does not have yet. And only where that place answers, which is asked first on
// a thread of its own and waited for rootListWithinMs at most. Windows asks there while the thread that speaks a line's
// TLS waits, where its own record of the list is some days old, and its fetcher keeps to no time while it looks up the
// name: on a network without the internet, whose gateway takes everything and answers nothing, it was about it for 5 to
// 12 s (measured, 2026-12-22; given two seconds, for 5 to 7 still), and a KVM (4.5 s, kvm_times.h) or a server (ten,
// ServerLines) right there was said not to be reached. Without the list Windows goes by what it has.
//
// Once for the process, at its first call, from any thread: at the program's start, before any line is made (main),
// and in useWindowsOwnTls, which whatever speaks TLS calls first. False where the fetcher could not be put before
// Windows' own: useWindowsOwnTls then says false too, and nothing is spoken to over HTTPS.
namespace qkvm::core {

bool refuseCertificateFetches();

// How long a line waits at most to learn whether the place of Windows' list of roots answers: less than the shortest
// time a line is given for the whole of its beginning, a search's (1.5 s, Discovery::searchPace).
inline constexpr int rootListWithinMs = 1'000;

// Whether an address is one of the files Windows asks for in its list of roots at Microsoft's fixed address
// (http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en/, its letters in either case): its three
// lists (authrootstl.cab, disallowedcertstl.cab, pinrulesstl.cab) and a root of it, named by its SHA-1 in 40 hex
// digits with ".crt" after them. These are the names Windows' library of certificates (crypt32) carries for that
// folder, and the only ones Windows' own record of what it fetched there names (its cache, read on a test PC, 2-C1).
// The one kind refuseCertificateFetches lets go on, to Windows' own fetcher, with signing on forbidden. Nothing in
// front of that address, nor any other place, scheme or port, nor any other name in that folder, nor anything after
// one of these names.
bool isWindowsRootList(QStringView address);

namespace fetches {

// For a test: said on the thread Windows asks on, with the address, for each fetch the program's fetcher refuses,
// before it refuses it, for as long as the hook takes. So a test can hold that thread there, as Windows held it while
// it waited on an address that did not answer, and see what holds and what goes on. Set none to take it away.
void whileRefusing(std::function<void(const QString& address)> hook);
// For a test: stands in for Windows' own fetcher where an address of Windows' list of roots goes on, and is handed
// what Windows' own would be: the address, the flags (CRYPT_NO_AUTH_RETRIEVAL among them) and the sign-on handed
// along (none). It says whether the place answers: called first for that, on a thread of its own, and where it does,
// again for what Windows asked (false there: it failed after all). Nothing is fetched then, and the asking is refused.
// What is known of the place is forgotten as one is set. Set none to take it away.
void insteadOfWindows(std::function<bool(const QString& address, unsigned long flags, const void* credentials)> hook);

} // namespace fetches

} // namespace qkvm::core
