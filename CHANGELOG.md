# Changes

## 0.6.1

- Find devices says which networks it looks through before it asks. The network of this PC's own adapter is ticked, and
  so are Tailscale and NetBird, but never any other VPN's: tick it yourself, or type another. It says how far it has
  come, and Stop keeps what it has found. Where a VPN leads into a network of the same numbers as yours, the line names
  both.
- Find devices no longer asks this PC's own addresses, and is about four times as fast.
- A key or a mouse button that stayed down on a machine as its connection ended is let go of also where you edited the
  machine's card meanwhile, to type its new password, say. After you trusted another certificate, only keys such as Ctrl
  and Shift and the mouse buttons are: no character goes there that was typed for the server before.
- On the wall, a machine's name comes first in the line under its picture. Beside a long model it was cut to a few
  letters. What has no room now is left out in this order: the address, the model, the numbers. Warnings, "over plain
  HTTP" and how old a still is stay. Rest the pointer on the line to read all of it.
- A PC with Intel AMT, or a VNC server, whose screen does not come says why until it comes. The reason went away for some
  seconds at every new try, and where the card had an older still, it showed that and said nothing.
- A reset is no plain "done" any more where qKVM did not see what became of it: always on a JetKVM, and on other KVMs
  where the computer's screen could not be read. It says so, and to look at the machine before pressing again. So does a
  restart after an image was mounted, which said "It was restarted".
- Restart it now, after an image was mounted, could shut down a running machine whose power light is not wired to its
  KVM: while its screen was dark or, on a PiKVM, the wall paused, and on a JetKVM beside a picture too. Where qKVM
  cannot be sure that the machine is off, it now presses the reset button and says so. A machine that was off is still
  off then: switch it on yourself. Leave Restart it now unticked for a machine whose power light is not wired where qKVM
  has not seen its picture since qKVM was started, or since you changed the KVM's address or trusted another certificate
  of it.
- Restart it now restarts a machine on a Comet or a PiKVM also where the KVM's board says "off" while the screen shows a
  picture, and where the machine came on just before the press: it presses the reset button, as the qKVM server does.
  Until now nothing was pressed there. On a KVM with several inputs a board that says "off" still gets no press, as the
  picture may be another computer's, and the box says that the machine was not restarted.
- After a press of a Comet's or a PiKVM's power button that brought no power light on, qKVM says that the light stays
  out. It said that the computer was still off, which is not so where the light is not wired.
- Mount, for an image that is in the KVM's drive already, restarts the machine where Restart it now is ticked. It only
  said that the image was mounted already.
- Over HTTPS, an image that you mounted on a Comet or a PiKVM with several inputs could be connected to another computer:
  where the KVM was slow to answer and somebody switched it in that moment. In the same way a reset, or the press of
  Restart it now, could come seconds late, after the computer had changed. Each of them now goes in its time or not at
  all, and qKVM says which.
- A press of the power button on a Comet or a PiKVM that was slow to answer could come seconds late, over HTTP too: one
  that was to switch a machine on could shut it down, where it had come on meanwhile. It now goes in its time or not at
  all, and qKVM says which. A press of a Fingerbot no longer waits behind other questions to its Comet either.
- Where a Comet or a PiKVM gives no answer to the connecting of an image, qKVM says that whether it was connected is not
  known, and to look at its drive again.
- A machine of a qKVM server showed no activity at all once its "Open in" links had been changed twice: qKVM Desktop did
  not understand that one entry, and left the others out with it. It now shows them all.
- Where a JetKVM gives no answer to the press of that restart, qKVM says that whether the machine was restarted is not
  known. It said that it was not restarted.
- Started again right after it was quit, while it still wrote to a slow disk, qKVM could miss the last wrong password it
  had counted. It now waits for that to be written.
- A PC with Intel AMT that you set to health only with a key held down, and back to stills at once, could go without a
  new still for most of a minute. The still now comes once the last connection has ended, a second or two later.
- A VNC server that takes one viewer at a time could refuse qKVM for some seconds after you saved its card with a key
  held down in its console. The new connection now waits until the last one has ended.
- The hole in GL.iNet's KVMs of November 2026 is named by its number, CVE-2026-156900.

## 0.6.0

- KVMs with two-factor login on this PC's own wall: a PiKVM, a GL.iNet Comet, and others whose software is made from
  PiKVM's. Tick "This KVM asks for a two-factor code" when you add or edit the KVM, and type the code its app shows. The
  code is sent once and kept nowhere, and the password is never sent without one. After a restart of qKVM or of the KVM
  its card says "Needs a code", with a button, "Type the code". After five codes that a KVM did not take within ten
  minutes, qKVM sends it no more for a while.
- The same for such a KVM of a qKVM server 0.6.0 or later: an operator or admin types its code, and the server signs its
  whole wall in to it.
- Firmware with publicly known holes: where the version a machine gives has some, its menu says what to do until it is
  updated and the version to update to, and "What is known" lists each hole with a link to its notice. It covers GL.iNet
  Comets, PiKVM, JetKVM, HPE iLO 4 to 7, Dell iDRAC and Intel AMT; for the machines of a qKVM server, its admins see it.
  The list comes with qKVM and is as new as your qKVM; nothing is asked on the internet. No note does not mean no hole.
- When you sign in in the browser, a "Copy" button beside the code copies it.
- A PiKVM on this PC's own wall shows its model and version, and a JetKVM Mini is called one.
- Security: qKVM no longer connects to a device or a qKVM server whose certificate was revoked by the authority that
  issued it, and says what to do. Where Windows trusts a certificate, qKVM asks its authority for the list of revoked
  ones, once a day, over plain HTTP, with no sign-in and no word of which certificate or device it is about. Where the
  list cannot be had, as without the internet or behind a proxy, nothing changes. Where the authority itself was
  revoked, qKVM warns and still connects.
- Security: once you cancel the box that adds or edits a device, no password typed in it goes out any more. In earlier
  versions, a sign-in that was just beginning could still go to the address in the box.
- On the start page in a small window, the card that signs in to a qKVM server scrolls, its buttons stay in sight, and
  it no longer covers the buttons at the foot of the window.
- On a small card the heading and the button stay whole, and the sentence gives way. The large view has all of it.
- Closing qKVM on a network without the internet no longer keeps its files in use for some ten seconds.
- A key or a mouse button that was held down as the connection to a VNC server, a PC with Intel AMT, a Proxmox guest or
  a server with OpenBMC ended could stay down there. The next connection to it now lets go of it first.
- The same where no connection came after it: a VNC server or a PC with Intel AMT that you took off the wall, or such a
  PC you set to health only, with a key or a mouse button still held down. qKVM now gives it up to a second to read that
  it was let go of, without making you wait. When you close qKVM itself while a key is held down, that key can still
  stay down there.
- An update no longer gives up, and leaves qKVM closed, because qKVM was still writing a file to a slow disk as it
  closed.
- Settings, Alerts and incidents: the source you choose and "Include history" stay as you set them. In earlier versions
  both went back once a minute while a window was at a qKVM server's wall.
- Opening a qKVM server in a window no longer ends its alerts and begins them anew: at a start of qKVM, what you
  acknowledged there stays acknowledged, a pause goes on, and a machine that went down while qKVM was closed is told.
- Going back to 0.5.0 loses the tick of a KVM with two-factor login: 0.5.0 then tries its password alone, which the KVM
  refuses. The copy of the settings kept at that start (settings.json.0.6.0.bak) still has it.
- Known limits: two-factor login, the notes on firmware and the lists of revoked certificates were tried against
  stand-ins only, not with a real KVM that asks for a code or an authority's own list. A GL.iNet KVM that wants each
  sign-in approved on its own screen cannot be added. The first connection after a start does not wait for the list of
  revoked certificates, and an authority that names no list, but only a service that answers for one certificate at a
  time (OCSP), is not asked. On a PiKVM or GL.iNet KVM, a restart asked with a mount is refused, with nothing pressed,
  where the KVM's board cannot be read within half a second of its switch, as over a slow far line.

## 0.5.0

- Security: at an IPv6 address over HTTPS or TLS, qKVM could trust a certificate made out to somebody else, of a KVM,
  another device or a qKVM server. Earlier versions have this fault too, so update if you use IPv6 addresses. The
  certificate now has to contain that very address. If one does not, qKVM says that it is not trusted: a server's it
  shows you and asks about, and a device's you look at with "Review certificate" in the device's Edit box. Where
  trusting it is not enough, use the name as the address, or a certificate with the address in it. Names and IPv4
  addresses are checked as before.
- Sign in to a qKVM server 0.5.0 or later in your browser, with an account of an identity provider too. qKVM opens the
  server's own sign-in page and shows a code to type there. Type the code only on the page qKVM opened. Where that page
  is at another address than the server's, or another account than last time signed in, qKVM says so and asks first.
- Find devices lists Tailscale and NetBird beside this PC's networks where their client is installed. Tick one, and
  the search also looks for KVMs, servers and PCs with Intel AMT among the other machines of your tailnet, each shown
  with its name there. Nothing is asked of a tailnet you did not tick, and where one could not be asked, the box says
  why. A Comet or PiKVM that answers at two addresses is listed once, and you choose which one to use.
- Open in for the KVMs of this PC's own wall too: Open in... in a KVM's menu takes its MeshCentral page, its RustDesk
  ID and its Remote Desktop host, and the menu then opens it there. An exported wall file carries them, and Import takes
  them from one that the web app wrote.
- Quiet hours for the notifications of alerts, by this PC's clock and on the days you tick (Settings, Alerts and
  incidents): what is still wrong when they end, or when a pause ends, is told then. And a reminder of a machine that
  is still in trouble, every 30 minutes up to once a day, if you choose one. Both are off until you set them, and are
  for this PC alone.
- Going back to 0.4.0 loses the Open in links of this PC's own wall, the quiet hours and the reminder. The copy of the
  settings kept at that start (settings.json.0.5.0.bak) still has them.
- Over plain HTTP, a qKVM server's password and session now go only on a connection on which a qKVM server has just
  said that it is one. Whatever else answers at its address is given neither. Use HTTPS all the same: only its
  certificate says which server answers.
- Intel AMT: where a card over TLS could not read its PC's number, Add and Edit look at the certificate a PC's TLS port
  shows before they use its plain HTTP port. Where it is that card's, it may be the same PC: qKVM says so and does not
  sign in.
- Server boards: where the controller lists a button's choices on a page of their own, qKVM asks again after it which
  server answers and whether it is on, and sends nothing if the server cannot be read again. An answer of the
  controller that comes late no longer makes a start into BIOS setup clear another tool's boot override, or restart
  the server over it.
- Closing a window no longer waits while a picture of a machine in it is still being decoded.
- On the start page, "Sources..." stands beside "Lock qKVM". In earlier versions it lay under that button.
- On a network without the internet, a KVM or qKVM server over HTTPS could be said not to be reached at first, while
  Windows looked for its list of trusted roots at Microsoft. A connection now waits a second at most to learn whether
  Microsoft answers.
- Known limits, as in 0.4.0: a certificate taken on Windows' word is not looked up for revocation. On a PiKVM or GL.iNet
  KVM, a restart asked with a mount is refused, with nothing pressed, where the KVM's board cannot be read within half
  a second of its switch, as over a slow far line.

## 0.4.0

- A qKVM server before 0.4.0 is only looked at: nothing that acts on a machine (power, keys, text, mouse, media, BIOS
  setup, a console's pass, a PC's view) is sent to it, and its machines' menus say to update it to 0.4.0 or later. Take
  control on an open view asks the server's version again, so a server updated or put back meanwhile is treated as it
  is now.
- As in the web app 0.4: a server's PC with Intel AMT says on its tile when it is shutting down, sleeping or resetting,
  and when it is reached over plain HTTP; where its screen fills the tile, the power word stays and the late shutdown
  note is in Details until the power is Off. Where a qKVM server lists Open in for a machine, its menu opens it in
  MeshCentral, RustDesk or Remote Desktop: a link's scheme and host are checked, and Remote Desktop's file names the
  host alone and is written in a protected folder of qKVM's own, judged with every folder above it. As on the web,
  Open console is not offered for a machine whose page is on the host name the server is reached under. Connect says
  that an account of an identity provider cannot sign in here, and to ask for an account with a password.
- PiKVM and GL.iNet KVM: a KVM whose streamer rests keeps its last word on the signal; the large view says when the
  mouse moves by steps only; a drive that says offline is called not ready, to try once the machine has started; and a
  reset is judged by the screen: done once the picture changes, otherwise "pressed and not seen to change". A JetKVM
  card whose video offer was refused tries again by itself, less often each time (every 2 minutes at the longest).
  Typing into a JetKVM stops, and its line is made anew, where the JetKVM does not confirm a key's release in time,
  rather than typing on.
- Export, Import and Save screenshot work beside the window, so a share that stops answering no longer freezes it. A
  read that gets no answer within a minute is given up, and a file that cannot be read whole is said, never taken as
  empty. A file being written is never said to be not kept while Windows may still put it in place: after a minute
  qKVM says the place has not answered and that the file may still be kept, then what came of it. The window stays
  open while it writes, and says how to quit now; no update installs meanwhile. Two windows no longer write one file
  at once where its folder is reached by another name (a junction, a subst drive, a mapped drive and its share). A
  renamed wall file never replaces a file that appeared under that name, and a large screenshot no longer holds the
  window still.
- A copy run from the ZIP checks, as it starts, who may change its folder and every folder above it up to the drive's
  root; where another account may, or a link is in its folder, a notice says to unpack the ZIP again into a new folder
  that only your account can change. qKVM Setup asks only this Windows account's own copy of 0.4.0 or later to close;
  an older copy is asked as before.
- Updates: the newest version a signed feed offered is kept for each channel, so an older feed sent again no longer
  offers an older release. Updates say why they are off when Setup's note beside the program cannot be read.
- Each release lists what it ships in an SBOM (CycloneDX 1.5), covered by its signature. SECURITY.md says how a
  security fix is announced. The licence notes of Qt's parts now hold the text of every licence that asks for its
  text to go with a copy of the program.
- Security and fixes, from outside reviews of 0.4.0: an Intel AMT reading that was cut short is never taken as an
  answer, and Start into BIOS setup powers on only where BIOS setup reads armed. A KVM's restart after a mount goes by
  the board's reading just before it. A video connection naming this PC's own addresses is refused, and a server
  controller's buttons go only to its own Redfish actions. A profile, the BIOS setup note and the sign-in pacing file
  are no longer taken for missing when Windows cannot look at them; a screen history qKVM could not have written is put
  aside whole; a mounted image in a shape that cannot be read is no longer shown as none; quitting no longer waits on a
  stalled picture read. Past 32,768 sign-in records, a new sign-in waits for the soonest hold to run out.
- Known limits: over plain HTTP, nothing holds a qKVM server's password and session to the connection that answered
  as the server (use HTTPS). A certificate taken on Windows' word is still not looked up for revocation. Closing a
  window while a device's still is decoded waits for that decode, which the still's size bounds. On a PiKVM or GL.iNet
  KVM, a restart asked with a mount is refused, with nothing pressed, where the KVM's board cannot be read within half
  a second of its switch, as over a slow far line.

## 0.3.0 (beta)

- New: PCs with Intel AMT on this PC's own wall, with no qKVM server needed: power, a start into BIOS setup, and the
  PC's own screen with its keyboard and mouse. Add one by its address, or find it with Find devices. Over TLS it is
  held to the certificate its engine showed, or to one Windows trusts for its name; plain HTTP only where you ask for
  it, by typing http:// or picking such an address, and said to be unencrypted. Tried on two real PCs, over TLS.
- Its card shows its power, processor and memory, and its screen as Stills (the default), Live KVM or Health only. Its
  menu has the power buttons and, where its engine offers them, Start into BIOS setup and a switch for its KVM. Before
  every power command and screen session the engine is asked which PC it is: another PC there is sent nothing. Where
  user consent is on, no session is opened, and the card says how to turn it off. Export and import carry them too.
- Adding a PiKVM, GL.iNet KVM, JetKVM, server controller or PC with Intel AMT by a name, or changing one where the
  change asks it first, signs in only at the address that answered. Add refuses, before any sign-in, an address where
  two kinds of device answer. Taking a KVM off says when Windows kept its password record, and names it.
- The 22 rare edge cases that 0.2.1's release notes listed are fixed, among them a restart into BIOS setup through a
  slow qKVM server, removing a card while its picture loads from a stalled disk or share, a JetKVM's password after a
  settings backup is restored, and a server board's retry after its controller ends the session.
- Also fixed: the BIOS setup question no longer promises to show the setup where the screen cannot be shown; a PiKVM
  or GL.iNet KVM with several inputs lets no short power press through at a start before its picture is known; and the
  first still of a server's console, a VNC server or a Proxmox VE guest is no longer taken half drawn.
- Security, from an outside review: a server board's or Intel AMT PC's open live view, and any typing, now ends
  and sends nothing once another machine answers at its address, even if the right one answers again a moment
  later. Video with far more pieces than any picture has is refused. The record of refused passwords has a size
  limit, and a hold still in force survives a restart. A qKVM server's machine ids "." and "..", and a last seen
  time too large to hold, are refused.
- Security, from a second review: Windows no longer fetches anything a device's or server's certificate names from
  inside qKVM, where it could sign on as you; one taken on Windows' word that does not send its whole chain is refused,
  and says so. A crafted still can no longer hold a picture decoder for minutes. On a PiKVM or GL.iNet KVM with several
  inputs, virtual media is mounted, and its restart pressed, only while the computer its question named is on screen,
  and on one whose inputs cannot be read, only where the KVM says it has no switch. A wall's file or an edit can no
  longer bring in a second certificate for a Proxmox VE host on the wall. Over plain HTTP a KVM's password goes only on
  the connection that just answered as such a KVM does, a JetKVM's number and its line go to one address of its name,
  and a PC with Intel AMT says what anything on the way could do. Install and restart is refused while qKVM runs as an
  administrator.
- Windows on Arm: the ARM64 program does all of the above, and the test that failed there at 0.2.1 (test code only) is
  fixed. It is still guarded less than the x64 program.
- Known limits: narrower forms of a few of those 22, and some other rare cases, remain; each needs several unusual
  events at once. The likeliest: a boot choice that another tool sets on a server board in the seconds of a start into
  BIOS setup can be cleared where the board leaves its boot settings out of some answers; and quitting qKVM while a
  picture is read from a stalled disk or share leaves it running unseen until the read ends. A name with several
  addresses is looked up anew at each later connection, which a certificate, or a PC's number with Intel AMT, holds to
  the device it was added for; nothing holds a KVM over plain HTTP to it. A revoked certificate taken on Windows' word
  is let in unless Windows already knows it was revoked.

## 0.2.1 (beta)

- With a qKVM server 0.4, what you ask of a machine goes to the machine you asked it of. Power buttons, keys,
  typed text, saved actions, runs over several machines, a PC's view and the live view name the machine its tile
  is at. Keys and text from a machine's menu and boxes, and the large view's Ctrl+Alt+Del and Alt+F4, also name
  the computer on the KVM's screen; what you type into the large view while you control it goes to the computer
  you see there, as on the page. Where an admin has pointed the tile at another
  machine meanwhile, or another computer is on the screen, nothing is sent and the corner says so in the server's
  words; the wall is fetched again, and nothing is sent again by itself. Keys and text from a menu or a box are
  not sent at all where which computer is on screen is not known. A qKVM server 0.3 is sent what 0.2.0 sent it.
- With a qKVM server 0.4, a machine's menu, its question, and the Send keys and Type text boxes close when the
  tile is pointed at another machine while they are open. The two boxes send to the computer that was on the
  KVM's screen when they opened, and a question about keys or text names its port ("Ctrl+Alt+Del on rack 1,
  Build box (port 2)?").
- After a tile was pointed at another machine while its large view was open, the large view shows the machine
  that is there now: its live view still ends, and its header no longer keeps the old address.
- With a qKVM server 0.4, a large view whose live picture dropped opens it again only for the machine it was
  opened for. Where the tile is at another machine by then, or the server names the machine anew (as across its
  upgrade from 0.3 to 0.4, where it named none before), or refuses the live picture, the corner says why, and
  says to close the large view and open it again where that is what helps. After the tile is pointed elsewhere
  or the machine is named anew, what the large view would send to it (its menu, Type text, port buttons,
  console, Ctrl+Alt+Del and Alt+F4) is refused, in this program's own words, until you close it and open it
  again.
- With a qKVM server 0.4, the wall's pictures, how each machine is, the computers a KVM can wake, the way into a
  server's console and the Media box's lists are of the machine at its tile as the wall shows it. Where an admin
  has pointed a tile at another machine, nothing of that one is shown or listed under the old one's name: the wall
  is fetched again, and an open Media box closes and says why, so that it never mounts an image on the machine
  put there.
- A menu, its question and the boxes close when the machine they were opened for is shown at another address
  since (a KVM of this PC's own wall that was edited, say, also where it was given another certificate or user
  at the same address), and what you confirmed for it is not sent to it then, however soon after the edit: the
  corner says why. Its tile is drawn afresh, with nothing of the machine that was there before.
- Keys, typed text, Ctrl+Alt+Del and saved actions for a KVM of this PC's own wall with several inputs, as the
  page sends them for its KVMs: they name the computer on its screen ("Ctrl+Alt+Del on NAS, port 2?"), the KVM is
  asked which one is on screen right before they go, and where another is on screen, or it does not say, nothing
  is sent and the corner says so. While which one is on screen is not known, no keys are sent, and the large view
  offers no Ctrl+Alt+Del, Alt+F4 or Type text (nor for a qKVM server 0.4's KVM then). A PiKVM or GL.iNet KVM of
  this PC's own wall that has shown one input is asked the same way right before its keys go, and they go only where
  it says it has no switch: where it lists several inputs by then (a switch put in, or one that came up after the
  program started), or does not answer, nothing is sent and the corner says so. Its large view's Ctrl+Alt+Del and
  Alt+F4 are asked and sent as an action too, never over the live view. The keys go within half a second of that
  answer, as on the page, also to a KVM that closes its connection after each answer. Where it takes longer to let
  them in, they are not sent and the corner says so, over plain HTTP as well. qKVM remembers across its starts
  which of these KVMs have shown several inputs: after a power cut that restarts the PC and the KVM together, one
  whose switch is still coming up is not taken for a KVM of one input, and keys that name no computer are not sent
  to it. It is taken for one of one input again once qKVM has seen its switch say for ten minutes that it has none,
  however those minutes are split over qKVM's starts, the last two of them without a break. Where what qKVM
  remembers of them cannot be read at a start, each of these KVMs is taken for one that has shown several inputs
  until then, and its log says so.
- After keys or a text was refused, nothing sent, you have the large view's keyboard and mouse back, as on the
  page; after one that got no answer, or where their giving back was not confirmed in time, you take them again
  yourself.
- With a qKVM server 0.4, a tile pointed at another machine is drawn afresh: the last picture of the machine that
  was there is not shown for the one there now, also while the wall's pictures are paused. A picture asked before a
  machine was taken off the wall and put back is not shown on the tile that came back.
- A PiKVM or GL.iNet KVM's live picture over plain HTTP no longer lets the KVM fill qKVM's memory while qKVM is
  busy: qKVM reads it on a connection of its own and takes no more than it shows, and it comes as fast as
  before.
- What a qKVM server answers is taken no further than qKVM accepts of it, also while qKVM is busy.
- With a qKVM server 0.4, nothing is sent to a machine without naming the machine at its tile: power buttons, keys,
  text, a PC's view, the console, the computers to wake, the Media box, a picture of the machine and the live view.
  This could happen just after the server was updated from 0.3 while qKVM still showed the wall from before, or
  for a tile the server named no machine at. Now nothing is sent, the corner says why, and the wall is fetched
  again, for a Media change or an upload as for the rest. A call that names its machine is no longer sent to a
  server that was put back to 0.3 once contact with it came back, which would have ignored the name, also where
  another call brought contact back first, or where the server's version cannot be read. How a machine
  is shown is likewise taken only where the server names the machine at its tile. Before a power button, keys,
  text, a PC's view, an upload or a Media change that names no machine, qKVM asks the server its version again
  where it last heard it more than a few seconds before, so an update between two looks of the wall is caught too.
- The live view asks the server for the machine it shows. After you signed out and in again, a late answer from the
  server could have it ask for the machine that was at the tile before.
- A display link pasted with a server's address now opens that server's display wall even where this PC was kept
  signed in to the server as a person. Before, the person's wall opened instead, with its controls, and the link
  was not used. Once the link is taken, this PC no longer keeps the person signed in to that server, so the screen
  comes back by its link. An answer that says the link is a person's account, not a display screen's, as a page that
  is no qKVM server may give, is refused and signs nothing in.
- With a qKVM server 0.3, a tile an admin pointed at another address is drawn afresh too: a window whose pictures
  were paused kept the last picture from the old address.
- Answers a qKVM server never gives are no longer taken as meaning something: a wall that lists one machine twice,
  a Media list without the mark of the machine it was made of, and a switch whose inputs cannot be read (a list of
  inputs with an entry that is no input is one), to which keys are then not sent.
- A server controller on this PC's own wall that you sign in again for another server at the same address, or,
  where the server gives no number of its own, for another node of its controller, is another device to what you
  asked before: a power question left open across that change is not sent. The server
  a new card takes at its first look is no such change: what you had open for it stays.
- A server controller's password and its web page's password go only on the connection where qKVM read the
  controller's service root just before, and the console's pass is asked for only there. The pass then goes, with
  the web page's session, on the console's own connection. In 0.2.0, over plain HTTP, the passwords and the question
  for the pass could go on a new connection instead (where the controller closed the connection after its root, or
  the network library qKVM uses made a new one), to whatever answered there; over HTTPS they were held to that
  connection. Now, over plain HTTP, where that connection is gone, or anything came on it unasked, none of them is
  sent and the card says the controller closes its connection.
- A VNC server that ends every connection is no longer said to be offline for a moment at the end of a wait
  between its connections, which could raise an alert that it went away and came back.
- A rare crash as a connection to a device ended, when a view closed, a device was removed or closed
  its side, or qKVM quit, is fixed.
- Start into BIOS setup goes only while the machine's power is as it was when you were asked: a machine that was
  switched on while "Switch on into setup" was asked is not restarted, and one that went off while "Restart into
  setup" was asked is not switched on, nor is one whose power is not known by then. The power is asked again at
  your Yes, of a qKVM server as of this PC's own wall; of a qKVM server that is the server's own look, which may be
  up to 4 seconds old, so a server switched on within those seconds is still restarted, and one shut down within them
  may be switched on by the server's restart. Nothing is sent where it
  changed, and the corner says to ask again. A server board of this PC's own wall is held to it too, as its power is
  read right before its setup is set, and again right before its restart or switch-on goes: a server that went off,
  came on, or whose power cannot be read by then is sent nothing, and its BIOS setup override is cleared again.
- A large view, its keys and menu, and the Media box of a KVM of this PC's own wall stay with the KVM as it was when
  they opened: once it is edited to another address, user or certificate, nothing is sent or listed there and the
  corner says so. A large view whose machine is reached elsewhere since lets its picture go and does not open again
  by itself, so the last picture of one machine never stays under another's name.
- The question before Alt+F4 or Ctrl+Alt+Del from a large view names exactly the keys that go: with Shift or Win held
  on the keyboard on the screen, it asks about Shift+Alt+F4 (say), and no longer says that it closes a window.
- Where something pressed from here may still be down on a machine, keys, a text or a saved action wait until its
  keyboard and mouse are taken again there, also once its large view has shown another machine, from another window,
  or from a run on several machines. And a word that keyboard and mouse were given back for a text, heard after its
  time, no longer starts that text.
- Ctrl+Alt+Del and Alt+F4 from the large view of a KVM that takes no keys as an action are held to the machine and
  the computer on its screen as the rest are: where either is not as you saw it, nothing is asked or sent.
- A console asked for one machine is not opened once the wall shows another machine at its tile, or the machine at
  another address, by the time its pass comes.
- A late refusal for one machine no longer closes a menu opened since for another. A mount or change with no answer
  is told in the corner also when its Media box was opened again meanwhile. And the progress of another upload of the
  same name is not shown as this one's.
- Keyboard and mouse held on a KVM with several inputs are given back once the wall hears that it shows another
  computer than the one they were taken on (switched at the KVM itself, or by somebody else), and the large view says
  so: take them again for the computer shown now. A switch made from that window keeps them, unless the KVM refuses
  it or does not answer it as done, or they were given back meanwhile other than for Type text, a text, keys or a
  saved action, however long those go. Type text, which keeps them while its box is
  open, and a text, keys or a saved action, which give them back while they go, take them again only where the KVM
  still shows the computer they were held on, or one switched to from that window: after such a switch made elsewhere
  they are given back, and the large view says so; where the KVM says no input by then, or has not answered which
  for 8 seconds, however often they were taken again meanwhile, nothing is taken until it says one. While they are held,
  qKVM asks which input the KVM shows every second, and goes on asking while a report does not say, so that the one
  that says again is heard within the second: of a KVM of this PC's own wall that KVM alone, told as soon as
  its switch has said it however slow its other answers are, and no other KVM of the wall sooner than usual; of a KVM on a qKVM server, the server's status, which it answers from its own look
  of up to 4 seconds old. Keys typed in the moment between such a switch and that answer still go where the switch
  is, and with a qKVM server, also until the server has read the switch itself: no KVM says which of its inputs a
  key reaches. They are given back too, and the large view says so, where no answer about which input the KVM shows
  has come for 8 seconds (a server that is slow, or has stopped answering; an answer that says no input, or one of
  this PC's own wall whose switch did not answer in time, is none): the keys would go where the switch is, with
  nobody to say which.
- Keys for a PiKVM or GL.iNet KVM with a switch go within half a second of the KVM's answer that the computer
  they were typed for is still on screen, counted from when that answer came and no longer from when qKVM took it
  up. Where qKVM was too busy to send them in that time, none are sent and the corner says so. A KVM slow to
  answer, or one that closes its connection after each answer, has them sent all the same.
- Which PiKVM or GL.iNet KVMs showed several inputs is no longer taken for none at a start after its record was
  put aside as unreadable and no new one was written in its place (the disk full, or the power gone between the
  two): it is taken as unreadable, so each such KVM may still have several inputs. So it is where settings that
  could not be read are kept aside beside the ones read, whose KVMs may be put back: nothing is written then of
  the KVMs read alone.
- A KVM held back for showing another card's certificate stays held where that card was renewed and then taken
  off the wall while a third card is still known by the old certificate. Where a look at the KVM then shows the
  renewed certificate of the same card, the hold goes by that one from then on.
- Keys or text for a PiKVM or GL.iNet KVM sent just before qKVM locked or made a wall screen are no longer signed
  in for anew and sent again where the KVM refuses their session: they are said to be stopped.
- A PiKVM or GL.iNet KVM whose switch answers in an unexpected shape (an "ok" that is not a plain yes among them),
  or with a "not found" that is not kvmd's own, is no longer taken for one without a switch.
- Keys or text for a PiKVM or GL.iNet KVM with several inputs are no longer sent where the input they were meant for
  has been renamed on the KVM since: they are stopped, and the corner says so.
- Where a PiKVM or GL.iNet KVM refuses keys or a text, its own words of the refusal, which may repeat what was typed,
  are no longer shown: qKVM says it in its own.
- A KVM tile no longer goes back to the computer it showed before after a newer read of the KVM's switch, also in
  the KVM's first look, and keys stopped while the switch was read still count what it said, also where it failed
  or said what is no word of the KVM's.
- Keys or text whose read of the KVM's switch was overtaken by a newer read that shows another computer on screen
  are not sent: the corner says so.
- A picture of a KVM's screen asked just before another computer came onto it, or its input was called otherwise
  (renamed, or another computer put on it), is no longer shown for that computer. A screen that changes under the
  asking does not keep whoever asked waiting longer than the patience that asking had.
- The record of which KVMs showed several inputs is written again, within half a minute, once a write of it
  failed, no longer only with the next change, and no longer keeps
  KVMs that were taken off the wall by another version of qKVM, unless settings that could not be read are kept
  aside beside the ones read: their KVMs may be put back.
- Changing the user of a KVM of this PC's own wall, with a new password: the password kept for the user before
  is taken out of Windows Credential Manager first, and is never sent with the new user name to whatever answers
  at that address. Where it cannot be taken out, or Windows cannot say whether it is, nothing is changed and the
  old password is put back. Where saving is cut off between the two (the power gone), the KVM has no password and
  its card asks for one: the one limit of this order, since keeping both would take a second entry in Windows
  Credential Manager, which an older version of qKVM would leave behind. Where the new password cannot be kept
  after the settings were written and the settings cannot be put back either, the card asks for a password, is
  no longer left with the driver of the user before, and the change is said to be saved without its password.
- Changing the user of a KVM of this PC's own wall, with a new password, where no password was kept for it:
  the settings are written first and the new password after them, as where one was kept. Saving cut off between the
  two leaves the new user and no password (the card asks for one), and no longer the new password beside the user
  before.
- Changing the user of a KVM of this PC's own wall, refused after the password kept for the user before was
  taken out of Windows Credential Manager: where Windows does not take it back either, you are told that it has to
  be typed again, also where the settings could not be written (you were told only that they were not), and you
  are no longer told so where the password is still kept after all.
- After you edit a PiKVM or GL.iNet KVM of this PC's own wall while another computer has just come onto its screen
  and no look has seen its picture yet, a short press of the power button stays refused until a look has, as it did
  before the edit, also in the moment before its first look.
- A look that was under way when another computer came onto a KVM's screen no longer shows the picture and size of
  the computer before under the new one's input, also the first look of a KVM with several inputs. Until a look has
  said its picture, such a KVM's card does not say that its power is off, and a short press of the power button is
  refused where its board says off.
- A KVM added to this PC's own wall, or taken from a file, is given an id that Windows Credential Manager holds no
  password record under, so it never writes over or uses a record that another list of the same Windows account
  keeps (the id is asked about to see that nothing is there, and what is found is looked at no further). Where
  Windows cannot say it for nine ids in turn, the KVM is not added, and nothing is kept or forgotten.
- A refused change of the user of a KVM of this PC's own wall now says so where Windows said it put the old
  password back and does not hold it, and where Windows cannot be read afterwards, that it could not be seen
  whether the password is still kept: you were told the password was still there, or that it was gone.
- A refused change of the user of a KVM that has no password no longer says that its password has to be typed
  again.
- Changing the user of a KVM of this PC's own wall together with its address, where Windows Credential Manager
  still holds an old password for the new address (a backup of the settings put back leaves one), the new
  password is kept first, so that saving cut off in between never pairs the new user with that old password.
- Changing the user of a Redfish server of this PC's own wall, refused because Windows did not keep the new
  password, no longer loses the note that a start into BIOS setup may still come.
- Editing a PiKVM or GL.iNet KVM of this PC's own wall twice in a short time can no longer lose or leave behind
  the refusal of a short press of the power button.
- Keys sent to a KVM after a read of its switch no longer go out past their half second where qKVM was held up
  just then: over HTTPS on a kept connection none of them is sent, and over plain HTTP what is left of them is not
  sent once their time is over.
- A request on a kept connection that closed before anything of it was sent is asked again on a new connection,
  no longer said to have perhaps reached the device.
- An answer framed in a way qKVM does not read is refused instead of misread, and a connection whose answer is
  framed two ways at once is no longer used for the next question.
- A console or KVM connection let in with words other than WebSocket's own, or sending a message's parts out of
  order, is ended, as on the web; and a device asking "are you there" faster than it takes the answers no longer
  grows qKVM's memory.
- A server's screen no longer ends qKVM where this PC has no memory left for a new picture of it: that picture is
  not shown, and the next one is, whole, so that no part of the screen stays as it was.
- A server's screen where small things change far apart (a clock in one corner, a cursor in another), or where a
  fair part of it changes, no longer has qKVM copy much of the picture each time while the screen waits for it.
- A KVM's live picture that stalls asks the KVM for a whole picture no more often than meant: two asks could go
  out close together, also where a window was opened while an ask of the stall was still to go out.
- A text that waits for keyboard and mouse to be given back, where the KVM answers at once and the text is written at
  once, no longer leaves them untaken: they are taken again a moment later, as where the answer came late.
- What may still be down on a machine is known by the machine as its tile pointed at it, and not by the tile alone:
  a tile pointed at another machine is not held to what is down on the one before, and taking keyboard and mouse on
  the machine now there no longer says the one before is clear.
- A start into BIOS setup whose power answer comes after its tile was pointed at another machine opens no large view
  of that machine. An answer to a mount or an unmount that comes after you signed out, or in again under another
  account, is told to nobody, and a Media box that is left lets go of what it had asked. A late refusal of a saved
  action that was changed meanwhile no longer says it of the one that is saved now.
- A tile that comes to name another machine no longer shows the earlier machine's picture counts and diagnostics.
- A question that may go only on the connection the question before it was answered on is no longer sent anew where
  that connection is gone, where its answer would have no end, or where it is larger than a connection takes: it is
  refused, nothing is sent, and the connection kept for the next question is left alone. A question that carries a
  password goes only right behind the question that read the controller's service root, on its connection, with no
  other question between them: asked in any other place, it is refused and nothing is sent. And an answer that its
  asker deletes as it is handed over is no longer touched afterwards.
- A password that goes only right behind the question that read the service root is no longer asked where that
  question was let go of while it waited for its turn, and no longer over HTTPS by an asker that does not hold its
  questions to one connection: it is refused, nothing is sent, and no connection is made for it.
- An answer without a body (204, 304) that is framed two ways at once ends its connection, as other answers so framed
  do; and a goodbye said while the connection's thread is at its last taking goes before the connection ends.
- Start into BIOS setup on a server board of this PC's own wall no longer restarts the server where, right before
  the restart, another tool's boot override shows in place of its BIOS setup boot override, or where that override
  was known set and shows cleared meanwhile or is not said: nothing is sent, and the corner says so. A restart the
  board asks to sign in for again is checked again the same way before it goes. Where the board only queued the
  change and first shows it right before the restart, its card no longer goes on saying the change may still come.
- With a qKVM server 0.4, a large view's live picture and console, the computers a KVM can wake, a picture of a
  machine and the Media box's list are not asked for once the server answers as a version before 0.4, or as one whose
  version cannot be read, whether they waited while the server could not be reached or not: such a server would give
  what is of whatever machine is at the tile.
- A wall screen opened by its display link takes the screen's own session only: a server answer without one, or
  that does not say it took the link, is not taken, and the screen is not shown under a session this PC had before.
- An upload to the Media box that you stopped while the server could not be reached is no longer sent once it can.
- A server that begins refusing a machine's picture and then sends nothing more is treated as no longer reached, so
  that what answers there is checked before anything else is sent.
- The wall no longer keeps a note of every tile that went from it for as long as qKVM runs.
- A KVM's answer on a kept connection is told a turn of the loop after it came, and not from inside the connection's
  own delivery: whatever waits for the next answer there no longer finds it held until that returns, and deleting what
  asked, or its connection, as the answer is told no longer frees what the delivery is still using. (So it is for the
  questions qKVM asks itself: whoever is handed a question's reply to follow it, and connects its own observer to the
  reply's end, hears the end from inside the delivery, as before; and a reply it deletes before it ended, without
  stopping it first, is told to nobody. No part of qKVM does either.)
- Keyboard and mouse that a machine grants only after its KVM's last word of which computer it shows has grown old are
  given back at once, not after the next look a second later. After you move on to another machine, the word of the
  one before no longer counts for it: keyboard and mouse taken again after keys wait for that machine's own word.
- A key pressed in the window, or a box opened in it, while keyboard and mouse wait for the KVM to say which computer
  it shows no longer lets them be taken again behind your back: they are not taken again, and the bar says so. They
  are not taken again either once the window left the front, or when the KVM's word arrives after the time allowed for
  it was over.
- A late refusal of an earlier switch of a KVM's input no longer cancels what a later switch to the same input made
  from this window expects, so that keyboard and mouse stay held on it.
- Leaving one server no longer takes away the notice and busy mark of what the Media box sent out at another: that
  stays until its answer comes, or until you leave that server too.
- A sign-in that qKVM asks, and that is refused before it is sent, no longer leaves its password in memory. (A body
  that whoever asked keeps as its own, and has sent out by the connection's lower call itself, is left as it is.)
- A live view asked for on a KVM of this PC's own wall that was edited before the view could open (its address, user
  or certificate, say) is refused, in words, and not opened on what the KVM is now.
- On a KVM with several inputs, a read of its input that fails late, or that is older than what is already known, no
  longer passes for a fresh word of which input is on screen: the eight seconds a word may stand for are counted from
  a read that brought one. The signal and the size of the screen of the input that was shown before are no longer
  shown for the next one before it has been looked at.
- A server's screen read from its controller's console, where two small changes at the two sides of it came together to
  an eighth of the picture or more, was sent on to the large view whole and uploaded to the graphics card whole, 6 MB
  at 1080p. Now only the rows they are in are.
- A start into a server's BIOS setup is no longer told as a restart done, on a board that keeps the override for every
  boot, nor as a switch-on the controller accepted, where the controller refused or never answered it, or only
  accepted the restart to do later, or where another tool cleared the override after it. Words of the controller said
  beside the restart no longer end in a restart into the setup that was not seen.
- With a qKVM server put back to a version before 0.3.2, or one whose version cannot be read, a mount, unmount, delete
  or upload from the Media box is not sent once contact with it came back, whether it waited for that or not: such a
  server would do it to whatever machine is at the tile.
- Where another tool's boot override showed on a server right before its restart, so that nothing was restarted, that
  override is left as it is also when the server's controller then does not say the override, and also where the
  server had been switched off by then.
- On a board that keeps the BIOS setup override for every boot, a server is restarted into its setup only where the
  controller answered the change as made in full, no longer where its answer showed the override for the next boot
  only. A change the controller answered without showing it, and that the server shows cleared right before the
  restart, no longer has the server restarted.
- A sign-in or a wall screen's display link whose answer gives two sessions (a proxy's beside the server's, say) takes
  neither, and is told as an answer not understood, no longer as a sign-in done. One that also ends a session for
  another path is taken. A display link's answer whose account cannot be read is treated as the server no longer
  reached, and the session this PC had with that server is let go of; one that comes after you signed in again
  meanwhile changes nothing.
- A Media change or upload that a qKVM server refuses because another machine is at the tile now has the wall fetched
  again.
- A sign-in stopped because the account must first set up two-factor sign-in no longer leaves its session behind:
  the server named again asks for the password, and no question after carries that session.
- A sign-in kept signed in, for an account that must first set up two-factor sign-in, no longer has its session kept
  with Windows' secrets, not even for a moment.
- A sign-in whose answer gives no session of the server's (none, or one for another path only) is told as an answer
  not understood, no longer as a sign-in done.
- A late answer to an earlier sign-in or display link of a wall screen no longer replaces or ends the session of a
  newer one with the same server, nor has the wall say that contact is lost.
- After contact with a qKVM server was lost, what waited for it is no longer sent where something other than qKVM
  answers there by then, also where an earlier answer of the server's came late.
- With a qKVM server put back to a version before 0.4, a wall or a machine's state that names a machine in a way
  this program does not read no longer lets what names its machine go to whatever machine is at the tile. A version
  damaged after its numbers ("0.4..") is no longer read as 0.4 or 0.3.2, and nothing that names its machine is sent.
- After a qKVM server was updated from 0.3.1 to 0.3.2 in place, a Media change is no longer refused until the
  program loses contact with the server and finds it again.
- A qKVM server whose version reads in a shape this program does not know ("0.4.." say) is no longer sent a power
  press, or anything else that names no machine: such a server may name its machines, and would do it to whatever
  machine is at the tile.
- With a qKVM server put back in place to a version before 0.4 or 0.3.2, with nothing failing meanwhile, a press, a
  live view, a console or a Media change for a machine of the wall asks the server its version first, also a moment
  after the server last said it, and a picture does where that was longer ago than one look of the wall or the wall
  names its machines no more. None is sent to a server that would do it to whatever machine is at the tile.
- A press or a Media change that waited for a qKVM server to say its version again is no longer sent where the program
  was locked, the wall was left, or another session was taken meanwhile.
- Where nobody is signed in to a qKVM server, a cookie of qKVM's name that a proxy in front of it sets for another path
  no longer has the server's address asked for again and again.
- Where two questions of who is signed in to a qKVM server crossed, behind a proxy that signs people in, the later
  answer no longer gives its account while the session is the other one's. A sign-in or a display link answered after
  the session changed is no longer told as done.
- A sign-in or a display link whose only session says no path, or names a host, is told as an answer not understood,
  as one for another path is.
- Coming back to a qKVM server where no session was kept, a late answer to an earlier display link or sign-in no longer
  gives the new visit a session, nor has the wall say that contact is lost, also where that answer came while you were
  away from the wall.
- A qKVM server that gives its version as a number, as nothing, or with spaces or line breaks in it is no longer taken
  for one from before versions were given: a power press, or anything else that names no machine, is not sent to it.
- A press that waited for a qKVM server to say its version is no longer sent where the wall meanwhile shows another
  machine at that tile.
- A Media change picked from the list of a qKVM server before 0.3.2 is refused once the server says it is 0.3.2 or
  later, and the list is to be opened again.
- A start into BIOS setup through a qKVM server has the machine's power read again after the server said its version,
  right before the start is sent, and is not sent where the power changed meanwhile.
- A console, a live view, a new order of the wall or a wall file that waited for a qKVM server to answer again is no
  longer sent where the program was locked, the wall was left, the file box was closed, or another session was taken
  meanwhile.
- A sign-in whose answer does not say that it went well, or who was signed in, no longer keeps the session it came
  with, and is told as an answer not understood.
- Opening an incident no longer fails as unavailable where a proxy in front of the qKVM server gives a new session with
  every answer and the regular check of who is signed in crossed it.
- A sign-in to a qKVM server that was still connecting when you named another server is ended, and is never let through
  by the certificate the other server is known by. The certificate you are asked to trust is the one kept when you say
  yes, whatever a connection of an earlier visit showed meanwhile.
- A start into a server's BIOS setup no longer restarts the server where the controller's answer to the change
  pointed at the server itself and another tool cleared the change right before the restart.
- An upload you stopped while the server could not be reached is told as stopped, also where what answers then is no
  qKVM, and no longer as not sent.
- Keyboard and mouse held on a machine of a qKVM server whose tile was pointed at another machine are given back after
  the time allowed, also while the new wall has not come: what was known of the machine before no longer counts as a
  fresh word of which computer is on screen.
- A question to a KVM that whoever asked it stopped (an upload you cancelled, say) is told as stopped, no longer as a
  connection that failed.
- A sign-in's password is written over in memory by whoever lets go of it last, where qKVM asks the sign-in: also
  where what asked it keeps a copy of its question and ends the asker as the answer, or its refusal, is told. A
  question that its caller keeps whole beside the question given to the asker is the caller's to write over.
- Keys, a text or a saved action that is called off, where what it is told ends the large view or begins another
  action, no longer touches what ended; and the taking again of keyboard and mouse that was to follow waits only for
  the calling off, not for what the refusal began.
- Keys or a text begun right after an earlier one on the same machine was refused no longer have keyboard and mouse
  taken again beside them by the earlier one's posted taking again.
- Keyboard and mouse that whoever sits here takes by hand are no longer carried along to another computer of a KVM
  when somebody else switches it. This happened where a switch asked for from this window was accepted, keys or a
  text were then begun, and the taking again of keyboard and mouse that was to follow was dropped (by another action,
  by calling the text off, or because it could not be made): the switch stayed expected for half a minute.
- Keyboard and mouse are not taken again beside something that another window began at the same machine while they
  were being waited for; the bar says so, and they are taken when the person takes them.
- A refusal that ends the control while keyboard and mouse are being given back no longer touches the control once it
  is gone, also where the refusal comes at once.
- A key that Windows never heard go up, where such a refusal that comes at once ends the control, is still known to
  the next window that takes keyboard and mouse. Keys or a text called off because the window was closed, was taken
  from the front, had its KVM's line end, or was pointed at another machine no longer touch the control where the
  refusal ends it.
- A refusal of keys or a text that begins an action which asks for a switch of the KVM's input of its own no longer
  clears that switch from what is expected. The taking again of keyboard and mouse that was posted, and that whoever
  sits here took by hand before it went, is no longer made, and leaves no switch expected.
- Keyboard and mouse that the KVM grants again, also at once inside the call that asks for them, while something else
  that was begun at the same machine since they were asked for again is still under way there are given back, and the
  bar says so. What began and was over in between is not seen. A window that ends while a text waits no longer
  touches a control that its refusal ended, and a saved action's runner that was left for another no longer holds the
  old control back for what is under way.
- Where a KVM's line closes while keys are let go of, or says yes that nobody waits for while a text waits for keyboard
  and mouse to be given back, and the text's refusal ends the control, nothing of that control is touched after it.
  A key that Windows never heard go up is still known to the next window where such a refusal first took keyboard and
  mouse again and then ended the control.
- Keyboard and mouse that whoever sits here takes inside a refusal, or takes over from another before a taking again
  is made, no longer leave the switch of the KVM's input that was kept for that taking again expected. A refusal that
  only asks for a switch of its own is not followed by a taking again beside it, and keeps that switch expected. A
  take by hand no longer clears a newer switch that was asked for between the taking again being posted and made.
- A window's saved actions that go on to another control or end no longer leave the old control's waiting taking
  again unheld by what is under way, and no longer take away the look at what is under way that another window's
  runner gave that control.
- Where a KVM's line closes while keys are let go of, as keyboard and mouse are given back for a text, for keys, or
  because the KVM granted them to nobody who waited, the program no longer stops: nothing more is asked of the line
  that ended, and a giving back that the line answers at once leaves nothing owed. Where what a grant tells, or a
  taking again's yes that comes at once, ends the control, nothing of it is touched after that.
- Keyboard and mouse are not taken again beside what is under way on the machine as they are taken, also for a text
  from the Type text box and for keys or a saved action that were given the machine's keyboard and mouse back first. A
  taking again that waits is called off, and the bar says so, when what was under way there is no longer looked at.
  A taking again soon after a take by hand no longer has the time for a first word that the take by hand had: where
  the KVM's word of its input is old by then, keyboard and mouse are given back at once.
- Something typed before a taking again that was posted is made calls that taking again off. A take by hand while the
  taking again waits for the KVM's word, or inside the refusal, no longer clears a newer switch of the KVM's input that
  was asked for since, and no longer leaves the one kept for the taking again expected.
- Keyboard and mouse taken inside the refusal of a giving back stay swallowed from Windows and are counted once, as
  they are taken anywhere else.
- A window that ends, or goes on to another control, calls off only the text, keys or Type text box that it asked for:
  what another window asked for at the same control goes on, and a Type text box that held keyboard and mouse at the
  control that was left gives them back there.
- The question about Ctrl+Alt+Del or Alt+F4 in the large view closes when the keys would go to another input of the
  KVM than the one it was asked for, and a yes that comes late sends nothing.
- On a board that keeps the BIOS setup override for every boot, a start into BIOS setup no longer writes "Disabled"
  over a boot choice that somebody set after the override was read cleared: it is left as it is, and the press says
  that something else cleared the override and that qKVM sent nothing over it. A board that shows the override for
  every boot at the read before the restart and for the next boot only after it is read as it is then: a boot that
  takes it ends the wait as a start into BIOS setup, and nothing is cleared after it.
- A server whose restart its controller answered with an error of its own, and whose BIOS setup override was then seen
  cleared (by a boot, or by another tool) or changed to another tool's, is no longer told as restarted into its
  setup, or as restarted: the press says that it is not known whether the server started into its setup, and the
  other tool's override is left as it is. A read that comes at the very end of the time allowed for the restart is
  counted as the others are.
- On a board that keeps the BIOS setup override for every boot, a start into BIOS setup that saw the override
  cleared by something else is no longer told as a start that took it where another tool then set it again and
  cleared it again with the server still on: the press says it was not seen to start into its setup, and the
  warning that an earlier change was only queued by the controller stays on the server's card. Where the first read
  after the restart is the one that sees the override cleared by something else, nothing is written over it, and
  where that read shows the override for the next boot only, it is cleared as that.
- Where such a press sees the override cleared by something else, and the controller then says nothing of the boot
  override at the end, the press says that it is not known whether the server's later boots are ordinary ones. It
  said that they were.
- A start into BIOS setup that switches a server on, and that its controller answered with an error of its own, is
  told as a switching on, not as a restart.
- Another tool's boot override that qKVM sees while it looks for its own change, or while it asks the controller
  again after being signed out, is left as it is also where the end of the time allowed for the restart comes while
  that read is on its way, and where the reads after it say nothing of the override.
- A PiKVM or GL.iNet KVM with several inputs, whose card was made again while another computer had come onto its
  screen (an edit, or a start), no longer lets a short press of the power button through on the strength of its
  first look: that look may have asked the picture of any of them, and the press stays refused where the board says
  off until a look that began after the input on screen was known has said the picture.
- The first look of a PiKVM or GL.iNet KVM, and the first time its switch says which computer is on screen, no
  longer leave a picture, its signal and its size that were seen before that under the input that is then shown: a
  picture that was on its way is asked again.
- Keys sent to an input of a PiKVM or GL.iNet KVM after a read of its switch that a newer one overtook are no longer
  sent where the newer read says the same input is called otherwise than when the keys were named for it.
- A PiKVM or GL.iNet KVM of this PC's own wall that shows several inputs for the first time late, after its address,
  user or password was edited, is kept as one with several inputs also then: keys that name no input are refused,
  and a short press of the power button is not let through on a board that says off, as it was before the edit.
- Where Windows holds a password record under some of the ids drawn for a KVM added to this PC's own wall, and
  cannot say it of others, the count of ids it could not say it of starts again at each record found, and no more
  than 64 ids are asked about in all: the KVM is not added after that, and nothing is kept or forgotten.
- A file of KVMs taken into this PC's own wall that Windows did not keep no longer forgets a password record under
  the id of a KVM of it that had no password: only what the file wrote is taken out again.
- A refused change of the user of a KVM of this PC's own wall together with its address, where Windows still holds
  an old password for the new address (a backup of the settings put back leaves one), now says so where that
  password could not be put back, or could not be read to see whether it is still kept.
- Saying yes to the certificate of a KVM of this PC's own wall whose password was lost, where Windows holds a password
  record saved for that certificate at its address, now takes that record as the KVM's password, and its card says
  that a password is kept, and not that none is.
- A start into BIOS setup is no longer restarted over another tool's boot override that qKVM saw earlier, where the
  last read before the restart says nothing of the override (a change the controller only queued, whose task was
  followed): nothing is sent and the press says so. Where a later read shows qKVM's own override, or none, the earlier
  sight of another tool's no longer holds the clearing back, and its own override is cleared. A server's computers
  read anew after a sign out, the whole search for the server included, count as the other reads do.
- A restart whose time comes while the server is read anew after a sign out waits for that read for ten seconds at the
  most, then ends and clears the override. Over HTTPS, a restart that has to wait for a new connection is not sent
  once its time is over.
- A change of the BIOS setup override, or its clearing, that is asked again after a sign out is not sent over what the
  server shows by then: another tool's override set meanwhile, or none said at all, is left as it is.
- When qKVM ends while a start into BIOS setup is under way, the clearing it sends as the connection goes is held to
  what it has seen: nothing is written over an override that was seen kept for every boot and is read cleared, over
  another tool's override that was seen and that the read does not say, or, for a server known by its controller
  alone, over a computer at its place when the controller no longer lists it alone.
- Where a start into BIOS setup was seen cleared by something else, what is said as qKVM ends says that nothing is
  sent and what stands is left as it is. A result that says the next boot is an ordinary one also says that an earlier
  change, which the controller only queued, may still be made, where its note stands.

## 0.2.0 (beta)

New kinds of machines on this PC's own wall, virtual media, and upgrades that put the earlier qKVM back
where they stop.

- Virtual machines on Proxmox VE, as a qKVM server 0.3 has them. In Add a KVM, give a Proxmox host's
  address and an API token, then tick the guests to add. Each guest has a card of its own: start, shut
  down, stop and reset, its screen live with keys, typed text and control, and Media... to put an ISO
  image from its Proxmox storage in its CD-ROM drive and start from it. Its boot order is put back after,
  even across a restart of qKVM. A guest is known by its SMBIOS UUID: where Proxmox gave its number to
  another virtual machine, nothing is sent to that one. The token's secret stays in Credential Manager.
- VNC servers, as a qKVM server 0.3 has them: `vnc://` and `vncs://` (TLS, held to the certificate it
  showed first), with a password or without, the screen live with keyboard and mouse, keys and typed
  text. A `vnc://` server is said to be unencrypted wherever a KVM over plain HTTP is.
- The console of a server whose controller runs OpenBMC: its screen on the card and live, with keys,
  typed text and control.
- Virtual media of this PC's own GL.iNet Comet, PiKVM and JetKVM, as a qKVM server 0.3 has them. The
  machine menu's Media... lists the images on the KVM's own storage, mounts one as a CD-ROM drive, a USB
  flash drive or a disk, takes it out, deletes one, and uploads an image from this PC. Where the KVM has
  a power board and you tick Restart it now, the machine is restarted after the mount; a Comet or a
  PiKVM does not restart one whose card says Power unknown (where its board does not say whether the
  machine is on, it is reset, and the Media box says so). What is in the drive is on the card. Nothing is
  fetched from an address, and what another client of the KVM chose meanwhile is not taken for yours.
  One short moment is left on a Comet or a PiKVM: where a mount finds the wrong image in the drive and
  takes it out again, an image another client put in just then is taken out too.
- A KVM whose plain address sends everybody on to HTTPS says so: "This KVM answers on HTTPS". Add a KVM
  and the KVM's edit box offer that address (Use https://...) and take it only when you choose it. qKVM
  never follows the KVM there by itself, and adding or changing one sends no password the plain way to be
  passed on.
- A KVM whose power board says the computer is off while its screen shows a picture says Power unknown
  on its card, and its Details say why: its power-LED wires are probably not connected. On a KVM with
  several inputs the card says Power unknown alone: its board may be another computer's.
- On a PiKVM a lit disk light counts as a machine that is on, and on a GL.iNet Comet or a PiKVM whose power is
  unknown, a short press of its power button is refused and says why: it could shut a running machine down.
  A hold of the power button still goes. On a KVM with several inputs, a computer whose board says off
  while another input is shown is switched on by a short press once its own input is shown.
- Where another computer has just come onto the screen of a KVM of this PC's own wall (somebody pressed a button on
  the KVM, or you chose it in qKVM) and its board says the power is off, a short press of the power button, also the
  Fingerbot's and the restart after a mount, is refused until qKVM has looked at that computer's picture, which it
  does within a few seconds: the card says Power unknown and not Power off in that moment, and the refusal says
  why. Before, the moment between the switch and that look let a press through that could shut a running machine
  down. A look that finds the KVM's video at rest, and says nothing of whether the computer sends a picture, does
  not end the refusal: it ends once a look or a picture says it.
- Where qKVM itself puts another computer on the screen of a KVM of this PC's own wall, the card no longer shows
  the signal, the size of the picture and the keyboard of the computer before under the new input until the next
  look: it shows them as not known.
- Alerts of the watch of screens are told in the order they were found. Where a screen lost its picture, and came
  back while the picture kept for the first alert was still being saved, the second alert was told ahead of the
  first, and the history had them the wrong way round.
- Alerts of the watch of screens no longer wait for another KVM's picture. Where the picture of one KVM was slow to
  be saved (its folder is on a share that does not answer), the alerts of the other KVMs were held back behind it;
  now each KVM's own alerts keep the order they were found in, and the others are told as they are found.
- Where qKVM ended between the alert of a screen that lost its picture and the alert that it came back, because
  the picture of the first was still being saved, the next start told no recovery and the history had the outage
  only. The file now says what has been told, and the recovery is told at the next start.
- Alerts of the watch of screens are put into the history as they are found, and the file that says what has been
  told is written once for all the alerts of a round (a round that finds many KVMs' screens off no longer rewrites
  it once for each of them); their pictures are kept after, and the notice of an alert is told once its picture is
  kept. Where qKVM ends while a picture is being saved, the alert is in the history already, and so is a recovery
  found after it, in the order they were found in. A picture that could not be saved is left out of the alert's
  history entry, and the alert is told without it.
- Alerts of the watch of screens are no longer lost or repeated where qKVM ends or the disk is slow. The file that says
  what has been told is written in a thread of its own, one write waiting at a time with the newest content, so a
  picture that is slow to save holds back neither the file nor another KVM's alert (each KVM's pictures are saved in
  turn, in order). Where the file would grow past what qKVM can read back, it is written with a shorter history and
  what stands whole, and no longer taken for empty at the next start. An alert found and not told yet when qKVM ends
  is told again at the next start, and not taken for told; the history names only pictures that are kept; a
  picture's name is never one an older alert had. An alert found while the notice of another of the same round is
  being told is told after it.
- The file of what the screen watches kept no longer loses half of every KVM's history where it grows too big: the
  oldest entries of all KVMs go, and only as many as it takes. A file that is too big to read at all is put aside as
  screens.json.too-big, and not taken for empty and written over. Where qKVM ended with an outage found and its notice
  not told yet, the next start no longer enters the same outage in the history a second time; and what the file says
  stands is what was last told, also where another alert of the same screen was found meanwhile.
- Pictures of alerts of the watch of screens: a KVM taken off the wall and put back, or put back under the id of one
  that left, no longer loses its picture to the removal of the old one's, nor gets back the pictures of the one that
  was taken off; a picture asked for in Details while it is being saved is answered when it is kept, and not as none;
  at a start, a history whose newest picture is not in a folder that can be read names none of it; and a history
  edited by hand to hold a picture name of the highest number no longer makes every later picture one that cannot be
  read back. A notice of recovery is told after the notice
  of the outage before it, whatever a handler of the first does. The file of what was told is written once for the
  pictures kept one after the other, and no longer once for each.
- Virtual media through a qKVM server 0.3.2 are held to the machine they were picked for. Where its tile
  was edited to another KVM meanwhile, nothing is mounted, removed or uploaded, and the Media box says why.
- On a qKVM server's wall, a KVM keeps the server's rules: where its tile says Power unknown, a short
  press of its power button goes to the server, which presses it. The refusal above is this PC's own
  wall's.
- A server's own screen through its controller, as web 0.3.2 has it: its console is left alone where the
  controller does not say whether it switches the server's own monitor off, and its card says so.
- Start into BIOS setup: where the controller only queues the change, qKVM follows the controller's task
  for up to a minute, and restarts the server once the server shows the change, or, where nothing can
  be read back at all, as 0.1.2 did; where it cannot tell, it says so, and the card keeps its note. A
  controller that allows no override for the next boot only is not asked, and an override of qKVM's
  that a board kept for every boot is cleared again. Where qKVM ends before the controller has answered
  the change (quit, a crash, Windows' restart), the server's card says at the next start that the
  controller may have queued it. A server switched on that stays off is said still off, also where its
  controller kept the override for every boot or another tool's override shows meanwhile.
- A server's card is not taken for another computer of its controller, such as another node of a
  chassis. Where the server gives no UUID (some boards give none while they are off), qKVM goes by the
  place on the controller where it last saw the card's computer, and does nothing to a server whose
  place it has not seen yet. On a controller that lists several computers, a server that gives no UUID
  is taken for no card at all: such a node, off and giving none, is not switched on from qKVM, where
  0.1.2 pressed it. Nor is any of several computers that give the same UUID (boards whose maker gave
  them one for all), and AMI's placeholder UUID (03000200-0400-0500-0006-000700080009) counts as no
  UUID at all. Each press reads the controller's list of computers anew, and a command goes only to
  the computer it was decided for: where the controller numbers its computers anew meanwhile, nothing
  is sent, and the card says so. The cases this cannot tell: another computer put in the card's own
  place, off and giving no UUID, on a controller never seen to list more than one; for a card added
  while its server gave no UUID, such a computer on or off; and two computers that give one UUID of
  their own that is no known placeholder, the card's own pulled. Where the computer at the place of a
  card added while its server gave no UUID gives a UUID of its own now, the card asks once whether it
  is its server, Yes or No: Yes knows it by that UUID from then on, with no password typed; No refuses
  that computer from then on, on or off, until you change the card and type its password while the server
  gives its UUID; until it is answered, nothing but looks goes to it (no power, no boot override, no keys,
  no console: one open then is closed). The known limits below say what this means for server cards of
  0.1.x.
- A server's controller is held to more than in 0.1.2. Its password goes only where the address
  answers as a Redfish controller (its service root): an error page or another device's sign-in there
  gets nothing. A controller that closes the connection after every answer is not signed in to, since
  its password would have to go on another connection than the one where qKVM asked what it is, and its
  card says so. Start into BIOS setup is refused, with nothing sent, where the controller does not say
  whether a boot override is set.
- An update or upgrade whose copy stops partway (a file in use, a full disk) puts the earlier qKVM back
  at once: the setup sets every file aside first. Where the PC loses power or the setup is ended during
  the copy, qKVM does not start until a setup runs again: its start says that an update did not finish,
  and the next setup, of any version, puts it right. (In 0.1.2 there was then no program at all to
  start.)
- The setup installs only into a folder of its own that no other account may change, one setup or
  uninstall runs at a time for your account, and an upgrade removes exactly the files an earlier version
  installed and this one no longer ships. Your own files beside the program stay.
- Keys and clicks to a machine through a qKVM server no longer wait in qKVM: what has waited there longer
  than a quarter of a second is never sent, as on every other line, and the live view is opened again.
  Before, it could wait in qKVM and be pressed up to nine seconds later. What qKVM had already handed to
  Windows when the way stalled (under 4 KB, some thirty keys) may still arrive when the way comes back,
  on every line, until the line is given up for its silence: 9 seconds on a live view through a qKVM
  server, 3 on a GL.iNet Comet's or a PiKVM's keyboard, 40 on a server's console of AMI's, and up to
  some 85 seconds on a VNC server's, a virtual machine's or an OpenBMC console whose screen does not
  change. On a server's console of AMI's, what waits in qKVM may wait ten seconds in 0.2.0, as its
  controller may pause for a few seconds.
- One copy of qKVM for each Windows account: another account's copy in the same session no longer keeps
  yours from starting, and a second copy of yours in another session says so and ends.
- No more freezes of up to 17 seconds where a device's certificate names a signer that Windows cannot
  fetch: every line to a device speaks TLS on a thread of its own. Quitting does not wait for Windows
  there. It still gives each server's controller its session back first (5 seconds at the most), and
  clears a start into BIOS setup still under way (30 seconds at the most).
- A large wall takes less memory: a card's picture is kept at the size the card draws it, and the wall
  looks at its machines a few at a time.
- Your wall, settings and passwords survive an upgrade and a way back: an entry of the settings that
  this version cannot read, or that a later version wrote, is kept as it stands, and a change of a saved
  password that was cut off is made whole at the next start. Every build is tested against real profiles
  of 0.1.0, 0.1.1 and 0.1.2. What a way back drops, and the server cards of 0.1.x that refuse everything
  until you act, are in the known limits below.
- The readers of what KVMs, VNC servers and server controllers send are fuzzed by every check before a
  release, but for these, which are not fuzzed yet: kvmd's WebRTC signalling, AMI's web sign-in, the
  probe of an address being added, kvmd's Fingerbot, a Proxmox host's answers, what a JetKVM says of its
  media, and a qKVM server's answers. No reader fault was found.
- An update's feed is taken by a PC whose clock is a few minutes behind.
- For Windows on Arm, the ARM64 program, which runs natively: a ZIP of its own
  (`qKVM-Desktop-0.2.0-windows-arm64.zip`), and one setup for both kinds of PC
  (`qKVM-Desktop-0.2.0-windows-setup.exe`), which installs the x64 program or, on Windows on Arm, the ARM64
  one. A copy of the x64 program of 0.2.0 or later on Windows on Arm, which Windows runs under its emulation,
  is offered the ARM64 program of its own version too, and says that it is for Windows on Arm. x64 PCs see no
  change.
- Known limit: a server card from 0.1.x does not know yet where on its controller its server is, and two
  kinds of them refuse everything after the upgrade, with nothing done to the server and the card saying
  why. A card whose server gives no UUID while it is off is refused while the server stays off, Power on
  too: switch the server on once another way (from its BMC's own page, say), and the card finds it; or
  change the card and type its password. A card added under 0.1.x while its server gave no UUID, or gave
  AMI's placeholder UUID (03000200-0400-0500-0006-000700080009), which 0.2.0 takes for no UUID, is refused
  until you change it and type its password. Have those BMC passwords at hand before you
  upgrade. The same comes back after going back to 0.1.2 and up again, and for a server card taken from
  a file of the wall.
- Known limit: a server card added while its server gave no UUID (some boards give none while they are
  off) asks once, when the server gives a UUID of its own (switched on, say), whether that is its server,
  since qKVM cannot tell it from another computer put in its place. Until you answer Yes on the card (or
  change the card and type its password), nothing but looks goes to it, its screen included. A start into
  BIOS setup under way then is watched to its end and says what it saw. After a No the card refuses that
  computer, also once it is off and gives no UUID. To take your own server there after that, once it stands
  there again, switch it on from its BMC's own page, then change the card and type its password; or remove
  the card and add it again, the only way where your own server gives no UUID even when it is on. A No is
  written to the settings a few seconds after you say it (half a minute at the most): if qKVM crashes
  within them, or cannot write its settings file at all, the No is lost, and the card takes that computer
  as its own again while it gives no UUID, and asks again once it gives one.
- Known limit: going back to 0.1.2. 0.1.2 does not hold a server card to its place or to a No. A card added
  while its server gave no UUID takes whatever computer answers at its controller there, the one you said
  No to as well, until you come back up; then it refuses until you change it and type its password. Before
  you go back, remove such a card if another computer may stand in its server's place, and add it again
  under 0.1.2; or, under 0.1.2, look at its screen before you press its buttons.
- Known limit: 0.1.2 drops a VNC server from the settings when it writes them. The copy of the settings
  it keeps first (`settings.json.<version>.bak`) still holds it until three later changes of version, and
  its password stays saved. 0.1.0 and 0.1.1 keep no such copy: started over the settings of 0.2.0, they
  drop a VNC server for good.
- Known limit: where a change of a saved password was cut off, and 0.1.0, 0.1.1 or 0.1.2 is started
  before 0.2.0 and trusts a new certificate of that device, its saved password is lost and asked for
  again.
- Known limit: two VNC servers behind one certificate (one TLS proxy before several displays, or a PiKVM
  and its own VNC server) are asked Keep both when they are added. When that certificate is renewed, the
  first card's yes takes the new one, and the other card is removed and added again with its password.
  A JetKVM over plain HTTP held back for that other card (its HTTPS showed the old certificate) is let go
  then where its HTTPS shows nothing at all, and its password may go the plain way: remove such a
  JetKVM's card before, and add it again after.
- Known limit: Proxmox's power commands and consoles carry nothing that ties them to one virtual machine.
  qKVM asks which virtual machine has the guest's number right before each one, and sends it on that
  very answer; a virtual machine deleted and made anew under that number in the moment between the
  answer and the command is not seen.
- Known limit: on a JetKVM, Restart it now after a mount presses the machine's power button where the ATX
  extension says its power light is off and its disk light is dark at that moment, also while the
  screen shows a picture. A running machine whose power light is not wired is then shut down, not
  restarted. Leave Restart it now unticked for such a machine.
- Known limit: on Windows on Arm, a ZIP copy of 0.1.x takes two steps to the ARM64 program: it is offered
  the x64 0.2.0 ZIP first, as every 0.1.x ZIP copy is, and that copy then offers the ARM64 one.
- Known limit: the ARM64 program is guarded less than the x64 one. Qt's own ARM64 build does not sign
  its return addresses, so Qt's code in it (the interface's engine, and the network, JSON and picture
  readers that take in what KVMs and servers send) has no guard of its returns, where on x64 the
  processor's shadow stack guards them on a processor that has one. qKVM's own code has its guard where
  Windows turns it on, as Windows 11 on Arm did on the PC it was tried on. And the interface's script is
  interpreted there: what of it is not compiled runs slower than on x64 (the pictures do not go through
  it). SPEC.md section 3 says what each kind has.
- Known limit: Setup waits up to a minute for a start of qKVM made while it installs to end. An
  installation you run yourself says so on its own page; during that wait, and for some seconds after it,
  Windows may show Setup as not responding, and Setup ends by itself soon after: leave it be. One that
  still runs after that (held by a scanner of the PC, say) is never ended, and the update is not
  installed: Setup says why. Where that start still holds the program then, the earlier version cannot
  all be put back yet, and qKVM's next start says that an update did not finish: run the setup again,
  and it puts everything right.

## 0.1.2 (beta)

Upgrades that close qKVM for you.

- The setup says what is installed: "qKVM Desktop 0.1.1 is installed. This upgrades it to
  0.1.2 and keeps your wall, settings and passwords." An upgrade asks nothing it asked before:
  no folder, no desktop shortcut.
- Where qKVM is running, even only behind its icon in the notification area, the setup offers
  Close qKVM and continue. qKVM ends the way Install and restart ends it, and only where
  nothing would be cut short; otherwise it stays open, and the setup shows what qKVM says holds
  it. Where qKVM does not close within about 10 seconds, the setup offers End it now or Cancel;
  it ends qKVM by force only when you choose so. 0.1.0 and 0.1.1 cannot be asked: quit them
  from their icon, or choose End it now.
- The last page offers Start qKVM Desktop, ticked when the setup closed qKVM.
- A silent setup closes qKVM the same way and starts it again. Where qKVM stays open, it
  changes nothing, ends with exit code 7 and says why in its log (the `qKVM-RESULT:` line);
  `/FORCECLOSE=1` ends qKVM by force where it does not close.
- A copy from the ZIP that runs from its own folder is left alone by the setup.
- The uninstall does not begin while qKVM runs or while a setup is open, and says why.
- Everything survives an upgrade: your wall, settings, preferences, the passwords of your KVMs
  and servers, your server sign-ins, the app password and automatic sign-in. Every build is now
  tested against real profiles made by 0.1.0 and 0.1.1, which must open unlocked and unchanged.
- At the first start of another version, qKVM keeps a copy of its settings as they were
  (`settings.json.before-<version>.bak`, never with a password in it). Reset saved secrets keeps a copy
  first, erases nothing if that copy cannot be made, and says why the reset is needed.
- SPEC.md lists everything the program stores, and the rule that no release changes it without
  carrying your data across.
- A BIOS setup override left from before whose time of doubt is over (its server down, or no
  longer on the wall) no longer holds Install and restart or Close qKVM and continue: only a
  start into BIOS setup still under way does. Its card and the notice still say it.
- Where a server's controller only queues the BIOS setup boot override (it answers 202, or with
  a task), the press says so, and the server's card says "The controller queued a change qKVM
  could not follow; check the boot override in its BMC" until a later start into BIOS setup on
  it ends as it should, or the server is taken off the wall; no look or time ends it. Following
  the task itself comes in 0.2.0.

## 0.1.1 (beta)

Fixes for the first beta, and updates whose files may come from the GitHub release.

- The window's title says what the window shows, then the program's name, as Windows titles
  go: "This PC - qKVM", "192.168.1.10:8787 - qKVM", "Rack B - This PC - qKVM", and "qKVM"
  alone before anything is chosen. In 0.1.0 it began with "qKVM" and a long dash, and Windows
  added a second "- qKVM" after it.
- No long dash, short dash or curly quote in any text of the program, its notifications or its
  documents; the project's checks refuse them.
- Updates: a file of a release may come from its GitHub release page. The program follows the
  one redirect GitHub's download address answers with, to GitHub's own file host, and checks
  the file by the signed feed's SHA-256 and size as before. It follows no other redirect, and
  the feed follows none.

## 0.1.0 (beta)

The first public release of qKVM Desktop, a beta, for Windows 10 (22H2) and Windows 11, x64,
as a setup or a ZIP to unpack. It works with a qKVM server 0.3 or later.

- A wall of this PC's own machines, with no server: GL.iNet Comet and other kvmd KVMs such as
  PiKVM, JetKVM, and servers through their management controllers over Redfish (state, power,
  the light, sensors), with a server's own screen where its controller runs AMI MegaRAC.
- Each device known by the certificate it showed first; a password goes only to the device it
  was saved for, and only after what answers there has said what it is. Passwords and saved
  texts are kept in Windows Credential Manager.
- One machine shown large and live: H.264 over WebRTC where the KVM sends it, decoded on the
  graphics card, JPEG otherwise; keyboard and mouse taken in its window, with the Windows key,
  Alt+Tab and a leave key, absolute or relative mouse, typed text, and keys on screen.
- A qKVM server's wall beside the program's own, signed in with an account or a display link,
  with its live connection, its actions, its history and, for admins, its activity; virtual
  media of a server's machines through the server.
- Find devices on a private network; saved actions (key combinations and texts); favorites
  and recent machines; alerts for machines that go away or come back.
- The wall as a file, as the qKVM server writes it: exported and imported, sealed with a
  passphrase where it holds passwords.
- The program's own password, made at the first start: Lock (Ctrl+L), a wall screen that only
  shows until a person with the password signs it out, and a wrong password that waits longer
  each time.
- A setup, beside the ZIP. It installs the program for you alone, without asking for an
  administrator, into `%LOCALAPPDATA%\Programs\qKVM Desktop`, adds it to the Start menu (to
  the desktop only if you tick that) and to Settings, Apps, where it is uninstalled. It
  upgrades an installed copy where it is, and never puts an older version over a newer one.
  If an update was cut off and qKVM no longer starts, the setup run again puts it back.
- Updates: a daily check of a signed feed (it can be switched off). An installed copy installs
  its own: Settings, Updates, Install and restart. It takes only a setup from its own signed
  feed, checks it as every update is checked, closes once nothing it is doing would be cut
  short (or says what holds it), and starts again after; the next start says how the update
  went. A copy from the ZIP downloads and verifies a new release when you ask, and shows it to
  you to unpack. Your wall, its passwords and its settings stay with your Windows account, for
  either kind of copy.
- Several windows and monitors, light and dark, and the web page's look and words.
