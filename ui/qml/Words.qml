pragma Singleton
import QtQuick

// Every sentence the program shows, in one place; and for whatever the page also says, the page's
// words (app/qkvm/static/app.js and index.html).
QtObject {
    readonly property string appName: qsTr("qKVM")
    // A window's title: what it shows, then the program's name, as Windows titles go (Qt adds " - qKVM" to a
    // title that does not end with it). What it shows may be several, with " - " between them (Main.qml).
    readonly property string inTheTitle: qsTr("%1 - qKVM")
    readonly property string about: qsTr("About")
    readonly property string close: qsTr("Close")
    readonly property string cancel: qsTr("Cancel")
    readonly property string saveScreenshot: qsTr("Save screenshot")
    readonly property string copyScreenshot: qsTr("Copy screenshot")
    readonly property string relativeMouse: qsTr("Relative mouse")
    readonly property string relativeMouseHelp: qsTr("%1 releases the pointer.")
    readonly property string alwaysOnTop: qsTr("Always on top")
    readonly property string controlSettings: qsTr("Keyboard and mouse")
    readonly property string releaseKey: qsTr("Release key")
    readonly property string releaseKeyHelp: qsTr("Press and release this key on its own to give control back. Changing it ends any current control session.")
    readonly property string relativeMouseActive: qsTr("Relative mouse: the pointer stays in the picture.")

    readonly property string version: qsTr("Version %1")
    readonly property string licence: qsTr("Licence")
    readonly property string freeSoftware: qsTr("qKVM is free software under the GNU Affero General Public License, version 3 (%1). You may use it, study it, change it and share it.")
    readonly property string runsOn: qsTr("Runs on")
    readonly property string theseLibraries: qsTr("These libraries ship with it, each under its own licence, and their source is offered where each says.")
    readonly property string sourceAt: qsTr("Source: %1")

    // What is told of a machine whose firmware has publicly known holes (its menu).
    readonly property string firmwareHasHoles: qsTr("This firmware has publicly known holes.")
    readonly property string whatIsKnown: qsTr("What is known")
    readonly property string whatIsKnownOfTheFirmware: qsTr("What is known of this firmware")

    // Which QKVM, and who.
    readonly property string addressOfYourQkvm: qsTr("Address of your qKVM")
    readonly property string orADisplayLink: qsTr("Or paste a display link here, for a screen nobody sits at.")
    readonly property string connect: qsTr("Connect")
    readonly property string signInTo: qsTr("Sign in to %1")
    readonly property string notEncrypted: qsTr("What you type goes to this qKVM unencrypted: the address is not an https:// one. Sign in this way only on a network you trust.")
    readonly property string isThisYourQkvm: qsTr("Is this your qKVM?")
    readonly property string certificateNotKnown: qsTr("%1 shows a certificate that Windows does not know, as a qKVM does that made its own. Nothing has been sent to it yet.")
    readonly property string certificateChainNotSent: qsTr("Windows cannot complete this qKVM server's certificate chain from what %1 sends, and no part of it is fetched from elsewhere. Have the server send its whole chain, or trust this certificate to know it by that. Nothing has been sent to it yet.")
    readonly property string itsCertificate: qsTr("Its certificate's SHA-256")
    readonly property string compareWithQkvm: qsTr("qKVM prints this when it starts, after \"certificate SHA-256:\". Where the two are alike, this is your qKVM.")
    readonly property string trustThisCertificate: qsTr("Trust this certificate")
    readonly property string anotherCertificate: qsTr("This qKVM shows another certificate than before")
    readonly property string certificateNotTheSame: qsTr("%1 is known here by another certificate. That happens when qKVM was set up anew or was given a new certificate. It is also what it looks like when something has come between this PC and your qKVM. Nothing is sent to it until you say so.")
    readonly property string itShowsNow: qsTr("It shows now")
    readonly property string itWasKnownBy: qsTr("It was known by")
    readonly property string trustTheNewCertificate: qsTr("Trust the new certificate")
    readonly property string userName: qsTr("User name")
    readonly property string password: qsTr("Password")
    readonly property string showPassword: qsTr("Show password")
    readonly property string hidePassword: qsTr("Hide password")
    readonly property string codeFromYourApp: qsTr("Code from your authenticator app")
    readonly property string keepSignedIn: qsTr("Keep this PC signed in for 30 days")
    readonly property string signIn: qsTr("Sign in")
    readonly property string anotherQkvm: qsTr("Another qKVM")
    readonly property string atTheQkvm: qsTr("on the qKVM at %1")
    readonly property string signOut: qsTr("Sign out")
    readonly property string lostContactAt: qsTr("Lost contact with qKVM at %1. Trying again…")
    readonly property string notEncryptedShort: qsTr("Not encrypted")
    readonly property string notEncryptedHint: qsTr("What is seen and typed here goes to this qKVM unencrypted: its address is not an https:// one.")
    // (Of a KVM over plain HTTP, and of a VNC server over vnc://, whose VNC answer is worked out from what goes: outside
    // review c9a-4, M1. And of a PC's Intel AMT engine over http://, whose signed questions anything on the way can use
    // for questions of its own: the second security review of 0.3.0, 3-C1.)
    readonly property string notEncryptedHintOwnWall: qsTr("A KVM or VNC server of this wall is spoken to unencrypted: what is seen and typed there can be read on the way, and its password read or worked out from what goes. Anything on the way can make a PC's Intel AMT engine over http:// do whatever its account may, and work out a weak password from what it sees. Its card says which, with http:// or vnc:// before its address.")
    // (0.6.0) Of a certificate taken on Windows' word, known only where a list could be had: that the authority that
    // made it was revoked itself, which is said and let in; and in the settings, that it was itself, which is refused
    // (what the card and the naming of a server say then is core's: revokedSentence of kvm and of ServerClient).
    readonly property string certificateRevoked: qsTr("Authority revoked")
    readonly property string certificateRevokedHint: qsTr("The authority that issued the certificate of this qKVM was itself revoked, so what answers at its address may not be your qKVM. Ask whoever runs it, and give it a certificate from another authority.")
    readonly property string certificateRevokedHintOwnWall: qsTr("The authority that issued the certificate of a KVM of this wall was itself revoked, so what answers at its address may not be your KVM. Settings, KVMs says which one. Give it a certificate from another authority.")
    readonly property string certificateRevokedOn: qsTr("Certificate revoked on %1, not connected")
    readonly property string authorityRevokedOn: qsTr("Its certificate's authority was revoked on %1")
    readonly property string restartedLocked: qsTr("This qKVM was restarted locked, and reaches no machine until somebody has signed in.")
    // (0.5.0) The sign-in in the browser, for every account and the only one for an identity provider's; and what is said
    // where the qKVM takes none.
    readonly property string signInInBrowser: qsTr("Sign in in your browser")
    readonly property string signInInBrowserHint: qsTr("On this qKVM's own page, as you sign in there: also with an account of an identity provider.")
    readonly property string signInInBrowserNotHere: qsTr("Signing in in your browser is not offered at this address: no browser opens one that names a network adapter (%).")
    readonly property string orWithAPassword: qsTr("or with a password of this wall")
    readonly property string providerAccountsOlder: qsTr("An account that signs in through an identity provider cannot sign in here yet: this qKVM is older than 0.5.0. Update it, or ask an admin of it for an account with a password.")
    readonly property string providerAccountsLocked: qsTr("An account that signs in through an identity provider can sign in here once somebody has signed in with a password.")
    readonly property string signInCode: qsTr("Code")
    readonly property string copyTheCode: qsTr("Copy")
    readonly property string copyTheCodeHint: qsTr("Copies the code")
    readonly property string codeCopied: qsTr("Copied")
    readonly property string codeNotCopied: qsTr("Failed")
    readonly property string typeTheCode: qsTr("Sign in on the page that opened in your browser, and type this code there. Type this code only on the page this program opened.")
    // (The page says the first of the two in the same words, with the address the qKVM was told. Another there: a machine
    // in between has said something else. The same, and not this qKVM's: this program is connected to that machine.)
    readonly property string programConnectedTo: qsTr("The program is connected to %1.")
    readonly property string typeItOnlyWhereAlike: qsTr("The page says so too. Type the code only if both name the same address and you know it as this qKVM's.")
    readonly property string codeWorksUntil: qsTr("The code works until %1.")
    readonly property string noBrowserForSignIn: qsTr("No browser could be opened for this qKVM's sign-in page.")
    readonly property string openThePageAgain: qsTr("Open the page again")
    readonly property string signInElsewhere: qsTr("This qKVM has people sign in at another address than %1:")
    readonly property string signInElsewhereOnlyIfKnown: qsTr("Go on only if you know that address as this qKVM's.")
    readonly property string openThatPage: qsTr("Open that page")
    readonly property string signedInAsAnother: qsTr("%2 (%1) signed in in the browser. This PC used this qKVM as another account before.")
    readonly property string signedInAsAnotherOnlyIfMeant: qsTr("Go on only if that is the account you signed in with.")
    readonly property string goOn: qsTr("Go on")
    readonly property string tryingAgainByItsLink: qsTr("This screen opens by its display link, and asks again by itself until its qKVM answers.")

    // The bar.
    readonly property string aboutQkvm: qsTr("About qKVM")
    readonly property string all: qsTr("All")
    readonly property string online: qsTr("Online")
    readonly property string noSignal: qsTr("No signal")
    readonly property string attention: qsTr("Attention")
    readonly property string findAKvm: qsTr("Find a KVM")
    readonly property string findByNameOrAddress: qsTr("Find a KVM by name or address")
    readonly property string allGroups: qsTr("All groups")
    readonly property string group: qsTr("Group")
    readonly property string order: qsTr("Order")
    readonly property string asArranged: qsTr("As arranged")
    readonly property string byName: qsTr("By name")
    readonly property string byGroup: qsTr("By group")
    readonly property string problemsFirst: qsTr("Problems first")
    readonly property string columns: qsTr("Columns")
    readonly property string fit: qsTr("Fit")
    readonly property string aNewPictureEvery: qsTr("A new picture every")
    readonly property string seconds: qsTr("%1 s")
    readonly property string paused: qsTr("Paused")
    readonly property string displayMode: qsTr("Display mode")
    readonly property string newWindow: qsTr("New window")
    readonly property string arrangeTheTiles: qsTr("Arrange the tiles…")
    readonly property string arrange: qsTr("Arrange")
    readonly property string arrangeHow: qsTr("Drag a tile to its place, or type the place it is to have.")
    readonly property string saveThisOrder: qsTr("Save this order")
    readonly property string onePlaceEarlier: qsTr("%1: one place earlier")
    readonly property string onePlaceLater: qsTr("%1: one place later")
    readonly property string placeOf: qsTr("Place of %1")
    readonly property string rotateGroups: qsTr("Rotate groups")
    readonly property string exitDisplay: qsTr("Exit (Esc)")
    readonly property string picturesArePaused: qsTr("No new pictures are asked for: paused. How the wall is shown")
    readonly property string view: qsTr("View")
    readonly property string howTheWallIsShown: qsTr("How the wall is shown: order, columns, how often, display mode")
    readonly property string select: qsTr("Select")
    readonly property string selectKvms: qsTr("Select KVMs")
    readonly property string selected: qsTr("%1 selected")
    readonly property string selectAll: qsTr("Select all")
    readonly property string clear: qsTr("Clear")
    readonly property string leaveSelection: qsTr("Leave selection")
    readonly property string bulkActions: qsTr("Bulk actions")
    readonly property string selectNamed: qsTr("Select %1")
    readonly property string runAction: qsTr("Run action…")
    readonly property string inTheOrderShown: qsTr("In the order shown")
    readonly property string howFast: qsTr("How fast")
    readonly property string stop: qsTr("Stop")
    readonly property string addKvms: qsTr("Add KVMs")
    readonly property string addKvmsOnThePage: qsTr("Add KVMs on the qKVM page, in your browser")
    // Discovery asks only the networks selected here, anonymously, and adds nothing itself.
    readonly property string discoverKvms: qsTr("Find devices")
    readonly property string discoveryHint: qsTr("Choose networks to search from this PC. No passwords are sent and no devices are added until you choose an address and check it.")
    readonly property string discoveryNetwork: qsTr("%1, %2 (%3 addresses)")
    // (A tailnet of this PC's, Tailscale's or NetBird's: its other machines, by the client installed here.)
    readonly property string discoveryTailnet: qsTr("%1, the other machines of your tailnet (at most %2)")
    readonly property string discoveryAskingTailnet: qsTr("Asking which machines your tailnet has")
    readonly property string discoveryNoNetworks: qsTr("No active private IPv4 networks were found. Enter a reachable private address or range below.")
    readonly property string discoveryScope: qsTr("Additional subnet, range or address")
    readonly property string discoveryScopeHint: qsTr("Examples: 192.168.1.0/24, 192.168.1.10-192.168.1.40, or https://192.168.1.20:8443. Private IPv4 only; at most 4096 addresses per search. Larger adapter networks need a smaller range.")
    readonly property string discoveryConfirm: qsTr("This search will check %1 addresses. Review the selected networks, then start the search below.")
    readonly property string discoveryFound: qsTr("Devices found: %1")
    readonly property string discoveryKvmd: qsTr("PiKVM / Comet (kvmd)")
    // (Another address the same KVM answered at, and the button that uses that one, in the web's words.)
    readonly property string discoveryAlso: qsTr("Also at %1")
    readonly property string discoveryUseThisAddress: qsTr("Use this address")
    readonly property string discoveryJetKvm: qsTr("JetKVM")
    readonly property string discoveryRedfish: qsTr("Server controller (Redfish)")
    readonly property string discoveryAmt: qsTr("PC with Intel AMT")
    readonly property string discoveryCheckAgain: qsTr("Sign-in and certificate will be checked when adding.")
    readonly property string discoveryPlainHttp: qsTr("HTTP connection; traffic is unencrypted.")
    // (A PC's Intel AMT engine found over plain HTTP: what that gives away, 3-C1.)
    readonly property string discoveryAmtPlainHttp: qsTr("Plain HTTP, unencrypted: anything on the way could make this PC's engine do whatever its account may, type into its screen, and work out a weak password from what it sees. Use TLS where the PC has it.")
    readonly property string discoveryServerNeeded: qsTr("Use a qKVM server for this device family.")
    readonly property string discoveryUseAddress: qsTr("Use address")
    readonly property string discoveryProgress: qsTr("Checked %1 of %2 addresses · %3 devices found")
    readonly property string discoveryProgressOne: qsTr("Checked %1 of %2 addresses · 1 device found")
    readonly property string discoveryComplete: qsTr("Search complete · %1 devices found")
    readonly property string discoveryCompleteOne: qsTr("Search complete · 1 device found")
    readonly property string discoveryFailed: qsTr("Search ended before all addresses could be checked.")
    readonly property string discoveryStopped: qsTr("Search stopped after %1 of %2 addresses")
    readonly property string discoveryReady: qsTr("Select a network or enter an address, then start the search.")
    readonly property string discoverySearch: qsTr("Search")
    readonly property string discoverySearchConfirmed: qsTr("Search %1 addresses")

    readonly property string addAKvm: qsTr("Add a KVM")
    readonly property string addAKvmToThisPc: qsTr("Add a KVM to this PC's wall")
    readonly property string address: qsTr("Address")
    // What the adding box adds, as the page's form chooses it ("What to add"): KVMs and servers, VNC servers, or
    // virtual machines on Proxmox VE.
    readonly property string whatToAdd: qsTr("What to add")
    readonly property string kvmsAndServers: qsTr("KVMs and servers (told apart automatically)")
    readonly property string vncServers: qsTr("VNC servers")
    readonly property string proxmoxGuests: qsTr("Virtual machines on Proxmox VE")
    readonly property string addressOfAVncServerHint: qsTr("IP address or name of the VNC server, with its port after a colon where it is not 5900 (192.168.1.20:5901). The password below is the VNC password; the user name is not used.")
    readonly property string addressOfAKvmHint: qsTr("IP address or name of the KVM, of a server's management controller (BMC), or of a PC with Intel AMT. GL.iNet Comet, PiKVM, JetKVM, Redfish controllers and Intel AMT are spoken to by this program itself.")
    readonly property string none: qsTr("None")
    readonly property string groupHint: qsTr("Optional: a rack, a room, a customer. The wall can show one group at a time.")
    readonly property string itsCertificateIsRemembered: qsTr("It is contacted to check the login. Over HTTPS its certificate is remembered, so qKVM will refuse to send the password to anything else at that address.")
    readonly property string rememberedSha256: qsTr("Remembered SHA-256: %1")
    readonly property string checkAndAdd: qsTr("Check and add")
    // A KVM that asks for a two-factor code, in both boxes, and the box its code is typed in (the page's words, held
    // the same in both: API-CHANGES-0.6.0, pikvm2fa).
    readonly property string asksForACode: qsTr("This KVM asks for a two-factor code")
    readonly property string asksForACodeHint: qsTr("For a KVM with two-factor login switched on. qKVM then never sends the password alone: somebody types the code from the authenticator app when one is needed.")
    readonly property string twoFactorCode: qsTr("Two-factor code")
    readonly property string twoFactorCodeAdding: qsTr("Six digits from the authenticator app. Used once, and not kept.")
    readonly property string twoFactorCodeEditing: qsTr("Six digits from the authenticator app, needed only where qKVM has to sign in again. Used once, and not kept.")
    readonly property string typeItsCodeHere: qsTr("This KVM asks for a two-factor code. Type the one its authenticator app shows now. It is used once, and is not kept.")
    readonly property string typeItsCodeForAServer: qsTr("This KVM asks for a two-factor code. Type the one its authenticator app shows now. It signs in the whole wall, and is not kept.")
    // Virtual machines on Proxmox VE (wave 2), in the page's words (app.js addDevicesForm, fromProxmox).
    readonly property string addressOfAProxmoxHint: qsTr("The address of a Proxmox VE host (its port after a colon where it is not 8006). The virtual machines the API token may see are listed to pick from; to add one at once, put its ID after the address (192.168.1.5/100).")
    readonly property string apiTokenId: qsTr("API token ID")
    readonly property string apiTokenSecret: qsTr("API token secret")
    readonly property string listItsGuests: qsTr("List its virtual machines")
    readonly property string addTheTicked: qsTr("Add the ticked ones")
    readonly property string guestsToTick: qsTr("%1 virtual machines the token may see. Tick the ones to put on the wall:")
    readonly property string guestsListedHere: qsTr("List its virtual machines: the ones the token may see come here, to tick.")
    readonly property string noGuestSeen: qsTr("The token may see no virtual machine there. It needs VM.Audit on them (on their pool, say).")
    readonly property string containersNotListed: qsTr("%1 containers are not listed: the wall shows virtual machines only.")
    readonly property string checking: qsTr("Checking…")
    readonly property string done: qsTr("Done")
    // The box that changes a KVM of this PC's wall, and its look at the KVM's certificate.
    readonly property string editNamed: qsTr("Edit %1")
    readonly property string name: qsTr("Name")
    readonly property string typeOfAKvm: qsTr("Type: GL.iNet Comet / PiKVM")
    readonly property string typeOfAGuest: qsTr("Type: Virtual machine (Proxmox VE)")
    readonly property string typeOfAJetKvm: qsTr("Type: JetKVM")
    readonly property string typeOfAServer: qsTr("Type: Server (Redfish)")
    readonly property string typeOfAVncServer: qsTr("Type: VNC server")
    readonly property string typeOfAnAmtPc: qsTr("Type: PC with Intel AMT")
    readonly property string unchanged: qsTr("Unchanged")
    readonly property string leaveEmptyToKeep: qsTr("Leave empty to keep the saved one.")
    // A KVM's screen watches, as the page's Edit box has them (app.js).
    readonly property string noSignalFor: qsTr("No signal for")
    readonly property string screenUnchangedFor: qsTr("Screen unchanged for")
    readonly property string watchOff: qsTr("Off")
    readonly property string noSignalHint: qsTr("Minutes. Told once the computer has shown nothing that long, with its last picture.")
    readonly property string unchangedHint: qsTr("Minutes, while its card is on a screen somewhere. Not the same as hung: an idle screen does not change either.")
    readonly property string noCertificateRememberedYet: qsTr("No certificate remembered yet.")
    readonly property string answersOverHttpsNow: qsTr("It answers over HTTPS now.")
    // Where a JetKVM says by its number that it is one of the wall already, as on the page.
    readonly property string keepBoth: qsTr("Keep both")
    // A KVM whose plain address sends everybody on to HTTPS: the address it names, offered (the page's words).
    readonly property string useInstead: qsTr("Use %1")
    readonly property string spokenToOverPlainHttp: qsTr("This KVM is spoken to over plain HTTP: its password, and what is seen and typed there, can be read on the way.")
    // (And a VNC server's over vnc://, which is no HTTP: VNC authentication sends no password, but an answer it can be worked out from.)
    // (And a PC's Intel AMT engine on its plain port, 16992: its password does not travel, but its Digest covers no
    // question's body, so whatever is on the way can send any question under a signed one, as this card's account; and
    // its screen's session is in the clear; and a weak password can be worked out from a Digest seen on the way. The
    // second security review of 0.3.0, 3-C1.)
    readonly property string amtSpokenToOverPlainHttp: qsTr("This PC's Intel AMT engine is spoken to over plain HTTP, unencrypted: anything on the way can make it do whatever this card's account may (switch the PC on or off, change how it starts, change the engine's own accounts), type into its screen while that is open, and work out a weak password from what it sees. Use its TLS port where the PC has one.")
    readonly property string vncSpokenToInTheClear: qsTr("This VNC server is spoken to unencrypted (vnc://): what is seen and typed there can be read on the way, and its password worked out from what goes.")
    readonly property string remove: qsTr("Remove")
    readonly property string reviewCertificate: qsTr("Review certificate")
    readonly property string save: qsTr("Save")
    readonly property string savedNamed: qsTr("%1 saved")
    readonly property string removeNamed: qsTr("Remove %1?")
    readonly property string whatRemovingDoes: qsTr("The KVM disappears from the wall and its saved password is erased. The KVM itself is not touched.")
    readonly property string removingLeavesTheBootOrder: qsTr("qKVM changed this guest's boot order to %1 to start it from an image, and has not put back the order it had, %2. Removing the card forgets that order: the guest keeps the one it has now. To have it put back, take the image out first; or set it on Proxmox (Options, Boot Order).")
    readonly property string certificateOf: qsTr("%1 certificate")
    readonly property string rememberedByQkvm: qsTr("Remembered by qKVM:")
    readonly property string noneYet: qsTr("none yet")
    readonly property string presentedRightNow: qsTr("Presented by the device right now:")
    readonly property string theyMatch: qsTr("They match. qKVM is talking to the same KVM as before.")
    readonly property string aNewCertificateOrAnotherDevice: qsTr("A KVM gets a new certificate after a factory reset or some firmware updates. If neither happened, something else may be answering at this address: do not trust it.")
    readonly property string certificateTrusted: qsTr("%1: certificate trusted")
    readonly property string presentedAtTheNewAddress: qsTr("Presented right now at the new address, %1:")
    readonly property string shownAnotherThanSaidYesTo: qsTr("What answers at that address shows another certificate now than the one that was just said yes to.")
    readonly property string changedThen: qsTr("Changed. %1")
    readonly property string noCertificateToCompareWith: qsTr("This KVM is known by no certificate yet, so there is none here to compare this one with: compare it with what the KVM's own page shows. Saying yes sends the password to what shows it, and the KVM is known by it from then on.")
    readonly property string knownByWindowsWordSoNoneToCompareWith: qsTr("This KVM is known by Windows' word and by no certificate of its own, so there is none here to compare this one with: compare it with what the KVM's own page shows. Saying yes sends the password to what shows it, and the KVM is known by this certificate from then on, and no longer by Windows' word.")
    // (The same two of a VNC server, which has no page of its own to compare with, and whose VNC authentication sends no
    // password: with none kept, none at all.)
    readonly property string vncNoCertificateToCompareWith: qsTr("This VNC server is known by no certificate yet, so there is none here to compare this one with: compare it with the certificate the server was set up with. Saying yes signs in to what shows it, and the server is known by it from then on.")
    readonly property string vncKnownByWindowsWordSoNoneToCompareWith: qsTr("This VNC server is known by Windows' word and by no certificate of its own, so there is none here to compare this one with: compare it with the certificate the server was set up with. Saying yes signs in to what shows it, and the server is known by this certificate from then on, and no longer by Windows' word.")
    readonly property string windowsTrustsWhatIsShownThere: qsTr("Windows trusts what is shown there for this name")
    readonly property string trustWindowsWord: qsTr("Trust Windows' word")
    readonly property string yesMeansWindowsWordNotItsCertificate: qsTr("Saying yes means that this KVM is known by Windows' word from then on, and no longer by its certificate.")
    readonly property string yesMeansWindowsWord: qsTr("Saying yes means that this KVM is known by Windows' word from then on.")
    // (The same two of a VNC server: outside review c9a-4, L3.)
    readonly property string vncYesMeansWindowsWordNotItsCertificate: qsTr("Saying yes means that this VNC server is known by Windows' word from then on, and no longer by its certificate.")
    readonly property string vncYesMeansWindowsWord: qsTr("Saying yes means that this VNC server is known by Windows' word from then on.")
    readonly property string showsTheCertificateOf: qsTr("What answers at this address shows the certificate of %1, which is on this wall. Either that KVM answers here now, or the two were given the same certificate: then each needs one of its own before both can be on the wall.")
    // (Where one of the two is a VNC server, behind one certificate by what it says: the road SPEC gives, review cx6-2 L2.)
    readonly property string showsTheCertificateItSaysOf: qsTr("What answers at this address shows the certificate of %1, which is on this wall. Either that one answers here now, or the two are behind one certificate (a TLS proxy before both, or a PiKVM's VNC server and its page): then remove this card and add it again, with Keep both.")
    readonly property string oneThenAnother: qsTr("%1. %2")
    readonly property string plainHttpThereShowsNothing: qsTr("Plain HTTP at %1: nothing shows who answers there, and its password, and what is seen and typed, can be read on the way")
    // (The same of a PC's Intel AMT engine, whose password does not travel: what does go, 3-C1.)
    readonly property string amtPlainHttpThereShowsNothing: qsTr("Plain HTTP at %1: nothing shows who answers there, and anything on the way could make this PC's engine do whatever its account may, type into its screen, and work out a weak password from what it sees")
    readonly property string usePlainHttp: qsTr("Use plain HTTP")
    // (The same of a VNC server going from vncs:// to vnc:// at another address, in its family's words: %1 is that
    // address whole.)
    readonly property string vncUnencryptedThereShowsNothing: qsTr("Unencrypted at %1: nothing shows who answers there, what is seen and typed can be read on the way, and its password worked out from what goes")
    readonly property string useVncUnencrypted: qsTr("Use vnc:// (unencrypted)")
    readonly property string windowsWordForItsCertificate: qsTr("Windows' word for the certificate it shows")
    readonly property string afterWindowsWordNotTrusted: qsTr("Windows' word was said yes to for that address, and Windows does not trust what answers there now. It shows this certificate.")
    readonly property string afterWindowsWordAnotherTrusted: qsTr("What answers at that address is not what it was when Windows' word for it was said yes to. Windows trusts what it shows now, too.")
    readonly property string thisPc: qsTr("This PC")
    readonly property string thisPcsOwnWall: qsTr("The KVMs on this wall were added on this PC, which speaks to them itself. No qKVM server is used.")
    readonly property string connectToAQkvmServer: qsTr("Connect to a qKVM server")
    readonly property string thisPcsOwnKvms: qsTr("This PC's own KVMs")
    readonly property string noKvmsYet: qsTr("No KVMs on this wall yet")
    readonly property string noKvmsYetHint: qsTr("Add a KVM by its address and its password. Or connect to a qKVM server, where you have one, and see its wall here.")
    readonly property string leaveFullscreen: qsTr("Leave fullscreen")
    readonly property string fullscreen: qsTr("Fullscreen")
    readonly property string theme: qsTr("Theme")
    readonly property string settings: qsTr("Settings")
    // The bar's menu of what gave way in a narrow window.
    readonly property string more: qsTr("More")
    readonly property string startWithWindows: qsTr("Start qKVM when I sign in to Windows")
    readonly property string keepRunningInTray: qsTr("Keep running in the notification area when the window is closed")
    readonly property string tellMeNews: qsTr("Tell me when a KVM goes away or comes back while the window is out of sight")
    readonly property string themeDark: qsTr("Dark")
    readonly property string themeLight: qsTr("Light")
    readonly property string themeAsWindows: qsTr("As Windows is set")
    readonly property string yourAccount: qsTr("Your account")
    // What the server lets an account do, in the page's words (app.js, ROLE_NAMES).
    readonly property string admin: qsTr("Admin")
    readonly property string operator: qsTr("Operator")
    readonly property string viewer: qsTr("Viewer")
    readonly property string aScreenOnTheWall: qsTr("A screen on the wall")
    // The wall as a file: the page's words for it.
    readonly property string theWallAsAFile: qsTr("The KVMs and servers on this wall, the saved actions and the alert settings can be written to a file, and a file can be taken in here or on another qKVM.")
    readonly property string exportDots: qsTr("Export…")
    readonly property string importDots: qsTr("Import…")
    readonly property string exportToAFile: qsTr("Export to a file")
    readonly property string importFromAFile: qsTr("Import from a file")
    readonly property string passphraseForTheFile: qsTr("Passphrase for the file")
    readonly property string whatAPassphraseDoes: qsTr("With a passphrase the file is encrypted, and holds the passwords of the devices, the saved texts and the address alerts go to. Left empty, it is a plain file with none of those in it.")
    readonly property string yourPassword: qsTr("Your password")
    readonly property string whatIsInNoFile: qsTr("Accounts, tokens and two-factor keys are not in the file: each belongs to the qKVM it was made on.")
    readonly property string saveDots: qsTr("Save…")
    readonly property string chooseAFile: qsTr("Choose a file…")
    readonly property string aFileQkvmExported: qsTr("A .qkvm or .json file that qKVM exported.")
    readonly property string passphraseOfTheFile: qsTr("Passphrase of the file")
    readonly property string readTheFile: qsTr("Read the file")
    readonly property string takeIn: qsTr("Take in")
    readonly property string thisFileHoldsPasswordsInPlainText: qsTr("This file holds passwords in plain text. Whoever wrote it chose to; delete it once it is taken in.")

    // A machine's virtual media through its qKVM, as the page's Media box says it.
    readonly property string mediaImages: qsTr("Images")
    readonly property string mediaUpload: qsTr("Upload…")
    readonly property string mediaUploadHint: qsTr("Upload an image from this computer")
    readonly property string mediaDelete: qsTr("Delete")
    readonly property string mediaDeleteHint: qsTr("Delete the image that is picked")
    readonly property string mediaMount: qsTr("Mount")
    readonly property string mediaUnmount: qsTr("Unmount")
    readonly property string mediaInItsDrive: qsTr("In its drive")
    readonly property string mediaMountAs: qsTr("Mount as")
    readonly property string mediaStartFromIt: qsTr("Start from it")
    readonly property string mediaRestartItNow: qsTr("Restart it now")
    readonly property string mediaRestartItNowHint: qsTr("At once: unsaved work on it is lost. One that is stopped is started.")
    readonly property string nothingInThisFileToTakeIn: qsTr("There is nothing in this file to take in.")
    readonly property string showWhatItTypes: qsTr("show what it types")
    readonly property string hideIt: qsTr("hide it")
    // This PC's own wall as a file: the program makes the file and reads one itself.
    readonly property string thisPcsWallAsAFile: qsTr("Choose KVMs, saved actions and wall settings to keep in a file or bring to this PC. A qKVM server writes and reads the same file.")
    readonly property string whatAPassphraseDoesHere: qsTr("A passphrase encrypts the file, including device passwords and saved text actions. Left empty, the file omits passwords and all text actions.")
    readonly property string makeTheFile: qsTr("Make the file")
    readonly property string makingTheFile: qsTr("Making the file…")
    readonly property string theFileIsMadeEncrypted: qsTr("The file is made, encrypted with its passphrase, and is not saved yet. Before you save it: what is not in it, and what a qKVM server will read differently.")
    readonly property string theFileIsMadePlain: qsTr("The file is made, plain and without passwords, and is not saved yet. Before you save it: what is not in it, and what a qKVM server will read differently.")
    readonly property string readingTheFile: qsTr("Reading the file…")
    readonly property string nothingOnTheWallHasChangedYet: qsTr("Nothing on the wall has changed yet, and nothing was asked at any address. Each KVM that is taken is asked what it is before a password goes to it.")
    readonly property string takeOneKvm: qsTr("Take 1 KVM")
    readonly property string takeKvms: qsTr("Take %1 KVMs")
    readonly property string details: qsTr("Details")
    readonly property string toBeOpenedBeforeAnythingIsTaken: qsTr("To be opened before anything is taken.")
    readonly property string sha256OfTheCertificateTheFileNames: qsTr("SHA-256 of the certificate the file names, to compare with what the KVM's own page shows:")
    // (Of a VNC server, which has no page of its own: outside review c9a-4, L3.)
    readonly property string sha256OfTheCertificateTheFileNamesOfAVncServer: qsTr("SHA-256 of the certificate the file names, to compare with the certificate the server was set up with:")
    readonly property string notTakenColon: qsTr("Not taken:")

    // The wall.
    readonly property string pressEnterToEnlarge: qsTr("%1. Press Enter to enlarge.")
    readonly property string actions: qsTr("Actions")
    readonly property string carryOn: qsTr("Continue")
    readonly property string sendKeys: qsTr("Send keys")
    readonly property string pressedTogether: qsTr("Pressed together on the connected computer, then released.")
    readonly property string key: qsTr("Key")
    readonly property string nothingChosen: qsTr("Nothing chosen")
    readonly property string typeText: qsTr("Type text")
    readonly property string text: qsTr("Text")
    readonly property string typedAsOnItsKeyboard: qsTr("Typed on the connected computer as if on its keyboard (US layout; on a JetKVM, the layout set on its own page). It is not saved, and its content is not written to the activity log.")
    readonly property string pressEnterAfterwards: qsTr("Press Enter afterwards")
    // Where else a KVM of this PC's own wall is opened, in the page's words (app.js, openInDialog).
    readonly property string openInFor: qsTr("Open in: %1")
    readonly property string openInWhat: qsTr("Links in this machine's menu, to open it in another tool. No password is kept for them or put in them: each tool asks for its own.")
    readonly property string openInMeshCentral: qsTr("MeshCentral")
    readonly property string openInMeshCentralHint: qsTr("The https address of the machine's page on your MeshCentral, as its browser shows it.")
    readonly property string openInRustDesk: qsTr("RustDesk")
    readonly property string openInRustDeskHint: qsTr("The machine's RustDesk ID, as the RustDesk app shows it. The link opens the app at that ID.")
    readonly property string openInRdp: qsTr("Remote Desktop")
    readonly property string openInRdpHint: qsTr("Its host name or address, with :port where it is not 3389. The menu gives a small .rdp file holding only that.")
    readonly property string actionsFor: qsTr("Actions for %1")
    readonly property string openConsole: qsTr("Open console")
    readonly property string openTheConsoleOf: qsTr("Open the console of %1")
    readonly property string live: qsTr("Live")
    readonly property string previousKvm: qsTr("Previous KVM")
    readonly property string nextKvm: qsTr("Next KVM")
    readonly property string server: qsTr("Server")
    readonly property string locatorLightOn: qsTr("Locator light on")
    // A card's line where a start into BIOS setup that did not end may have left the boot set (its panel says it
    // whole).
    readonly property string nextBootMayLandInSetup: qsTr("Next boot may land in the BIOS setup")
    readonly property string powerOn: qsTr("On")
    readonly property string powerOff: qsTr("Off")
    readonly property string nothingToShow: qsTr("Nothing to show")
    readonly property string noKvmsMatch: qsTr("No KVMs match")
    readonly property string showAll: qsTr("Show all")

    // Keyboard and mouse of a machine that is shown large.
    readonly property string control: qsTr("Control")
    readonly property string takeKeyboardAndMouseOf: qsTr("Take keyboard and mouse of %1")
    readonly property string keyboardAndMouseGoTo: qsTr("Keyboard and mouse go to %1.")
    readonly property string givesThemBack: qsTr("%1 gives them back.")
    readonly property string ctrlAltDel: qsTr("Ctrl+Alt+Del")
    readonly property string pressCtrlAltDelOn: qsTr("Press Ctrl+Alt+Del on %1")
    readonly property string altF4: qsTr("Alt+F4")
    // Asked before they go, as the page asks: the machine set off as a sentence sets a name off.
    readonly property string ctrlAltDelOn: qsTr("Ctrl+Alt+Del on %1?")
    readonly property string altF4On: qsTr("Alt+F4 on %1? It closes the window that is in front there.")
    // Keys pressed together, named as they are pressed ("Shift+Alt+F4"), on a machine.
    readonly property string keysOn: qsTr("%1 on %2?")
    readonly property string giveBack: qsTr("Give back")
    readonly property string giveBackToThisPc: qsTr("Give keyboard and mouse back to this PC")
    readonly property string givesThemBackShort: qsTr("%1: back")
    readonly property string askingForKeyboardAndMouseOf: qsTr("Asking %1 for its keyboard and mouse…")
    readonly property string stopAsking: qsTr("Stop asking")
    readonly property string stopAskingFor: qsTr("Stop asking %1 for its keyboard and mouse")
    readonly property string asking: qsTr("Asking...")
    // Control's words while somebody else has them, as the page's (app.js, the label of "focus-control").
    readonly property string takeOverFrom: qsTr("Take over from %1")
    readonly property string takeOverFromAfterConfirmation: qsTr("Take over from %1 after confirmation")
    readonly property string controlledBy: qsTr("Controlled by %1")

    // The settings box, in its sections: the page's groups and sections, of what is this PC's wall's
    // and what is the program's. (A QKVM server's own settings are on its page.)
    readonly property string thisPcsWall: qsTr("This PC's wall")
    readonly property string thisProgram: qsTr("This program")
    readonly property string kvms: qsTr("KVMs")
    readonly property string kvmsAbout: qsTr("The KVMs of this PC's wall: add, change, remove.")
    readonly property string exportAndImport: qsTr("Export and import")
    readonly property string exportAndImportAbout: qsTr("This PC's wall as a file: to keep, or to take to another PC or a qKVM server.")
    // A server's wall as a file, in the page's words (app.js, filesTab).
    readonly property string theServersWall: qsTr("The server's wall")
    readonly property string theWallAsAFileAbout: qsTr("The wall as a file: to keep, or to take to another qKVM.")
    readonly property string serverEncryptedFileHolds: qsTr("Made with a passphrase you choose. It holds the passwords of the devices, the saved texts and the address alerts go to, and opens with that passphrase only.")
    readonly property string serverPlainFileHolds: qsTr("Made without a passphrase. The same, with every password and saved text left out: its devices ask for their password where they are taken in.")
    readonly property string serverAddsWhatIsNotHereYetHow: qsTr("Nothing on this wall is changed or removed by it. The alert and wall settings are replaced only where you tick them.")
    readonly property string whatAServersFileHolds: qsTr("Accounts, tokens, two-factor keys and the recovery key are in no such file: each belongs to the qKVM it was made on. To keep a whole qKVM, accounts and all, keep a copy of its data folder.")
    readonly property string general: qsTr("General")
    readonly property string generalAbout: qsTr("How the program behaves on this PC, and how it looks.")
    readonly property string video: qsTr("Video")
    readonly property string videoAbout: qsTr("How live pictures are decoded and drawn on this PC.")
    readonly property string decoding: qsTr("Decoding")
    readonly property string hardwareAcceleration: qsTr("Hardware acceleration")
    readonly property string hardwareAccelerationHint: qsTr("The graphics card decodes H.264 more smoothly and leaves the processor free. Its driver does that inside qKVM. Automatic uses it for the machine shown large. A change takes effect within seconds.")
    readonly property string automatic: qsTr("Automatic")
    readonly property string switchedOn: qsTr("On")
    readonly property string switchedOff: qsTr("Off")
    readonly property string graphicsCard: qsTr("Graphics card")
    readonly property string useTheCard: qsTr("Draw and decode on")
    readonly property string cardHere: qsTr("On this PC: %1")
    readonly property string cardWithoutTheScreen: qsTr("The screen is on another graphics adapter here: Windows carries every picture to it.")
    readonly property string mostPowerful: qsTr("The most powerful")
    readonly property string powerSaving: qsTr("The one that saves power")
    readonly property string asSetInWindows: qsTr("As set in Windows")
    readonly property string cardAtTheNextStart: qsTr("Takes effect when qKVM starts again.")
    readonly property string aboutAbout: qsTr("What this is, whose it is, and under which licence.")
    // The KVMs, as a list.
    readonly property string connection: qsTr("Connection")
    readonly property string edit: qsTr("Edit")
    readonly property string removeOne: qsTr("Remove %1")
    readonly property string kvmdKind: qsTr("GL.iNet Comet / PiKVM")
    readonly property string jetKvmKind: qsTr("JetKVM")
    readonly property string proxmoxGuestKind: qsTr("Virtual machine (Proxmox VE)")
    readonly property string serverControllerKind: qsTr("Server (Redfish)")
    readonly property string amtPcKind: qsTr("PC with Intel AMT")
    readonly property string vncServerKind: qsTr("VNC server")
    readonly property string knownByItsCertificate: qsTr("Known by its certificate")
    readonly property string knownByWindowsWord: qsTr("Known by Windows' word")
    readonly property string plainHttpInTheClear: qsTr("Plain HTTP: its password goes in the clear")
    // (The page's words for a VNC server spoken to over vnc://.)
    readonly property string plainVncUnencrypted: qsTr("Unencrypted (vnc)")
    // (The page's words for a PC's Intel AMT engine on its plain port, as for any device over http:// (app.js, the
    // list of devices): the connection is unencrypted.)
    readonly property string plainAmtUnencrypted: qsTr("Unencrypted (http)")
    readonly property string sameDeviceAs: qsTr("Same device as %1")
    readonly property string noPasswordSaved: qsTr("No password saved")
    // (A JetKVM out of its box runs without one: nothing is wrong with that.)
    readonly property string noPasswordFineWithout: qsTr("No password: fine if it runs without one")
    readonly property string takenOffThisWall: qsTr("Taken off this wall")
    readonly property string noKvmsYetAddTheFirst: qsTr("No KVMs yet. Add the first one with the button above.")
    readonly property string takenOffMeanwhile: qsTr("%1 was taken off this wall meanwhile.")
    // (A sign-in to that KVM with the same password is out, another window's or the wall's own: one at a time.)
    readonly property string waitsForAnEarlierSignIn: qsTr("Waiting for an earlier sign-in to this KVM to be answered before this one is sent.")
    // This PC's wall as a file: what the page says of the two kinds of file and of taking one in.
    readonly property string fileIsOneOfTwoKinds: qsTr("A file is one of two kinds")
    readonly property string encryptedFile: qsTr("Encrypted (.qkvm)")
    readonly property string encryptedFileHolds: qsTr("Made with a passphrase you choose. Selected KVMs include passwords and saved actions include their text. It opens with that passphrase only.")
    readonly property string plainFile: qsTr("Plain (.json)")
    readonly property string plainFileHolds: qsTr("Made without a passphrase. Device passwords and all saved text actions are left out. Keyboard actions and selected wall settings can still be carried.")
    readonly property string takingAFileIn: qsTr("Taking a file in")
    readonly property string addsWhatIsNotHereYet: qsTr("Adds what is not here yet")
    readonly property string addsWhatIsNotHereYetHow: qsTr("Existing devices and actions are kept. Actions with the same name are skipped. Each new KVM is identified before a password goes to it.")
    readonly property string actionsAlertsAndSettings: qsTr("Saved actions, alerts and a wall's settings")
    readonly property string stayInTheFile: qsTr("Review each saved action before importing it. Wall settings replace the picture interval and automatic update checks only when selected. Server alert settings stay in the file.")
    readonly property string whatAFileOfThisWallHolds: qsTr("Accounts, sessions, the app password, window layout and this PC's other preferences are not portable. Previewing a file changes nothing.")
    // The program's own.
    readonly property string look: qsTr("Look")
    readonly property string whileTheWindowIsOutOfSight: qsTr("While the window is out of sight")
    readonly property string windows: qsTr("Windows")
    readonly property string qkvmServer: qsTr("qKVM server")
    readonly property string theQkvmServerAt: qsTr("The qKVM server at %1")
    readonly property string managedOnItsPage: qsTr("Its machines, its accounts and its own settings are managed on its page, in your browser.")
    readonly property string openItsPage: qsTr("Open its page")
    readonly property string whatThisProgramIs: qsTr("The wall of screens of qKVM, and keyboard and mouse on one machine, as a program of this PC's own.")
    readonly property string whereToFindIt: qsTr("Where to find it")
    readonly property string website: qsTr("Website")
    readonly property string qkvmSite: qsTr("qkvm.com")
    readonly property string itsSource: qsTr("Its source")
    readonly property string library: qsTr("Library")
    readonly property string versionOf: qsTr("Version")
    // The live connection's observed video; no claim about device capture or network latency.
    readonly property string videoDetails: qsTr("Video details")
    readonly property string videoWebRtc: qsTr("Native H.264 over WebRTC")
    readonly property string videoMjpeg: qsTr("JPEG stream")
    readonly property string videoSnapshots: qsTr("Individual pictures")
    readonly property string videoReconnecting: qsTr("Reconnecting video")
    readonly property string hideVideoDetails: qsTr("Hide video details")
    readonly property string videoWaiting: qsTr("Waiting for a live connection")
    readonly property string videoConnected: qsTr("Live connection")
    readonly property string videoUnknown: qsTr("Not measured yet")
    readonly property string videoDecoderGpu: qsTr("Graphics card")
    readonly property string videoDecoderSoftware: qsTr("Software")
    readonly property string videoFormat: qsTr("%1 · %2")
    readonly property string videoResolution: qsTr("%1 × %2")
    readonly property string videoReceiveRate: qsTr("Received: %1 frames/s · %2 Mbit/s payload")
    readonly property string videoReceiveAge: qsTr("Last frame received %1 ms ago")
    readonly property string videoDecoder: qsTr("Decoder: %1")
    readonly property string videoShownRate: qsTr("Shown: %1 frames/s · %2 ms from arrival to screen")
    readonly property string videoNotShown: qsTr("Not shown: %1 made way for a newer one · %2 dropped behind · %3 rejected")
    readonly property string videoLateSteps: qsTr("Gaps over 38 ms: %1 on screen · %2 as they arrived")
    readonly property string videoDrawnOn: qsTr("Drawn on: %1")
    readonly property string videoDecodeTime: qsTr("Average decode: %1 ms")
    readonly property string videoMeasurementsHow: qsTr("An unchanged screen can show 0 frames/s. Time since the last picture arrived is not keyboard or mouse response time.")

    // The words the server and this program share (the web's W8): its states and their labels, a device's codes and
    // the state each is shown under, the wall's refusals with their HTTP statuses, the kinds of device and the words
    // of `can`, as the server's app/qkvm/static/words.json has them. A copy of that file is kept beside this one
    // (ui/words.json; ui/words-from.txt says from where), and ui/tests/test_words.cpp fails on a word of it these
    // lack or name otherwise. (The page's three dots are the one sign here.)
    readonly property var states: ({
            "connecting": qsTr("Connecting…"),
            "online": qsTr("Online"),
            "no_signal": qsTr("No signal"),
            "offline": qsTr("Offline"),
            "auth": qsTr("Login failed"),
            "error": qsTr("Problem"),
            "busy": qsTr("In use elsewhere")
        })
    readonly property var serverStates: ({
            "no_signal": qsTr("Powered off")
        })
    // The troubles that have a label of their own, in place of their state's.
    readonly property var codeStates: ({
            "code_needed": qsTr("Needs a code")
        })
    readonly property var codes: ({
            "unreachable": "offline",
            "timeout": "offline",
            "dropped": "offline",
            "auth_failed": "auth",
            "code_needed": "auth",
            "no_password": "auth",
            "no_stream": "connecting",
            "in_use": "busy",
            "no_sign_in": "error",
            "cert_mismatch": "error",
            "cert_invalid": "error",
            "plain_only": "error",
            "https_only": "error",
            "another_machine": "error",
            "unknown_kind": "error",
            "not_set_up": "error",
            "bad_response": "error",
            "missing_driver": "error",
            "console_held": "error",
            "console_time_up": "error",
            "no_picture": "error",
            "no_video": "error",
            "health": "error",
            "power_led_unwired": "online",
            "internal": "error"
        })
    readonly property var refusals: ({
            "disconnected": [400],
            "bad_code": [401],
            "bad_key": [401],
            "bad_password": [401],
            "bad_recovery": [401],
            "code_required": [401],
            "unauthorized": [401],
            "bad_setup_code": [403],
            "denied": [403],
            "forbidden": [403],
            "not_allowed": [403],
            "stopped": [403],
            "suspended": [403],
            "totp_required": [403],
            "no_backup": [404],
            "no_console": [404],
            "no_live": [404],
            "no_virtual_media": [404],
            "no_media": [404],
            "no_picture": [404],
            "not_found": [404],
            "method_not_allowed": [405],
            "timeout": [408, 504],
            "busy": [409, 422, 429, 503],
            "cert_mismatch": [409, 502],
            "changed": [409],
            "conflict": [409],
            "console_held": [409],
            "container": [409],
            "duplicate": [409],
            "elsewhere": [409],
            "enabled": [409],
            "in_use": [409],
            "input_changed": [409],
            "no_input": [409],
            "initialized": [409],
            "last_admin": [409],
            "locked": [409, 503],
            "machine_changed": [409],
            "moved": [409],
            "no_chain": [409],
            "no_folder": [409],
            "no_key": [409],
            "no_password": [409, 502],
            "no_second_step": [409],
            "no_text": [409],
            "no_webhook": [409],
            "not_empty": [409],
            "not_enabled": [409],
            "not_initialized": [409],
            "not_offered": [409],
            "not_started": [409],
            "not_yet": [409],
            "other_address": [409],
            "own_account": [409],
            "own_first": [409],
            "own_role": [409],
            "provider_account": [409],
            "same_device": [409],
            "same_host": [409],
            "unknown_kind": [409],
            "unreadable": [409],
            "yourself": [409],
            "length_required": [411],
            "too_large": [413, 422],
            "another_machine": [422, 502],
            "https_only": [422, 502],
            "code_needed": [422, 502],
            "code_refused": [422],
            "damaged": [422],
            "invalid": [422],
            "name_required": [422],
            "newer": [422],
            "not_a_backup": [422],
            "not_a_file": [422],
            "passphrase_needed": [422],
            "password_needed": [422],
            "wrong_key": [422],
            "wrong_passphrase": [422],
            "rate_limited": [422, 429],
            "internal": [500],
            "missing_driver": [501],
            "action_failed": [409, 502],
            "auth_failed": [502],
            "bad_response": [502],
            "cert_invalid": [502],
            "console_time_up": [502],
            "dropped": [502],
            "not_delivered": [502],
            "not_set_up": [502],
            "plain_only": [502],
            "provider_refused": [502],
            "unfit": [502],
            "unreachable": [502],
            "update_failed": [502],
            "activity_unavailable": [503],
            "history_unavailable": [503],
            "no_sign_in": [422, 503],
            "no_stream": [503],
            "no_video": [503],
            "no_certificate": [507],
            "no_space": [507],
            "not_saved": [507]
        })
    readonly property var kinds: ({
            "kvmd": qsTr("GL.iNet Comet / PiKVM"),
            "jetkvm": qsTr("JetKVM"),
            "redfish": qsTr("Server (Redfish)"),
            "amt": qsTr("PC with Intel AMT"),
            "vnc": qsTr("VNC server"),
            "proxmox": qsTr("Proxmox VM")
        })
    readonly property var can: ({
            "screen": qsTr("Screen"),
            "keys": qsTr("Keys"),
            "text": qsTr("Type text"),
            "jiggler": qsTr("Keep awake"),
            "power": qsTr("Power button"),
            "reset": qsTr("Reset button"),
            "fingerbot": qsTr("Fingerbot"),
            "power_state": qsTr("On and off"),
            "wol": qsTr("Wake-on-LAN"),
            "ports": qsTr("Ports"),
            "reboot": qsTr("Reboot"),
            "resume": qsTr("Show here"),
            "locator": qsTr("Locator light"),
            "console": qsTr("Console, signed in"),
            "live": qsTr("Live picture"),
            "control": qsTr("Keyboard and mouse"),
            "bios_setup": qsTr("Start into BIOS setup"),
            "media": qsTr("Virtual media")
        })
}
