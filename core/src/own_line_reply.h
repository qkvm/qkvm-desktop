#pragma once

#include <functional>
#include <memory>
#include <optional>

#include <QByteArray>
#include <QByteArrayView>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/device_line.h>

namespace qkvm::core {

// A header's value as one line that prints: nothing that could end the line, or begin another.
bool isOneLine(const QByteArray& value);

// An answer that never ends, asked over plain HTTP, and read on a line of the program's own (a raw DeviceLine) rather
// than on Qt's: a kvmd KVM's stream of pictures (DeviceAsker::sendOut, kvmd_stream.h); and, since 0.2.1, every answer
// with an end of an asker of one connection over plain HTTP (DeviceAsker::keepToOneConnection; "a line it may keep",
// below). To whoever asked it is Qt's reply in every way that asker and the stream look at: its status and headers
// (metaDataChanged), its body as it comes (readyRead, read), its end (finished, with Qt's numbers for what ended it),
// and abort().
//
// Why not Qt's: over plain HTTP Qt reads from a socket that holds nothing itself, so that what it may read is all that
// Windows holds at this end of the line; and of an answer that says no length (ustreamer's), or comes in a piece of no
// end, it takes all of that at once, whatever the reply was told it may hold (setReadBufferSize bounds the first of its
// reads of 128 KB alone: Qt 6.12's QHttpNetworkReplyPrivate::readReplyBodyRaw). Windows makes that room as large as it
// likes, and anything at the KVM's address can have it grow, so a stream could grow this program by tens of
// megabytes, and several streams by as many times that (2026-11-27: given 64 MB of room there, Qt took 57 MB into this
// program within a tenth of a second). Over TLS Qt's own socket holds 64 KB, and that stays Qt's.
//
// What it holds: what waits to be read here, which is never more than setReadBufferSize allows (with nothing read, one
// of the line's pieces at the most; of an answer with an end, up to a piece more than that allows: holdIfFull): it
// takes nothing more off the line while that is full (DeviceLine::holdBack); and
// below that what its line holds (DeviceLine's socket and the line itself, a piece each: Limits::largestFrameBytes,
// DeviceAsker::endlessPieceBytes for the stream): the rest waits with Windows, and then with the KVM, which TCP holds
// back. Of the answer's head, the words before it (of the hundreds) counted with it, no more than mostHeadBytes is
// read, and of each line of its chunked framing no more than mostFramingBytes: more ends it (ProtocolFailure). But at
// the line's end, once: told that the KVM has closed the line (where the socket has room to be told), Qt 6.12 on
// Windows takes all that Windows still holds at this end into the line's socket at once, whatever that socket's bound
// (QAbstractSocketPrivate::canCloseNotification), and that goes as the line ends, a turn of the loop later: given 64 MB
// of room at this end, the program's peak grew by 62 MB there for a moment (2026-11-28, a probe). So at the most the
// line's receive window, once a line: 64 KB to 256 KB on this PC's own address, up to about 16 MB at Windows' default
// tuning on a line far off that carries much; over TLS as well, and every line on a socket of Qt's does so. A window of
// the program's own (SO_RCVBUF) was measured and not taken: a line far off carries no more than its window each round
// trip (SPEC 8).
//
// What it reads: a status line of HTTP/1.0 or HTTP/1.1 and its headers (lines that end in CRLF or in LF alone, a
// header said twice joined as Qt joins it, a line folded onto the one above it); an answer of 100 or of 102 to 199
// passed over, as Qt passes it over; and a body in pieces (Transfer-Encoding: chunked, whatever its length says), of
// the length it says (Content-Length), or up to where the line ends: none after 204 and 304. The line's end before a
// body that says how long it is, or is in pieces, is whole is a line that fell (RemoteHostClosedError). A body up to
// the line's end ends well there, but may be cut short: what had not come off the line by the time it ended goes with
// the line (DeviceLine's end), and where the reader was behind, or the KVM sent its last faster than a piece a turn,
// that is the end of the body (what the line held, and what Windows held). The stream has no whole. An answer with an
// end is never taken for whole so: where its line fell with something that was not handed here
// (DeviceLine::fellUnread), it ends as one whose line fell (RemoteHostClosedError), as one cut short of the length it
// says does. So one of more than some 64 KB to 128 KB, with the line's end right behind it, may end so here where Qt
// read it whole (an asker of one connection takes answers of a few KB). A head that Qt 6.12 does not read either ends
// the answer here (ProtocolFailure): a blank before a header's colon, a line without a colon, a head that begins with a
// blank, more than mostHeaders headers. Qt reads such a head as one of no headers at all, and reads on
// (QHttpHeaderParser::parseHeaders refuses it, and QHttpNetworkReplyPrivate::parseHeader keeps nothing of it), so that
// a stream of it said no kind and ended "no_stream_here"; here it ends "dropped". A length said twice (the same twice
// as well) is joined, as Qt joins a header said twice, into one that is no length, and ends it too, where Qt takes the
// first (QHttpNetworkHeaderPrivate::contentLength). Nor does it say who asks (Qt says "Mozilla/5.0" and the language),
// nor, of the stream, ask again on a new line where its line closed before any answer, as Qt does once (SPEC 8).
//
// What it says of a line that did not come about, or was not let in in its time, and of one that ended otherwise, is
// in Qt's numbers (ConnectionRefusedError, TimeoutError, RemoteHostClosedError, UnknownNetworkError), which
// DeviceAsker::whyNoAnswer reads as it reads Qt's; and of a KVM that sends more in a second than its line takes, the
// mark "tooMuch", as for an answer that is too large. Nothing the KVM sent is in any of its words.
//
// On the interface thread, as its asker is. It asks when the line is up, with `asking` as it is, and says that it
// went (requestSent) once the line has it. Once; and, where Asked lets it, once more on a line made anew. It may be
// aborted, or let go of (deleteLater), from inside anything it says. What comes on its line before the question has
// been handed to Windows is no answer to it, and is never read as one (DeviceLine::askBytes): on a line made for it the
// question ends as one whose line fell.
// In the clear alone: its line is given the address and nothing else, so that over TLS it would not hold the KVM to the
// certificate it is known by. Given an address that is not http, it asks nothing, and says a turn of the loop later
// that no line came about (ConnectionRefusedError).
//
// A line it may keep (Asked::keeps): a question for one of the answers that have an end, asked on a line that the next
// question goes on as well, as one asker's questions go one connection where what each sends hangs on the one before
// (a server controller's root, then its password: DeviceAsker::keepToOneConnection). Its answer once whole, the line is
// handed on (takeLine) where nothing more came on it, and its answer said nothing of ending it: HTTP/1.1, its body of
// the length it says, or in pieces, or none, and no "Connection: close". Given that line (the constructor with one), it
// asks on it; where that has ended by then, or anything came on it before the question, not a byte of the question
// goes on it, and a question that goes only on it (Asked::onlyOnThisLine) goes nowhere, any other on a line made for it
// (outside review of 0.2.0, 5.4: Qt's line made a new connection for the password, over plain HTTP, where nothing tells
// of one; and, of 0.2.1's own line, what came on it before the question was read as its answer).
// What it sent (a password, in a sign-in's body) it writes over as it goes, once nothing else holds it.
//
// A question to a qKVM server over plain HTTP (ServerLines) goes only on a line whose first question, what answers
// there, was answered by a qKVM, and those lines are ServerLines' to make and to keep: a reply that waits is given one
// (start), asks for another where that came to nothing before it was answered (Asked::another), and has it looked at
// right before it goes whether it still may (askFirst). What it carries besides may be a file, read as the line takes
// it (Asked::from).
class OwnLineReply final : public QNetworkReply {
    Q_OBJECT

public:
    struct Asked {
        QUrl url;          // the question's address, as url() says it
        QUrl to;           // where the line goes: http, a host (the one address it is held to, where it is), a port
        QByteArray asking; // the whole question as it goes on the line, its empty line at the end included
        DeviceLine::Limits limits;
        QByteArray method = QByteArrayLiteral("GET"); // as operation() says it
        bool keeps = false; // the line is handed on once the answer is whole, where it may carry the next (takeLine)
        // The longest nothing may come, from the question on, once it went, and from each piece of the answer
        // (TimeoutError), as Qt holds a question to its transfer timeout; 0: no such limit.
        int quietMs = 0;
        // Where the line falls under it before a byte of the answer came, asked once more on a line made anew, as Qt
        // asks a question again by itself (a GET, never one that does something, or goes only on its line).
        bool againOnce = false;
        // On the line handed on alone: where that ended before it went, or something came on it before that, it goes
        // nowhere (lineMadeAnew), but where it is held to an address (`at`). Any other goes on a line made for it then,
        // whatever it asks: nothing of it went.
        bool onlyOnThisLine = false;
        // Where set, every line made for it goes to that one address, and to no other its host is found at
        // (DeviceLine::Where::at): the one the answer before it came from (DeviceAsker::Ask::anewToItsPeer). One that
        // goes only on the line handed on goes once on a line made anew there, where that line ended before it went.
        // None: wherever its host is found, as ever.
        QHostAddress at{};
        // Of an answer that never ends (Ask::endless): the line held back, as its reader falls behind, where one more
        // of its pieces would not fit beside what waits. Any other answer its reader takes nothing of until it is
        // whole, so that it is held back only where its bound (setReadBufferSize) is full, and a body that ends
        // within a piece of it comes whole.
        bool endless = false;
        // It goes out by then or not at all (DeviceAsker::Ask::outBy: keys within half a second of the read of their
        // KVM's switch). Said so on its line (DeviceLine::askBytes' `by`), whose own thread looks at the time the
        // moment before its socket has it: past it, none of it goes, and it ends with the mark gaveUp "tooLate". On a
        // line handed on that ended before any of it went, it is asked on a line made anew, by the same time (and ends
        // so at once where that is over); where any of it went, on none (againOnce is not for it: "tooLate" says that
        // nothing went). Where something came before it on a line made for it, it ends with the mark "spokeFirst".
        QDeadlineTimer outBy{QDeadlineTimer::Forever};
        // The question as whoever asks it made it, which request() gives back with its attributes and its times. None:
        // one of the address alone.
        std::optional<QNetworkRequest> request{};
        // What it is asked of, in what is said of a line that came to nothing ("The device did not answer in time").
        QString of = QStringLiteral("device");
        // Where its lines are another's to make: told where it needs another one, none of it, or nothing of its answer,
        // having come of the last (one handed on that ended before it went, held to no address; the line of one that is
        // asked again once, `againOnce`: `went` is true of that alone). It waits then, as one that was not started,
        // until `start` is said again. None: it makes itself a line, as ever.
        std::function<void(bool went)> another{};
        // What goes behind `asking`, `fromBytes` of it: read from there as the line takes it, mostAheadBytes and a
        // piece at the most waiting to leave here. It has to outlast this. None: nothing goes behind it.
        QIODevice* from = nullptr;
        qint64 fromBytes = 0;
    };
    // Why a question was not sent, where whoever asks held it back before it went (askFirst, endUnsent); and whether
    // that says that contact with what it was for is lost.
    struct Unsent {
        base::Error why;
        bool contactLost = false;
    };
    // A line a reply before this one handed on (takeLine), and its number (lineNumber): none, and the reply makes one.
    struct Handed {
        std::unique_ptr<DeviceLine> line;
        quint64 number = 0;
    };
    // Of a reply that waits its turn behind another of the same asker (DeviceAsker::keepToOneConnection): nothing of
    // it goes anywhere, and it has no line, until `start`.
    struct Waiting {};

    static constexpr qsizetype mostHeadBytes = qsizetype{16} * 1024;
    static constexpr qsizetype mostFramingBytes = 1024;
    static constexpr int mostHeaders = 100; // header lines of a head, a folded line counted with the one above it
    // Of a body read as the line takes it (Asked::from): how much waits here to leave before no more is read, and how
    // much is read at once.
    static constexpr qint64 mostAheadBytes = qint64{1024} * 1024;
    static constexpr qint64 pieceOfABody = qint64{256} * 1024;

    // The whole question as it goes on a line of this program's own, its body with it: none where a part of it could
    // split it. `fromBytes`, where given: how long the body is that goes behind it (Asked::from), which is not in it.
    static std::optional<QByteArray> askingOf(const QByteArray& method, const QUrl& url, const QNetworkRequest& request,
                                              const QByteArray& body, bool keeps,
                                              std::optional<qint64> fromBytes = std::nullopt);

    OwnLineReply(Asked asked, QObject* parent);
    // On the line handed on (Asked::onlyOnThisLine says what where that ended meanwhile).
    OwnLineReply(Asked asked, Handed handed, QObject* parent);
    // In its turn, which `start` says: where there is no line handed on, one made for it.
    OwnLineReply(Asked asked, Waiting waiting, QObject* parent);
    ~OwnLineReply() override;
    // The line, where its answer ended whole on it, it was asked to keep it, and the line may carry another question;
    // none otherwise (and once). Nothing of this reply listens to it from here on.
    std::unique_ptr<DeviceLine> takeLine();
    OwnLineReply(const OwnLineReply&) = delete;
    OwnLineReply& operator=(const OwnLineReply&) = delete;
    OwnLineReply(OwnLineReply&&) = delete;
    OwnLineReply& operator=(OwnLineReply&&) = delete;

    // Which of this program's lines it is on (Waiting: none, 0): a line keeps its number from the reply that made it to
    // the next it is handed to, one made anew (askAnew) gets one of its own.
    quint64 lineNumber() const { return m_lineNumber; }
    // The address its line reached (DeviceLine::reached), where its answer came to its end: where a question that
    // answers it may go on a line made anew (DeviceAsker::Ask::anewToItsPeer). Null otherwise.
    const QHostAddress& answeredFrom() const { return m_answeredFrom; }
    // Its turn came: on `line` (its number, and it is the kept one) or, where there is none, on one made for it.
    // Nothing where it was let go of while it waited.
    // `at`, where set: it goes on that line or, once, where that ended before it went or there is none, on one made
    // anew to that one address (the one the answer on that line came from), as Asked::at has it for the lines of an
    // asker.
    void start(std::unique_ptr<DeviceLine> line, quint64 number, const QHostAddress& at = {});
    // Asked right before the question is said on a line, whichever that is: what it says of why not ends it there, with
    // nothing sent (unsent).
    void askFirst(std::function<std::optional<Unsent>()> mayGo) { m_mayGo = std::move(mayGo); }
    // It is not sent, for this reason: it ends there and then (unsent), one that waits and one whose line stands alike.
    void endUnsent(Unsent why);
    // No line came about for one that waits: it ends as one whose own line did not.
    void endWithoutALine(NetworkError error, const QString& said);
    // Why it was not sent, where whoever asks held it back.
    const std::optional<Unsent>& unsent() const { return m_unsent; }
    // What came of its body and was not read yet, as it lies here.
    QByteArrayView unreadBody() const { return QByteArrayView(m_body).sliced(m_bodyAt); }
    // Its turn came, and the line it goes only on is not the one that is there: nothing went, and a turn of the loop
    // later it ends so (lineMadeAnew, as DeviceAsker reads it).
    void refuse();

    void abort() override;
    qint64 bytesAvailable() const override;
    void setReadBufferSize(qint64 size) override;

signals:
    // It is asked anew, on a line made for it in the place of the one before: nothing of it has gone on that, whatever
    // was said of the one before (requestSent; and the marks of whoever asked, "wentOut" and "saidToItsLine", are taken
    // back). Said once at the most.
    void askedAnew();

protected:
    qint64 readData(char* data, qint64 most) override;

private:
    // Where in the answer it is: its head, or its body, and how that body is framed.
    enum class At { Head, Body };
    enum class Framed { UntilTheEnd, ByLength, InPieces };
    // In a body in pieces: the line that says how long the next is, that piece, the line end behind it, and what may
    // follow the last.
    enum class Piece { Size, Data, DataEnd, Trailer };

    void listen();
    // On a line of its own, made for it.
    void onALineMadeForIt();
    void letIn();
    // Nothing of it went on the line handed on, and nothing will.
    void nothingWent();
    // It waits for another line of whoever makes them (Asked::another).
    void waitForAnother(bool went);
    // More of its body onto the line, as far as may wait there (Asked::from).
    void sayMore();
    // That body read from its beginning again, for a question said anew. False: it cannot be, and this has ended.
    bool bodyFromItsBeginning();
    // On a line made for it, in the place of the one that ended (that nothing of it went on, or of whose answer nothing
    // came: Asked::againOnce). Where it goes out by a time that is over, nothing went and nothing will: it ends so.
    void askAnew();
    void came(const QByteArray& bytes);
    // Each takes of the front of `bytes` what is its own (and ends the answer where it is not one this reads).
    void readHead(QByteArrayView& bytes);
    void readBody(QByteArrayView& bytes);
    void readInPieces(QByteArrayView& bytes);
    // A line of the framing, gathered in m_framing: true once it is whole (its line end taken, and not kept), false
    // where more of it is to come; none where it is longer than may be, which ends the answer.
    std::optional<bool> framingLine(QByteArrayView& bytes);
    // What the head says, once it is whole (m_head).
    void headWhole();
    // `most` of the front of `bytes`, which are the body's, to what waits to be read.
    void take(QByteArrayView& bytes, qint64 most);
    void lineEnded(DeviceLine::End why);
    void endWell();
    // `said` of a device, or of what the question is asked of (Asked::of); and in these very words.
    void endBy(NetworkError error, const QString& said);
    void endSaying(NetworkError error, const QString& said);
    // What waits here to be read, and whether the line is to be held back for it.
    qint64 unread() const { return m_body.size() - m_bodyAt; }
    void holdIfFull();

    // What is said of a question whatever its line: what it asks, where, and how it is read. False: it asks nothing
    // (no plain HTTP address), and says so a turn of the loop later.
    bool prepare(const Asked& asked);
    // Whether the line may carry the next question once this answer is whole (Asked::keeps).
    bool mayKeep() const;

    // A question on a line handed on that ended before any of it went: asked on a line made anew (by its time, where it
    // goes out by one: Asked::outBy): true where so.
    bool anewWhereNoneWent();

    std::unique_ptr<DeviceLine> m_line; // none while it waits (Waiting)
    quint64 m_lineNumber = 0;
    QUrl m_to;
    DeviceLine::Limits m_limits;
    int m_quietMs = 0;
    bool m_begun = false; // start was said
    bool m_asksNothing = false;
    QTimer m_quiet;
    bool m_againOnce = false;
    bool m_onlyOnThisLine = false;
    QString m_of;
    std::function<void(bool)> m_another;
    std::function<std::optional<Unsent>()> m_mayGo;
    std::optional<Unsent> m_unsent;
    // What goes behind the question (Asked::from): how much, from where in it, how much of that is still to be read,
    // and whether the question went, so that it may follow.
    QPointer<QIODevice> m_from;
    qint64 m_fromBytes = 0;
    qint64 m_fromAt = 0;
    qint64 m_fromLeft = 0;
    bool m_fromMayGo = false;
    QHostAddress m_heldTo;       // Asked::at, or what `start` said
    QHostAddress m_answeredFrom; // answeredFrom
    bool m_endless = false;
    QDeadlineTimer m_outBy{QDeadlineTimer::Forever};
    qint64 m_saidAt = 0; // where on its line the question was said (DeviceLine::mark), once it was
    QByteArray m_asking;
    // What went, held until nothing else holds it, then written over (~OwnLineReply).
    QByteArray m_sent;
    // Asked to keep the line; keeping it, to be handed on (takeLine); the answer's status line said HTTP/1.1; and
    // something came on the line behind the answer.
    bool m_keeps = false;
    bool m_handed = false; // its line was handed on by a reply before it
    bool m_kept = false;
    bool m_http11 = false;
    bool m_moreCame = false;
    bool m_lengthBeside = false; // it said a length beside its pieces: read in pieces, and its line not kept
    qint64 m_piece = 0;          // the most the line hands at a time (Limits::largestFrameBytes)
    At m_at = At::Head;
    Framed m_framed = Framed::UntilTheEnd;
    Piece m_inPiece = Piece::Size;
    qint64 m_left = 0;           // of the body of a stated length, or of the piece under way
    qsizetype m_trailerSeen = 0; // what followed the last piece so far
    qsizetype m_passedOver = 0;  // the heads of the words before the answer (of the hundreds), all of them
    QByteArray m_head;
    QByteArray m_framing;
    QByteArray m_body;
    qsizetype m_bodyAt = 0;
    qint64 m_appended = 0; // to what waits to be read, since readyRead was last said
    bool m_whole = false;  // all of the answer has come
    bool m_held = false;
    bool m_over = false;
};

} // namespace qkvm::core
