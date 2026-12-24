# Intel AMT in the desktop: design

Business PCs with Intel AMT as a family of their own. This round adds only this plan and a stand-in engine for the
tests. Every number below is the web's (`amt.py` and `amtserial.py` of web 0.4.0) unless it says otherwise. Revised
after the outside review of this design (rv030): its findings are named where they are taken in.

## 1. What the web does

**The wire.** WS-Management, SOAP 1.2 by POST to `/wsman`: port 16993 with TLS, 16992 plain. One answer is at most
128 KiB; an answer that starts as UTF-16, has a nought in its first bytes, or holds a DOCTYPE or an ENTITY is refused
before it is parsed. Lists come by Enumerate and Pull, 64 items a pull, 8 pulls at most: a list not at its end
(EndOfSequence) by then is unreadable, not what was read (T5). At most 64 items of a list are read: one that reaches 64
is handed on as those 64, end or not (030c-1-F4): the boot role read from such a list is unreadable (roleIn takes 64 as
perhaps cut), and the inventory's memory total is the sum of what was read, as the web's (a bank that says no
Capacity, an empty slot's, counts nothing; one that says it in a way that cannot be read leaves no total said:
1-F13). Every page of a list under the
nonce of its first; a page under another, or a Pull whose line fell after it went (it may have moved the engine's place,
so it is never sent again), begins the list again from Enumerate, once (T4, T5). OperationTimeout PT30S.

**The calls, and why.**

- Get `AMT_GeneralSettings`: the sign-in question (it needs the password, changes nothing), and the realm.
- `CIM_AssociatedPowerManagementService`: PowerState and the states offered now; the look's first read.
- `CIM_ComputerSystemPackage`: the PlatformGUID. The PC's number is `amt:` and 32 hex of SHA-256 of the lowercased
  GUID; fewer than 4 different characters count as none.
- Every ten minutes: `CIM_Chassis` (or `CIM_Card`), `CIM_Processor`, `CIM_PhysicalMemory`, `CIM_BIOSElement`,
  `CIM_SoftwareIdentity` and `AMT_BootCapabilities`.
- At the standard hold: control mode (`IPS_HostBasedSetupService`), the KVM's state (`CIM_KVMRedirectionSAP`: 2 a
  session open, 6 idle, 3 off; DestinationUnreachable: no KVM, vPro Essentials), `IPS_KVMRedirectionSettingData`
  (MEBx switch, consent policy, SessionTimeout), `IPS_OptInService.OptInRequired` (0, 1 KVM, 4294967295 all), the
  listener (`AMT_RedirectionService`).
- Writes: `RequestPowerStateChange`; to switch the KVM on, `RequestStateChange(2)` and a Put of the listener; for
  BIOS setup, a Put of `AMT_BootSettingData` and `CIM_BootService.SetBootConfigRole(1)`.

**Sign-in.** Digest by hand to RFC 7616: qop auth only; MD5, SHA-256 and their -sess forms; the challenge bounded and
checked by character; counts per nonce; one signed request at a time. Every sign-in has three outcomes:

*Over plain HTTP, a limit (the second security review of 0.3.0, 3-C1).* qop auth signs the method and `/wsman` alone,
never a question's body, and every question is a POST to `/wsman`; so whatever is on the way can hold back a signed
question and send any other under its nonce and count, as the card's account (often the engine's admin): power, boot
settings and `SetBootConfigRole`, and `AMT_AuthorizationService` (adding a user, changing the admin entry: a lasting
takeover of the engine and through it of the PC). The program hands out such questions unasked: a card's look whenever
it has gone stale (`freshMs`, 10 s, and the wall looks again), the sign-in, and the Stills view's session on 16994
every 5 minutes, whose RFB after its Digest runs in the clear, so a relay can type into the PC. The password itself
never travels (a weak one can be worked out from a Digest seen on the way). Nothing over plain HTTP can close this; the TLS port does. So every word of a plain card, of Add's
refusals and of a plain find says it: anything on the way can make the engine do whatever the card's account may
(switch the PC on or off, change how it starts, change the engine's own accounts), type into its screen while that
is open, and work out a weak password from what it sees; use the TLS port where the PC has one. The Import box's short
reason of such a row says the first of these: "Unencrypted (http): anything on the way can make its engine do whatever
its account may". `test_core_amt_device` pins it: a relay on the way puts a switch-off in
the place of a look's first signed Enumerate, headers kept, and the stand-in switches off with nothing pressed.

- *yes*: a SOAP answer, or the fault AccessDenied (let in, not allowed this);
- *no*: a 401 with a fresh challenge (stale=true is answered once and is no verdict);
- *neither*: a 5xx or 429 to the unsigned question, a 401 without a challenge, stale=true said a second time (T15), or
  an answer that is not SOAP to a signed one. Held back as an answer that came to nothing, never offered again at every
  look.

An unsigned question answered by anything but a Digest 401 gets no password at all. A no to a password the engine took
before is tried once more; refused again, it is the engine refusing this address (it does so on both ports after
failed sign-ins, another tool's included): nothing for 16 minutes, one last try 90 s later, and only then a verdict
on the password, waited out as every family's (1, 5, 15, 60 minutes). A hold is said as the engine refusing only while
that wait stands; one after it is said as its own (R9). A changed realm makes the next identity check strict. An engine
is known by its Server header or a realm `Digest:` and hex.

**Identity before a command.** A command is signed only under the nonce of the last identity answer, on the line and
in the realm that answer came on (R7); the reads that decide it come under that nonce too (at most three asked). A
read that watches for a switch-on or a power cut to be carried out is not bound so (it would cost an engine whose nonces
last three uses every confirmation), but one answered after a sign-in anew (a plain no to something signed, as from
another engine at the address in the same realm), on a new line or in another realm, is not taken, and identity is
asked again before the next (T14). One answered after a nonce said to have run out is taken: only a real engine can
say whether another engine at the address answers the old nonce so (step 6). A no
to such a command asks identity again, never signs in on its own; a command is sent again only after a 401. A lock held by each read of a look, and by a command from
its identity question to its answer: a command waits one read, never a whole look, and no look runs in between.

**Identity before a session (rv030 H1).** Before every screen session, still, console and KVM switch, the PC's number
is read afresh, and the session goes to the address that answer came from (not the name resolved again). A number
remembered and none said refuses (NO_NUMBER). A number that cannot be read at adding refuses the add. A card that knows no
number takes the first one read later (kept and written to the card), or goes by the engine's word where it gives none,
only where it is held to its engine's own certificate (TLS, known by the certificate it showed). Any other card that
knows none is sent nothing, signed or not, its looks included (R1); its card says why (another_machine) and what to
change: an account that may read the PC's number, or TLS with the engine's own certificate. Add and Edit refuse such a
card (invalid). The web takes the first number on any card (T24, the owner's choice of 2026-12-09). On the
redirection line, the engine's realm is compared with the identity's before the password goes.

**TLS or plain.** Typed without a port, both are asked, TLS first. Plain is taken only where the TLS port refuses a
bare connection (the desktop: only where `http://` was typed too, section 2, P1); a TLS port that is slow or fails its
handshake is "plain only": the person types the plain address to take it. (The desktop asks a TLS port whose line was
neither let in nor refused within its 4.5 s once more, with 9 s, where an engine answered at the plain port: Windows
says that a line is refused only after it has called again, which took 4.1 s on a loaded PC, P5. A search does the
same with its own 1.5 s, so that an engine heard only the plain way is listed at its plain address: L1.) Typed `https://`,
plain is never taken. The
certificate is pinned like any KVM's: the one its engine showed, unless Windows trusts the certificate shown for the
name, where nothing is pinned and the card is held to Windows' trust for its name (`knowByWhatItShowed`; C4). The
plain way is refused (`not_in_the_clear`, T27) where a card of the wall is
at the same host over TLS at the engine's TLS port, `http://` typed or not: that PC is not signed in to in the clear
beside it (its password itself never goes; what would is what its account may do there, and a weak password worked
out from what is seen on the way, 3-C1). A TLS card of the same
PC added under another host name, address or port is not matched by its host, and the plain way is taken there by the
rules above (N3); but once signed in, the PC's number makes the two one PC (`same_device`), and a PC has no card over
plain HTTP beside one over TLS: Keep both is not offered for such twins, its sentence says which way the card on the
wall is over, and a file's `keep_both` does not take one either (3-V1: the plain card's looks would hand a signed
question to anything on the way every few seconds for good). Two twins over TLS, or two over plain HTTP, may be kept
both as any. A TLS card that knows no number of its PC (its account may not read it) is told by no number: while the
wall has one, Add at an engine's own plain port typed, and an edit that moves a card there, ask the TLS port of that
host first what it shows, with no password, and sign in to nothing where that is the certificate such a card is known
by (3-C2; "may be the same PC": one certificate may be on several engines, T26). That costs the wait of a TLS port
that lets no line in, on such a wall alone; a TLS port that shows nothing in that time tells nothing, and the plain way
is taken. What stays open: a card that knows its number is told only after one sign-in over plain HTTP, as before; a
file asks nothing, so its plain card beside such a TLS card is taken; and so is a TLS card without a number that comes
second.

**Power.** Power on asks 2, power off 12, the long press 8, reset 10 (else 5); on, off and the toggle are refused while
the engine says a state between two, and a graceful off not offered is refused (never turned into 8); "already so" is
said; a reset of a PC that is off is refused. Reset and the long press go in a state between two, as on the web (T13).
ReturnValue 0 or 4096 is done, read from RequestPowerStateChange_OUTPUT in its service's namespace alone; an answer that
cannot be read (but a 4xx, which is a no: 030c-1-F3), another output, or a status other than 200 without a Fault element
is "may have been done" (T12; BIOS setup's role and Put, the KVM's switch and its listener's Put alike). The PC is
looked at again at 2, 4, 6, 8, 11 and 15 s, but only on (2) and off (8) are waited for, up to 25 s (rv030 H2; no read
begins after them, and one out then gets one spacing of reads more, T11): a real engine reads PowerState 2 all through a
reset, a cycle and a shutdown, so those are done when taken. A graceful off is "Shutting down" until the PC is seen off,
late after 180 s; meanwhile the engine offers no 8. Real engines neither offer nor do 8 and 5 while any redirection
session is open (ReturnValue 2): the web closes its own screen session and, where that session ended within 5 s,
re-reads the offer every 0.5 s for up to 5 s.

**Redirection.** Port 16995 beside 16993 and 16994 beside 16992, and no other. Start (KVMR, or "SOL "); the engine's
status (0 yes; 2 in use on older engines; newer ones reset the line, said as in use where EnabledState is 2, asked
again no sooner than a doubling hold up to 60 s); which sign-ins (4, Digest); Digest over the line, MD5 only, nc
00000002, over POST and `/RedirectionService`; accepted; then for the screen "go", up to 4 "recorded" bytes, and RFB.
8 s per answer, 30 s in all.

**RFB inside.** "RFB 004.000" as 3.8, None only, RGB565 only (32 bits a pixel resets the line), Raw and DesktopSize.
A bell before the first update, a size alone as the first answer; keys in the first 0.3 s dropped, so none goes for
0.5 s. A key that waits for the next session (up to 10 s) and lands after its holder lost the keyboard is let go
again (the web's rule 25). A session ends at SessionTimeout (no failure; the last
picture kept 20 s). One viewer at a time. No session to a PC that is off; one opened before a watched power-on shows
the whole start; "starting" only words a failure in the 90 s after a start.

**Serial console.** Built, read only, and not shown (its status says no console): a real PC wrote nothing on it.

**Consent.** In client control mode, or where consent is on, the engine shows a six-digit code on the PC for every
session; the web opens none there, and none where consent or the KVM's state is not known. Power and status go on.

**Views.** "stills" (default: a short session every standard hold, at first sight and after a power change),
"health" (none ever), "live" (held while shown).

**BIOS setup.** Identity, the power read under its nonce, the capability; refused where a destructive boot option is
armed; the Put with BIOS setup on and the rest at safe values; the role; power on or a reset; within 120 s; cleared
again where a step fails; "armed before" and "may have been done" said where they hold. A stop mid-way is logged.

## 2. What the desktop does the same, and what differently

The same on the wire, and every rule above. Differently, the tree's own way, and stricter where the review found
the web lenient:

- **Asking.** `DeviceAsker` (one connection, interface thread, never blocking) gets a Digest carrying mode: the driver
  makes Authorization per question; callers still cannot. Hashes by `QCryptographicHash`, TLS by Qt: no new dependency.
- **One address (H1).** Each identity answer's address gets an asker of its own, held to it by `DeviceAsker::onlyTo`
  before its first question, and the redirection `DeviceLine` goes to that address under the card's name for TLS.
  Both need building (section 9). A number first read later is noted by the driver and saved as `serverPlace` is.
  Add's sign-in, and an edit's with the password typed once its engine was asked, go to the address whose engine
  answered the walk, not to the name looked up again (T30; X5). A limit that stays: an edit that asks nothing first
  (section 8), and every later connection of the wall, look the name up anew; what holds them to the PC is the
  certificate its card is known by, or the PC's number. Over plain HTTP that number is read only once the Digest answer
  has gone: where a name gives two addresses, such a Digest answer may go to the other engine, which is then refused by
  its number (X5).
- **Power results (H2).** As the web: only 2 and 8 waited for; reset, cycle and graceful off said done when taken,
  and never "not carried out".
- **Parsing.** `QXmlStreamReader` after the refusals above, and an XML declaration naming any encoding but UTF-8 is
  refused too (the reader would decode it). Faults by subcode. A tag of more than 64 attributes is refused before the
  reader sees it, and so is a comment, a section of character data or an instruction after the declaration, which no
  engine's answer holds and whose quotes could hide a tag's attributes from that count (T8); a challenge longer than
  16 KiB, of more than 32 fields or a field name over 64 signs, before it is weighed; the first Digest challenge this
  program answers is taken (the outside review of AMT steps 1 to 4, M2, L12). A namespace is at most 256 signs and kept
  once for all the elements in it: one copied into each of 16,384 elements made some 2 GiB of a 128 KiB answer (T3).
  All of it runs on the interface thread, for every engine a discovery asks.
- **No password to what is no engine (M1 of that review).** Over TLS or plain, a Digest 401 whose Server header and
  realm do not say Intel AMT gets nothing of the password: at the first sign-in, and at every 401 after it, each judged
  whole whatever nonce it hands out; one that does not say so, or holds no challenge this answers, leaves none behind
  it, so the next sign-in asks without the password again (T2). Over plain HTTP whatever is signed goes only on the
  line the engine was asked on without the password (`beforeAPassword`, then `onItsLine`): where that line ended, the
  engine is asked without it on the new one first, once a question, and one in the realm the password was taken in is
  then asked the question with no sign-in counted (one question more per new line); a command bound to a nonce of the
  old line is not bound (T1), nor one bound before a new line or another realm that hands out the same nonce text
  again (R7: bound to the nonce, the line and the realm). Over TLS every new line shows the pinned certificate (or one Windows trusts for the
  name) before a byte goes, and Qt makes a new line after each 401 it leaves unanswered, so there the rule would only
  refuse every sign-in. The web signs in to any Digest 401.
  Step 6 found an engine that says "Connection: close" with every 401, to a question with or without the
  password, closes that line some 9 ms later, and takes its nonce on a new line: over plain HTTP the rule above left
  nothing to sign on, and such an engine could never be signed in to. So what answers a 401 follows it once
  (`DeviceAsker::Ask::anewToItsPeer`): where that 401's line ended with it or right after it, the sign-in or the signed
  question made with its challenge goes on a line made anew held to the very address that line reached
  (`DeviceLine::reached`, `DeviceLine::Where::at`) and its port, never to the name looked up again, and only right
  behind that 401 within the question it answers. What T1 protects stays: a Digest answer goes only to the address
  and port whose 401 said it is an engine and asked for it, right behind that 401, never to another address the name
  may give then; a 401 to it is the verdict as on a kept line (R3: a wrong password costs one try, a no to one taken
  before its one more), a non-engine's 401 there no verdict, and nothing more goes. (What it does not shut out: another
  listener taking that very address and port in the moment between the 401 and the new line.) A command,
  and a question asked later on a challenge kept from before, still find no line made anew and ask without the
  password first. The redirection port's Digest (16994/16995) is asked and answered within its one TCP line by its
  protocol: nothing of it rides on another line, so it has no such gap.
- **Unreadable is not none (M3).** A destructive boot flag present but unreadable refuses BIOS setup; an offer list
  present but unreadable (no number, a record, or past the first 256 properties) refuses the command; unknown consent,
  KVM state or control mode opens no session. Nothing is sent in each case. A PlatformGUID said but not as one text of
  32 hex digits (twice, as a record, another shape, past what is read) is neither none nor a number: no card is added
  or bound on it, and nothing is sent to it (M3 of the outside review of AMT steps 1 to 4). Nor is one read out of a
  text that is not as written (cut short, or cleaned of signs that print nothing), out of an instance not read whole,
  or beside another instance of the listing that says another number or none (T6); two that say the same say it.
  Which of several a real engine would mean is step 6's question. Absent, empty or noughts
  is none; so is AMI's placeholder UUID in either byte order, as SPEC section 8 has it for a server's controller (T9:
  boards whose maker left it in would all be one PC); a fault saying the account may not read it is none, as on the
  web. None binds only a card held to its engine's own certificate; any other card with none is sent nothing, and not
  added or saved (T24, R1).
- **Plain only where typed (P1, the owner's decision of 2026-12-11).** Add takes the plain port only where `http://`
  was typed (`kvm::engineWayOf`). Typed with nothing before it, a host whose engine answers only plain is refused also
  where nothing listens on its TLS port, where the web takes it: "plain_only", "Nothing answers over TLS at this
  address, but an Intel AMT machine answers over plain HTTP. Over plain HTTP, anything on the way can make its engine
  do whatever its account may (switch the PC on or off, change how it starts, change the engine's own accounts), type
  into its screen while that is open, and work out a weak password from what it sees. To add it that way, type
  http://..." (section 2's limit, 3-C1), and
  nothing of the password goes. Edit asks only the address typed, at its engine's port
  of its way (`https://` where none was typed), and a file brings a card at the address it names: neither chooses the
  plain way by itself.
- **Pacing (M2).** Marks as `SignInPacing::what` makes them (road, address, user, password), on the road `login`
  for both ports, as the web's one mark. "Refusing this address" is a `later` wait; "taken before" and "last try" live in memory beside the pacing, as
  the web keeps them, so the pacing file keeps its version and 0.2.1 still reads it (a test proves it).
- **Order (M7).** A command chain goes before queued look reads and holds the asker's queue from its identity
  question to its answer; a look gives way between its reads.
- **Screen.** A plain C++ `amt/` library beside `rfb/` and `bmc/`, without input or output, does the handshake and
  is fuzzed. `RfbScreen` runs over a raw `DeviceLine` and feeds it before `RfbReader` (RGB565, Raw and DesktopSize,
  the 4.0 greeting, None only); `inputAfterMs` 500.
- **Power and BIOS setup** follow `redfish_device` and `redfish_setup`: the same verbs, card states and words.
  BIOS setup is `core/src/amt_setup.cpp` (step 7). Where the plan left a choice open it does as the web: what the
  engine offers (`AMT_BootCapabilities`) is read with what the PC is, every ten minutes, and the card offers the start
  only where it says BIOSSetup true (an answer that did not come keeps what was known and fails no look, and is
  asked again ten minutes later, with the rest); the role's and the power command's refusals are the web's words;
  which PC answers is asked again at most three times for each change, and for each bound read; and a driver let go
  of mid-way (a quit, its card changed) tells nobody, as the wall answers whoever waits, and logs it, its note saying
  the rest. Where it does more than the web: a BIOSSetup in the boot settings that cannot be read refuses the press
  before anything is sent, as an unreadable destructive flag does (neither "armed before" nor "not armed" could be
  taken for it); whether the BIOS setup boot is still the next boot's is the role's to say (`CIM_ElementSettingData`
  of the boot configuration toward the PC, its IsNext: 1 or 3 next, 2 not; read past the settings of every other kind
  that class lists, however many, within its 8 pulls: W4), never BIOSSetup's alone, which a real
  engine leaves on after the boot that used the role (step 6, amt7 L3): where BIOSSetup reads on, the press reads the
  role (armed before only where it is next; a role that cannot be read refuses the press as above), and so does a look
  while a note stands (a role read not next lets the note go, one that cannot be read lets none go); the boot settings
  are read once more, bound, right before the power command, and a destructive
  option armed or unreadable then sends no power command, leaves the BIOS setup boot armed (the clearing's Put would
  write over that option) and says so (L2 of the review of step 7), and is named first also where BIOSSetup reads off
  then (a tool that arms one writes the whole boot settings, BIOSSetup off with it as often as not: that is said, and
  the note goes; L2); and no read, change, or question of which PC
  answers asked again for either begins after the
  press's 120 s from the press (one out is waited for, never cut; past them before the Put, nothing is sent and the
  press says the engine took longer), while the clearing that may follow has 60 s of its own (`setupClearWithinMs`)
  from its start, past which it begins nothing more and the press says the boot may be left armed. The note's doubt
  covers both, and the answer's wait after them.
- **The family.** "amt" joins `namesAFamily`, the settings, the exchange, `LocalWall::driverFor`, adding and probing
  (Server header or realm; the plain-or-TLS rule above), and discovery (16993, 16992).
- **The window.** Cards, menus, views and BIOS setup already exist for AMT PCs shown through a qKVM server.
- **Console (M4), new.** Not in 0.3.0 (section 7). Had the owner said yes: read only, under the screen's rules
  (identity, consent known off), and closed before 8 and 5 as the screen is.
- **Consent (M5), new.** Not in 0.3.0 (section 7): only the web's refusal. Had the owner said yes, after a real engine
  was seen doing it: in a live window, `StartOptIn`, the six digits typed, `SendOptInCode`, `CancelOptIn` when it
  closes. Its timeouts are read from the engine (`OptInCodeTimeout`, `OptInPolicyTimeout`), wrong codes are bounded
  (three, then cancelled), and BIOS setup under consent "all" waits for what a real engine does.

## 3. What it stores

By SPEC.md section 11. The card: `kind` "amt"; `address` `https://host:16993` (or `http://host:16992`, said on the
card), as `kvm::addressFrom` writes it; `user`; `known_by_certificate`, `certificate`, `certificate_pem`; `number`
and `machine` as `amt:` and 32 hex (passes `isAnIdent`); and `amt_view`, written only where not "stills". An
`amt_view` of a value this build does not know keeps the entry as it stands. The password is `kvm:<id>`. No new file.

**0.2.1 and an AMT card.** "amt" is no family it names, so it keeps the entry as it stands (an 8-hex id, at most
64 KiB), writes it back, counts it, never reuses its id, and never forgets its credential record. `test_local_wall`
keeps a kind "amt" card at an https address with its record; round 2 adds a fixture holding a card exactly as stored.

**The BIOS setup note (step 7).** A PC's record in `settings.json.setup-overrides` is the server boards' own, its
`machine` the PC's `amt:` number: no new field and no new version. 0.2.1 keeps it as it stands: it finds it by its
address, tells nothing of it at a start (it tells of its servers' cards alone), and prunes nothing while an AMT card
is on its wall, as such a card leaves its list not read whole (`test_local_wall_amt`, the fixture
`core/tests/data/amt/setup-overrides.json`). At 9e4f2a795 `setup_overrides.cpp` is 0.2.1's, and was run there: it reads
the record whole, keeps it, writes it back as it was, and tells nothing of it at a start. `settings.cpp` there is
0.3.0's, which knows AMT: that 0.2.1's leaves its list not read whole with such a card, so that `prune` takes nothing,
was read in 0.2.1's `settings.cpp` (lines 604 to 607, listWhole false for an entry of another family), and stood in
for in the test, not run.

## 4. Threads and stalls

0.2.1's lesson y5.1: removing a card while a picture read of it was stalled froze the window. Here:

- Nothing on the interface thread waits on the engine; the redirection line has its own thread.
- The wall refuses to remove a busy card. A look, a still or a session is dropped on removal, a window's close or a
  quit, without waiting. A command that went out is never aborted: its answer is waited for, bounded. A BIOS setup
  is noted in the server boards' record (`SetupOverrides`) before its Put goes, so a quit or a crash mid-way is told
  at the next start, on the card and as a notice, until a look reads that it is not the next boot's: BIOSSetup off,
  or its role not next (section 9).
- Bounds: 30 s a call, 8 s a redirection answer, 30 s a handshake, 120 s a BIOS setup's press (no read or change
  begins after them), then 60 s its clearing's (the same, from the clearing's start).

## 5. Round 2's plan

Each step lands with tests on the stand-in, red first. Review stop rule: one outside review per step, one recheck;
a third round is reported as not converging, not run. Estimates in builder-days, each flake adding half a day.

| Step | What | Stand-in faults (its names) | Days |
|---|---|---|---|
| 1 | Family, storage, a fixture as stored, `amt_view` | none | 0.5 to 1 |
| 2 | WS-Man, Digest's three outcomes, pacing in memory, parser refusals | wrong password, `staleOnce`, `forgetsWithoutSaying`, `cutIn`, `strictNc`, `nonceUses`, `blockAfter`, `bareNoes`, `unsignedStatus`, `basicOnly`, no Server header, a realm change, `algorithm`, every `Odd` (refused after sign-in included), stall, slow, dropped line, another certificate | 2 to 3 |
| 3 | Power and status, identity binding, order | `someoneElse`, `resetSays` and `resetTakesMs`, barred offers, `gracefulTakesMs`, `returns`, `drops` (taken, not done), `powerTakesMs`, a lost answer, `newLease` (in another realm or the same), no number, `pullsPerList`, `sayInstead`, `reshaped`, `saidLast` | 2 to 3 |
| 4 | Adding, editing, discovery, plain or TLS | not an engine, TLS refused or failing its handshake, no number | 1 to 1.5 |
| 5 | Screen and views, KVM switch | `newLease` and `redirectionRealm` before a session, `Where` (another PC under the name), each handshake step stalled, late or cut, `secondSession`, `startingForMs`, `takesBits`, `sessionLastsMs`, `recorded`, `withoutConsentStatus`, `putFails`, removal mid-read | 3 to 4 |
| 6 | Real engine, with the owner's leave: TLS from Qt, nonce lifetime, the power words, a session, BIOSSetup after the boot (read off, or not) | none | 0.5 |
| 7 | BIOS setup | `secureEraseArmed`, `sayInstead`, `reshaped` and `saidLast` on a flag (by name, or in one class alone), a Put refused, `bootClearFails`, `roleReturns` (a start uses the role up, where it was taken, and leaves BIOSSetup as Put, as a real engine did), `eraseArmedMeanwhile`, a lost answer, slow answers, `newLease` and `takeTheAddress` at each step (in another realm or the same), `nonceUses`, `staleOnce`, `afterEach`, a quit mid-way | 1.5 to 2 |
| 8 | Console: not in 0.3.0 (section 7, 2) | none | none |
| 9 | Consent: not in 0.3.0 (section 7, 1). Only its refusal stays, with step 5: no session where the code would be asked, and the card says that consent is on and how to turn it off, in the web's words | `withoutConsentStatus` (step 5's) | none |

The window's parts come with steps 3 and 5: about 1.5 more. Each step's review and recheck, with their fixes, add
half a day to a day. In all 16 to 24 builder-days.

## 6. The stand-in

`core/tests/amt_by_hand.h`: the calls above on a loopback port (TLS or plain) with Digest, and the redirection port
two above it, a seam of the tests only (the program knows 16995 and 16994 alone); a record of every power change,
boot setting and consent step; and the faults of section 5. `test_core_amt_by_hand` proves each.

## 7. Questions for the owner, answered

The owner's answers of 2026-12-08:

1. **Consent.** As the web: no code is asked for or typed. Where a session would need the code, none opens, and the
   card says plainly that consent is on and how to turn it off (step 9).
2. **Console.** Not in 0.3.0, as the web shows none (step 8).
3. **BIOS setup record.** Decided by the coordinator: the server boards' record, not the web's log line alone.
4. **Plain port.** 16992 and 16994 are allowed, the card saying that the connection is unencrypted, as the web; and
   since the second security review of 0.3.0, what that gives away (section 2's limit, 3-C1), and never beside a card
   of the same PC over TLS (3-V1).
5. **Default view.** "stills", as the web.
6. **Real engine.** The owner's new test PCs, once they arrive (step 6). Until then everything runs on the stand-in.

## 8. Low findings not taken

rv030's L1 to L3 are in sections 1, 2 and 6. Of the outside review of AMT steps 1 to 4:

- **L7, in part.** `fuzz_amt` (core/fuzz/fuzz_amt.h) reads every input as a 401's challenge and as an answer, as the
  driver reads both, each read held to a time of its own and to its readers' bounds; its seeds are the stand-in's
  answers. It runs only in the fuzz preset, which the build VMs do not offer: `test_core_amt_fuzz` runs the same
  harness over answers and challenges made by chance and damaged, in every build. Its own long run is still to come.
- **L8.** A plain engine's card says "http://" as every family's and the web's do; no "Unencrypted" tag on it.
- **L9, done in 0.3.0.** A file carries a PC as the web's does: its number as `machine` and `ident`, its user, its
  certificate, `amt_view` (written for every PC, as the web writes it; none or null read as "stills"), and in a sealed
  file its password; one at 443 or 80 is written with its port, which a url without one would put at 16993 or 16992.
  A file's entry is read by the web's rules (a view of no such word is left out; so is a machine of no PC's shape,
  where the web takes any number a driver gives) and taken by Add's (T24): one that would know no number for its PC and
  not be held to its engine's own certificate is refused, in words of its own (the file names no number for it, and
  nothing was asked: X3); one over plain HTTP at a host where the wall, or the same file before it or after it, has a
  card over TLS at the engine's TLS port is refused before anything of it is kept (`not_in_the_clear`, T27 as Add holds
  it: X2), and the one over TLS of a file that holds both is taken, where nothing refuses it itself. A file's entry
  over TLS that is refused itself (T24, a duplicate, a full wall) or not chosen still keeps its plain one out, on the
  strict side, where nothing is asked and no password goes anywhere: counting only the entries over TLS that are taken
  would need the whole file settled first, as a plain one taken changes the duplicates, the twins and the room of those
  after it. Its words say what is so either way: use it over TLS, or add the plain one by hand once the wall has no
  card of it over TLS (N2). Duplicates are judged by address and by the PC's number as every family's are; nothing is
  sent to the PC at import.
- **X5, in part.** An edit's sign-in that nothing was asked before (another user, or a password typed where the card
  is), and any with the kept password (`LocalWall::signerIn`, onto a JetKVM's own HTTPS too), goes by the name.
- **L11.** After a no to a command, which PC answers is asked again and its power is not read again, as on the web:
  identity, both reads of power and the command would not fit under one nonce of an engine whose nonces last three
  uses, which would then never be sent one.

Of the review of step 7:

- **L2, in part.** The destructive boot options are read again, bound, right before the power command (section 2;
  `anEraseArmedBeforeThePowerCommandStopsIt`, `eraseArmedMeanwhile` with the role taken). A Put sent again after
  which PC answers was asked anew is still the one made of the first read, so it writes those options false: another
  tool that arms an erase in the second between that read and that Put has it written over, as on the web. Reading
  them again before each Put sent again would cost an engine whose nonces last three uses the Put.

## 9. Left from the verify

Four findings were closed only in part; each is a build item of round 2 with its test.

1. **H1, before step 3.** `DeviceAsker::onlyTo` refuses loudly (an error the driver must handle, never a silent
   false) on an asker that has asked; the driver makes a new asker per identity address. `DeviceLine::Where` gets a
   fixed address to connect to while TLS, SNI and the pin stay held to the card's name. Tests: `onlyTo` after a
   question refuses and nothing goes; a stand-in at `::1` under "localhost" beside another PC at 127.0.0.1 (`Where`)
   gets no session, password or key meant for the other; the line connects to the given address and refuses a
   certificate for another name.
2. **M2, before step 2's pacing lands.** The road is `login`, which `SignInPacing::forget` already walks, so typing
   the password clears the waits of both ports; `LocalWall::forgetSignInsAt` also clears the AMT pacing when a card
   is removed. Tests: a refusal on the redirection port waits the WS-Man question too; typing the password lifts it;
   removing the card forgets it.
3. **M8, with step 7.** A BIOS setup is noted in `SetupOverrides` before its Put goes, kept until the clearing reads
   BIOSSetup off, or a look reads that the boot is not the next one (BIOSSetup off, or its role not next: a real engine
   leaves BIOSSetup on after the boot, step 6), at or after `doubtUntil`, and told at the next start on the card and as
   a notice, as for a server board. Tests: a quit between the Put and the power step leaves the note and the next start tells it;
   a look that reads it off lets it go; 0.2.1 reading a file with an AMT note keeps it and tells nothing wrong.
   Built with step 7: `test_core_amt_setup` (`aQuitMidwayLeavesTheNoteUntilALookReadsItOff`, and the note of each
   fault's case) and `test_local_wall_amt` (`aPcsSetupNoteIsKeptAsItWasStored`). A look reads BIOSSetup, and the role where
   BIOSSetup is on, only while a note stands for its PC; removing the card forgets the note, as a server board's.
4. **M9.** The stand-in is in this round's commits; every fault of section 5 is one of its switches by that name, each
   proven in `test_core_amt_by_hand`; review time is in the estimates.
