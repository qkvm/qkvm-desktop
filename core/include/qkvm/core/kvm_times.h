#pragma once

// How long a KVM is given, by whoever speaks to one: the driver that signs in to it (KvmdDevice)
// and the asking of what answers at its address, which goes before every sign-in (KvmProbe). One
// place for both, so that the two cannot come apart again: an asking that had less time than the
// driver said "nothing answers" of a KVM the driver would have reached (one behind a VPN or a
// relay, or one that is busy, lets a line in after two to four seconds), and since nothing is
// signed in to that was not asked first, that KVM was never on the wall.
namespace qkvm::core::kvm {

// To be let in at all. A KVM that is not there takes Windows far longer to give up on.
inline constexpr int letInWithinMs = 4500;
// The longest nothing may come while an answer is waited for.
inline constexpr int quietMs = 8000;
// And how much longer than those two together a whole answer may take.
inline constexpr int transferMs = 24'000;
// A two-factor code that somebody typed: until what came of it is told, from its first question to the KVM on, whatever
// the KVM does with them; and how much of that the question before the code may take, whether the KVM can take one now.
// (The web's CODE_WITHIN and CODE_ASKED_WITHIN. A code is good for a minute and a half at the most: one that waited
// longer behind a slow answer would go too old, be refused, and count.)
inline constexpr int codeWithinMs = 25'000;
inline constexpr int codeAskedWithinMs = 10'000;
// How long a PC's engine's TLS port is given to let a line in when it is asked once more, by an adding (P5) and by a
// search (L1): where its plain port answered as an engine, and its TLS port's line was neither let in nor refused
// within the first let-in. Windows says that a line is refused only after it has called again, which took 2 s on one PC
// and 4.1 s on a loaded one, near an adding's 4.5 s and past a search's 1.5 s: about twice that. Nowhere else: an
// address where no engine answers is not kept waiting the longer.
inline constexpr int tlsRefusedWithinMs = 9000;

} // namespace qkvm::core::kvm
