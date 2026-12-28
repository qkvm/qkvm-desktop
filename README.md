<div align="center">

<a href="https://qkvm.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/qkvm/qkvm/main/.github/brand/qkvm-dark.svg"><img src="https://raw.githubusercontent.com/qkvm/qkvm/main/.github/brand/qkvm-light.svg" alt="qKVM" height="64"></picture></a>

# qKVM Desktop for Windows

**Every KVM and server screen you run, on one native Windows wall.**<br>
Open source. No server, no cloud, no account. Built in C++ and Qt 6 for video that feels like you are sitting at the machine.

<a href="https://github.com/qkvm/qkvm-desktop/releases"><img src="https://img.shields.io/github/v/release/qkvm/qkvm-desktop?include_prereleases&label=release&color=0b6bff" alt="Latest release"></a>
<a href="https://github.com/qkvm/qkvm-desktop/releases"><img src="https://img.shields.io/github/downloads/qkvm/qkvm-desktop/total?label=downloads&color=0b6bff" alt="Downloads"></a>
<img src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64%2C%2011%20Arm64-0b6bff" alt="Windows 10 and 11, x64, and Windows 11 on Arm">
<img src="https://img.shields.io/badge/C%2B%2B-20-0b6bff" alt="C++20">
<img src="https://img.shields.io/badge/Qt-6.12-0b6bff" alt="Qt 6.12">
<a href="LICENSE"><img src="https://img.shields.io/badge/licence-AGPL--3.0-0b6bff" alt="Licence: AGPL-3.0"></a>

[Website](https://qkvm.com) · [Download](https://github.com/qkvm/qkvm-desktop/releases/tag/v0.6.1) · [qKVM server](https://github.com/qkvm/qkvm) · [Live demo of the web app](https://demo.qkvm.com) · [Documentation](https://qkvm.com/docs/desktop) · [Security](SECURITY.md)

<br>

<a href="https://github.com/qkvm/qkvm-desktop/releases/tag/v0.6.1"><picture><source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/qkvm/qkvm-desktop/main/docs/readme/hero-dark.svg"><img src="https://raw.githubusercontent.com/qkvm/qkvm-desktop/main/docs/readme/hero-light.svg" width="100%" alt="qKVM Desktop: a wall of nine machines with their live screens, names and state, one of them shown large and live with the real keyboard, and a server's power and sensors."></picture></a>

<sub>An illustration of the wall. The machines are made up.</sub>

<br>

<a href="https://github.com/qkvm/qkvm-desktop/releases/download/v0.6.1/qKVM-Desktop-0.6.1-windows-setup.exe"><img src="https://img.shields.io/badge/Download-the%20setup-0b6bff?style=for-the-badge" alt="Download the setup" height="38"></a>
&nbsp;
<a href="https://github.com/qkvm/qkvm-desktop/releases/download/v0.6.1/qKVM-Desktop-0.6.1-windows-x64.zip"><img src="https://img.shields.io/badge/Download-the%20ZIP%2C%20no%20install-1f2937?style=for-the-badge" alt="Download the ZIP" height="38"></a>

<sub>Version 0.6.1. For Windows 10 (22H2) and Windows 11, x64, and Windows 11 on Arm. No administrator rights needed.</sub>

</div>

<br>

## What is this?

An **IP KVM** is a small box (or a server's own management controller) that lets you see a computer's screen and
use its keyboard and mouse over the network: from the moment it powers on, through the BIOS, even when its
operating system is down. Homelabs, offices and data centers use them to look after machines nobody sits in front of.

**qKVM** puts all of those screens on one wall. You see every machine live at a glance, and with one click you work on
one of them as if you were there. qKVM comes in two forms that share one look and one way of working:

- **qKVM Desktop for Windows** (this repository): a native program for one Windows 10 or 11 PC. Nothing else to run.
- **[qKVM server](https://github.com/qkvm/qkvm)**: a self-hosted web app for a team, opened in any browser.

They work together: the desktop can sign in to a qKVM server and show that server's wall beside its own.

## Highlights

<table>
  <tr>
    <td width="33%" valign="top">
      <b>A live wall</b><br>
      Every machine's screen, its name and its state, on one wall that you can sort into groups and spread
      over several windows and monitors.
    </td>
    <td width="33%" valign="top">
      <b>One machine, live and smooth</b><br>
      H.264 decoded on your graphics card, every frame shown, about half a millisecond from arrival to screen.
    </td>
    <td width="33%" valign="top">
      <b>Your real keyboard</b><br>
      The Windows key, Alt+Tab and the other keys a browser keeps go to the machine, not to your PC. Typed text,
      saved key combinations, keys on screen.
    </td>
  </tr>
  <tr>
    <td width="33%" valign="top">
      <b>Servers too</b><br>
      Server boards through their management controller over Redfish: power, health, temperatures, fans, the
      locator light, and the server's own screen where its controller runs AMI MegaRAC or OpenBMC.
    </td>
    <td width="33%" valign="top">
      <b>Safe with passwords</b><br>
      A KVM over HTTPS is known by the certificate it first showed, a server by the numbers it gives for itself. A
      password goes only to the device it was saved for, kept in Windows Credential Manager; the app password guards
      the program itself.
    </td>
    <td width="33%" valign="top">
      <b>Signed updates</b><br>
      A daily check of a feed signed with the release key. An installed copy updates itself with Install and
      restart, and the setup it downloaded is checked against that feed before it runs.
    </td>
  </tr>
</table>

**Works with** GL.iNet Comet · PiKVM-style KVMs (kvmd) · JetKVM · servers with a Redfish management controller (BMC),
including the console of AMI MegaRAC and OpenBMC · VNC servers · Proxmox VE guests · PCs with Intel AMT · a
[qKVM server](https://github.com/qkvm/qkvm) 0.3 or later.

<sub>qKVM is an independent project. It is not affiliated with GL.iNet, PiKVM, JetKVM, AMI, Intel or Proxmox.</sub>

## Desktop or web?

Both are free and open source under the same licence. Pick by where you work; many people run both.

| | **qKVM Desktop** | **qKVM server (web app)** |
|---|---|---|
| **Best for** | One person at a desk, a NOC screen, a laptop on the road | A team that shares one wall, from any browser |
| **What it is** | A native Windows program | A self-hosted server you open in a browser |
| **Install** | A setup or a ZIP, no administrator rights | pip or Docker, on Linux or Windows |
| **Needs a server** | No | It is the server |
| **People** | One per PC, with an app password and a lock | Accounts with three roles, limits to groups, two-factor sign-in, single sign-on and access tokens |
| **GL.iNet Comet, PiKVM-style KVMs**, with two-factor login too | ✓ | ✓ |
| **JetKVM** | ✓ | ✓ |
| **Servers over Redfish:** power, health, sensors | ✓ | ✓ |
| **A server's own screen** (AMI MegaRAC) | ✓ | ✓ |
| **OpenBMC's console** | ✓ | ✓ |
| **VNC servers** (`vnc://`, `vncs://`) | ✓ | ✓ |
| **Proxmox VE guests:** power, screen, keys, the guest it was added for | ✓ | ✓ |
| **PCs with Intel AMT:** power, BIOS setup, screen, keys | ✓ | ✓ |
| **Virtual media** (mount an ISO) | GL.iNet Comet, PiKVM, JetKVM and Proxmox VE guests directly; servers through a qKVM server | ✓ |
| **Keyboard** | Taken in its window, the Windows key and Alt+Tab included | The keys the browser lets through |
| **Video** | Decoded on your graphics card, in the program | Decoded in the browser |
| **Windows and monitors** | Several windows, across monitors, saved as workspaces | Browser tabs and windows |
| **Alerts** | On screen, and as Windows notifications with quiet hours | On screen, by phone push and syslog, and to fourteen kinds of destination, such as mail, chat, PagerDuty and webhooks; screen watches; quiet hours |
| **History, activity log, metrics, API, backups** | A machine's history and activity, from a qKVM server | ✓ |
| **Updates** | Signed feed; Install and restart; an update cut off halfway is rolled back | Signed, in place, and rolled back if the new version does not start; or by pip or Docker |
| **Licence** | AGPL-3.0 | AGPL-3.0 |

<sub>As of qKVM Desktop 0.6.1 and qKVM server 0.6. The desktop adds a PC with Intel AMT whose engine gives no number
for it only over TLS, held to the engine's own certificate; the web app takes it either way. And the desktop goes over
plain HTTP to a PC with Intel AMT only where http:// is typed; the web app takes plain HTTP by itself where nothing
listens for TLS.</sub>

## Why native C++, and not Electron?

qKVM Desktop could have been the web app in a window. We chose not to, because a console is only as good as the
moment the picture reaches your eyes and your keystroke reaches the machine. Electron is a fine choice for many
programs; a console you sit at all day is not one of them. So there is nothing between the network and the screen
but our own code and your graphics card.

- **Video is the product.** One machine at 60 frames a second, every frame shown, decoded on the graphics card in
  the same process that draws the window: 0.5 to 0.7 ms on average from a frame's arrival to the screen, at 1080p60
  and at 4K60 ([SPEC.md](SPEC.md), section 9). A bundled browser engine would add its own video pipeline and
  compositor in between.
- **Keys a browser never gets.** The Windows key, Alt+Tab and the like belong to your PC in a browser. A native
  program can take them for the machine you are working on, and hand them back with a leave key.
- **Small and quiet.** One process. No bundled browser engine, no Node.js, no local web server. About 26 MB to
  download as a ZIP. A wall of 64 previews at one picture a second took 0.33 % of a current desktop PC's processor.
- **Fewer things to trust.** A short list of dependencies, each pinned: Qt 6.12 and FFmpeg (both LGPL), and
  libdatachannel with Mbed TLS for WebRTC. Every download the build makes is checked by its SHA-256, and WebRTC is
  built from pinned sources. Every line of qKVM's own code is written for this project.
- **The same product, twice.** Not a wrapper: the desktop has the web page's look and words, drawn natively with Qt
  Quick, and speaks to every device itself.

<br>

<div align="center">
<picture><source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/qkvm/qkvm-desktop/main/docs/readme/how-it-connects-dark.svg"><img src="https://raw.githubusercontent.com/qkvm/qkvm-desktop/main/docs/readme/how-it-connects-light.svg" width="100%" alt="How qKVM Desktop connects: one native Windows process, with its interface, video engine, device drivers and secrets, speaks directly to IP KVMs, server controllers and, if you have one, a qKVM server. No cloud, no relay, no local server."></picture>
</div>

## Get started in a minute

1. **Download** the [setup](https://github.com/qkvm/qkvm-desktop/releases/download/v0.6.1/qKVM-Desktop-0.6.1-windows-setup.exe)
   (or the ZIP) and start it.
2. **Choose an app password.** It guards the passwords of your devices. Leave "Sign in automatically on this PC"
   ticked only if the PC is yours alone.
3. **Add your first KVM or server** by its address, or let qKVM find the devices on your network. Its screen
   appears on the wall; open it to work on that machine.

Already run a [qKVM server](https://github.com/qkvm/qkvm)? Sign the program in to it, and its wall appears beside
your own.

## Download

For Windows 10 (22H2) and Windows 11, x64, and for Windows 11 on Arm, the same program in two forms:

- **The setup**,
  [qKVM-Desktop-0.6.1-windows-setup.exe](https://github.com/qkvm/qkvm-desktop/releases/download/v0.6.1/qKVM-Desktop-0.6.1-windows-setup.exe),
  one for both kinds of PC: it installs the x64 program, or on Windows on Arm the ARM64 one, which
  runs natively. It installs the program for you alone, without asking for an administrator, into
  `%LOCALAPPDATA%\Programs\qKVM Desktop`, and adds it to the Start menu (to the desktop only if
  you tick that) and to Settings, Apps.
- **The ZIP**,
  [qKVM-Desktop-0.6.1-windows-x64.zip](https://github.com/qkvm/qkvm-desktop/releases/download/v0.6.1/qKVM-Desktop-0.6.1-windows-x64.zip),
  or for Windows on Arm
  [qKVM-Desktop-0.6.1-windows-arm64.zip](https://github.com/qkvm/qkvm-desktop/releases/download/v0.6.1/qKVM-Desktop-0.6.1-windows-arm64.zip).
  Nothing is installed: unpack the whole ZIP into a folder of its own that only your account
  can change, such as one under your user folder (not one at the root of a drive, or a shared
  one), and start `qkvm-desktop.exe` in it. Started from a folder that another account can
  change, or that lies in such a folder, it says so in a notice: unpack the ZIP again into a new
  folder that only your account can change, and start it from there.

On Windows on Arm, an x64 copy of 0.2.0 or later (which Windows runs under its emulation) is offered the ARM64
program of its own version too, and says that it is for Windows on Arm.

The files, `SHA256SUMS` with its signature `SHA256SUMS.sig`, and the release notes are on the
[release page](https://github.com/qkvm/qkvm-desktop/releases/tag/v0.6.1). Installed copies and ZIP
copies take their updates from `download.qkvm.com`. At the first start the program asks for a
password of its own.

Windows may say it protected your PC: neither file is signed with a certificate yet. Choose
More info, then Run anyway.

### Check the download

Before you run the setup or unpack the ZIP, compare its SHA-256 with the line for it in
`SHA256SUMS` on the release page. In PowerShell, in the folder you downloaded it to:

    Get-FileHash .\qKVM-Desktop-0.6.1-windows-setup.exe -Algorithm SHA256
    Get-FileHash .\qKVM-Desktop-0.6.1-windows-x64.zip -Algorithm SHA256
    Get-FileHash .\qKVM-Desktop-0.6.1-windows-arm64.zip -Algorithm SHA256

If the two differ, do not run it. `SHA256SUMS` itself is signed with the release key the program pins
(`SHA256SUMS.sig`).

### Upgrade and uninstall

To upgrade an installed copy, run the setup of the newer version: it installs over the copy
you have, where it is. Its first page says which version is installed and which one it
installs, and that your wall, settings and passwords are kept.

If qKVM is running, in a window or only behind its icon in the notification area, the setup
offers to close it when you choose Install: *Close qKVM and continue*. qKVM then ends the way
it does for Install and restart: it lets its consoles go, releases any key held down and
clears a start into BIOS setup. It closes only where nothing would be cut short: while
something is under way (control of a machine, an upload, a box with changes not saved), it
stays open and the setup shows what qKVM says. Finish that, then choose Try again. If qKVM does
not close within about 10 seconds, the setup offers End it now, which ends it at once, or
Cancel, which changes nothing. At the end the setup offers
*Start qKVM Desktop*, ticked when it closed qKVM. A copy from the ZIP, running from its own
folder, is left alone.

A silent setup (`/VERYSILENT /SUPPRESSMSGBOXES`) closes qKVM the same way and starts it again
afterwards. Where qKVM stays open, the setup changes nothing and ends with exit code 7, and its
log (`/LOG="<file>"`) has one line that begins with `qKVM-RESULT:` and says why. Add
`/FORCECLOSE=1` to end qKVM by force where it does not close.

The uninstall does not close qKVM: quit it first, from its icon. While it runs, the uninstall
asks you to close it. Nor does it begin while a qKVM setup is open: let the setup finish first.

An installed copy can also do it itself: when Settings, Updates offers a newer release, choose
Install and restart. qKVM checks the setup it downloaded against its signed feed, closes, lets
that setup install it, and starts again.

To upgrade a copy from the ZIP, close it and unpack the newer ZIP into a folder of its own that
only your account can change, or run the setup instead. Either finds your wall as it was (see
below).

An update or upgrade that stops partway through its copy (a file in use, a full disk) leaves
the earlier qKVM as it was: the setup sets the earlier version aside before it copies, and
puts it back. If an update was cut off (the PC lost power or the setup was ended), qKVM says
so when you start it: choose OK, then run the setup again, the newer one or the one you have:
it puts the earlier version back first, or finishes the update. Nothing of your wall,
settings or passwords is lost either way.

To uninstall it: Settings, Apps, Installed apps, qKVM Desktop, Uninstall. A copy from the ZIP
is removed by closing the program and deleting its folder.

### Where your data stays

Uninstalling the program, or deleting the folder of the ZIP, removes the program and nothing
of what it keeps for you. That stays with your Windows account, for the next copy you install
or unpack:

- the settings (the devices and servers of your wall, its layouts): `%LOCALAPPDATA%\QKVM Desktop`;
- crash summaries, video diagnostics and update downloads: `%LOCALAPPDATA%\qKVM\Cache`;
- the passwords of your KVMs and servers, saved actions and server sessions: Windows
  Credential Manager, in the entries whose names begin with `QKVM Desktop:`.

To remove those too, delete the two folders and those entries.

## With a qKVM server

Works on its own, and with a qKVM server 0.3 or later; what a server does not have is not
shown.
To act on a server's machines (power, keys, text, mouse, media, BIOS setup, a console's pass, a PC's view), the
server must be 0.4.0 or later: the machines of an older one can only be looked at here, and their menus say so.
To sign in to it in your browser, with an account of an identity provider too, it must be 0.5.0 or later.
To type the code of a KVM of its wall that has two-factor login, it must be 0.6.0 or later.

## Building

Windows 10 or 11, x64, and PowerShell 7. Four things are needed, and none of them is in the
repository:

1. **Microsoft's compiler.** Build Tools for Visual Studio 2022, with its C++ tools and its
   "C++ Clang tools": CMake, Ninja, clang-format and clang-tidy come with them. Installing it
   asks for administrator rights once, and takes about 9 GB:

       winget install --id Microsoft.VisualStudio.2022.BuildTools -e --override "--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --add Microsoft.VisualStudio.Component.VC.Llvm.Clang"

   Qt 6.12 refuses a compiler older than Visual Studio 2022's, and a CMake before 3.25.
2. **Qt 6.12.0**, the open-source edition, kept outside the repository because of its size
   (2.3 GB). The script takes only the modules the program uses, and writes where it put them
   into `local.cmake`, which git does not keep:

       tools\fetch_qt.ps1 -Into D:\Qt

3. **FFmpeg**, an LGPL build, into `.deps` (180 MB):

       tools\fetch_ffmpeg.ps1

4. **Native WebRTC**, libdatachannel 0.24.6 with Mbed TLS 3.6.7, built here from pinned
   sources (`experiments/webrtc/dependencies.json`). It installs no runtime or toolchain
   for the whole PC:

       tools\fetch_webrtc.ps1

   CMake copies `datachannel.dll` beside each program. Its C interface is used across the
   DLL boundary, so the release library also serves the debug and sanitizer builds.

The Qt and FFmpeg scripts check each downloaded archive against its recorded size and SHA-256.
Then:

    tools\check.ps1            all of it: how the code is set, three kinds of build, every test, the linters
    tools\build.ps1            the debug build alone, while working
    tools\run.ps1              starts the program
    tools\package.ps1          the program folder and its ZIP, under build\packages
    tools\make_testdata.ps1    makes the pictures the engine is tested and measured with

`tools\check.ps1` keeps everything it printed in `build\check.txt`; it has passed when its
last line says so. A test that passes only when it is run a second time is named there.

### For Windows on ARM

The program is built for ARM64 too, natively: its own code, Qt, FFmpeg (with its NEON code) and
libdatachannel are ARM64, and it decodes and draws on the graphics card through Direct3D 11 as it does
on x64. It is built on an x64 PC (a cross-build), with the Build Tools' "MSVC ARM64 build tools" beside
the x64 ones, and the x64 Qt above as Qt's host:

    tools\fetch_qt.ps1 -Into D:\Qt -Arch arm64     Qt for ARM64, into local.cmake as QKVM_QT_DIR_ARM64
    tools\build_ffmpeg.ps1 -Arch arm64             FFmpeg for ARM64, in WSL, with llvm-mingw (pinned)
    tools\fetch_webrtc.ps1 -Arch arm64             libdatachannel and Mbed TLS for ARM64

The libraries go to `.deps\arm64`, or where `local.cmake` says (`QKVM_DEPS_ARM64`). The one tool of its
own the build runs while it builds comes from the x64 debug build of the same sources
(`cmake --build --preset debug --target qkvm-make-jetkvm-layouts`), and then, in a PowerShell where
`Enter-BuildEnvironment -Arch arm64` of `tools\common.ps1` has run, the `arm64-debug` and
`arm64-release` presets build as the others do; `tools\package.ps1 -Arch arm64` makes the ARM64 folder
and ZIP. Programs made so cannot start on the x64 PC: the tests and the package's checks run on
Windows on ARM itself. The address sanitizer is not offered for ARM64 by Microsoft's compiler.
A cross-build refuses an x64 tool older than its source (built from an earlier tree): build it again.

Three things differ there. The interface's script is interpreted: Qt's own ARM64 build has no QML
just-in-time compiler, so what of the QML is not compiled to C++ runs slower (the pictures do not go
through it). Returns are guarded by the processor's pointer authentication in our own code and the
Visual C++ runtime's, where x64 has the shadow stack, but not in Qt's, whose ARM64 build does not
sign them (SPEC.md section 3 says what each kind has, and `tools/image-protections.json` holds every
file to it). And the debug build's tests take about three times as long as x64's (Qt's debug
libraries and the interpreter): some run past the limits CTest gives them, which are x64's, so run
them with three times their limits, as the ARM64 leg's runner does, or run the release preset.

How the program is meant to behave is in [SPEC.md](SPEC.md), and how it is built in
[DESIGN.md](DESIGN.md). What changed from one release to the next: [CHANGELOG.md](CHANGELOG.md).

## Security

What is kept where, what the program connects to, its known limits, and how to report a problem:
[SECURITY.md](SECURITY.md). Use HTTPS for a qKVM server: over plain HTTP (only where you type http://) anything on
the way can read its password and its session.

**The app lock on a shared Windows account.** A passer-by gets no device's control through
qKVM's interface alone, but anyone at the lock, or at a wall screen's sign-out box, can choose
Forgot password: it erases every secret, ends a wall screen and closes qKVM, and whoever then
sets a new password has the cards and the devices that ask for no password. With the Windows
account, a Credential Manager Restore can replace the app password record and its retry count. Also, restoring an older backup resets the wrong-try
count. Windows Credential Manager's *Back up Credentials* can export qKVM's secrets without
the app password, and *Restore* may bring in a password record and secrets from another PC.
App lock alone cannot protect saved secrets from another person who uses that unlocked
Windows account.

## Licence

Copyright (c) 2026 qKVM, part of [PyPV Python Platform Ventures](https://pypv.com). Free
software under the [GNU Affero General Public License, version 3](LICENSE) only: you may use,
study, change and share it, and if you pass it on, or run a changed version for others, you
must offer them your source under the same licence. It comes with no warranty. The name qKVM
and its logo are not covered by that licence.

Every line here is written for this project: no code is copied from another project, whatever
its licence. The libraries the program ships with, and their licences:
[THIRD-PARTY.md](THIRD-PARTY.md) and [licenses/](licenses/). Reports are welcome; pull requests
are not taken.

<div align="center">
<br>
<a href="https://qkvm.com"><b>qkvm.com</b></a> · <a href="https://github.com/qkvm/qkvm">qKVM server</a> · <a href="https://demo.qkvm.com">Live demo</a> · <a href="https://qkvm.com/docs/desktop">Documentation</a>
</div>
