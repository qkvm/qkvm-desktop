#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include <QByteArray>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QNetworkAccessManager>
#include <QNetworkCookie>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QUrlQuery>

#include <qkvm/base/result.h>
#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/network_end.h>
#include <qkvm/core/tls.h>

class QIODevice;
class QNetworkReply;
class QNetworkRequest;

namespace qkvm::core {

class DeviceLine;

// How the driver of a KVM of this PC's own asks its KVM a question over HTTP or HTTPS, the same for
// every family (SPEC.md section 8): straight to it, whatever proxy this PC uses for the web, and
// followed nowhere; Qt's store of cookies neither written nor read, the session carried by hand in
// the one cookie the family names, or in a header of its own (a server's controller's); of the
// caller's headers only the few that sign on to nothing; Qt signs on to nothing by itself; over HTTPS
// the certificate looked at when the two have agreed on how to speak and before a byte of the
// question goes out (one Windows trusts for the KVM's name, or exactly the one the KVM is known by:
// kvm_certificate.h's rule); every answer within a size and a time; and whether a question went out,
// on which hangs whether something may have been done. Taken out of KvmdDevice as it was (M6,
// increment 1a), so that a second family's driver asks as the first does, and not by a copy of it.
//
// On the interface thread, as its driver is. Its questions are its own network manager's, or, an
// answer without end over plain HTTP, its own (Ask::endless): whoever holds one of them lets go of it
// before this goes (KvmdDevice's streams do).
class DeviceAsker : public QObject {
    Q_OBJECT

public:
    // Where the KVM is and what it is known by.
    struct Where {
        QUrl address; // http or https, a host, a port where one was typed, and nothing else
        // Over HTTPS: whether it is known by a certificate, and that certificate's SHA-256. One that
        // is known by none has to be trusted by Windows for its name.
        bool knownByCertificate = false;
        QByteArray certificate;
    };
    // The times of a question (kvm_times.h): to be let in at all; the longest nothing may come while
    // an answer is waited for; and how much longer than that a whole answer may take.
    struct Times {
        int connectWithinMs = 0;
        int quietMs = 0;
        int transferMs = 0;
    };
    struct Ask {
        // "GET", "POST", "PATCH", "PUT" or "DELETE": a question asked any other way is refused before
        // anything goes ("invalid"). A PATCH, a PUT and a DELETE do something, whatever `doesSomething` says. Qt
        // asks a PUT once more by itself where the line falls before an answer, as it does a GET (HTTP holds a PUT
        // to be idempotent): only what cannot be done twice by a second one goes as a PUT.
        QByteArray method = QByteArrayLiteral("GET");
        QString path;
        QUrlQuery query;
        QByteArray body;
        // A body read from this device as it goes, in the place of `body`: of the length it has from where it stands,
        // said first (Content-Length), and read as the line takes it, never gathered whole first (an image carried to
        // the KVM: a file read at a place). Whoever asks keeps it until the answer; Qt reads it on this thread.
        QIODevice* streamed = nullptr;
        QByteArray bodyIs; // the body's kind, where there is a body
        // Of the answer: whoever asks says how much it takes; of one that never ends, how much of it may wait to be
        // read at a time. Either is the reply's bound on what it gathers (setReadBufferSize), given it the moment it
        // is made, before anything else: Qt has handed the question to its own thread by then, and that thread
        // reads without a bound until it is told one, which it is only by a word queued to it. A question that sends
        // a body Qt hands its thread only a turn later, and the word told before that reaches nobody: it is told once
        // more right behind Qt's own call, in the same breath, with no turn of this thread's loop between where this
        // thread could be held (outside review of 0.2.1; and 1.7: by a call queued behind Qt's, it could be).
        qsizetype largest = 0;
        int quietMs = 0;            // 0: the usual
        bool doesSomething = false; // to the computer: never told as "not there" on a guess
        // The answer never ends: no limit on its whole, neither in time nor in size. Whoever asks
        // reads it as it comes and keeps limits of its own. A GET; over plain HTTP asked on a line of
        // this program's own, and not Qt's, which takes in all Windows holds of such an answer at once
        // (own_line_reply.h).
        bool endless = false;
        // The longest the whole may take, from the asking on; 0: to be let in, quietMs and transferMs, as for any.
        int wholeMs = 0;
        // Told the reply as it is handed to the line: for whoever follows how far its body has gone (uploadProgress),
        // or stops it (abort, which may be followed by a delete of the reply: `done` is told that it was cancelled all
        // the same (cancelled), and not that a connection failed; a reply deleted that was not ended by abort is told
        // to nobody). A reply that is not deleted by whoever was handed it is there, with what it came to (whether an
        // answer began on it: its status), until `done` has returned (also where `done` runs a nested loop, or
        // dispatches deferred deletes), and is let go of after that. It is for following and stopping, not for hearing
        // the reply's end: an observer that connects to its `finished` and turns a loop there runs `done` inside the
        // line's own delivery, which `done` is not otherwise run from (the fourth re-check, 1.13 and n1.4: no driver
        // does).
        std::function<void(QNetworkReply*)> handed;
        // It goes only on a line this asker has open already, the one the question before it was answered on (a
        // sign-in's password, after the question that asked which device answers there). Over HTTPS, where Qt makes a
        // new line for it, it is stopped as the two agree on how to speak, before a byte of it goes (lineMadeAnew).
        // Over plain HTTP nothing of Qt's tells that before it goes, and Qt made new lines for it: an asker of one
        // connection (keepToOneConnection) asks it on a line of this program's own, the one the answer before came
        // whole on, or nowhere (lineMadeAnew) where that line has ended, said it ends, or carried anything unasked: up
        // to the moment the question is handed to Windows, so that nothing said before it is taken for its answer.
        // (Outside review of 0.2.0, area 5, MEDIUM 5.4; over plain HTTP 0.2.0 left it to Qt.) Of an asker not held to
        // one connection it is refused, over HTTPS as over plain HTTP, nothing sent ("invalid"): on Qt's several
        // connections it could go on one that was open already, another than the one its root was answered on, with
        // no new agreement on how to speak to stop it by (the seventh re-check of the outside review of 0.2.1, 1.3).
        // It goes on the line of the question it was asked right behind: asked with another between the two, it goes on
        // that one's line, not the first's (the outside review of 0.2.1, 1.3: no caller does; a controller's sign-in
        // asks its root and then its password on an asker of its own, nothing between). And it goes only behind a
        // question that says it is read before a password (`beforeAPassword`), with no other question asked since but
        // others that go only on their line: asked behind any other it is refused as where its line is gone
        // (lineMadeAnew), nothing sent. A question between the two on a line made anew could otherwise leave the
        // password on a connection that the root was never compared on (the fifth re-check of the outside review of
        // 0.2.1, 1.3).
        bool onItsLine = false;
        // Of one that goes only on its line, over plain HTTP: it answers what the answer right before it on that line
        // asked for (an Intel AMT engine's 401 and its challenge: AmtAsker, the one that asks so). Where that answer's
        // line ended with it (it said so: "Connection: close") or after it, before any of this went, it goes once on a
        // line made anew to the address that line reached (DeviceLine::reached; the one this asker is held to, where it
        // is: onlyTo) and its port, never to wherever its name is found then (one with a zone is gone to by no line:
        // DeviceLine::Where::at); where that address is not known (that answer did not come to its end), nowhere
        // (lineMadeAnew), as ever. Only right behind that answer: with any other question asked between the two, or
        // asked while another is out (it waits behind that one), it goes on its line or nowhere, as ever. Its answer
        // comes on the line made anew, which is kept for the next question as any. (A real engine said "Connection:
        // close" with every 401 and closed its line some 9 ms later, step 6: what is signed with its challenge had no
        // line to go on.) Over HTTPS it changes nothing.
        bool anewToItsPeer = false;
        // This question is the one read and compared before a password goes on its line (a sign-in's root): what goes
        // only on its line (onItsLine) is allowed behind its answer, and behind no other question's. It arms that only
        // once it is on its way: one refused here (not fit to be sent, too large for a line, its certificate not read)
        // leaves nothing armed, and a password asked behind it is refused as where its line is gone. One that waits
        // behind another question and is let go of before its turn never went: nothing stays armed for it either, and
        // the password asked behind it is refused when its turn comes. An answer without end (`endless`) is none: it
        // goes on a line of its own, and is refused as not fit to be sent (the sixth and the seventh re-check of the
        // outside review of 0.2.1, 1.3).
        bool beforeAPassword = false;
        // It goes out by then, or not at all (keys after the read of a KVM's switch, whose word holds that long: the
        // web's KEYS_AFTER_READ): at once on a line this asker has open already, or on a line made for it that is let
        // in by then. Past then before it is handed over: refused, nothing made (tooLate). Over HTTPS a line made for
        // it that the two agree on later is stopped then, before a byte of it goes (tooLate), and one not agreed on by
        // then is let go of then (tooLate: nothing goes over TLS before that); whether a line was made for it is Qt's
        // word (socketStartedConnecting), and a question that went on a line kept is never let go of for its time,
        // however late its answer. One with a body Qt starts a turn after it was made: past its time by then, it is not
        // started, and nothing of it goes (tooLate; the outside review of 0.2.1, 1.1: this thread held across its time,
        // it went later); and Qt comes for its body as it is about to write it, where it is looked at the last time
        // (TimedBody). It waits behind no other question of this asker's: one with a body has a line made for it alone
        // where as many are out as Qt has lines to one device, and one that sends nothing where any is, as nobody could
        // look at its time on whichever line it went, nor say whether it went (before 0.6.1 either waited for one of
        // them to be answered, and went then, told as "done": an image's drive went to whichever computer was on
        // screen by then). A line made after the read costs a part of the time it gave: where both can go on one line,
        // the read is asked on an asker of its own (KvmdDevice::lineOfItsOwn). An asker of one connection
        // (keepToOneConnection) keeps to that one: what waits there behind another is held to its time by
        // its body. Not held: one that sends nothing, on a line kept, where Qt's own thread is held between that start
        // and its write; nothing of Qt's looks at its time there. Over plain HTTP, where nothing of Qt's tells when a
        // line is let in or a question goes out, it goes on a line of this program's own (own_line_reply.h; kept from
        // the answer before where this asker is held to one connection), whose own thread looks at the time the moment
        // before its socket has the question, the one place it leaves this program: past it, none of it goes (tooLate);
        // one not said to its line by then (the line not let in) is let go of then, and nothing went either. Nor does
        // any of it go there where the device said something on the line made for it before it was asked: that is
        // another word (spokeFirst). And one that went there is asked no second time where its line falls, a GET
        // neither (told as a line that fell); over HTTPS Qt may ask a GET again, on a line agreed on in time. So it is
        // never sent later than its time, and never answered "done" unsaid (the outside review of 0.2.1). Not with
        // `endless`: such a question is not fit to be sent. Forever: no such time.
        QDeadlineTimer outBy{QDeadlineTimer::Forever};
        // Whom it is for, where whoever that is may go while it is out and its line stays (a sign-in, and a two-factor
        // code: what the device says to them is heard by their line where their driver was let go of meanwhile, as by
        // whoever pressed Cancel). It is looked at wherever its time is (`outBy`): once whom it is for is gone, nothing
        // of it goes that has not gone, and it ends there and then (notWanted). On a line that is being made for it:
        // let go of at once, or, let in all the same, stopped before a byte of it goes. On a line kept: up to where Qt
        // starts it, a turn after it was asked where it has a body, or over plain HTTP, where it goes on a line of this
        // program's own as one that goes out by a time does, up to where it is said to that line. Given to a line that
        // was let in, it is on its way: nothing calls it back, and its answer is waited for. Not with `endless`: such a
        // question is not fit to be sent. None: it goes whoever is gone. Only for a question that Qt never sends twice
        // (a POST): over HTTPS Qt may send a GET again, on another line, and one stopped there would be told as one of
        // which nothing went, where the first may have gone.
        std::optional<QPointer<const QObject>> wantedBy;
        // Headers of the question beside the asker's own: only "If-Match" and "Accept", with a
        // value that prints and is one line. Any other, "Authorization", "Cookie" and "Host" among
        // them, and the question is refused before anything goes ("invalid"): nothing of the
        // caller's signs this program on to anything, and no secret leaves in a header of its.
        QList<std::pair<QByteArray, QByteArray>> sent;
        // Headers of the answer that whoever asks reads (their names as a KVM sends them).
        QList<QByteArray> headers;
        // And those whose case matters (a session's pass, where to sign out of it, a mark on a
        // state): read as they were sent.
        QList<QByteArray> headersAsSent;
    };
    struct Reply {
        int status = 0;
        QByteArray body;
        QByteArray kind; // what it says its body is, in small letters and without what follows a ";"
        QHash<QByteArray, QByteArray> headers; // those that were asked for: trimmed, in small letters
        // Those that were asked for as sent: by their names in small letters, trimmed, as they came.
        QHash<QByteArray, QByteArray> headersAsSent;
        QList<QNetworkCookie> cookies;
        // The words of its status line after the status ("Not Found"), as they came, mostReasonBytes of them at the
        // most: where a Proxmox says why it refused (its API's own format puts nothing in the body), and read as
        // hostile words by whoever reads them (proxmox::saidBy). Empty where there were none.
        QByteArray reason;
        // It said that its line ends with it ("Connection: close"): a question after it goes on a new line.
        bool lineEnds = false;
    };
    static constexpr qsizetype mostReasonBytes = 1024;
    // What the line of this program's own of an answer without end over plain HTTP (Ask::endless) takes off at a time,
    // and holds in its socket and in itself, as much again: a stream's pictures come to the interface thread a piece of
    // this a turn of its loop. A kvmd stream of 300 KB pictures at 30 a second, the interface busy 10 ms a turn: 64 KB,
    // a line's usual, showed 19 a second (the KVM dropped the rest), where Qt's line, which hands up to the reply's
    // read buffer a turn, showed all 30, over TLS and over plain HTTP (0.2.0). Busy 30 ms a turn, 256 KB showed 27 and
    // Qt's 30; 512 KB showed 30 at 10, 30 and 50 ms a turn, as Qt's (the build box, 2026-11-28; test_core_kvmd_stream).
    static constexpr qint64 endlessPieceBytes = qint64{512} * 1024;
    // How the session goes with every question: in the one cookie the family names (a kvmd's
    // "auth_token", a JetKVM's "authToken"), or in a header of its own (a server's controller's
    // "X-Auth-Token"), with no cookie at all; or, a controller's own web page's (AMI's), in the cookies
    // it handed out and a header of its own beside them (`name`: its "X-CSRFTOKEN"), the session handed
    // to send() then being those cookies as a Cookie header says them and that header's value, on two
    // lines (each one that prints, or nothing is sent). Or, an Intel AMT engine's (Digest), in the Authorization header
    // its driver makes anew for each question (AmtAsker): the session handed to send() being that header's value, one
    // line that begins "Digest " (or nothing is sent), and `name` not used. Of no other asker does Authorization go.
    struct Carried {
        enum class In { Cookie, Header, CookiesAndHeader, Digest };
        In in = In::Cookie;
        QByteArray name;
    };

    // `cookie`: the name the session goes under ("auth_token" for a kvmd, "authToken" for a JetKVM).
    DeviceAsker(Where where, Times times, QByteArray cookie, QObject* parent = nullptr);
    DeviceAsker(Where where, Times times, Carried session, QObject* parent = nullptr);
    ~DeviceAsker() override;
    DeviceAsker(const DeviceAsker&) = delete;
    DeviceAsker& operator=(const DeviceAsker&) = delete;
    DeviceAsker(DeviceAsker&&) = delete;
    DeviceAsker& operator=(DeviceAsker&&) = delete;

    const Where& where() const { return m_where; }
    // From now on every question of this asker goes to `at` and to no other address (one its address's name was found
    // at), whatever Windows would find that name at for a line of its own: its Host header is its address's name and
    // port as ever, and over HTTPS the certificate is held to that name and the name said to it (SNI), as by its name.
    // Where it cannot be, said as an error that whoever holds it must handle (heldToNone), and from then on every
    // question of this asker is refused the same way, nothing sent: an address no address of the web can be written
    // with (none, or an IPv6 one with a zone), and any once a question was asked of it (Qt may keep a line to the
    // address before, and a question after would go on that one: the outside review of 0.2.1, 1.4). So a driver that
    // goes on asking after a refusal asks nothing, rather than its question going to whatever the name is found at
    // (H1 of docs/amt-design.md section 9). Said before its first question, as by the one who makes it (JetKvmUpload,
    // AmtAsker).
    base::Result<void> onlyTo(const QHostAddress& at);
    // Every question of this asker on one connection at a time (Qt's manager of HTTP keeps up to six to a device):
    // what goes only on its line (Ask::onItsLine) then never finds another connection open that a question before
    // made, and nobody asked anything on. From the first question on. Over plain HTTP that connection is a line of
    // this program's own (own_line_reply.h), handed from one answer to the next question where the answer came
    // whole on it and nothing came behind it before that question goes, and no question goes on Qt's line, which made
    // new connections as it pleased. A question asked while another of this asker is out waits behind it, as Qt queued
    // one on the only connection it kept: the questions of a device that takes one at a time go one after the other, in
    // the order they were asked (a pair of keys for a KVM held so, on two lines, could have been taken in either
    // order). Each then goes on the line kept from the answer before, or, where that ended (or carried anything
    // unasked) before it went, on a new one, whatever it asks, but one that goes only on its line (Ask::onItsLine): it
    // goes on the line the question before it was answered on, where that is the line it was asked behind, and on none
    // otherwise (lineMadeAnew). (Its bodies in hand: none is read as it goes. An answer without end goes on a line of
    // its own, and none waits behind it.)
    void keepToOneConnection() { m_oneConnection = true; }

    // Sends one question out, as every question goes: straight to the KVM, within its limits, the
    // certificate looked at first. The answer is the caller's to read, and to end (deleteLater) when
    // it is over. Not sent at all: what is saved as its certificate is none; or the KVM's address is
    // an HTTPS one and TLS is not Windows' own (tls.h).
    base::Result<QNetworkReply*> sendOut(const Ask& question, const QByteArray& token);
    // Why a question that is over got no answer of the KVM's own, in the drivers' words: the line,
    // the certificate, or a limit that was marked on it. Nothing where the KVM answered, whatever
    // it said.
    static std::optional<base::Error> whyNoAnswer(const QNetworkReply* reply);
    // One question and its whole answer, handed to `done` later, on this thread, exactly once, unless this is gone by
    // then. Always a turn of the loop after the reply's end, from the loop and never from inside the line's own
    // delivery of the answer (the second re-check of the outside review of 0.2.1, n1.4, r1.6 and r1.2): `done` (as
    // every `then` here) may ask again on the line kept and wait for that answer in a nested loop, and may delete this
    // asker, and what holds it, there and then; and a question whose reply `handed` ends (abort) and deletes at once is
    // answered all the same, as one that was cancelled. What it carries (its body) is written over by whoever lets go
    // of it last, where it is refused before it went as where it was sent and answered, or its reply let go of: not by
    // this asker alone, nor before `done` has returned, which may hold a copy of the question (the third re-check of
    // the outside review of 0.2.1, t1.4). A body that its caller keeps as its own (a question it holds on, and does
    // not hand over) is the caller's to write over: the storage is one, written over by whichever of the holders
    // that have this guard lets go of it last, and a holder without one frees it as it is (the fourth re-check, t1.4).
    // A refusal by sendOut itself leaves its body as it is: that is send's. Told exactly once, except where a reply
    // that `handed` gave out is deleted before it ended with no abort: that is told to nobody, as its holder ended it
    // (the second re-check, r1.6).
    void send(const Ask& question, const QByteArray& token, std::function<void(base::Result<Reply>)> done);
    // Whether the KVM answered on this asker within the last `ms`, whatever it said: it is there.
    bool heardWithin(qint64 ms) const { return m_heard.isValid() && m_heard.elapsed() <= ms; }
    // For a question that carries what a KVM counts (a sign-in's password), asked only on a line shown to be up:
    // where the KVM was not heard on this asker just now (within the time a line has to be let in), `first`, a
    // question that carries nothing, is asked before it, under the guess that tells a KVM that is not there; and
    // `then` is told nothing where the KVM answered it (whatever it said) or was heard just now, and why not where
    // it did not. Nothing of the other has gone then; once it goes, as one that does something, it is never told
    // "not there" on a guess, and goes on the line just shown up where the KVM keeps it.
    void whenUp(const Ask& first, std::function<void(std::optional<base::Error>)> then);

    // What it showed the last time it was refused for its certificate; empty before that.
    QByteArray shownCertificate() const { return m_shownCertificate; }

    // The words of what came of a question that got no answer of the KVM's own (whyNoAnswer), which a
    // driver says too: the server's driver's words, which a card shows as they are.
    static base::Error unreachable();
    static base::Error tookTooLong();
    static base::Error lineFell();
    static base::Error tooMuch();
    static base::Error packed();
    static base::Error certificateChanged();
    static base::Error certificateNotTrusted();
    static base::Error certificateOfAnUnknownSigner(const QString& host); // (kvm::bySignerSentence)
    // Known by Windows' word, and its chain as sent stops short (kvm::Objected::ChainNotSent).
    static base::Error certificateChainNotSent();
    // Known by Windows' word, and its maker revoked what it showed (certificate_revocation.h).
    static base::Error certificateRevoked();
    static base::Error certificateNotRead();
    // A question this program does not ask: another way of asking than its four, or a header that
    // is not one of the few it sends. Nothing went.
    static base::Error notFitToBeSent();
    // A question that goes only on its line (Ask::onItsLine) found that line gone, and a new one made for it: stopped
    // before a byte of it went.
    static base::Error lineMadeAnew();
    static constexpr const char* lineMadeAnewCode = "line_made_anew";
    // The question was ended by abort() from whoever was handed its reply (Ask::handed): told as that, and not as a
    // failed connection; whether the device had any of it is not said.
    static base::Error cancelled();
    static constexpr const char* cancelledCode = "cancelled";
    // A question that goes out by a time (Ask::outBy) would have gone later: nothing of it went.
    static base::Error tooLate();
    static constexpr const char* tooLateCode = "too_late";
    // Whom a question was for (Ask::wantedBy) was gone before it went: nothing of it did.
    static base::Error notWanted();
    static constexpr const char* notWantedCode = "not_wanted";
    // ...or the device said something on the line made for it before it was asked: nothing of it went there either.
    static base::Error spokeFirst();
    static constexpr const char* spokeFirstCode = "spoke_first";
    // It was to be held to one address (onlyTo), and could not be: nothing of it goes, nor of any question after.
    static base::Error heldToNone();
    static constexpr const char* heldToNoneCode = "held_to_none";

signals:
    // The KVM has shown, on a line of this asker's, the certificate it is known by: the certificate
    // itself, as its bytes (DER), which have the SHA-256 its lines are held to. Said once, the first
    // time, and never of another certificate: of a KVM that is known by none, and of one that shows
    // another, nothing is said.
    void showedItsCertificate(const QByteArray& der);

private:
    void later(std::function<void()> what);
    // A certificate came to be known as revoked: what is out on a line that showed it is ended, told as that, and where
    // a line of these did, none of these is used again. (But a question that does something to the computer, and is
    // out: its answer is all that says whether it was done.)
    void lookAtWhatWasLetIn();
    // An answer without end over plain HTTP, asked on a line of this program's own (own_line_reply.h): `url` as the
    // question goes, `request` with every header it carries.
    base::Result<QNetworkReply*> onALineOfItsOwn(const QUrl& url, const QNetworkRequest& request, int quietMs);
    // A question of an asker of one connection over plain HTTP (keepToOneConnection), on the line kept from the answer
    // before (m_keptLine) where it still stands, or on a new one but where it goes only on its line: then nowhere, or
    // once to `answeredFrom` (where the answer before it came from) where it may (Ask::anewToItsPeer).
    base::Result<QNetworkReply*> onTheKeptLine(const Ask& question, const QUrl& url, const QNetworkRequest& request,
                                               int quietMs, const QHostAddress& answeredFrom);
    // A line an answer came whole on, kept for the next question, and its number; none: nothing kept.
    void keep(std::unique_ptr<DeviceLine> line, quint64 number);
    // Of an asker of one connection over plain HTTP: the line kept, and its number, where it still stands (its
    // reader's signals are let go of); none otherwise.
    std::unique_ptr<DeviceLine> takeKept();
    // A question is on its line now (`m_onTheLine`), or none: the next that waits behind it, where there is one, goes
    // on the line kept from the answer before, or on a new one.
    void nextOnTheLine();

    Where m_where;
    Times m_times;
    Carried m_session;
    // Where every question goes (onlyTo), in the place of its address's host; empty: its address as it is.
    QString m_onlyTo;
    bool m_asked = false;      // a question was asked of it (sendOut): onlyTo is refused from then on
    bool m_heldToNone = false; // onlyTo was refused: every question is (heldToNone)
    // Windows' own TLS, as for a QKVM server (ServerClient): the same trust on every PC. Chosen before
    // anything of Qt's that speaks is made, which is why it stands before that here; and where it is
    // not what is in use, nothing goes out to an HTTPS address (sendOut, tls.h).
    const bool m_windowsOwnTls = useWindowsOwnTls();
    // Ended off the interface thread, its questions with it here (network_end.h): its end may wait five seconds.
    OwnNetwork m_network = ownNetwork();
    LinesOnWindowsWord m_onWindowsWord; // (m_network's, and the managers that take its place where they have to)
    // What is out over HTTPS on the lines Qt shares among this asker's questions (those that are over among them until
    // the next is asked): what goes by a time goes behind none of them (Ask::outBy).
    QList<QPointer<QNetworkReply>> m_onQtsLines;
    QByteArray m_shownCertificate;
    bool m_toldItsCertificate = false; // showedItsCertificate was said
    bool m_oneConnection = false;      // keepToOneConnection
    QElapsedTimer m_heard;             // since the KVM last answered on this asker; not started: never
    // The last question to be asked was one read before a password (Ask::beforeAPassword), or what goes only on its
    // line after one (Ask::onItsLine): a question that goes only on its line goes now.
    bool m_afterTheRoot = false;
    // Of an asker of one connection over plain HTTP: the line the last answer came whole on, for the next question,
    // and its number (OwnLineReply::lineNumber); the question that is on it, or that a line is being made for; and
    // those asked since, which wait their turn (a question that goes only on its line: the number of the line it was
    // asked behind).
    struct Waiting {
        QPointer<QNetworkReply> reply;
        bool onItsLine = false;
        quint64 behind = 0;
        bool root = false; // Ask::beforeAPassword
    };
    std::unique_ptr<DeviceLine> m_keptLine;
    quint64 m_keptNumber = 0;
    QPointer<QNetworkReply> m_onTheLine;
    QList<Waiting> m_waiting;
    // ...and the address the last answer came from (OwnLineReply::answeredFrom): where the question right behind it may
    // go on a line made anew (Ask::anewToItsPeer). Null otherwise; let go of by every question asked.
    QHostAddress m_answeredFrom;
};

} // namespace qkvm::core
