#pragma once

#include <functional>
#include <memory>
#include <optional>

#include <QElapsedTimer>
#include <QHash>
#include <QIODevice>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/handoff.h>
#include <qkvm/core/live_link.h>
#include <qkvm/core/media_place.h>
#include <qkvm/core/network_end.h>
#include <qkvm/core/server_details.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/wall_source.h>

class QNetworkReply;
class QNetworkRequest;

namespace qkvm::core {

class ServerLines;

// Every call to a QKVM server, in one place: nothing else in the program builds an address or reads
// an answer (DESIGN.md section 4). Each call has a limit on its time and on the size of its answer,
// follows no redirect, and gives its answer as a type or the reason there is none.
//
// On the interface thread. A call comes back at once; what it asked for is handed to `done` later,
// on the same thread, exactly once, unless the client is gone by then. The session is the client's:
// a sign-in leaves it holding the server's cookie, and the calls after it carry it. A session goes
// to the server it came from and to no other: naming another server lets go of it. The client
// holds it itself and takes it from the answer to a sign-in alone: Qt's store of cookies is not
// used, since any answer that is still on its way writes into that one, a sign-out's that comes
// after the next sign-in among them.
//
// Over HTTPS the server has to be one of two: one whose certificate Windows itself trusts for that
// name, or one that shows exactly the certificate it is known by here (setKnownCertificate). The
// certificate is looked at when the two have agreed on how to speak and before a byte of a question
// goes out; a server that is neither hears nothing, and what it showed can be asked for.
//
// Over plain HTTP nothing says who answers, so what carries the session, a password, a display link's key, a file or
// an action goes only on a line on which a qKVM this program speaks to has itself just said so: asked first on that
// very line, with nothing that says who asks (server_lines.h; the outside security review of 0.3.0, 8-F1, where the
// password went on another line than the one /healthz was answered on, to whatever had the address by then). What says
// anything else there is told as a qKVM that is not there (notSent), and is handed nothing. What is left: whoever
// answers as a qKVM does is taken for one, which only a certificate can tell; the live line, which carries its one-use
// pass, is made as before; and a server, or a proxy before it, that ends every line with its answer is asked on a line
// made anew to the very address that has just answered.
//
// After contact was lost, the session goes to nothing that has not said what it is. Contact is
// lost by what says something of who answers, and by nothing else. That is no answer at all:
// the line refused, fell (also under an answer that had begun), or nothing came in a call's
// time. And an answer that is no QKVM's where a QKVM's always has a shape: a refusal that is
// not in the server's own shape (a gateway's page, another program's, a 401 among them); an
// answer other than a picture that is cut off for its size, or that dribbles for longer than a
// whole call may take; a wall, a list of how the machines are, or a session that is none; a
// picture that does not say it is a JPEG or a PNG, or does not begin as one; a yes to something
// that was to be done, said with what is not understood; and what is said at the address of what
// answers there that is no QKVM's word about itself. It is not lost by a picture that is larger
// than is taken, or that the server is too slow to give: a machine's screen may be that large,
// and the server fetches the picture from the machine while it is asked. That picture fails,
// and nothing else.
// From then on every call that would carry the session first has what answers at the address
// asked what it is, as askHealth asks, with nothing that says who asks; calls that come while
// that is asked wait for the one answer. Behind the yes of a QKVM that speaks this program's
// version they go out: a yes to a question that was asked after contact was lost, whoever asked
// it. (One that was asked before that says nothing of what answers now.) Otherwise they are not
// sent (notSent; a certificate that is not the server's, and a QKVM that speaks another version
// of its API, are told as that), and the next call asks again: so a server that is away is
// asked what it is as often as it was asked anything before, and no oftener. The rule is here
// because the session is: the wall's looks and pictures, a button, the wall's order and every
// other call pass this class, and none of them has to remember to ask. (What answers as a QKVM
// answers is taken for one: who it is, its certificate says.)
// What has left when contact is lost, and is answered already or is a POST, went with its
// session: it is not given up, and is answered or fails by itself. What has not left this PC
// yet is taken back (lostContact): Windows goes on trying to reach a place for seconds on behalf
// of a question, and Qt keeps what it has no line for, and either would hand it to whatever
// answers there by then. So is what has left and is not answered yet, where it is of what is
// sent again by itself (below): the line for that once more may be one Windows is still trying
// to make when something else begins to listen there. Of all that, what does something is
// given up, and what only asks is asked anew behind the question for what answers there now,
// so that whoever asked hears nothing of it.
// Over plain HTTP that is all there is to it: nothing goes on a line that was not asked itself, what only asks is
// asked once more where its line fell before an answer, on a line asked anew, and what sends something is sent once.
// Over HTTPS the lines are Qt's, and the server's certificate holds each of them. There the rule does not keep back:
// whatever had been answered or was a POST when contact was lost, the call that found it lost among them; what Qt
// gets a line for before the taking back has reached it (a turn of the loop, and then the way to
// Qt's own thread), or sends in the moment before it says that a question left; and what Qt asks
// again by itself before contact is seen to be lost. Where a line falls before an answer, Qt
// sends a GET, and a PUT (the wall's order), again inside itself, and this program hears nothing
// of it; a POST it sends once (seen, and held by a test). Nothing of QNetworkRequest's or
// QNetworkAccessManager's turns that off in the Qt this is built with (6.12: no attribute of a
// request and no setting of the manager names it; it is the reconnecting of its private
// channel; nor does Qt say that it begins to make the new line, as it says of the first one), so
// those questions reach whatever shows that certificate at the address by then.
// One more thing Qt does by itself (seen): where the server hangs up under an answer that had
// begun, Qt fails with it every question to that server that still waits for a line of its own,
// each as a line the server hung up on, though none of them had left. That is contact lost here,
// as the answer that broke off is; the one case in which the answer itself is not (a picture
// that this program cut off for its size, with the server hanging up as well) loses contact by
// those others all the same.
//
// It is one of the two places a wall's machines come from (wall_source.h): what a wall asks of
// such a place, it asks a server through this.
class ServerClient : public QObject, public WallSource, public MediaPlace {
    Q_OBJECT

public:
    explicit ServerClient(QObject* parent = nullptr);
    ~ServerClient() override;
    ServerClient(const ServerClient&) = delete;
    ServerClient& operator=(const ServerClient&) = delete;
    ServerClient(ServerClient&&) = delete;
    ServerClient& operator=(ServerClient&&) = delete;

    // Which server: what was typed, with "http://" put before it where no scheme was. An address
    // that is typed with "https://" is never spoken to in the clear. Refused: anything that is not
    // an address of a web server, and one with a name and password in it ("invalid"); and an
    // HTTPS address where TLS is not Windows' own (tls.h, with the code and the sentence there).
    // A server that is refused is not named: the one before stays the one that is spoken to.
    base::Result<void> setAddress(const QString& typed);
    QUrl address() const { return m_address; }
    // The same reading of what was typed, for whoever has to look at an address before it is used.
    static base::Result<QUrl> addressFrom(const QString& typed);
    // An address as somebody would type it again: without "http://", with "https://".
    static QString asTyped(const QUrl& address);
    // Whether what goes to this server is encrypted on the way.
    bool isEncrypted() const { return m_address.scheme() == QStringLiteral("https"); }

    // What the server says of itself, to anybody: asked first of all, before the session is asked
    // about or a password goes anywhere (SPEC.md section 6.1). It needs no session and carries
    // none: who answers at the address is not known yet. What answers and is no QKVM gives
    // "bad_answer", whatever it sent. A QKVM that does not speak this program's version of the API
    // (spokenApi) gives otherVersion, and nothing more is to be asked of it.
    void askHealth(std::function<void(base::Result<Health>)> done);
    void askSession(std::function<void(base::Result<Session>)> done);
    // Where the server refused a sign-in in its own words and said how long to wait (429 rate_limited, Retry-After:
    // the address is locked out for that long), none goes to it before that time, fifteen minutes at the most: it is
    // refused here, "rate_limited", saying how long is left. (Asking sooner would only be refused again.)
    void signIn(const QString& name, const QString& password, const QString& code, bool keepSignedIn,
                std::function<void(base::Result<Account>)> done);
    // (0.5.0) A sign-in in the browser: begun here with the challenge of a verifier only this program has
    // (HandoffVerifier) and with where this program is connected to, as the question itself goes there (Handoff::wall;
    // `noBrowserOpens`, with nothing sent, where no browser could be there: browserOrigin), said yes to on the server's
    // page there, and asked of until it is. Both go as a sign-in does (`sent`: a line of their own, over plain HTTP one
    // on which a qKVM has just said that it is one; no session with them, the certificate rule, no redirect, no proxy),
    // and each is an attempt of its own as one is. Begun: held back for as long as a refused sign-in is
    // ("rate_limited"), whose count the server keeps for both, and holding one back alike; what came with the answer's
    // certificate is in it.
    void beginHandoff(const QString& challenge, std::function<void(base::Result<Handoff>)> done);
    // Asked of, one asking at a time (the caller's to keep): with a session taken from the answer that says who is
    // signed in, and from no other, and that only where it is whole (a person's account, and the server's one session).
    // Before anything is sent, the server is held to the certificate it showed as this was begun; another ends it:
    // anotherCertificate, or, of a server known by its certificate, certificateChanged. Asked too soon (429
    // rate_limited) is told as nothing yet, with how long to wait. Any refusal is the server's word that it is over but
    // that one; whatever is no word of the server's (unreachable, notSent) leaves open whether it is.
    void pollHandoff(const Handoff& begun, const HandoffVerifier& verifier,
                     std::function<void(base::Result<HandoffWord>)> done);
    // Signed out here at once, whatever comes of it: the question names the session that is to be
    // ended, and nothing asked after it carries that session.
    void signOut(std::function<void(base::Result<void>)> done);
    // Hands in the key of a display link for a session, as the page on a wall screen does: the
    // screen is then signed in as what the link is for, and may look. A link that was taken back
    // or has run out gives the server's refusal, "bad_key".
    void openDisplay(const QByteArray& key, std::function<void(base::Result<Account>)> done);
    // How long the server asked to be left alone when it last refused a display link's key, in
    // milliseconds: what `Retry-After` said in whole seconds, on a refusal in the server's own
    // shape, and never more than longestLinkWaitMs, whatever it said. 0: it named no time, or
    // took the key, or what answered was not the server (a gateway's page says nothing of when
    // the QKVM behind it is back). For whoever hands the key in again by itself.
    int linkWaitSaidMs() const { return m_linkWaitSaidMs; }
    // The longest that a display link's key waits to be handed in again, whoever says so: five
    // minutes.
    static constexpr int longestLinkWaitMs = 300'000;
    // The key in a display link, where what was typed is one (an address that ends in
    // "#display&key=qkvm_..."); empty where it is none. The address is read from the same text
    // with addressFrom.
    static QByteArray displayKeyIn(const QString& typed);

    // The certificate this server is known by, as its SHA-256; empty: none, and only a server that
    // Windows trusts is spoken to. Naming another server forgets it.
    void setKnownCertificate(const QByteArray& sha256);
    // What the server showed the last time it was refused for its certificate, on a line of this visit (a line of a
    // visit before, or of a server named before, shows nobody anything: the seventh re-check of the outside review of
    // 0.2.1, x3.2); empty before that.
    QByteArray shownCertificate() const { return m_shownCertificate; }
    // And whether that refusal was of a server known by Windows' word whose chain, as it sends it, stops short
    // (kvm::Objected::ChainNotSent): told with certificateUnknown and chainNotSentSentence.
    bool shownChainNotSent() const { return m_shownChainNotSent; }
    // A certificate's SHA-256 as the server prints it when it starts: capitals, a colon between
    // every two.
    static QString written(const QByteArray& sha256);

    // The session a sign-in left, for whoever keeps it over the program's end; empty while there
    // is none.
    QByteArray session() const { return m_session; }
    // Carries on with a session that was kept. What is not of the shape of one is not taken. Each is a visit of its
    // own, one with nothing kept too (the sixth re-check of the outside review of 0.2.1, of v3.5, v3.6 and u3.3).
    void setSession(const QByteArray& session);
    // Nobody is signed in here from now on, whatever answer is still on its way; the server is told nothing (a
    // sign-out tells it: signOut). For a screen that comes in by a display link, where a person's session is not to go
    // with what it asks (ServerSource::connectTo).
    void letGoOfTheSession();
    // Whatever waits here to be done to a machine (for the server's word of what it is, asked anew: ask) is not sent
    // once that word comes, and is told notSent: the program was locked, or the wall left (MergedWall, ServerSource;
    // the sixth re-check of the outside review of 0.2.1, w3.2).
    void stopWhatWaitsToAct() { ++m_actsStopped; }
    // The visit to this server ends (its wall left, its source stood aside): an answer to an attempt to have a session
    // asked before it (a sign-in, a display link, a session question) gives nothing and is told as superseded, also
    // where the visit after it keeps the session of this one (setSession with nothing kept); and what a line of it
    // shows of its certificate later is shown to nobody (the seventh re-check of the outside review of 0.2.1, v3.5 and
    // x3.2).
    void endTheVisit();
    void askWall(std::function<void(base::Result<Wall>)> done) override;
    // A machine's history. The server reads it one at a time of each account (its W4b), and so does this: each read
    // waits for the one before it to be answered, whoever on this PC asked (two windows of the same server among
    // them); and where the server refused one in its own words with a time (503 busy, Retry-After), none goes before
    // that time, a minute at the most. Where another server was named, or whoever was signed in was signed out,
    // while one waited, it is not sent (notSent).
    void askHistory(const QString& machine, std::function<void(base::Result<HistorySummary>)> done);
    void askHistorySamples(const QString& machine, std::function<void(base::Result<HistorySamples>)> done);
    void askDeviceActivity(const QString& machine, std::function<void(base::Result<DeviceActivity>)> done);
    // Puts the wall's machines in an order: those named first, as named, and the rest after them
    // as they stood. It is the wall's own order, for everybody who looks at it; only an admin is
    // let. What comes back is the order of all the wall's machines as the server has it now.
    void arrange(const QStringList& machines, std::function<void(base::Result<QStringList>)> done) override;
    void askStatus(std::function<void(base::Result<QHash<QString, Status>>)> done) override;
    // A picture at least `width` pixels wide where the machine has that many, that may be up to
    // `mayBeOldSeconds` old.
    //
    // (0.4.0) This picture, the computers a KVM can wake, a way into a console and a machine's list of images are asked
    // with the `target` they are handed (`&target=`, `?target=`) where it is one, as a server 0.4.0 takes it: it asks
    // nothing of the machine where the tile is at another by then (409 machine_changed), and the wall is asked for
    // again (wallToAskAgain). An empty one goes as none, as before. One its wall gave in a shape this program does not
    // know (unknownMark) is refused here, nothing asked, as an action is.
    void askSnapshot(const QString& machine, int width, double mayBeOldSeconds, const QString& target,
                     std::function<void(base::Result<Snapshot>)> done) override;

    // The wall as a file, by the server's own three calls (see server_types.h). A file is made
    // for an admin who types their own password once more: `password` is that one, and a wrong
    // one is refused in the server's words, which is not the end of the session. `passphrase`:
    // what the file is encrypted with; empty: a plain file without secrets. `parts`: of
    // wallFileParts(). Sealing and opening a file takes the server a while: these calls are
    // given a minute, and taking a file in two.
    void exportWall(const QString& password, const QString& passphrase, const QStringList& parts,
                    std::function<void(base::Result<WallFile>)> done);
    // What a file holds, and what of it would be new on this wall. Changes nothing.
    void readFile(const QByteArray& file, const QString& passphrase,
                  std::function<void(base::Result<FileContents>)> done);
    // Takes in the named parts of a file: what is not on the wall yet is added, nothing that is
    // there is changed or removed, and the alert and wall settings are replaced where named.
    void takeFile(const QByteArray& file, const QString& passphrase, const QStringList& parts,
                  std::function<void(base::Result<Taken>)> done);

    // A machine live (SPEC.md section 6.2), in two steps. First the server is asked for a pass,
    // as it is asked everything: with the session, over a line whose certificate was looked at.
    // A server that has no live pictures, or none of this machine, refuses in its own words.
    // Then the line itself is opened, and the pass is its first word: the session never goes
    // over that line. The line is the caller's from then on, and says itself what becomes of it.
    // An account has as many lines at the most (32, the server's W2b): where the server refused a pass in its own
    // words with a time (429 busy, Retry-After), none is asked for before that time, of any machine, five minutes at
    // the most: refused here in the words it was refused in.
    // The pass is asked for `target`, the machine the view that asks shows at the tile (`?target=`), as it took it from
    // the wall it showed, where that named one: never for what some other answer of the wall's named (one of an earlier
    // sign-in among them, which came late: the outside review of 0.2.1, 3.2). A server 0.4.0 gives none where the tile
    // is at another machine by then (409 machine_changed), and opens no line on a pass given before such an edit (`bye
    // gone`); either way the wall is asked for again (wallToAskAgain). A mark in a shape this program does not know
    // (unknownMark) has none asked for: refused here, as an action and a PC's view of that machine are; and so has none
    // given, where the server names its machines (act).
    // (Virtual as a test seam only: the live-link tests hand a pass in by overriding it. Nothing in the
    // program derives from ServerClient.)
    virtual void askLive(const QString& machine, const QString& target,
                         std::function<void(base::Result<QByteArray>)> done);
    std::unique_ptr<LiveLink> openLive(const QString& machine, QByteArray pass, LiveLink::Need need,
                                       LiveLink::Watch watch = {});
    // The two steps in one, as a wall asks for a machine live: the pass, and then the line. A
    // pass goes to the server that gave it and to no other: where another server was named
    // before the pass came, no line is opened, and that is told as a server that was not reached.
    void openLive(const QString& machine, const QString& target, Live::Need need,
                  std::function<void(base::Result<std::unique_ptr<Live>>)> done) override;

    // Has something done to a machine. The answer comes when the machine has done it, and that can
    // be long: a power button is held for seconds, a text is typed key by key. So this call is
    // given far longer than the others before the server counts as not answering: two and a half minutes, and Start
    // into BIOS setup ("bios_setup", whose controller may be slow to come to its restart) four, as the page waits.
    // Only the server's own no is a no here. Told as no answer of the server's (`unreachable`):
    // an error from what stands before it (500 and above, in anything but the server's own
    // shape: a gateway's 502 or 504 in the middle of a long action), as the driver for a KVM has
    // it ("action_unknown"); an answer that was cut off here for its size, whatever its number,
    // since nobody read whether it was a no; and a yes (200) said with what is not understood,
    // which is contact lost as well. Refused here, with nothing sent, where the machine's mark it carries is no mark
    // (unknownMark: its wall named it in another shape). And it goes only to a server whose word of what it is, asked
    // right before it goes, says 0.4.0 or later: one before 0.4.0 picks the machine by its tile alone, and does it to
    // whatever machine is at the tile by then; one that says no version, a pre-release of 0.4.0 or one that cannot be
    // read counts as such (olderServer: the outside security review of 0.3.0, 8-F2). So too a start into BIOS setup, a
    // PC's view, a way into a console, a change of media and an upload. One that carries no `target` (a change of media
    // no `listed`) goes to no server: refused as olderServer, or, where the server says 0.4.0 or later (which takes it
    // as an older program's, and does it to whatever machine is at the tile by then), as notWhereItWas, and the wall is
    // asked for again (wallToAskAgain), the outside review of 0.2.1, 3.1. The computers a KVM can wake, a live line's
    // pass and a list of images asked without `target` of a server that names its machines are refused so too, as is a
    // picture of a tile that names none (the outside re-check of 0.2.1, n3.7). A refusal of a change to an image or of
    // an upload has the wall asked for again as well (n3.8).
    void act(const QString& machine, const Action& what, std::function<void(base::Result<Done>)> done) override;
    // What a machine's menu says where nothing may be done to this server's machines: its newest word of what it is
    // does not say 0.4.0 or later (none heard yet among it). Its machines are only looked at (act).
    QString keptToLooking() const override;
    // Whether an error of act() leaves open that the machine did it all the same: no answer came
    // from the server, or the server lost sight of it on the way (its own "timeout"), or the
    // machine's answer to it broke off there (its own "dropped"), or the server failed inside after
    // it may have gone out (its own 500, "internal": from the merged review, 5). That is no refusal, and what was
    // asked is not asked a second time on the strength of it: a power button pressed twice undoes
    // the first press. (A machine the server could not reach at all did nothing: a refusal. So
    // did one that was never asked: notSent.)
    // (The same of every machine: the server's own words say it.)
    bool mayHaveBeenDone(const QString& machine, const base::Error& error) const override;
    // The actions saved on the server for any machine. For those who may act.
    void askSavedActions(std::function<void(base::Result<QList<SavedAction>>)> done) override;
    // Where a browser enters a machine's own console, signed in: a pass the machine's controller
    // makes out, good for one use. For those who may act, and only for a machine that says it hands
    // such passes out. Making one out is written down on the server. Held as an action is (act): only with its
    // `target`, of a server that says 0.4.0 or later.
    void askConsole(const QString& machine, const QString& target,
                    std::function<void(base::Result<QUrl>)> done) override;
    // The computers a KVM has saved to wake over the network.
    void askWakeTargets(const QString& machine, const QString& target,
                        std::function<void(base::Result<QList<WakeTarget>>)> done) override;
    // A PC with Intel AMT put in another of its three views: PUT .../view {view, target}, an operator's or
    // an admin's, signed in in person (the server refuses a token, 403 "not_allowed"). In effect at
    // once, and written in the server's activity log. What comes back is the view it is in now.
    // With its `target`, which a server 0.4.0 holds it to (409 machine_changed where the tile is at another PC by then:
    // nothing changed, and the wall is asked for again, wallToAskAgain); and held as an action is (act).
    void setView(const QString& machine, const QString& view, const QString& target,
                 std::function<void(base::Result<QString>)> done) override;
    // A two-factor code typed for a KVM of the server's: POST .../code {code, target}, an operator's or an admin's,
    // signed in in person (from the server's 0.6.0). The server signs in with it for its whole wall. Held to its
    // `target` as an action is (act). The code's body is written over once it went, as a password's is.
    void typeCode(const QString& machine, QString code, const QString& target, const QString& ownMark,
                  std::function<void(base::Result<void>)> done) override;
    // The picture that set off an alert of a machine's screen watch (b7), by the stamp its entry in the
    // activity log names: GET .../alert-picture/{stamp}, an admin's. A JPEG or a PNG within the
    // picture limit (largestPictureBytes), as a snapshot is; "no_picture" (404) once the server keeps
    // it no more. A stamp that is not of the server's shape (only digits) is not asked for.
    void askAlertPicture(const QString& machine, const QString& stamp,
                         std::function<void(base::Result<QByteArray>)> done);

    // A machine's virtual media (0.3.0): an admin's, signed in in person. The server refuses a token, and anybody
    // else, in its own words, as it refuses a machine that has none ("no_virtual_media"). `machine` is the machine's
    // id; `named` what the question named it, which the server holds to (409 "changed" where it is called otherwise
    // by then: nothing was done); `listed` (and a mount's own) the mark of the list it was picked from, which a server
    // 0.3.2 holds to (409 "moved" where the tile's machine is another by then: nothing was done). A change goes only
    // with one, and only to a server that says 0.4.0 or later (act): refused here otherwise, nothing sent.
    // The images that can be mounted on it and what is mounted, asked of the machine now.
    void askMedia(const QString& machine, const QString& target,
                  std::function<void(base::Result<MediaList>)> done) override;
    // Mounted, taken out, deleted: answered as act() is (only the server's own no is a no, and whatever else leaves
    // open whether it was done is told as no answer of the server's, `unreachable`), and given as long as the page
    // gives them: seven minutes, for a server's mount waits for its drive to show, its answer and its task.
    void mountMedia(const QString& machine, const MediaMount& mount,
                    std::function<void(base::Result<MediaDone>)> done) override;
    void unmountMedia(const QString& machine, const QString& image, const QString& named, const QString& listed,
                      std::function<void(base::Result<MediaDone>)> done) override;
    void deleteMedia(const QString& machine, const QString& image, const QString& named, const QString& listed,
                     std::function<void(base::Result<MediaDone>)> done) override;
    // An image carried to the machine's device as `name`, from `image` as it is read: a piece at a time as the line
    // takes it, kept nowhere on the way, with its length said first, 16 GB at the most (mostUploadBytes). `image` is
    // open for reading, and is read at a place (a file): what has no length of its own before it is read is not
    // taken (Qt would read all of it in first). Refused here, and nothing sent: an empty one, a larger one, and a
    // name the server does not take (isImageName). It is given as long as something comes or goes, six minutes of
    // nothing at the most (the server waits five for the device to say it has it all, once its last byte is out),
    // however long the whole takes; and it is answered as act() is. Driven by the network's own events on this
    // thread, which goes on meanwhile. What is handed back stops it: called before the answer, nothing more of it
    // goes, its line is closed, and `done` is told uploadStopped (what came of it the server takes off). `listed` goes
    // in its address beside the name and the machine; without one, nothing goes (as for a change of media, ask).
    std::function<void()> uploadMedia(const QString& machine, const QString& name, const QString& named,
                                      const QString& listed, std::unique_ptr<QIODevice> image,
                                      std::function<void(base::Result<MediaUploaded>)> done) override;
    // How far the upload under way to it has come, by the server's count; nothing: none is.
    void askUpload(const QString& machine,
                   std::function<void(base::Result<std::optional<MediaUploading>>)> done) override;
    // Who is signed in at which server: its address and the session, hashed (MediaPlace::mediaIdentity).
    QByteArray mediaIdentity() const override;
    // Nothing came back from the server: it could not be reached, or its answer broke off (`unreachable`), or it said
    // that it failed inside ("internal"). Its own `timeout` and `dropped` are its words, which say so.
    bool saidNothing(const base::Error& error) const override;
    // A server's list says nothing of where its machine is: nothing (the server holds to the name it was sent).
    std::optional<base::Error> movedSince(const QString& /*machine*/, const QString& /*bound*/) const override
    {
        return std::nullopt;
    }
    // For a test: how long an upload may go without a byte either way before it is cut off.
    void setUploadQuietMs(int ms) { m_uploadQuietMs = ms; }
    // How old the server's last word of what it is may be for an action that names no machine (ask's `does`).
    void setVersionWordMs(int ms) { m_versionWordMs = ms; }
    // For a test: how long a picture may go without a byte before it is given up (twice that as a whole).
    void setPictureWithinMs(int ms) { m_pictureWithinMs = ms; }

    // What this program finds itself, as the code of the error a call gives. Much hangs on each
    // (whether something may have been done, whether the wall is left, whether a certificate is
    // asked about), so none of them can be said by a server: they are written with a colon, and a
    // server's answer that is written so is not taken as a word at all (refusalFrom). The server
    // has words of its own that read alike ("unreachable" is its word for a machine it cannot
    // reach), and those are refusals like any other.
    //
    // The server could not be reached at all, did not answer in time, or its answer broke off;
    // and, of something that was to be done to a machine, whatever else is no answer of the
    // server's own (act). Everything else a call gives is one of those below, the server's own
    // refusal, "refused" (a refusal that is not in the server's shape), "too_large" or
    // "bad_answer".
    static constexpr const char* unreachable = "desktop:unreachable";
    // The session is gone: the server answered 401, in its own shape, to a call that is no
    // sign-in. (A 401 in any other shape was said by something else: "refused", contact is lost,
    // and nobody is signed out by it.)
    static constexpr const char* signedOut = "desktop:signed_out";
    // The server showed a certificate that Windows does not trust, and none is known for it here.
    static constexpr const char* certificateUnknown = "desktop:certificate_unknown";
    // The server showed another certificate than the one it is known by.
    static constexpr const char* certificateChanged = "desktop:certificate_changed";
    // A server known by Windows' word showed another certificate than as the sign-in in the browser was begun
    // (pollHandoff): nothing was sent.
    static constexpr const char* anotherCertificate = "desktop:another_certificate";
    // The address the server is spoken to at is one no browser opens (beginHandoff): nothing was sent.
    static constexpr const char* noBrowserOpens = "desktop:no_browser_opens";
    // What is said with certificateUnknown of a server whose chain, as it sends it, stops short: Windows fetches no
    // part of it from elsewhere (certificate_fetches.h, 2-C1).
    static constexpr const char* chainNotSentSentence =
        "Windows cannot complete this qKVM server's certificate chain from what it sends, and no part of it is fetched "
        "from elsewhere. Have the server send its whole chain, or trust its certificate to know it by that.";
    // The server showed the certificate it is known by, and somebody else signed that one, whom
    // Windows does not trust. A server is known by a certificate only where it made the
    // certificate for itself; one that somebody signed is let in where Windows trusts the signer.
    static constexpr const char* certificateSignerUnknown = "desktop:certificate_signer_unknown";
    // What is said with it, of a server at `host`: what helps there.
    static const char* signerUnknownSentence(const QString& host);
    // The server showed a certificate that Windows trusts, and that its maker is known to have revoked
    // (certificate_revocation.h): nothing was sent, or the lines it was let in on were ended as it was learnt.
    static constexpr const char* certificateRevoked = "desktop:certificate_revoked";
    // What is said with it: what was found, and the two ways on.
    static constexpr const char* revokedSentence =
        "This qKVM server's certificate was revoked by the authority that issued it, so qKVM Desktop does not connect. "
        "Give the server a new one from that authority, or one it makes itself, and trust that one here.";
    // A QKVM answered, and the version of its API that this program speaks is not among those it
    // speaks: one of the two is older than the other.
    static constexpr const char* otherVersion = "desktop:other_version";
    // The call was not sent. Contact with the server had been lost, and nothing answers at its
    // address now, or what does is no QKVM; or the session the call was to carry was let go of
    // while that was asked. Nothing went anywhere with the session: this is no refusal of a
    // server's, and nothing that may have been done. (A QKVM that speaks another version of its
    // API is told as otherVersion, and a certificate that is not the server's as that: nothing
    // was sent then either.)
    static constexpr const char* notSent = "desktop:not_sent";
    // An answer to the session question, a sign-in or a display link that came after the session was set, taken or let
    // go of, or another of these began, since it was asked (leftSince): nothing of it is taken, and it is not told as
    // the answer it was (the sixth re-check of the outside review of 0.2.1, w3.4: a session question's gave its account
    // while the session was another's).
    static constexpr const char* superseded = "desktop:superseded";
    // (An upload stopped by whoever began it is MediaPlace::uploadStopped.)
    // An upload's file could not be read on the way (core::ReadAhead::failure, in the message): nothing more of it
    // went, and what the server has of it is a part.
    static constexpr const char* imageUnreadable = "desktop:image_unreadable";

    // How many limits on a whole answer are kept at this moment: one for each call that is out,
    // and none that outlives its answer. (For the tests, which look that this is so.)
    int limitsAlive() const { return *m_limits; }

signals:
    // What the wall said of a machine may be so no longer: a live line ended because the machine's tile was edited or
    // removed (`bye gone`), or the server sent nothing that was asked for the machine its tile was at before (409
    // machine_changed: an action, a live line's pass, a PC's view, a picture, the computers a KVM can wake, a way into
    // a console, a list of images). Whoever keeps the wall asks for it again (WallFeed::askAnew), so that every view
    // shows the tile as it is now, as the page fetches its wall again; nothing that was refused is sent again by
    // itself.
    void wallToAskAgain();
    // The server sent no keys or text since another computer was on screen than the one they were for, or it could not
    // tell which (409 input_changed): how the machines are is asked again (WallFeed::lookNow); the keys never are.
    void statusToAskAgain();

private:
    // What a refusal says of the wall, for whoever keeps it (wallToAskAgain, statusToAskAgain).
    void heardOfAChange(const base::Error& error);
    // `withSession`: false for the one question that is asked before it is known who answers.
    QNetworkRequest request(const QString& path, int limitMs, bool withSession = true) const;
    // The two ways a question goes to the server, over plain HTTP and HTTPS alike, and there are no others: what only
    // asks (GET), and what sends something, on a line for it alone, once (`body`; `keeper` holds that body, where it
    // is a secret, for as long as Qt does; or `size` bytes of `file`, read as they go). Each from inside what `ask` is
    // handed, which holds it to contact, to its session and to its machine; over plain HTTP the line it goes on says
    // first what answers there (server_lines.h).
    QNetworkReply* asked(QNetworkRequest request);
    QNetworkReply* sent(const QByteArray& method, const QNetworkRequest& request, const QByteArray& body,
                        const std::shared_ptr<const void>& keeper = nullptr);
    QNetworkReply* sentFrom(QNetworkRequest request, QIODevice& file, qint64 size);
    // The lines to the server named, over plain HTTP: made as they are first needed.
    ServerLines& lines();
    // Over HTTPS:
    // How every line to a server is made, the client's own (m_network) and each one made for a question that changes
    // something (onALineOfItsOwn), from here and nowhere else, so that the two never differ: never through a proxy,
    // never somewhere else by itself. (All the rest is the question's own, the same for both: its session, its
    // certificate rule, its time and its HTTP, in request(); its size bound the moment it is made, in sendOut() and
    // askHealth(); its certificate looked at and its size held, in finish().)
    static void prepare(QNetworkAccessManager& network);
    // A question that changes something (anything but a GET: an action, a sign-in, a pass, media) goes out on a line
    // made for it alone (b11), by a manager of its own made as m_network is (prepare) and gone with its answer. Never
    // on a line the client kept: a server closes one it kept idle (qKVM's own after five seconds), and a question
    // written on it just as it closes never reaches it; a GET is asked anew where that happens (sendOut). This program
    // never sends such a question twice; Qt sends a POST once, and a PUT (a view, the wall's order) again inside itself
    // if its new line falls before an answer, which is the same order again (see above). Every line it makes is let
    // go of after idleLineSeconds besides (request), which
    // keeps a line that was idle all that while from being used; one line of several, idle as long while another is
    // busy, would be used all the same (Qt lets go of a whole pool, not of one of its lines).
    QNetworkReply* onALineOfItsOwn(const std::function<QNetworkReply*(QNetworkAccessManager&)>& send);
    // Another server, or another certificate rule: no line the client kept is used again. Its own lines (m_network)
    // end, and what it asks from now on goes on a manager made anew (prepare). The questions still out on the old
    // lines are given up a turn later (aborted: told once, as a server that could not be reached, as Qt's
    // clearConnectionCache had them told, and never sent again), and the old manager ends then, off the interface
    // thread (network_end.h): clearConnectionCache waited up to five seconds there for the thread they were spoken on,
    // which Windows may hold. (The lines for one question each are not the client's to end: each ends with its answer.)
    // So over plain HTTP as well (ServerLines::leave).
    void endItsLines();
    // A certificate came to be known as revoked: the questions that only ask, and the uploads, are ended and told as
    // that where their own line showed it, and no line of the client's that did is used again. (One that does
    // something, and is out, has its answer: that is all that says whether it was done.)
    void lookAtWhatWasLetIn();
    // Whether the session was set, taken or let go of, or another attempt to have one began (a sign-in, a display
    // link), since `had` (m_sessionsHad) was taken: an answer to the attempt of then is nothing to the session now.
    bool leftSince(quint64 had) const;
    // The session a good answer to an attempt brings (`given`: the server's, read once, sessionGiven), where nothing
    // was left since the attempt began (leftSince).
    void takeSession(const QByteArray& given, quint64 had);
    // Why nothing of a sign-in goes to the server now: locked out for as long as it said (m_signInHeldUntilMs).
    std::optional<base::Error> signInHeld() const;
    // An attempt's question, marked with its `had` (attemptMark) before it is made: what its answer says of who answers
    // loses no contact where the attempt was left since (finish).
    static QNetworkRequest marked(QNetworkRequest request, quint64 had);
    // The path of something of one machine's: "api/v1/devices/<the machine>/<what>".
    static QString ofMachine(const QString& machine, const QString& what);
    // The same, asked for the machine the tile was at (`?target=`, 0.4.0), where `target` is one: none goes where it is
    // empty, as before.
    static QString ofMachineAt(const QString& machine, const QString& what, const QString& target);
    // Has the reply look at the server's certificate before anything is sent.
    void watchCertificate(QNetworkReply* reply);
    // What a call's answer is handed to: the body of a good one or why not, and the reply it came
    // by (none: the call was not sent).
    using Answer = std::function<void(base::Result<QByteArray>, QNetworkReply*)>;
    // How a call names the machine it is of, beside its place, and so which server reads it (ask's `aimed`): not at all
    // (or by its place alone); by the mark of the list its image was picked from (`listed`, a change of media), which a
    // server reads from 0.3.2 on (the third re-check of the outside review of 0.2.1, t3.1); or by its `target` (an
    // action, a PC's view, the pass of its live picture, its console, its wake-on-LAN targets, a picture of it, its
    // images), which a server reads from 0.4.0 on (the outside re-check of 0.2.1, n3.3; the second re-check, r3.1).
    // What acts on a machine goes only to a server that says 0.4.0 or later, by either (sendOut).
    enum class Aim : quint8 { none, byListed, byTarget };
    // askHealth, and whether this is the once more it asks by itself: where its question was taken back on a line that
    // nobody had looked at, as the certificate before was learnt to be revoked (lookAtWhatWasLetIn), and the server and
    // the visit are the same still. Once, and then it is told as given up.
    void askWhatItIs(std::function<void(base::Result<Health>)> done, bool onceMore);
    // Waits for the reply, within `largest` bytes, and hands over the body of a good answer or why not. (The reply was
    // told its bound, a byte over `largest`, the moment it was made: server_client.cpp's boundAtOnce.)
    void finish(QNetworkReply* reply, qsizetype largest, bool signInCall, Answer done);
    // Sends a call that carries the session, and waits for its answer as finish() does. `send`
    // makes the question and hands it to the network: at once while the server is in contact;
    // after contact was lost, only behind the word of what answers there now (see the class).
    // `takenBack`: how often this question was taken back before it left (sendOut). `unnamed`: it is of a machine, and
    // names none (no `target`, no `listed`): not sent to a server that names the machine at each tile (namesHere), here
    // or when it is let go after contact came back, and told notWhereItWas a turn later (the outside review of 0.2.1,
    // 3.1).
    // `does`: it acts on a machine (an action, a start into BIOS setup, a change of media or an upload, a PC's view, a
    // way into its console): it goes only where this server's word of what it is (its version, askHealth), asked after
    // it, says 0.4.0 or later, and only where it names its machine (`aimed`); refused otherwise, with nothing sent, as
    // it would leave (sendOut, refusedToAct; the outside security review of 0.3.0, 8-F2). One that names none is never
    // sent; where the last word is older than one look of the wall (m_versionWordMs) that is asked anew first, so that
    // its refusal says what answers now.
    // `aimed`: how it names the machine, which the server has to read for it to reach that machine (Aim): where
    // contact was lost and what answers then says it is a server of a version before that, it is refused as well, since
    // that would give what is of whatever machine is at the tile. Where it names its machine so and does something
    // (`does`), or asks a pass (`bound`) after a word was heard, it waits for that word asked after it, however fresh
    // the last one: a server put back in place a moment before reads no name, and nothing the wall heard says so (the
    // seventh re-check of the outside review of 0.2.1, t3.1, r3.1 and n3.3).
    // `bound`: it goes with the visit and the session it was asked under, as what `does` does: not where that changed
    // while it waited, nor once the program was locked or the wall left (a console's or a live picture's pass, a wall's
    // order, a file of the wall: the seventh re-check, x3.6 to x3.8). `tile`: the machine's place, of what does
    // something or asks a pass: where it waited, and the wall names another machine at that tile by then, or none, it
    // is not sent (x3.3; a tile the last wall did not have as it was asked holds it to nothing). `askedAfter`: of one
    // that waited for a word asked after it and is put behind the next asking, the number of the last word asked as
    // it was made (m_wordsAsked then), which any word asked since lets go (the eighth re-check, y3.2: each such call
    // waited one asking more than the one before it).
    void ask(std::function<QNetworkReply*()> send, qsizetype largest, bool signInCall, Answer done, int takenBack = 0,
             bool unnamed = false, bool does = false, Aim aimed = Aim::none, bool bound = false,
             const QString& tile = {}, std::optional<quint64> askedAfter = std::nullopt);
    // Whether a call that names its machine so (`unnamed`, `aimed`: ask) is not for what answers now, by what it last
    // said of itself: refused, unsent.
    bool notForWhatAnswers(bool unnamed, Aim aimed) const;
    // Whether this server's last word of what it is is older than one look of the wall (none heard: no).
    bool versionWordIsOld() const;
    // Why what acts on a machine (ask's `does`) may not go to this server now, where it may not: its last word of what
    // it is does not say 0.4.0 or later (olderServer), or the call names no machine (`unnamed`, notWhereItWas).
    std::optional<base::Error> refusedToAct(bool unnamed) const;
    // Something said that it may not be the QKVM that answers (see the class): contact is lost.
    // `of`: the server the call was for, by `m_serverTurn` as it was when the call was made;
    // what a call to a server before this one came to says nothing of this one. What has left
    // and is answered already, or is a POST, stays out: its session went with it, and giving it
    // up would take nothing back and end what a QKVM is answering. Taken back, a turn later, is
    // what has not left this PC yet (Windows goes on trying to reach a place for seconds), and
    // what has left unanswered that Qt would send again by itself: what does something is given
    // up, so that no password and no action follows a server that was replaced, and what only
    // asks is asked anew behind the question for what answers there (sendOut), so that no
    // session does.
    void lostContact(quint64 of);
    // Asks what answers at the address now, for every call that waits for that.
    void askWhatAnswersNow();
    // Hands a question that carries the session to the network, tells its reply its bound before anything else, notes
    // that it is out, and waits for its answer (finish). A question that only asks and is taken back before it left
    // (lostContact) is asked anew from here, mostTakenBack times at the most: after that it is told as given up, so
    // that nobody waits without end on a server that comes and goes; held there to what it names as ask was (`unnamed`,
    // `does`, `aimed`, `bound`, `tile`).
    void sendOut(const std::function<QNetworkReply*()>& send, qsizetype largest, bool signInCall, Answer done,
                 int takenBack = 0, bool unnamed = false, bool does = false, Aim aimed = Aim::none, bool bound = false,
                 const QString& tile = {});
    // A start into BIOS setup (act): the machine's power read anew after the server's word of what it is (where the
    // start would wait for that word), and the start sent right after that read, only where the power is as the
    // question said (Action::askedOn), and that read's answer came within a few seconds of its going out (the eighth
    // re-check, y3.1). Before, the word asked anew came between the read at the Yes and the start, for as long as it
    // took (the seventh re-check of the outside review of 0.2.1, x3.5).
    void startIntoSetup(const QString& machine, const Action& what, std::function<QNetworkReply*()> send,
                        Answer answered, std::function<void(base::Result<Done>)> done);
    static constexpr int mostTakenBack = 3;
    // What came back to something that was to be done, read as act() reads it: the body of a yes that is
    // `understood`, or why there is none. A yes that is not understood is contact lost (`of`: the server's turn).
    base::Result<QByteArray> doneOrNot(base::Result<QByteArray> answer, const QNetworkReply* reply, quint64 of,
                                       const std::function<bool(const QByteArray&)>& understood);
    // The server's own 500 to something that was to be done, as it is told: "internal", whatever its word, with its
    // sentence (mayHaveBeenDone).
    static base::Error itsOwnError(const base::Error& said);
    // A mount, an unmount or a deletion of `machine`: posted to `path`, and answered as act() is. `unnamed`: it names
    // no list (ask).
    void changeMedia(const QString& machine, const QString& path, const QByteArray& body, bool unnamed,
                     std::function<void(base::Result<MediaDone>)> done);
    // What this server said that says it names the machine at each tile (0.4.0 and later): a wall or a row of how the
    // machines are with a `target`, or its version (askHealth). From then on nothing of a machine that names none goes
    // to it (ask). Until another server is named, or a wall asked after that word names no machine at all (the server
    // put back to a version before 0.4.0): a wall asked before it says nothing of what answers since. `word`: the
    // number of the question that said so (m_wordsAsked).
    void heardItNames(quint64 word);
    // Which machine each tile of the wall is at, as a wall asked of this server last said it (pictureOf), and since
    // which of those walls: what waits to be done at a tile is held to that (ask's `tile`; the seventh re-check of the
    // outside review of 0.2.1, x3.3). Of the last wall's tiles only: a server that numbers its tiles anew at every
    // wall has nothing kept of the ones that went (as WallFeed keeps its own, r3.3 of the second re-check).
    void noteWhereTheyAre(const QList<Machine>& machines);

    // Windows' own TLS, on every PC: Qt would take OpenSSL where it happens to find one lying
    // about, and the program would then trust and refuse differently from one PC to the next.
    // Chosen once, by whichever of the program's speakers is made first (tls.h), and before
    // anything of Qt's that speaks is made, which is why it stands before that here. Where it
    // is not what is in use, no HTTPS address is taken (setAddress).
    const bool m_windowsOwnTls = useWindowsOwnTls();
    // Ended off the interface thread, its questions with it here (network_end.h): its end may wait five seconds. Made
    // anew for another server and another certificate rule (endItsLines).
    OwnNetwork m_network = ownNetwork();
    // ...and over plain HTTP, of the server named (lines): this client's child.
    ServerLines* m_lines = nullptr;
    // What was let in on Windows' word on m_network, and the managers that take its place where they have to; and the
    // uploads that go by that word, each on a line of its own.
    LinesOnWindowsWord m_onWindowsWord{m_network, &ServerClient::prepare, this};
    QList<QPointer<QNetworkReply>> m_uploads;
    QUrl m_address;
    // The session the calls carry; empty: nobody is signed in here.
    QByteArray m_session;
    // Raised whenever the session is let go of: an answer to a sign-in that was asked before that
    // brings none any more.
    quint64 m_sessionTurn = 0;
    // Raised whenever the session is taken, set (the same as it was too) or let go of, and as an attempt to have one
    // begins (a sign-in, a display link): an answer to an attempt is nothing to the session where it was raised since
    // the attempt began (leftSince; the fifth re-check of the outside review of 0.2.1, v3.5, v3.6 and of u3.3).
    quint64 m_sessionsHad = 0;
    // Raised as a visit begins or ends (setSession, letGoOfTheSession, endTheVisit, another server named): what a line
    // of a visit before shows of its certificate is shown to nobody (watchCertificate; the seventh re-check of the
    // outside review of 0.2.1, x3.2).
    quint64 m_visits = 0;
    QByteArray m_knownCertificate;
    QByteArray m_shownCertificate;
    bool m_shownChainNotSent = false;
    // Whether this server names the machine at each tile (heardItNames); how many walls were asked of it, and how many
    // had been when it last said so.
    //
    // A wall whose every tile names none clears it (the page does so too: a server put back to 0.3.x says so in just
    // that); so a server 0.4.0 or later that sends such a wall (web 0.4.0 never does: it names every tile, or none) is
    // taken for one that was put back, until its word of what it is is asked again (the outside review of 0.2.1, 3.1;
    // stated here, since no server of ours breaks it).
    bool m_namesHere = false;
    quint64 m_wallsAsked = 0;
    quint64 m_namedAsOf = 0;
    // Whether the server's last word of what it is (askHealth) says a version before 0.4.0: what answers now reads no
    // `target` (ask's `aimed`).
    bool m_saysBeforeNaming = false;
    // Whether its newest word of what it is, by itself (askHealth), says 0.4.0 or later: what acts on a machine may go
    // (sendOut); and the number of that word (m_wordsAsked), which what acts waits to be past (ask; the outside
    // security review of 0.3.0, 8-F2).
    bool m_saysItActs = false;
    quint64 m_actsAsOf = 0;
    // And whether it says a version in a shape this program does not read (askHealth): one that may name its machines,
    // to which what names none is not sent (the sixth re-check of the outside review of 0.2.1, w3.1).
    bool m_versionUnread = false;
    // And whether a wall asked after a word that it names its machines named none (a server put back to 0.3.x says so
    // in just that): that word is taken for an old one, and asked anew before what names its machine goes (the seventh
    // re-check of the outside review of 0.2.1, r3.1). And the number of that wall (m_wordsAsked): only a word asked
    // after it ends the doubt, not one asked before it whose answer came later (the eighth re-check, of r3.1).
    bool m_versionDoubted = false;
    quint64 m_doubtedAsOf = 0;
    // Which machine each tile is at, and since which wall (noteWhereTheyAre): one taken away and put back is there
    // anew. None: not on the last wall. And the number of the wall it was last taken from (m_wallsAsked): a wall asked
    // before that one whose answer comes later is not taken (the eighth re-check of the outside review of 0.2.1, y3.5).
    struct Tile {
        QString picture;
        quint64 since = 0;
        bool operator==(const Tile&) const = default;
    };
    QHash<QString, Tile> m_tileIs;
    quint64 m_wallsNoted = 0;
    quint64 m_tilesAsOf = 0;
    // How often what waits to be done to a machine was stopped (stopWhatWaitsToAct).
    quint64 m_actsStopped = 0;
    // How many questions were asked that say what the server is (its word of itself, a wall, the rows of how its
    // machines are), and the number of the one these were last taken from: an answer to one asked before that says
    // nothing of what answers since.
    quint64 m_wordsAsked = 0;
    quint64 m_versionAsOf = 0;
    // When this server last said what it is, by m_clock (askHealth); none: not since it was named.
    std::optional<qint64> m_versionHeardAtMs;
    // How old that word may be for an action that names no machine to go without asking it anew (ask): one look of
    // the wall at the program's pace (WallFeed). A test makes it shorter.
    int m_versionWordMs = 4000;
    // Contact was lost, and what answers at the address has not said since that it is a QKVM
    // this program speaks to; that is being asked; and the calls that wait for its answer, each
    // told why it is not sent, or nothing. And a number that is another whenever another server
    // is named: what is said of the one before says nothing of this one.
    bool m_unsure = false;
    // How often contact was lost, or found lost again while it was (a word that found something else there): what a
    // QKVM says of itself brings contact back only where it was asked after the last time (askHealth; the fifth
    // re-check of the outside review of 0.2.1, v3.1).
    quint64 m_lost = 0;
    bool m_askingWhatAnswers = false;
    QList<std::function<void(const std::optional<base::Error>&)>> m_waiting;
    quint64 m_serverTurn = 0;
    // The questions that carry the session and are out (and some that are over, until the next
    // one goes).
    QList<QPointer<QNetworkReply>> m_out;
    // How many limits on a whole answer are alive: counted where each goes, which may be after
    // this has gone.
    std::shared_ptr<int> m_limits = std::make_shared<int>(0);
    int m_linkWaitSaidMs = 0;
    // How long an upload may go without a byte either way (uploadMedia): longer than the server waits for its device
    // to say it has it all once the last byte is out (its UPLOAD_ANSWER, five minutes). A test makes it shorter.
    int m_uploadQuietMs = 360'000;
    // How long a picture may go without a byte (a snapshot, an alert's): the server fetches it from the machine while
    // it is asked. A test makes it shorter.
    int m_pictureWithinMs = 15'000;

    // Where the server asked to be left alone (Retry-After), until when by m_clock: a sign-in, a live picture's pass
    // and its refusal then, and a history read. Of the server spoken to now: naming another lets go of them.
    QElapsedTimer m_clock;
    qint64 m_signInHeldUntilMs = 0;
    qint64 m_liveHeldUntilMs = 0;
    base::Error m_liveHeld;
    // Reads the server takes one at a time of each account: each waits for the one before it to be answered, and for
    // the time the server last named. `go` sends one, and is handed what to call with its reply when it is answered.
    struct InTurn {
        struct Waiting {
            std::function<void(std::function<void(QNetworkReply*)>)> go;
            std::function<void(const base::Error&)> unsent;
            quint64 serverTurn = 0;
            quint64 sessionTurn = 0;
        };
        QList<Waiting> waiting;
        bool out = false;
        qint64 heldUntilMs = 0;
        QTimer later;
    };
    InTurn m_historyReads;
    void readInTurn(InTurn& reads, std::function<void(std::function<void(QNetworkReply*)>)> go,
                    std::function<void(const base::Error&)> unsent);
    void nextInTurn(InTurn& reads);
    // Whoever waits there is told that nothing went, a turn later, and nothing of the server before is waited for.
    void forgetTheTurns(InTurn& reads);
};

} // namespace qkvm::core
