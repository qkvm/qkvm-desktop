#pragma once

#include <memory>

#include <QHostAddress>
#include <QTcpServer>

// A server in the clear on this PC's loopback whose callers Windows lets in only once the server takes them: while it
// does not (QTcpServer::pauseAccepting, StandIn::holdCallers), a caller's call goes unanswered and the caller waits, as
// for a KVM that is slow to let a line in (one that is busy, or whose call was lost on the way), and once it does, the
// caller is let in. Over TLS a stand-in has that by itself (LateToLetIn); in the clear Windows lets every caller in at
// once by itself, unless the listening socket says that the program decides (Windows' SO_CONDITIONAL_ACCEPT). For a
// StandIn made on it. (Winsock's own names stay in held_in_the_clear.cpp: windows.h makes macros of words such as
// "far".)
// What its property "saysFirst" holds, where it holds anything, it says on every new line the moment Windows hands the
// line over, before anything else of this program's runs: a server that is no server of the kind asked for, or speaks
// first. Its caller is let in only by that taking, and whatever the caller's own threads do next, those words are
// there before it can ask anything. (Said by a StandIn as it took the line, they came behind Qt's making of its socket,
// and a caller asking from a thread of its own could ask first: the keys' line, since the review of the 0.2.1 round,
// L2.)
namespace qkvm::core::testing {

// Listening at 127.0.0.1, at a port Windows chooses; nothing where Windows would not have it so. Or at another IPv4
// address of this PC's loopback (127.0.0.2 and on), and at a port of the test's choosing (0: Windows'): while it takes
// nobody, a call there goes unanswered, as to an address that drops what is sent to it (Y3).
std::unique_ptr<QTcpServer> heldInTheClear(const QHostAddress& address = QHostAddress(QHostAddress::LocalHost),
                                           quint16 port = 0);

// How many callers a server made by heldInTheClear has said its "saysFirst" words to, counted once Windows says that
// the caller's end has all of them (SIO_TCP_INFO: all sent, none in flight; on loopback they can then be read from the
// caller's socket at once): 0 of any other server, and a caller whose end Windows did not say so of within a minute is
// not counted. From any thread. So whoever holds a caller's thread, as a case can (lines::aboutToGive), lets it go once
// its question could not have been first, with no wait of its own for them to be there (the outside re-check of
// 0.2.1, n1.7: the words were sent as the server took the line, and a caller on a thread of its own that asked in that
// moment asked first, and the case failed on a loaded PC; the second re-check, r2.7: and a fixed 20 ms after the
// count was the case's proof that they were there).
int saidFirstTo(const QTcpServer& server);

} // namespace qkvm::core::testing
