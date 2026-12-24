#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QList>
#include <QNetworkRequest>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/device_line.h>

#include "own_line_reply.h"

class QIODevice;

namespace qkvm::core {

// The lines to one qKVM server over plain HTTP, each held to what answers on it (the outside security review of 0.3.0,
// 8-F1). Nothing in the clear says who answers, and Qt's manager puts each question on any of up to six lines, made
// and made again as it likes: a password, or a session, went on another line than the one /healthz was answered on, to
// whatever had the address by then. Here a question goes only on a line on which a qKVM this program speaks to has just
// said so itself, asked before anything else on that very line and with nothing that says who asks (the line's proof,
// GET /healthz: without what every other call of this program carries, X-QKVM). Whatever takes the address between two
// lines is asked what it is, and gets no more. (Whoever answers that as a qKVM does is taken for one: over plain HTTP
// there is no more to go by, and over HTTPS its certificate says who it is, and these lines are not used.)
//
// What it gives for a question is Qt's kind of reply (OwnLineReply), which waits here for its line. ServerClient has
// one of these for the server it speaks to, and hears and tells all else as it does of Qt's own.
//
// What only asks goes, first come first served, on mostAsking lines at the most, as with Qt, each kept for the next for
// idleMs, and let go of where anything comes on it unasked or it ends. What sends something (a password, an action, a
// file) has a line to itself, used once: nothing older than lately proven, since a server may be closing a line it kept
// just as the next question goes on it, and whether that one was done would not be known (b11). It takes the line of a
// word that was asked right before it (freshMs) where that carried nothing else since, so that the word an action waits
// for and the action go on one line, one round trip each.
//
// Asked once more, on a line proven anew, is a question that only asks and whose line fell before a byte of its answer
// came, as Qt asks one again; never one that sends. A line that ended before its question went carried none of it, and
// the question waits for the next. A server, or a proxy before it, that ends its lines with every answer cannot be held
// to one: a question to that goes, once, on a line made anew to the very address that has just said what it is.
//
// On the thread of its owner, as its replies are.
class ServerLines final : public QObject {
    Q_OBJECT

public:
    // What a line's proof comes to: why nothing goes on that line, or nothing; and whether what answers there says that
    // it does what it is asked only to the machine it is named (a qKVM 0.4.0 or later: ServerClient, 8-F2).
    struct Judged {
        std::optional<OwnLineReply::Unsent> refused;
        bool acts = false;
    };
    // The proof's answer, or why there is none that can be read.
    using Judge = std::function<Judged(const base::Result<QByteArray>& answer)>;
    // Asked right before a question goes, with what its line's proof said (Judged::acts): why not, or nothing.
    using MayGo = std::function<std::optional<OwnLineReply::Unsent>(bool acts)>;

    static constexpr int mostAsking = 6;
    // How long a line may be idle here before it is let go of: well within what a qKVM keeps one (five seconds before
    // 0.5.0), and long enough that the wall's own looks go on one line.
    static constexpr int idleMs = 2000;
    // How lately a line has to have said what it is for what sends something to go on it.
    static constexpr int freshMs = 250;
    // How long a line may take to come about and to say what it is, the lookup of its server's name with it.
    static constexpr int provenWithinMs = 10'000;
    // How long after one address of a name the next is called, where the first has not let the call in by then.
    static constexpr int nextAddressAfterMs = 300;
    // Questions that began to wait for a line within this of each other hear together that nobody lets a call in
    // (notReached): their own calls would come to the same within a moment.
    static constexpr int togetherMs = 250;

    ServerLines(QUrl address, Judge judge, QObject* parent);
    ~ServerLines() override;
    ServerLines(const ServerLines&) = delete;
    ServerLines& operator=(const ServerLines&) = delete;
    ServerLines(ServerLines&&) = delete;
    ServerLines& operator=(ServerLines&&) = delete;

    // A question that only asks.
    OwnLineReply* get(const QNetworkRequest& request);
    // What answers at the address now, on a line made for it: its own answer is that line's proof.
    OwnLineReply* whatItIsNow(const QNetworkRequest& request);
    // One that sends something: `body`; or `bytes` of `from`, read as the line takes them, which has to outlast it.
    OwnLineReply* send(const QByteArray& method, const QNetworkRequest& request, const QByteArray& body);
    OwnLineReply* sendFrom(const QNetworkRequest& request, QIODevice& from, qint64 bytes);
    // Asked right before a question of these goes, on whichever line.
    void askFirst(const OwnLineReply* reply, MayGo mayGo);

    // Contact with the server was lost: no line that is there now is kept for another question.
    void letGoOfWhatIsKept();
    // How a name is looked up, where a test says how (on `context`'s thread, and not once that is gone); Windows' own
    // way where none does.
    using LookUp = std::function<void(const QString& name, QObject* context,
                                      std::function<void(const QList<QHostAddress>&)> heard)>;
    void lookUpBy(LookUp lookUp) { m_lookUp = std::move(lookUp); }
    // Another server was named. The questions that only ask, for whoever ends them; nothing more of them goes. What
    // sends something goes on to where it was sent (its owner says whether it still may: askFirst), and this ends by
    // itself with the last of it.
    QList<OwnLineReply*> leave();

private:
    class Call;
    struct Question {
        OwnLineReply* reply = nullptr;
        quint64 number = 0;
        bool sends = false;
        bool itself = false;      // whatItIsNow
        bool waits = true;        // for a line
        qint64 waitsSinceMs = 0;  // on m_clock
        bool provenAnew = false;  // it goes on a line proven from here on, and on none that is kept
        bool onOneProven = false; // it was handed a line just proven, its first question
        int endedUnderIt = 0;     // how many of those ended before it went
        bool acts = false;        // what its line's proof said
        quint64 keptAsOf = 0;     // m_keptAsOf when it was handed its line
        MayGo mayGo;
        QTimer* patience = nullptr; // the reply's: how long it may wait for a line
    };
    struct Kept {
        std::unique_ptr<DeviceLine> line;
        bool acts = false;
        bool carried = false; // a question went on it since its proof
        qint64 atMs = 0;      // when it was proven, or carried its last answer
    };

    OwnLineReply* made(const QByteArray& method, const QNetworkRequest& request, const QByteArray& body, bool sends,
                       bool itself, QIODevice* from, qint64 bytes);
    // Hands out the lines there are, and calls for those there are not: a turn later, once however often it is said.
    void serveSoon();
    void serve();
    Question* found(const OwnLineReply* reply);
    // A line for `question` out of those kept: none where there is none for it.
    std::optional<Kept> keptFor(const Question& question);
    void call(Question& question);
    // A call came to its end (server_lines.cpp).
    void proven(Call& call, std::unique_ptr<DeviceLine> line, const QHostAddress& at, bool acts);
    void letIn(Call& call, std::unique_ptr<DeviceLine> line);
    void refused(Call& call, OwnLineReply::Unsent why);
    void notReached(Call& call, QNetworkReply::NetworkError error, const QString& said);
    void endCall(Call& call);
    void hand(Question& question, std::unique_ptr<DeviceLine> line, const QHostAddress& at, bool acts);
    void over(OwnLineReply* reply);
    void keep(std::unique_ptr<DeviceLine> line, bool acts, bool carried);
    void letGoOfTheIdle();
    void endIfLeft();

    QUrl m_address;
    Judge m_judge;
    DeviceLine::Limits m_limits;
    LookUp m_lookUp;
    std::vector<Question> m_questions; // in the order they came
    std::vector<Kept> m_kept;          // the newest last
    std::vector<Call*> m_calls;        // this one's children
    QHostAddress m_reachedLast;        // the address of the name that let a call in last: called first
    QElapsedTimer m_clock;
    QTimer m_idle;
    QTimer m_serve;
    quint64 m_numbered = 0;
    quint64 m_keptAsOf = 0; // raised by letGoOfWhatIsKept
    bool m_left = false;
};

} // namespace qkvm::core
