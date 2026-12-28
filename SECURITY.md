# Security

qKVM Desktop holds the passwords of your KVMs and can press the power button of the machines
behind them, so problems in it matter. Reports are welcome.

## Reporting a problem

Please do not open a public issue for something that could be used against other people's
computers. Report it privately instead: on https://github.com/qkvm/qkvm-desktop open the
*Security* tab and choose *Report a vulnerability*. A problem that is in the qKVM server as
well can be reported the same way on https://github.com/qkvm/qkvm.

Say which version you run (*About* in the program), what you did, and what happened. A way to
reproduce it helps most.

## What counts

- Acting on a machine while the program is locked, or while it is a wall screen that only
  shows, by any way the program offers. Known, and not counted: a press of a power button, a
  switch of computers, a waking or a start into BIOS setup that you asked for just before the
  lock, and that still waits for its device's sign-in or connection (a GL.iNet Comet's or a
  PiKVM's sign-in, a server controller's, a Proxmox host's question before its token goes, a
  JetKVM's connection), goes once that comes, after the lock. It is your own press, sent once.
  A typing or keys asked so are stopped at the lock.
- Making the program send a KVM's or a server's password to something other than the device
  it was saved for, or to an address that was not first asked what it is.
- Reading a saved password, a saved text or a server session from the program's settings,
  its logs, its crash summaries or its diagnostics.
- Making the program accept a device certificate other than the one it knows that device by,
  without being asked.
- Running code on the PC through the program, including through its update check or a file
  of a wall that it reads.

## What qKVM Desktop assumes

- Whoever is signed in to Windows as you, and every program that runs as you, is trusted.
  Windows keeps the program's secrets for that account, and another program running as the
  same person can ask Windows for them.
- **The app lock on a shared Windows account.** A passer-by gets no device's control through
  qKVM's interface alone, but anyone at the lock, or at a wall screen's sign-out box, can choose
  Forgot password. It erases every secret (the KVMs' and servers' passwords, the saved actions'
  texts, the sessions with qKVM servers and the display links, so a wall screen stops being one)
  and closes qKVM. The cards, the layouts, the alert history and the alert pictures stay, and
  whoever then sets a new password has the devices that ask for none (a JetKVM or a VNC server
  without a password). With the Windows account, a Credential Manager Restore can replace the app
  password record and its retry count. Also, restoring an older backup resets the wrong-try
  count. Windows Credential Manager's *Back up Credentials* can export the program's secrets
  without the app password. Sealing the secrets under the app password is planned, not built.
- The first contact with a KVM is taken on trust, as the qKVM server takes it: the certificate
  it shows then is the one it is known by from then on. On a network you do not trust, compare
  the fingerprint the program shows with the one on the KVM's own page. At an IPv6 address,
  a certificate that Windows trusts counts only if that very address is among its IP addresses;
  any other is taken as one Windows does not trust, for a KVM and for a qKVM server alike.
- A qKVM server the program signs in to is trusted with what it shows and what it is asked to
  do. Its accounts, roles and device passwords stay on that server; the program keeps none of
  that server's device passwords.
- **Signing in in the browser (0.5.0).** Where a qKVM server offers it, the program asks it to
  begin a sign-in, shows a code, and opens the server's page in your browser, where you sign in
  and type the code. The program and the server each work the code out, of a secret of the
  program's, the sign-in's id and the address the program is connected to; neither tells the
  other. So a machine that plays your server and passes on a sign-in of the real one has the
  program show a code the real one does not take, or has its own address named on the page: the
  program shows the address it is connected to beside the code, and the page names it too. Type
  the code only if the two are the same and you know the address as your server's. A machine
  that answers at your server's very address, over plain HTTP or with a certificate you
  accepted, is not held off by this, as with a password. **Type the code only on the page the
  program opened**: whoever gets you to type a code of theirs on your server's page is signed
  in as you. That is why it is typed and not clicked, is never put in the address, goes on
  the clipboard only when you press "Copy" beside it (from 0.6.0; before, never; marked so
  that Windows keeps it out of its clipboard history and off your other devices), and why the
  page says which address asked. The server never says what is opened:
  the program puts the address together of the server's own address, or the scheme, host and
  port the server names where people sign in at another address of it, and an id it has
  checked. Another place than the one you connected to is shown first and opened only when you
  say so. What proves that it was this program that asked is kept in memory only, and is of no
  use without your yes on the page. The session comes to the program on the way a password
  would go: over HTTPS from the certificate the sign-in was begun with (another one ends it),
  over plain HTTP on a connection on which a qKVM server has just said that it is one, and
  readable by anything on the way, as a password is. Where the account is
  another than this PC used that server as before, the program names it and asks before the
  wall is shown; for that it keeps a digest of the address and the account's id.
- From 0.4.0, nothing that acts on a machine (power, keys, text, mouse, media, BIOS setup, a
  console's pass, a PC's view) goes to a qKVM server that does not say it is 0.4.0 or later, or
  whose version cannot be read: one before 0.4.0 acts on whatever machine is at a tile by then,
  so its machines are only looked at until it is updated.
- **A server's controller over plain HTTP.** Its password and its web page's password go only
  on the connection where qKVM read the controller's service root just before (and compared the
  controller's number, where one is kept), and the console's pass is asked for only there; where
  that connection is gone, none of them is sent. Over plain HTTP that is all that holds them to
  the controller: anything on the way can read them, or answer in the controller's place on that
  connection. The pass itself then goes, with the web page's session, on the console's own
  connection, and over plain HTTP nothing holds that one to the controller. The session that the
  sign-in opens, and the web page's session, go with every later question on whatever connection
  there is: over plain HTTP, anything that answers in the controller's place for a moment can keep
  them and use them at the real controller while the wall keeps them alive. In 0.2.0, over plain
  HTTP, the passwords and the question for the pass could also go on a new connection. Use HTTPS
  where the controller offers it: there the controller's certificate holds all of them.
- **A KVM over plain HTTP.** From 0.3.0, a PiKVM's or GL.iNet KVM's password goes only on the
  connection where it just answered kvmd's sign-in check as kvmd does, and a JetKVM's only on the
  connection where it was just asked, with no session, for its page of itself and refused that as
  a JetKVM with a password does; where that connection is gone, none is sent. Over plain HTTP that
  is all that holds it to the KVM: anything on the way can read it, or copy that answer in the
  KVM's place on that connection, and the session the sign-in opens goes to whatever answers at
  that address later. A KVM added by a name is asked what it is, and signed in to, at the address
  that answered when it is added; later, a JetKVM's number and its line go to one address of its
  name, and other connections look the name up anew. Use HTTPS where the KVM offers it.
- **A qKVM server over plain HTTP.** qKVM speaks plain HTTP to a qKVM server only where you
  typed http://, and its bar then says the connection is not encrypted. Anything on the way can
  read the password and the session there. They go only on a connection on which a qKVM server
  has just said that it is one; whatever else answers at that address is given neither. Over
  plain HTTP that is all that holds them to the server: whatever answers there as a qKVM server
  does is taken for it. A machine's live view opens a connection of its own, with a pass that
  is good once and not the session. Use HTTPS: there the server's certificate holds all of
  them.
- **A PC with Intel AMT over plain HTTP.** Its password never goes, only a Digest answer, and that
  signs who asks and where, not what is asked. So anything on the way can hold back one of qKVM's
  questions and send another in its place: whatever the card's account may do, the PC's power, how
  it starts next and the engine's own accounts among them, at any look of the wall, with nobody
  pressing anything. A screen open over plain HTTP can be typed into on the way too, and a weak
  password can be worked out from a Digest answer seen on the way. qKVM speaks plain HTTP to a PC
  only where you typed http:// or picked such an address, says so there, and keeps no plain card
  beside a card over TLS of the same PC where both know the PC's number. Use the TLS port where
  the PC has it: there the engine's certificate holds every question.
- **Revocation.** From 0.3.0 qKVM lets Windows fetch nothing that a certificate names (below), so a
  certificate taken on Windows' word that was revoked is let in unless Windows already holds that
  answer. From 0.6.0 qKVM asks for its maker's list of revoked certificates itself, beside the
  connection, and refuses a device or a server whose own certificate is on it: its connections are
  ended, no new one is let in, and the KVM's card, or the place where a server is named, says why.
  An action that is already on its way to the device is answered first. There is no switch for it.
  The refusal ends by itself once the device shows another certificate, or a newer list no longer
  names this one. The way on is a new certificate from its maker, or one the device makes itself,
  known here by that. Each connection goes by the certificate it showed itself: one that showed the
  new certificate is not ended because the one before it is revoked.
  Only a list that this certificate's own maker signed, that is still good and that is not older
  than the last one read can refuse, or end a refusal: anything else, a damaged list, a page in its
  place or no answer, changes nothing. So a wall without internet works as before, and qKVM does
  not learn of a revocation where the list cannot be reached (no internet, or only through a
  proxy), where the certificate names no list over plain http, or where somebody on the way holds
  the list back or hands out an older one that is still good. The first connection after a start
  never waits: it may go before the answer, and nothing that was learnt is kept once qKVM ends.
  Where not the certificate but the authority that made it was revoked, qKVM warns (on the top bar,
  before the password at a server's sign-in, and in *Settings, KVMs*) and still connects. A device
  or server known by its own certificate is held to that certificate, revoked or not.
- **A BIOS setup boot override that a server's controller only queued.** Where a controller
  answers Start into BIOS setup by queueing the change (a 202, or a task), the change may be
  made at any time later, and the server's next boot may then land in its BIOS setup. qKVM marks
  the server's record queued and writes it down at once, at that answer; from 0.2.0 on already as
  the change goes, the mark taken off where the answer says the change was made or refused, so
  that a qKVM that ends before the answer (quit, a crash, Windows' restart) leaves it marked too.
  From 0.2.0 on, where
  the controller names the task, qKVM follows it, and only reads of the server's own computer
  that see this change through take the mark off (the change shown set after the task's end, or
  shown set and then taken as the server restarted). The task's own word never does, whatever it
  says: a board can say its task is done before the change shows. Otherwise no look and no time
  lets the mark go: the server's card says "The controller queued a change qKVM could not
  follow; check the boot override in its BMC" until a later start into BIOS setup on that
  server ends as it should (its change seen made, then the override seen off), or the server is
  taken off the wall.
  Check the override in the BMC yourself.
- Known limit: keys or text already handed to their connection to a KVM at the instant a stop is
  asked (the PC locks, or a wall screen is made) go as handed: qKVM cannot take back what a
  connection has begun to send, and a KVM that took them has done them. What is typed after the
  stop is not sent, and what the KVM refuses for its session after it is not sent again (the
  outside review of 0.2.1, 2.4).
- Known limit: a restart asked with a mount on a PiKVM or GL.iNet KVM is pressed only within
  half a second of the read of the KVM's switch, and its board is read again inside that half
  second, as the last read before the press. Where the KVM's board cannot be read within half a
  second of its switch, as over a slow line, the image is mounted and the restart is refused, said
  so: nothing is pressed (C4 of the release review of 0.4.0). An image is connected within half a
  second of that read too: a KVM, or a web server before it, that closes its connection after each
  answer needs a new one in that time, and over a slow line every mount there is refused, said so.
- Known limit: qKVM reads and compares the first 40 characters of a KVM input's label. Keys typed
  for an input whose label was changed only after its 40th character go where the KVM shows it now.
  Another computer put on an input under the same label is told by nothing the KVM says either
  (the outside review of 0.2.1, 2.5).
- Known limit: a picture of a KVM's screen that was already on its way to a window's drawing when
  another computer came onto the screen is drawn once for that window. That holds too for a picture
  that was still coming in from the KVM then, begun before the switch and whole only after it: it
  is drawn once as the screen's newest (the outside security review of 0.3.0, 4-F4). Of a
  computer put on the same input under the same name, nothing is said to qKVM, so what was seen of
  its screen is let go of only when a look finds another input or another name there (the outside
  review of 0.2.1, 2.15).
- Known limit: where a JetKVM's hold for its twin is whole in the settings file and the certificate
  it was made for is damaged, the hold is read as made for the certificate its twin card is known
  by then, as a hold written by 0.2.0 is: where that card was renewed since, the hold goes by the
  renewed one (the outside review of 0.2.1, 2.3).
- Known limit, which remains: a question to a KVM that must go by a set time (keys sent after the
  read of a KVM switch) is stopped where the program can stop it, before the network library has
  it. Once the program has handed it over just inside its time, the library's own thread writes it
  a moment later, and nothing of the program's looks at its time then. The same holds for the
  limit on how much of an answer is read: it is set in the same instant that the question starts,
  and where Windows holds the program's thread in between, a little more may come in before it
  holds.
- Known limit, which remains: over plain HTTP the program asks a KVM only on a line it has
  checked is quiet, and checks again just before it writes. Between that last check and Windows
  taking the bytes there is an instant, one wait for a lock and one write, in which a KVM that
  speaks unasked is heard after the question went, not before.
- Known limit, which remains: over plain HTTP, an answer that has no length and ends where the
  line closes is taken whole where the KVM resets the line after a part of it. Nothing of such a
  line tells a cut from an end.
- A power button, a restart or a start into BIOS setup pressed on a server's controller goes only
  to the place the controller gives for it among the actions of that server, or of the controller
  for its own restart. Where the controller gives a place that cannot be read as one of its own,
  nothing is sent, there or anywhere, and no boot override is set; Redfish's own place is taken only
  where the controller gives none at all (F3 of the outside code review of 0.4.0).
- A power button, a restart or a start into BIOS setup pressed on a server's controller goes once
  qKVM has asked which server answers at the controller's address. Where the controller describes
  that button's choices on a page of their own, which server answers is asked again after that page
  was read, and the press is decided on that answer: a server switched on or off in between is sent
  nothing that would now do another thing (the outside security review of 0.3.0, 6-F3).
- Known limit: where the controller gives the choices of its own restart on its own page, that page
  is read between that answer and the restart of the controller.
- Known limit, which remains: memory a device can make qKVM hold for a moment. As a line to a
  device ends, Windows hands the program at once all it still holds for that line, up to the
  line's receive window, whatever qKVM's own bound for that line is. Windows sets that window and
  qKVM does not: 64 KB to 256 KB was measured over this PC's own address, it reaches about 16 MB
  at Windows' default tuning on a busy far line, and more only where Windows is set to tune
  experimentally. A VNC server's update may hold one rectangle of up to about 64 MB compressed
  and, at the same time, about 66 MB unpacked, beside the screen, as a valid VNC stream may (at
  the largest screen qKVM takes, 16 million pixels). Each lasts that moment, for that one line.
- Known limit, which remains: a picture is decoded in one call that cannot be stopped partway.
  qKVM holds each picture to the shape, size and bytes a KVM or a server sends before the call.
  After it, the time a VNC server's JPEG took is charged to that server's drawing time, which ends
  a server whose pictures keep taking far too long; other pictures are decoded with no time
  limit. So a picture just inside those bounds takes as long as its decoding takes. Closing a
  window does not wait for it: the decoding ends by itself afterwards, and the program's own end
  waits for it, about a second at the most for a still.
- Known limit, which remains: Start into BIOS setup on a machine of a qKVM server. The program
  asks the server for the machine's power again when you say Yes, and sends nothing where it has
  changed since the question. The server answers from its own look, up to four seconds old, and
  the program takes that answer for up to four seconds after asking, so the power it goes by may
  be up to about eight seconds old; the server then switches the machine on or restarts it by its
  own reading of the power. So within those seconds before the Yes it works both ways: a machine
  switched on is still restarted, and one shut down may be switched on by the server's restart. Closing that needs the server to be told what
  the question saw, and the server's API does not take that yet.

## What is kept, and where

- **Secrets** (the password of each KVM and server added on this PC, the text of each saved
  action, sessions with qKVM servers, display links) are in Windows Credential Manager, and
  nowhere else: not in the settings file, not in a log, not on a command line.
- **The program's own password** is never kept: only what scrypt makes of it, with its salt.
- **A KVM's two-factor code** (from 0.6.0) is sent to the KVM once and kept nowhere: not in the
  settings, a log or an exported file, and it is written over in memory after it. The session it
  buys is held in memory only, so after a restart of the program each such KVM needs a code. The
  KVM's password is still kept as above, and never goes to that KVM without a code. The code does
  not protect the KVM from somebody who uses this PC while the program is signed in to it.
- **Settings** (the devices on this PC's wall, the servers, the layouts) are in
  `settings.json` in `%LOCALAPPDATA%\QKVM Desktop`. **Crash summaries, video diagnostics and
  update downloads** are under `%LOCALAPPDATA%\qKVM\Cache`. Nothing in them is a secret, and
  nothing is uploaded.
- **Alert pictures and the alert history**: the last alert's picture of each watched KVM, a JPEG
  of its screen, in `alert-pictures` beside the settings, deleted after 30 days or when the KVM
  leaves the wall; and the alerts, in `settings.json.incidents`. A screen can show anything, so
  they are as private as the screens were: they are not sealed, nothing is uploaded, and Forgot
  password leaves them.
- **A secret Windows would not remove** (a saved action's text that was changed or taken off, or
  written for a change that could not be saved, a server's session or a display link): qKVM says so, with the name it stands under in Credential
  Manager. From 0.3.0 a server's session or display link that Windows kept is named in
  `settings.json` (`secrets_left`) and never used again; nothing uses an action's old text. Take
  them out of Credential Manager yourself.
- **Wrong-password counts** of the sign-ins to the KVMs and servers on this PC's wall (a digest
  of each password with where it went and who signed in, never the password) are in
  `settings.json.sign-ins`, sealed under a key in Credential Manager. A refused password is not
  sent again for a minute, then five, fifteen and sixty. At most 32,768 are kept: a hold that
  stands is never let go of, and past that number a sign-in new to the program waits until the
  soonest hold has run out, so what is kept, and the memory it takes, stay bounded.
- **What is typed is never written down**: not keys, not pasted text, not passwords. The logs
  say that something was done, not what.
- **A file of the wall** exported with a passphrase holds the KVMs' passwords, sealed with a
  key that the passphrase locks (scrypt, AES-256-GCM). It is as safe as its passphrase.
  Written to a place that does not answer (a share whose server went away), it is never said
  not to be kept while Windows may still put it there: qKVM says that it waits, and says what
  came of it when the writing ends. It is only ever put at the name that was agreed to, and a
  name qKVM corrects to say what the file is never replaces a file that stands there.

## What qKVM Desktop connects to

- The KVMs and servers added in it, directly, at the addresses saved for them; for a PC with
  Intel AMT, also its engine's screen port beside that address (16994, or 16995 over TLS).
- The qKVM servers it is signed in to.
- The lists of revoked certificates (0.6.0): where Windows trusts the certificate of a device or
  a server that is not known by its own, the address that certificate names for its maker's list,
  and those of the makers above it. Over plain http, a few seconds after the first connection and
  then once a day while qKVM runs; again after an hour, and then less often, where the list did
  not come. It cannot be turned off. The question holds no sign-in, no cookie, and nothing of which
  certificate or device it is about. It goes through no proxy, and to no address it is sent on to.
  Once asked for, a list is asked for until qKVM ends, also where its device or server was taken off
  since, or is known by its own certificate now. In one run that is done for the first 4096
  addresses that were connected to: of a certificate at any further one, no list is asked for.
- Nothing else that a device's or a server's certificate names (0.3.0): Windows is not let fetch a
  missing part of a certificate's chain, or a revocation list, for qKVM, which could carry your
  Windows sign-in to an address a device chose. A device or server taken on Windows' word that
  does not send its whole chain is refused, and says so. Only Windows' own list of trusted roots
  may still come from `ctldl.windowsupdate.com`, with no sign-in.
- While somebody searches for devices: the addresses of the networks chosen for the search, on
  the ports KVMs answer on, with no password and no sign-in. Only when asked, and at most
  4,096 in one search. Several networks can be chosen (0.6.1). The one ticked at first is this
  PC's main one: of a real network adapter with a way to the internet, or of the Hyper-V
  switch such an adapter is under, never of a VPN or another virtual adapter, and at most the
  254 addresses around this PC. (A VPN into a network of the same numbers has the same
  addresses: Windows' routes say on which side they are asked, and the line names the VPN.)
  More can be typed: networks, ranges and addresses, wholly in 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16,
  100.64.0.0/10 or 169.254.0.0/16; nothing else is asked. Never asked, whatever they are in,
  are this PC's own addresses, and 100.100.100.200 and 169.254.169.254, where clouds' metadata
  services answer. Where Tailscale or NetBird is chosen for the search too (0.5.0), its own
  command on this PC is run for the list of its machines (`status --json`, nothing else), and
  at most 256 of them are asked the same, only at addresses of the shared space
  (100.64.0.0/10). The command is run only where no other account of this PC could have
  changed it, its folder or a folder above.
- `download.qkvm.com`, to ask whether a newer release exists, and to fetch one when you ask
  for it (*Settings, Updates, Check automatically* switches the daily check off). Where the
  signed feed names a file of a GitHub release, the file comes from `github.com` and the one
  address GitHub sends the program on to, on GitHub's own file host.
- Nothing of itself for *Open in* (0.4.0). Where a qKVM server lists where else one of its
  machines is opened (to its operators and admins), that machine's menu offers it, and only a
  row you choose is handed to Windows: a MeshCentral page only as an `https://` address with no
  user, password or sign-in parameter in it, whose host is written in one way only (a name, or
  an address in its plain form: no other spelling a browser reads as an address), and not on
  the host name the server is reached under (your browser would hand it what signs you in
  there), to your browser; a RustDesk ID only as `rustdesk://connection/new/<ID>`, of letters,
  digits, hyphens and underscores, to the program that took that scheme; a Remote Desktop host
  only as an `.rdp` file that holds the line `full address:s:` with that host (and its port)
  and nothing else, written in a folder of its own in `remote-desktop` in this program's own data
  folder under your account's `AppData\Local` (not your temporary folder, which another account
  may be let write in), that folder made so that only you, SYSTEM and the administrators may
  change it, and opened by Windows' Remote Desktop, which asks for the account and the password
  itself; where another account could change the file, its folder or one above it up to the
  drive's root (judged before anything is made in them), nothing is opened, and a notice says
  so. Each such folder is taken away at an opening
  a day or more after it was made. What the server sends is checked again here as the server
  checks it: nothing it sends becomes a command line, a path, a setting of the file or a link of
  another scheme, and what is not such a link is not offered. Nor is *Open console* offered for a
  machine whose own page is on the host name the server is reached under, whatever its port (a
  tunnel to `localhost` too), as the server's own page offers none there. From 0.5.0 you can set
  the same links for a KVM of this PC's own wall (*Open in...* in its menu): held to the same
  rule, and kept in `settings.json` and in an exported wall file, in the clear, so no password
  is taken for them.

- Nothing of itself for firmware with publicly known holes (0.6.0). What is told of a device's
  firmware is judged by a list that is in the program and is renewed with a release only, from the
  model and version the device says anyway, or is the word of the device's qKVM server. *Read more
  at...* hands the address it names to your browser, only when you press it, only an `https://`
  address, and only one with no user or password in it.

Nothing else: no telemetry, no licence check, nothing that reports use. It takes no incoming
network connection.

## What it listens for on this PC

- A second start of the program, which can only ask the running copy to show its window, over
  a pipe that only your Windows account may open, named with your account's SID. It says so
  only to a copy that Windows says runs as you, and lets only that copy come to the front. From
  0.3.0 a start ends without a word there only where a copy that runs as you, on a pipe your
  account owns, took its request; where none does within two seconds (the name taken first by
  another account's program, or a copy of yours that does not answer) it says so. A start still
  ends at once while a setup seems at work, which another account's program can feign (below).
- One copy for each Windows account (0.2.0): which copy is the first in a Windows session is a
  mutex named with your account's SID, which only your account may use; which copy writes your
  settings, in whatever session of your account it runs (signed in at the PC and by Remote
  Desktop at once), is a lock on an empty file beside them, `settings.json.running`, which
  Windows lets go of when the copy ends. A copy started while the one before it still writes its
  last files, on a slow disk, waits for it (0.6.1). A second copy of your account in another session says
  so and ends; another account's copy in the same session (Run as different user) is that
  account's, with its own settings, and keeps nobody out. The mutex Setup and earlier versions
  look for, `Local\QKVM Desktop`, is still made while a copy runs, with a list that admits only
  your account.
- In a copy the setup installed (0.1.2 and later), the setup's request to close it for an
  upgrade: an event of your Windows session that only your Windows account may set, and that
  carries nothing. The program then ends the way Install and restart ends it, and only where
  nothing would be cut short and that setup still waits for it (one it gave up on is refused);
  otherwise it stays, and says what holds it in the title of a
  hidden window of its own, which nothing else may set. A copy from the ZIP listens for no such
  request. Any program running as you could ask qKVM to close this way, as it could end qKVM in
  any case. From 0.4.0 the event's name, and the setup's ticket's, are your account's own in
  that session (your account's SID after them): another account's copy started first in the
  same session (Run as different user) no longer takes them from yours. A copy before 0.4.0 is
  asked by the session's name alone; where another account's copy took that name first, the
  setup says it cannot ask it and offers End it now (a silent setup ends with its code for
  that, or, given `/FORCECLOSE=1`, ends it by force).
- The setup ends qKVM by force only when you choose End it now, or when a silent setup is
  given `/FORCECLOSE=1`.
- While a setup or the uninstall works, a start of qKVM ends at once: the setup's mutex is
  there, and an event named with the number of a process that runs says that it is at work.
  The uninstall does not begin while a setup is open, or while qKVM runs: by its mutex, and
  (0.2.0) by the lock of its settings, which the uninstall then holds until it ends, so that it
  sees a copy of your account in any of its Windows sessions, and one that another account's
  copy keeps from the mutex's name. Where no copy of 0.2.0 or later has run for your account yet,
  the uninstall makes that empty file itself (and its folder where that is not there either),
  holds its lock all the same, and removes what it made as it ends: a first start in another
  Windows session during the uninstall then ends too.
- One setup or uninstall at a time for each Windows account (0.2.0), in whatever Windows session,
  and whatever kind of account it is (one of the PC, of a domain, or of Microsoft Entra ID):
  a mutex of the whole PC's names, named with your account's SID and made with Windows' own list
  of your account's, which each setup and uninstall takes as it begins and holds until it ends. A
  second one, at the PC or by Remote Desktop, waits a few seconds for it, then does not begin and
  says why. A start of qKVM takes it for an instant, and only then takes away a marker of an update
  whose record names nothing still set aside, so never one a setup has just written.
- Closed in 0.2.0: a start of qKVM in the instant between the uninstall's last look for it and
  the removal of its files. A start looks at the setup's gate again once its own mutex is there,
  and the uninstall makes its gate before it looks: one of the two always sees the other; and
  the uninstall holds the lock of the settings, which a start then cannot take. (A copy of 0.1.2
  or earlier, started from its ZIP, takes no such lock and looks once: it is not stopped so.)
- Known limit, which remains: the small update check that stands in the program's place while an
  update has the earlier version set aside looks for a setup at work in its own Windows session
  only, as the setup's mutex is that session's. Started from another session of your account
  during an update (Remote Desktop beside the PC), it shows its box there, and while that box is
  open its file is in use: the copy then cannot put the program in its place, the setup puts the
  earlier version back, and says so. Choose OK in that box, then run the setup again.
- Known limit, which remains: a program running as you that deliberately keeps the setup's
  handles open, or keeps its event until Windows gives that process number to another program,
  can delay a start of qKVM or the uninstall, or make a start take a setup to be at work. A
  program running as you is trusted (above), and could end qKVM in any case. The setup's own
  mutex and event are named by Inno Setup's rules, not by your account, so another account's
  program in the same Windows session could do the same. And another account's program on this
  PC could make the account's gate (above) under your account's name first, which it may then not
  open: your setups and uninstalls then do not begin, and say so, until it lets go; nothing of
  yours is changed.

## Checking what you install

- A copy from the ZIP runs from the folder it was unpacked into, and takes the files there as its
  own. Unpack it into a folder only your account can change, such as one under your own user
  folder: in a folder other accounts of the PC may write (one at the root of a drive, or a shared
  one), they could change or add a file there that qKVM then runs as you. The setup refuses such
  a folder. A copy from the ZIP cannot check before it runs; as it starts, it reads who may change
  its folder and every file and folder in it, and every folder above it up to the drive's root
  (who may remove or rename a folder in one, or change its rights or owner, could put another
  folder in its place), and where anybody but you, SYSTEM and the administrators may (another
  account, or a group such as Users or Authenticated Users), or that could not be read (a link in
  its folder, which leads elsewhere, counts so), a notice says so: unpack the ZIP again into a
  new folder that only your account can change, and start it from there. It runs on all the
  same.
- Each release lists the SHA-256 of its files in `SHA256SUMS`, on its GitHub release page.
  Check the setup before you run it, or the ZIP before you unpack it:

      Get-FileHash .\qKVM-Desktop-0.6.1-windows-setup.exe -Algorithm SHA256
      Get-FileHash .\qKVM-Desktop-0.6.1-windows-x64.zip -Algorithm SHA256
      Get-FileHash .\qKVM-Desktop-0.6.1-windows-arm64.zip -Algorithm SHA256

  A different value means: do not run it.
- From 0.4.0 each release also lists what it ships, in `qKVM-Desktop-<version>-sbom.cdx.json` (an
  SBOM in CycloneDX 1.5): every file of both ZIPs by its SHA-256, each as a file of its part (the
  program, Qt, FFmpeg, libdatachannel, the Visual C++ runtime), the parts inside them that
  THIRD-PARTY.md names, each at the version the release was built with (the Feather icons and
  Pascal Script, whose versions are not recorded, say so), with its licence, and the release's
  other files by their SHA-256. It is listed in `SHA256SUMS`, so the release's signature covers it
  as it does the rest.
- The program checks for updates against a feed signed with a key that is built into it, and
  checks a downloaded update against that signature, its SHA-256 and its size, wherever it
  came from. It follows no redirect but the one a GitHub release's download answers with,
  to GitHub's own file host. From 0.4.0 it keeps the highest version a signed feed offered,
  for each kind of copy and of Windows, in a file of its own beside the settings that no
  earlier version writes, and writes it down before it offers that version (where it cannot,
  it offers nothing). An older signed feed, sent again while it is still valid, offers
  nothing, and does not say that you have the latest version. A copy the
  setup installed takes only a setup from its own feed, and runs that verified setup with its
  own rights when you choose Install and restart; the setup never asks for an administrator's.
  From 0.3.0 a copy that runs as an administrator, or that cannot tell, refuses Install and
  restart and says to start qKVM normally; where UAC is off, so that every program of the
  account runs as an administrator, it says to run qKVM Setup from the release page.
  A copy from the ZIP shows you the verified file; it runs nothing it downloaded.
- An update never leaves the program a mix of two versions (0.2.0). Before it copies, the setup
  writes a marker in the program's folder (`qkvm-desktop.update-unfinished`) holding its record of
  which files it renames and with which ending, whole and on the disk before anything is renamed;
  then it renames each file of its own package that is there to its name and that ending
  (`.old-update`, or `.2.old-update` to `.9.old-update`: the first that no file of its package has
  beside it), beside it; after a whole copy, on the disk, it removes them, and where the copy does
  not complete it puts each back. A copy counts as whole only where every file of its package is
  there with the SHA-256 its manifest gives: one that went on without a file (its box's Skip this file),
  or with one of other bytes,
  puts the earlier version back too, and says so; so does a copy that Windows could not write to the
  disk, file by file, before the earlier version would go. Where a first install does not count,
  nothing is started. A put-back counts as whole only where every file
  its record names was seen and is as it should be: one that Windows will not let it look at, or a
  file only the newer copy made that it cannot remove, stays named in the record, which the next
  setup reads, and qKVM meanwhile says that an update did not finish. A file it set aside that cannot be removed after
  a whole copy (read-only, or held by another program) stays named in its record, and a later setup
  removes it; it never stops one. A setup ended halfway (the power gone) leaves them so: qKVM then says at its start
  that an update did not finish and starts nothing (while the earlier version is set aside, a small
  program of Windows' own calls alone, which the setup carries, stands in the program's place and
  says so; once the copy is whole, the program says so itself), and every setup, in any mode and before anything
  else (its refusal of an older version among it), first puts the earlier version back, or finishes
  the update where its copy was whole; where it cannot, it says why, and an update that cannot says
  so where qKVM shows it. What is the setup's own is decided by its package's list and the record
  together, never by an ending alone: it touches only what a record names, of the names of its own
  package and of what earlier versions of ours installed, made into it when it is built
  (`packaging/published-files.json`, from each published version's own package), never a pattern or
  a walk of the folder. A file of such an ending that no record names (a person's, or one left by
  anything else) it never touches, and it is never in the way, with one exception: where no marker
  of an update is there, `qkvm-desktop.exe.old-update` beside the program is taken for the earlier
  program as a setup of 0.1.2 set it aside, by that setup's own rule (removed where the program is
  there, renamed back where it is not), and only in a folder that holds an install of ours. A record
  it cannot read (a later version's, or not ours) it refuses, and names. After a whole copy it removes, by those exact names,
  what the earlier version installed and this one does not ship, and a folder only where that leaves
  it empty: only where that version's own record proves it was installed in that very folder (never
  on a first install, never in a folder another program has), by that version's own list. No folder
  is walked, plugins and qml among them. A marker whose record names nothing still set aside keeps nothing from starting: qKVM
  takes it away, only while no setup or uninstall of your account is at work. The setup holds its
  marker from its writing on, and sets nothing aside where it cannot. Where the earlier program itself is gone since it was set aside (0.1.2's own setup,
  run over a cut upgrade, removes it by its rule), the next setup puts back the rest, takes its own
  update check away from the program's place, and says so: the folder then holds no program until a
  setup completes. An update check of another version's setup is not told from a program, and stays.
- The setup installs only into a folder of its own (0.2.0): one that holds the marker of an
  install by qKVM's setup (`qkvm-desktop.installed`), or one that is not there yet or is empty, or
  one that holds nothing but what a setup of qKVM leaves there (the markers of an update, the files
  their records name with their endings, and folders of the package's own names: what an uninstall
  could not remove of what an update had set aside, which the next setup then removes). A folder
  that `/DIR` names and that holds anything else (another program's, your own files, a copy from
  the ZIP) is refused before anything is closed or changed, whatever its files are named, and
  nothing in it is set aside, written over or removed (SPEC.md, M4, says why every such folder).
  A record of what an update set aside is followed only in a folder of its own, which is decided
  first: in any other, nothing is put back or removed by it, and the setup does not begin, saying
  what is there. And only in a folder that no other account may change (below), which is decided
  before anything there is put right by a record: in any other, nothing in it is put right, and the
  setup refuses the folder before anything is closed or changed, saying that what an update left
  there stays as it is until then (or until qKVM is uninstalled). (To tell a folder of its own,
  the setup reads the records there before it judges the rights, and follows none of them then.)
  The uninstall removes what the records of its own folder name, whatever that folder's rights:
  only files of qKVM's own names, and those names with a set-aside ending, in the folder it empties.
- And only into a folder that your Windows account and Windows itself alone may change (0.2.0): a
  folder another account may write in could be given a library that qKVM then loads, and that
  would run as you. Refused before anything is closed or changed, naming the account: a folder
  whose list lets another account more than read and run what is in it, one whose owner is
  another, one not made yet below a folder whose such rights a new folder, or a file made in it,
  takes (Modify on "files only" among them), one below a
  folder that lets another account remove, rename or take it, a junction or a link, and a folder
  on a network share (whose share's own rights the setup cannot see). The setup never changes a
  folder's rights: they are yours or an administrator's to set. The default folder, in your own
  profile, is one wherever the profile keeps the rights Windows gives it.
- Neither the setup nor the program is signed with a code-signing certificate yet, so Windows
  SmartScreen may warn before the first start of either.
- Known limit, which remains: the commands that publish a release check every file against the
  build's record and the FFmpeg part's records, and the feeds and `SHA256SUMS` against the key
  the program pins; those records are local files that nothing signs. Whoever can rewrite all of
  them on the PC that builds a release can make a replacement that passes those checks, and the
  owner then signs it, not knowing. The build PC is trusted, as a program running as you is
  above.
- Known limit, which remains: each of a release's files is uploaded by a line that first looks
  that nothing is at its address, and uploads only then. Two people who run those lines at the
  same time can both see nothing there and both upload. A release is published by one person, by
  hand; nothing closes the moment between the look and the upload.

## Supported versions

The newest release is the one that gets fixes. There is no promise of a response time; a
report is answered as soon as it has been read and understood.

A security fix is announced by a GitHub security advisory of `qkvm/qkvm-desktop`, by a line
that starts "Security" in its version's part of CHANGELOG.md, and by the release itself, which
the program offers to every copy that checks for updates. Before 1.0, a fix comes in the next
release, and nothing is carried back to an older one.
