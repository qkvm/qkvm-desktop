#include "rtc_sdp.h"
#include "rtc_seam.h"
#include <qkvm/base/clock.h>
#include <qkvm/core/picture_box.h>
#include <qkvm/core/video_diagnostics.h>
#include <qkvm/core/webrtc_receiver.h>

#include <QMetaObject>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <rtc/rtc.h>
#include <utility>

using namespace Qt::StringLiterals;
namespace qkvm::core {
namespace {
constexpr int largestSdp = 64 * 1024;
constexpr qsizetype largestCandidate = 2048;
// A Comet's own pace: a key frame asked for twice a second at most, as before the box (M6 2b).
constexpr PictureBox::Pace cometPace{8, 500};
// The test seam picturesMadeWhole.
std::atomic<quint64> madeWhole{0};
// The test seam packetsCame: one relaxed add per packet, beside the lock and the clock the packet takes anyway.
std::atomic<quint64> packetsHanded{0};
// The test seam keyRequestsSent: one relaxed add where the library is asked, a request that is sent and not only
// decided.
std::atomic<quint64> keyRequestsMade{0};
// The test seam keyFrameAsks: how many asks were decided, and the moments of the last 64, under a lock of the seam's
// own. Each receiver has a mailbox lock of its own, and two receivers' library threads may decide at once: a count read
// and stored again in two steps lost one of them and wrote one slot twice (the review of 0.2.1). Taken
// last, inside a mailbox lock, and nothing else is asked for while it is held; through Held, as every lock of this file
// (M-D4: no call into the library is made under it).
std::mutex keyAsksLock;
quint64 keyAsks = 0;
std::array<qint64, 64> keyAskedAtUs{};
void askDecided(qint64 nowUs)
{
    const rtcseam::Held lock(keyAsksLock);
    keyAskedAtUs[keyAsks % keyAskedAtUs.size()] = nowUs;
    ++keyAsks;
}
} // namespace

using rtcseam::Held;
using rtcseam::intoLibrary;

namespace {
// The one place the far end is asked for a key frame (with no mailbox lock held, M-D4).
void askTheFarEnd(int track)
{
    intoLibrary();
    if (rtcIsOpen(track)) {
        keyRequestsMade.fetch_add(1, std::memory_order_relaxed);
        intoLibrary();
        rtcRequestKeyframe(track);
    }
}
} // namespace

struct WebRtcReceiver::Mailbox {
    std::mutex mutex;
    WebRtcReceiver* target = nullptr; // read only while mutex is held; cleared before QObject destruction
    PictureBox pictures{96, cometPace};
    QByteArray answer;
    QString error;
    bool posted = false;
    bool wantKey = false;
    int track = -1;

    using Known = rtcseam::Registry<Mailbox>;
    void post()
    {
        if (target != nullptr && !posted) {
            posted = true;
            QMetaObject::invokeMethod(target, &WebRtcReceiver::drain, Qt::QueuedConnection);
        }
    }
    static void state(int id, rtcState state, void*)
    {
        VideoDiagnostics::record("rtc_state", {{"peer", id}, {"state", static_cast<int>(state)}});
        if (state != RTC_FAILED && state != RTC_DISCONNECTED && state != RTC_CLOSED) {
            return;
        }
        if (const auto box = Known::find(id)) {
            const Held lock(box->mutex);
            if (box->target != nullptr) {
                box->error = u"The native video connection was lost."_s;
                box->post();
            }
        }
    }
    static void gathered(int id, rtcGatheringState state, void*)
    {
        VideoDiagnostics::record("rtc_gathering", {{"peer", id}, {"state", static_cast<int>(state)}});
        if (state != RTC_GATHERING_COMPLETE) {
            return;
        }
        if (const auto box = Known::find(id)) {
            {
                const Held lock(box->mutex);
                if (box->target == nullptr) {
                    return;
                }
            }
            // The answer is asked of the library with no mailbox lock held (M-D4), and handed in under it.
            QByteArray answer;
            QString error;
            intoLibrary();
            const int length = rtcGetLocalDescription(id, nullptr, 0);
            if (length <= 0 || length > largestSdp) {
                error = u"The native video answer is invalid."_s;
            } else {
                answer = QByteArray(length, '\0');
                intoLibrary();
                if (rtcGetLocalDescription(id, answer.data(), length) < 0) {
                    error = u"The native video answer could not be made."_s;
                } else {
                    answer.truncate(length - 1);
                }
            }
            const Held lock(box->mutex);
            if (box->target == nullptr) {
                return;
            }
            if (!error.isEmpty()) {
                box->error = error;
            } else {
                box->answer = std::move(answer);
            }
            box->post();
        }
    }
    static void message(int id, const char* bytes, int length, void*)
    {
        if (const auto box = Known::find(id)) {
            // Stamped as it came, on the library's thread: a picture it makes whole arrived now (2a).
            const qint64 now = base::steadyNowUs();
            const Held lock(box->mutex);
            if (box->target == nullptr) {
                return;
            }
            packetsHanded.fetch_add(1, std::memory_order_relaxed);
            // (What is no packet, a text or larger than the library's own largest, is a loss.)
            const QByteArrayView rtp = length > 0 && length <= 65536 ? QByteArrayView(bytes, length) : QByteArrayView();
            const quint64 wholeBefore = box->pictures.counts().whole;
            const bool waiting = box->pictures.packet(rtp, now);
            if (box->pictures.lostAndAsks(now)) {
                box->wantKey = true;
                askDecided(now);
            }
            if (waiting || box->wantKey) {
                box->post();
            }
            // (After the drain is asked for: whoever sees the count of one kept knows its drain waits for the interface
            // thread. The test seam picturesMadeWhole.)
            madeWhole.fetch_add(box->pictures.counts().whole - wholeBefore, std::memory_order_release);
        }
    }
};

WebRtcReceiver::WebRtcReceiver(Setup setup, QObject* parent) : QObject(parent), m_setup(std::move(setup))
{
    m_wishWaits.setSingleShot(true);
    connect(&m_wishWaits, &QTimer::timeout, this, &WebRtcReceiver::askAWishThatWaits);
}
WebRtcReceiver::~WebRtcReceiver()
{
    close();
}
bool WebRtcReceiver::supports(const QByteArray& sdp)
{
    return chooseVideo(sdp).has_value();
}

bool WebRtcReceiver::offer(const QByteArray& sdp)
{
    // One offer a receiver (the header says why).
    if (m_peer >= 0 || m_offered) {
        return false;
    }
    m_offered = true;
    // Its own addresses are taken out of it and go the way every address of the far end's goes, after it
    // (judged and counted, as a JetKVM's: 852bf06). The library would take those inside a description
    // straight, beyond any count, and look up the names among them.
    const WithoutAddresses parts = withoutAddresses(sdp);
    const auto chosen = chooseVideo(parts.rest);
    if (!chosen) {
        VideoDiagnostics::record("rtc_offer_rejected", {{"bytes", sdp.size()},
                                                        {"has_h264", sdp.contains("H264/90000")},
                                                        {"has_mode1", sdp.contains("packetization-mode=1")},
                                                        {"has_video", sdp.contains("m=video ")},
                                                        {"has_fingerprint", sdp.contains("a=fingerprint:sha-256 ")}});
        return false;
    }
    VideoDiagnostics::record("rtc_offer_selected", {{"payload", chosen->payload}});
    m_mailbox = std::make_shared<Mailbox>();
    m_mailbox->target = this;
    m_mailbox->pictures = PictureBox(chosen->payload, cometPace);
    if (!chosen->sps.isEmpty()) {
        m_mailbox->pictures.parameters(chosen->sps, chosen->pps);
    }
    rtcConfiguration config{};
    config.disableAutoNegotiation = true;
    config.forceMediaTransport = true;
    config.maxMessageSize = 65536;
    // No public STUN/TURN servers or credentials. Device candidates are learned through
    // the authenticated signaling connection; DTLS fingerprint verification stays enabled.
    intoLibrary();
    m_peer = rtcCreatePeerConnection(&config);
    if (m_peer < 0) {
        close();
        return false;
    }
    Mailbox::Known::remember(m_peer, m_mailbox);
    // (Each call into the library on a line of its own, said to the seam first: test_review_guards.ps1
    // holds every one in this file to that.)
    intoLibrary();
    rtcSetStateChangeCallback(m_peer, &Mailbox::state);
    intoLibrary();
    rtcSetGatheringStateChangeCallback(m_peer, &Mailbox::gathered);
    intoLibrary();
    rtcSetTrackCallback(m_peer, [](int, int track, void*) {
        intoLibrary();
        rtcDeleteTrack(track);
    });
    intoLibrary();
    rtcSetDataChannelCallback(m_peer, [](int, int channel, void*) {
        intoLibrary();
        rtcDeleteDataChannel(channel);
    });
    const QByteArray trackSdp = "m=video 9 UDP/TLS/RTP/SAVPF " + QByteArray::number(chosen->payload) +
                                "\r\na=mid:" + chosen->mid +
                                "\r\na=recvonly\r\na=rtcp-mux\r\na=rtpmap:" + QByteArray::number(chosen->payload) +
                                " H264/90000\r\na=fmtp:" + QByteArray::number(chosen->payload) + " " + chosen->format +
                                "\r\na=rtcp-fb:" + QByteArray::number(chosen->payload) + " nack pli\r\n";
    intoLibrary();
    m_track = rtcAddTrack(m_peer, trackSdp.constData());
    if (m_track < 0) {
        close();
        return false;
    }
    m_mailbox->track = m_track;
    Mailbox::Known::remember(m_track, m_mailbox);
    intoLibrary();
    bool ready = rtcChainRtcpReceivingSession(m_track) >= 0;
    intoLibrary();
    ready = ready && rtcSetMessageCallback(m_track, &Mailbox::message) >= 0;
    intoLibrary();
    ready = ready && rtcSetRemoteDescription(m_peer, parts.rest.constData(), "offer") >= 0;
    // (Where the library adds a description's own, after it and before the answer.)
    for (qsizetype each = 0; ready && each < parts.candidates.size(); ++each) {
        candidate(parts.candidates[each]);
    }
    intoLibrary();
    ready = ready && rtcSetLocalDescription(m_peer, "answer") >= 0;
    if (!ready) {
        close();
        return false;
    }
    return true;
}

bool WebRtcReceiver::candidate(const QByteArray& candidate)
{
    if (m_peer < 0) {
        return false;
    }
    // Every address said counts toward the most said, taken or refused, before anything of it is read: past it, none
    // is read at all, and that is said once (F1 of the outside security review of 0.4.0).
    if (m_received >= m_setup.mostReceived) {
        ++m_refused.candidates;
        if (m_refused.candidatesPastBudget++ == 0) {
            VideoDiagnostics::record("rtc_addresses_past_budget", {{"most", m_setup.mostReceived}});
        }
        return false;
    }
    ++m_received;
    // Judged by its own text first, and this PC's own addresses read only for one that would be taken, as they are now
    // each time (rtc_sdp.h, judgeFarAddress: F2 of the outside security review of 0.4.0, F13 of the outside code
    // review of 0.4.0). (Only those taken count toward the most taken: before, every one that came did, a refused
    // one among them.)
    const bool fit = candidate.size() <= largestCandidate && !candidate.contains('\0');
    const FarAddress far = fit ? judgeFarAddress(candidate, m_setup.loopbackAllowed,
                                                 m_candidates < m_setup.mostCandidates, m_setup.ownAddresses)
                               : FarAddress{};
    const AddressFault fault = far.judged.fault;
    if (fault != AddressFault::None || far.beyond) {
        ++m_refused.candidates;
        m_refused.malformedCandidates += fault == AddressFault::Malformed ? 1 : 0;
        m_refused.candidatesNotUdp += fault == AddressFault::NotUdp ? 1 : 0;
        m_refused.namedCandidates += fault == AddressFault::Named ? 1 : 0;
        m_refused.unreachableCandidates += fault == AddressFault::Unreachable ? 1 : 0;
        m_refused.candidatesBeyond += far.beyond ? 1 : 0;
        return false;
    }
    ++m_candidates;
    // As it was judged, made anew, and with no mid: the library takes the bundle's (Janus's is not trusted).
    intoLibrary();
    return rtcAddRemoteCandidate(m_peer, far.judged.candidate.constData(), nullptr) >= 0;
}

void WebRtcReceiver::requestKey()
{
    if (m_track < 0 || !m_mailbox) {
        return;
    }
    // A window's wish (design 3.2, M2): asked at the box's pace, and nothing it holds or is putting
    // together is thrown away for it, so that on a shared connection the other windows go on.
    bool ask = false;
    qint64 leftUs = 0;
    {
        const Held lock(m_mailbox->mutex);
        const qint64 now = base::steadyNowUs();
        ask = m_mailbox->pictures.mayAsk(now);
        leftUs = ask ? 0 : m_mailbox->pictures.paceLeftUs(now);
        if (ask) {
            askDecided(now);
            // (What the library's thread decided and the drain has not sent yet goes with this one: two asks a few
            // microseconds apart are one too many for the far end. Outside re-check of 0.2.1, 5.2.)
            m_mailbox->wantKey = false;
        }
    }
    if (!ask) {
        // Kept by the box, and asked at the next packet once the pace has passed; and by a timer then,
        // where no packet comes (a screen that stands still: 2c, the second reading).
        if (!m_wishWaits.isActive()) {
            m_wishWaits.start(static_cast<int>(leftUs / 1000) + 1);
        }
        return;
    }
    // Asked of the library with no mailbox lock held (M-D4).
    askTheFarEnd(m_track);
}

quint64 WebRtcReceiver::picturesLetGo() const
{
    // As it stands, not as of the last drain (2c, the second reading); once closed, as it was then.
    if (m_mailbox) {
        const Held lock(m_mailbox->mutex);
        return m_mailbox->pictures.counts().letGoBehind;
    }
    return m_letGo;
}

void WebRtcReceiver::askAWishThatWaits()
{
    if (m_track < 0 || !m_mailbox) {
        return;
    }
    bool ask = false;
    qint64 leftUs = 0;
    {
        const Held lock(m_mailbox->mutex);
        const qint64 now = base::steadyNowUs();
        ask = m_mailbox->pictures.wishAsks(now);
        leftUs = ask ? 0 : m_mailbox->pictures.paceLeftUs(now);
        if (ask) {
            askDecided(now);
            m_mailbox->wantKey = false; // (As requestKey does.)
        }
    }
    if (!ask) {
        // Not yet (a loss asked meanwhile), or answered already (a key frame came, or a packet asked it).
        if (leftUs > 0) {
            m_wishWaits.start(static_cast<int>(leftUs / 1000) + 1);
        }
        return;
    }
    askTheFarEnd(m_track);
}

int WebRtcReceiver::libraryCallsUnderOwnLock()
{
    return rtcseam::callsUnderOwnLock();
}

quint64 WebRtcReceiver::picturesMadeWhole()
{
    return madeWhole.load(std::memory_order_acquire);
}

quint64 WebRtcReceiver::packetsCame()
{
    return packetsHanded.load(std::memory_order_acquire);
}

quint64 WebRtcReceiver::keyRequestsSent()
{
    return keyRequestsMade.load(std::memory_order_acquire);
}

WebRtcReceiver::KeyFrameAsks WebRtcReceiver::keyFrameAsks()
{
    // (Under the seam's lock, so that the count and the moments go together.)
    const Held lock(keyAsksLock);
    KeyFrameAsks said;
    said.count = keyAsks;
    const quint64 kept = std::min<quint64>(said.count, keyAskedAtUs.size());
    for (quint64 at = said.count - kept; at < said.count; ++at) {
        said.atUs.append(keyAskedAtUs[at % keyAskedAtUs.size()]);
    }
    return said;
}

QByteArray WebRtcReceiver::remoteDescription() const
{
    if (m_peer < 0) {
        return {};
    }
    intoLibrary();
    const int length = rtcGetRemoteDescription(m_peer, nullptr, 0);
    if (length <= 0 || length > 4 * largestSdp) {
        return {};
    }
    QByteArray sdp(length, '\0');
    intoLibrary();
    if (rtcGetRemoteDescription(m_peer, sdp.data(), length) < 0) {
        return {};
    }
    sdp.truncate(length - 1);
    return sdp;
}

void WebRtcReceiver::drain()
{
    if (!m_mailbox) {
        return;
    }
    QList<PictureBox::Picture> pictures;
    QByteArray answer;
    QString error;
    bool wantKey = false;
    PictureBox::Counts counts;
    {
        const Held lock(m_mailbox->mutex);
        m_mailbox->posted = false;
        pictures = m_mailbox->pictures.take();
        answer = std::exchange(m_mailbox->answer, {});
        error = std::exchange(m_mailbox->error, {});
        wantKey = std::exchange(m_mailbox->wantKey, false);
        if (wantKey) {
            // (Asked of the far end now, below: the pace counts from here, not from the decision on the library's
            // thread, which a stall of this one may have held back. Outside review of 0.2.1, 5.2.)
            m_mailbox->pictures.askWentAt(base::steadyNowUs());
        }
        counts = m_mailbox->pictures.counts();
    }
    // What the box let go is said here, with no lock of ours held (nothing that writes may stall the
    // library's thread), and to whoever shows the machine (picturesLetGo).
    if (counts.letGoBehind != m_letGo) {
        m_letGo = counts.letGoBehind;
        VideoDiagnostics::record("rtc_let_go", {{"pictures", static_cast<qint64>(counts.letGoBehind)},
                                                {"runs", static_cast<qint64>(counts.runsLost)},
                                                {"key_asks", static_cast<qint64>(counts.keyAsks)}});
    }
    if (!error.isEmpty()) {
        emit failed(error);
        return;
    }
    if (wantKey && m_track >= 0) {
        askTheFarEnd(m_track);
    }
    if (!answer.isEmpty()) {
        emit answerReady(answer);
    }
    for (const PictureBox::Picture& picture : pictures) {
        if (!m_mailbox) {
            break;
        }
        emit pictureCame(picture.bytes, picture.key, picture.arrivedUs);
    }
}

void WebRtcReceiver::close()
{
    m_wishWaits.stop();
    if (m_mailbox) {
        const Held lock(m_mailbox->mutex);
        m_mailbox->target = nullptr;
        m_letGo = m_mailbox->pictures.counts().letGoBehind;
    }
    if (m_track >= 0) {
        Mailbox::Known::forget(m_track);
        intoLibrary();
        rtcDeleteTrack(std::exchange(m_track, -1));
    }
    if (m_peer >= 0) {
        Mailbox::Known::forget(m_peer);
        intoLibrary();
        rtcDeletePeerConnection(std::exchange(m_peer, -1));
    }
    m_mailbox.reset();
}
} // namespace qkvm::core
