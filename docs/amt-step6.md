# Step 6: the program's AMT code against a real engine

Step 6 of the AMT plan (amt-design.md section 5) is the first meeting of the program's AMT code with a real PC's
Intel AMT engine. The kit for it is the test program `test_core_amt_real` (`core/tests/test_amt_real.cpp`). Pointed
at a PC, it runs the program's own code against that PC's engine and writes down what the engine does, item by item,
with what each result means for the code. Without a PC named, its real case is skipped. Its proofs against the
stand-in engine (`core/tests/amt_by_hand.h`) run in every build: every read runs, the trace holds no secret, nothing
is done that was not named, and each act sends its one command.

What the kit holds to:

- The account comes from a Windows Credential Manager record that the owner makes. The kit never takes a password on
  its command line or from the environment. It never writes or prints the password, a Digest answer, a cnonce, a
  nonce or an opaque.
- It reads only, unless one act is named. A run does one act at the most, and before it only reads.
- Over TLS nothing signed goes until the certificate's fingerprint is given (`QKVM_AMT_REAL_PIN`), and every line of
  the kit's own is held to it, as the program holds a card's.
- A refused password stops everything signed for the rest of the run. No run sends more than one wrong password.
- Nothing goes with the password where what answers does not say it is an engine (its Server header or its realm).

## 1. The account record

On the PC that runs the kit, as the Windows account that runs it:

```
cmdkey /generic:qkvm-amt-trial/<address> /user:<the engine's account> /pass
```

`<address>` is the PC's address or name exactly as `QKVM_AMT_REAL` will say it. With `/pass` and no value after it,
cmdkey asks for the password and nothing of it is shown. To take the record away after step 6:

```
cmdkey /delete:qkvm-amt-trial/<address>
```

Without the record a run still reads what needs no account (the TLS ports, the plain ports, the probe, the
challenge), and says how to make the record.

## 2. Running it

The environment:

| Name | Says |
|---|---|
| `QKVM_AMT_REAL` | The PC's address or name alone, with no scheme, port or path. Required. |
| `QKVM_AMT_REAL_PIN` | The SHA-256 of the engine's certificate at 16993, as 64 hex digits (colons allowed). Needed for anything signed over TLS. |
| `QKVM_AMT_REAL_PLAIN` | `1`: signed questions go over plain HTTP at 16992 instead of TLS. |
| `QKVM_AMT_REAL_ACT` | One act, by its name (section 4). None: reads only. |
| `QKVM_AMT_REAL_TRACE` | Where the trace folders go. Default: the user's temporary folder, `qkvm-amt-real`. |

Run the real case alone from the build's folder, with Qt's and FFmpeg's `bin` folders on PATH as CTest puts them:

```
bin\test_core_amt_real.exe aRealEngine
```

Or with the stand-in proofs as well, under CTest (900 s at the most):

```
ctest --test-dir <build folder> -R "^test_core_amt_real$" -V
```

Where a PC is named, the program gives Qt Test's test functions an hour instead of its usual five minutes, unless
`QTEST_FUNCTION_TIMEOUT` says otherwise: a start into BIOS setup is watched up to five minutes after its press.

The order of the runs:

1. Reads with no pin. The TLS ports are shown and nothing is signed. Check the fingerprint `tls.16993` shows against
   the engine's own certificate, as a card's is checked when it is added.
2. Reads with `QKVM_AMT_REAL_PIN` set to it (or with `QKVM_AMT_REAL_PLAIN=1` for the plain port).
3. Each act in a run of its own. Suggested: `session`, `kvm_on` (only where the KVM is switched off), `power_off`,
   `power_on`, `power_cut`, `power_on` again, `reset`, `bios_setup`, and `wrong_password` last, as an engine may hold
   the address for a while after a wrong password. `bios_setup` leaves the PC in its BIOS setup: leave it at the PC.

Every run ends with its findings printed and the folder named.

## 3. The trace

Each run writes a folder of its own, `<root>\<yyyyMMdd-HHmmss in UTC>-<reads or the act>`:

- `trace.log`: every question the kit asked by hand and its answer, whole, with the time and the line it went on, and
  the program's own log lines of the run.
- `findings.txt`: one line an item, `item: what was seen | what it means for the code`.

In a header, each nonce, cnonce, Digest answer, opaque and next nonce is written as `#` and the first 8 hex digits of
its SHA-256, so that the same one can be followed from line to line and none can be read. Behind that, every secret
the kit knows (the password, and each of those values it saw) is looked for in each line before it is written, and
written as its tag where it is found. How often that happened is printed at the end, and is 0 where the first rule
held. The account's name is in the trace (`username="..."`), and so are the PC's names and number: keep the folder
with the owner's private notes, never in a repository.

The questions the program's own classes ask (the probe, the identity, the look, the acts) are not in `trace.log`,
except for what the program logs of them. The kit sees their outcome, and reads the engine by hand before and after.

## 4. The step 6 list

Reads, in the order a run asks them:

| Item | How the kit answers it | What the result means for the code |
|---|---|---|
| `tls.16993` | A TLS handshake by Qt (Windows' own TLS) that asks for the certificate without judging it: protocol, cipher, subject, issuer, self-signed or not, chain, expiry, SHA-256. | A handshake: sessions over TLS from Qt are possible (amt5). None: every TLS line of the program fails there, and the reason is the place to look. The SHA-256 is what a card is known by. |
| `tls.16995` | The same at the redirection port, and whether it shows 16993's certificate. | The same: the screen's line is held to the card's certificate. Another: no session opens over TLS until the code holds 16995 to its own. |
| `plain.16992`, `plain.16994` | A TCP connection, nothing said. | Open: the plain way can be offered (said unencrypted on the card). Closed: TLS only. |
| `probe.16993`, `probe.16992` | `KvmProbe::askForAnEngine`, as adding asks. | `Amt`: adding finds this engine. Anything else: `amt::looksLikeAnEngine` misses its Server header or realm, and adding would refuse it. |
| `challenge` | A question without the password on a line of the kit's own. | Realm, algorithm, opaque and Server as this engine says them; whether `challengeFrom` and `looksLikeAnEngine` take them. |
| `line.after-unsigned-401` | Whether the engine closes that line after its 401, and whether it said so (R4). | Closed: every sign-in over plain HTTP takes the program's new-line path. Kept: its usual path. |
| `general` | A signed Get of AMT_GeneralSettings, what a sign-in asks. | Taken: the account signs in as the program signs. |
| `identity` | CIM_ComputerSystemPackage listed, PlatformGUID read by `amt::numberSaid`. | A number: cards bind to it (R1). None or unreadable: what M3, T24 and R1 say of such a PC. |
| `identity.program` | `AmtIdentity`, as adding asks. | What adding shows; its number is the one read by hand, or the difference is a finding. |
| `power` | PowerState and AvailableRequestedPowerStates. | Which of the program's words this engine takes: on 2, off 12, the long press 8, reset 10 (else 5). One not offered is refused. |
| `bios.offer` | AMT_BootCapabilities.BIOSSetup. | The card offers a start into BIOS setup only where it is true. |
| `bios.settings` | AMT_BootSettingData: what is true now, and the destructive options armed or unreadable. | Any armed or unreadable: the press refuses (M1). A real engine leaves BIOSSetup as last Put after a start (step 6): whether it is the next boot's is `bios.role`'s. |
| `bios.put` | The names the program's Put would carry (`amt::bootSettingsPutOf`) against the names read. | Names said and not carried. Whether the engine takes the Put is the `bios_setup` act's to see (amt7). |
| `bios.role` | CIM_ElementSettingData listed: each instance of the boot configuration (CIM_BootConfigSetting) or of the boot service, by its two ends, with IsDefault, IsCurrent and IsNext (DSP1012: 1 next, 2 not next, 3 next for single use); how many others. | What says whether the boot settings are the next boot's (the role, SetBootConfigRole): next after a press, not next after the start (L3: a real engine said 3 after the press and 2 after the start, BIOSSetup true throughout; the program goes by the role, never by BIOSSetup alone). Also read in `act.before` and in the `bios_setup` act's watch. |
| `bios.config` | CIM_BootConfigSetting listed, each instance whole. | The boot configuration the role names, and what else it says of the next boot. |
| `kvm.listener` | AMT_RedirectionService: ListenerEnabled. | Off: the redirection ports do not answer, and `kvm_on` Puts it on. |
| `kvm.sap` | CIM_KVMRedirectionSAP: EnabledState. | 6: a session may open. 2: another viewer has it. 3: switched off. Anything else: no session opens. |
| `kvm.settings` | IPS_KVMRedirectionSettingData. | EnabledByMEBx false: off in MEBx, which only somebody at the PC changes. |
| `session-timeout` | Its SessionTimeout. | Minutes after which the engine ends a session, which the program bridges with the last picture. |
| `control-mode` | IPS_HostBasedSetupService: CurrentControlMode. | 1, client control: consent for every session. 2, admin control: as its setting says. |
| `consent` | IPS_OptInService: OptInRequired, OptInState and the rest. | Needed: the program opens no session and says how to turn it off (step 9). |
| `nonce.uses` | On a new line (a real engine let a question without the password in on a line it took a signed one on), a fresh nonce, then signed questions under it (on another new line where its 401 said the engine closes its line, as a real one did some 9 ms after it: the program sends nothing more on such a line) until the engine refuses it, 64 at the most, and the 401 that ends it. | 3 or more: a command's three questions fit under one nonce (L11, amt7). Fewer: they do not, and the code must change. Stale, or a plain 401 (N2). |
| `line.after-401-to-a-used-nonce` | Whether the engine closes its line after that 401 (R3, for a nonce run out). | Closed: the program's next try goes on a new line. Kept: on the same. |
| `nonce.across-lines` | Over TLS, the nonce in hand on a new line. | Taken: nothing more. Refused: each new line costs one 401 more. |
| `listing` | CIM_SoftwareIdentity listed one instance a page, the nonce left to change between pages, the listing's context asked again after each change (N6). | Taken after each change: going on under a new nonce while the context stands, N6's suggested fix, is safe. Not taken: the restart stays. |
| `look` | `AmtDevice` in the view "health", one look. | What the card says of the PC. |
| `r26` | Every answer the kit read, for a comment, character data or an instruction after its declaration (R26). | None: the reader's refusal of them (T8) costs nothing. Any: the program refuses that answer, and must change. |
| `signed` | Whether the account was taken, or refused once. | Refused: check the record; nothing more was signed in that run. |

Acts, one a run, each through the program's own driver with the PC read by hand before (`act.before`):

| `QKVM_AMT_REAL_ACT` | How the kit does it | What the result means for the code |
|---|---|---|
| `power_on` | The driver's `power_on`, then PowerState watched up to 90 s (`act.power_on.seen`). | The driver's words, and how long the PC takes to read on. |
| `power_off` | The driver's `power_off` (graceful, 12), then PowerState watched up to 240 s. | How long a graceful off takes, against the 180 s after which the card says it is late. |
| `power_cut` | The driver's long press (8), then PowerState watched. | Taken, and how soon the PC reads off. |
| `reset` | The driver's reset (10, else 5), then PowerState watched for 90 s. | H2: whether PowerState reads 2 all through a reset, as the driver takes it to. |
| `bios_setup` | The driver's press (asked with the PC on or off, as read), then BIOSSetup, PowerState and the role (`bios.role`'s IsNext) watched up to 300 s, until BIOSSetup reads off or the role reads not next after it read next (`act.bios_setup.after`). | amt7: the Put taken with its list, the role and the power command. L3: what a look can read after the start that says the setup boot is no longer the next boot's, so that the card's note goes: the role, read not next (2) after the start, as a real engine said; BIOSSetup stays on. Holds where the role read next and then not next. |
| `kvm_on` | The driver's KVM switch (RequestStateChange 2, and the listener's Put where it is off), then the PC read again. | amt7: whether the engine takes the Put. |
| `session` | A still in the view "stills": Intel's handshake over the redirection port and RFB inside it; then the KVM's state until the engine says the session is over (`act.session.closed`). | amt5: a session over TLS from Qt, and its close seen by the engine. |
| `wrong_password` | Asked without the password on a line of its own, then signed once with a made-up password; whether the engine closes that line after its 401; after 5 s, the record's password once (`act.wrong_password.after`). | R3: closed after a signed 401 makes the path that holds a changed password back without a verdict (R3's open item) the real one. After: whether the engine holds the address after one wrong try. |

## 5. What the kit does not answer

- amt5's L3, how a real engine refuses a session under consent: the driver opens none where consent is needed, so the
  engine is never asked.
- A reset with a session open (amt7): by hand, a live view open in the program and reset pressed on its card.
- The keys dropped in the first 0.3 s of a session (amt5): by hand, typing into a live view as it opens.
- Whether the role is answered 0 or 4096 (amt7): the driver takes both, and its own questions are not in the trace.
