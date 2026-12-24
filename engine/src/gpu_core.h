#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <qkvm/engine/gpu.h>

#include "d3d.h"
#include "decode_pool.h"
#include "ffmpeg.h"
#include "host_line.h"
#include "stills_gate.h"

namespace qkvm::engine {

// Whatever is made from the device, and so has to be let go and made again when the device was
// lost. Both are called on the thread that recovers, with the device's lock held.
class DeviceDependent {
public:
    virtual void dropDeviceObjects() = 0;
    virtual void makeDeviceObjects() = 0;

protected:
    ~DeviceDependent() = default;
};

// A stream as the Gpu needs to know it: something that may hold a decoder on the card.
class CardDecoderHolder {
public:
    // Lets go of the decoder on the card and of every picture it made, waiting for a decode that is
    // under way. Called without the device's lock held.
    virtual void dropCardDecoder() = 0;

protected:
    ~CardDecoderHolder() = default;
};

// The Gpu as the engine's own files see it.
//
// Three locks, and the order they are taken in:
//
//   the streams' list  ->  a stream's decoding  ->  the device
//
// * The device's lock guards the immediate context and everything that draws: scenes, surfaces,
//   canvases keep their drawing state under it. FFmpeg takes it around its own calls into the
//   context, from the decoding threads. It is recursive because FFmpeg asks for that.
// * A stream's decoding lock is held by whoever decodes for that stream, and is never asked for
//   while the device's lock is held.
// * The streams' list is held while the list changes and while a recovery walks it, and is never
//   asked for while one of the other two is held.
// * A stream's screen (Codec::Rgb: the server's screen as it stands, in this program's memory) has a
//   lock of its own, held while a packet is applied to it on a decoding thread and while what changed
//   is copied to the card. The drawing, which holds the device's lock, only tries it, and draws the
//   screen as it was where a packet is being applied; no other lock is asked for while it is held.
// * The stills' line (StillsGate: how many card stills that are key frames are decoded at once) has a lock of its
//   own, asked for after the device's, a stream's decoding and a stream's inbox where those are held, and the pool's
//   is asked for while it is held (a stream is woken under it); no other.
// * A scene's line to its host (HostLine) has a lock of its own, asked for with any of the others held; none is asked
//   for while it is held, and it is not held while the host is told.
//
// What ends when: a scene waits for nothing its streams decode. Each goes to the pool, which ends it once its decoding
// is over (SceneCore, DecodePool::retire), and tells the scene's host nothing more (HostLine::cut). So a stream
// outlives its scene, and never this: its end joins the pool's threads before anything else of it goes. The Gpu that a
// window holds is a door to this (gpu_door.cpp): where a stream is still being decoded as the window lets go of it,
// this ends on a thread that is there for that (Endings), and nobody else waits for it.
class GpuCore final : public Gpu {
public:
    explicit GpuCore(const Options& options);
    ~GpuCore() override;

    // Makes the device. Once, right after the constructor.
    base::Result<void> start();

    std::string adapterName() const override;
    bool decodesH264() const override;
    void setDecoding(DecodingChoice decoding) override;
    DecodingChoice decoding() const override;
    void* nativeDevice() const override;
    void* nativeContext() const override;
    std::unique_ptr<Scene> makeScene(Host host) override;
    base::Result<std::unique_ptr<Surface>> makeSurface(void* window) override;
    base::Result<std::unique_ptr<Canvas>> makeCanvas(SizePx size) override;
    Memory memory() const override;
    void loseDevice() override;
    void failTextures(int count) override { m_texturesToFail.store(count, std::memory_order_release); }
    // Whether the texture about to be made is one a test said is not to be (failTextures). Any thread.
    bool textureFails() noexcept
    {
        int left = m_texturesToFail.load(std::memory_order_acquire);
        while (left > 0 && !m_texturesToFail.compare_exchange_weak(left, left - 1, std::memory_order_acq_rel)) {
        }
        return left > 0;
    }
    void slowApplying(int ms) override { m_applyingMs.store(ms, std::memory_order_release); }
    int applyingMs() const noexcept { return m_applyingMs.load(std::memory_order_acquire); }
    int applyingHeld() const override { return m_applyingHeld.load(std::memory_order_acquire); }
    std::uint64_t packetsTaken() const override { return m_packetsTaken.load(std::memory_order_relaxed); }
    // On the decoding thread, as a stream takes up a packet, its decoding in hand (packetsTaken, Options::packetTaken).
    void notePacketTaken()
    {
        m_packetsTaken.fetch_add(1, std::memory_order_relaxed);
        if (m_options.packetTaken) {
            m_options.packetTaken();
        }
    }
    // What was let go of on this device is gone after this, a window's chain of buffers above all, though the device
    // itself still has to stay (gpu_door.cpp). On the drawing thread, or where nothing draws any more.
    void forgetWhatWasLetGo();
    int streams() const override { return m_streams.load(std::memory_order_acquire); }
    // A stream, for as long as it is there with all it holds: its first member (streams).
    class CountedStream {
    public:
        explicit CountedStream(GpuCore& gpu) noexcept : m_gpu(gpu) { ++m_gpu.m_streams; }
        ~CountedStream() { --m_gpu.m_streams; }
        CountedStream(const CountedStream&) = delete;
        CountedStream& operator=(const CountedStream&) = delete;

    private:
        GpuCore& m_gpu;
    };
    // On the decoding thread, as a packet is applied (slowApplying: tests only): holds it up to `ms`, or until a test
    // asks for 0 meanwhile. No lock is asked for.
    void holdApplying(int ms);
    std::uint64_t timesRecovered() const override;
    Stills stillsSeen() override;
    std::vector<std::string> objections() override;

    std::recursive_mutex& lock() noexcept { return m_lock; }
    // With the device's lock held. Null while the device is gone.
    ID3D11Device* device() const noexcept { return m_device.Get(); }
    ID3D11DeviceContext* context() const noexcept { return m_context.Get(); }
    IDXGIFactory2* factory() const noexcept { return m_factory.Get(); }
    bool tearingAllowed() const noexcept { return m_tearingAllowed; }

    // A new reference to FFmpeg's view of the device, for a decoder on the card; null when the
    // device is gone or cannot decode. Takes the device's lock itself.
    BufferPtr decodingDevice();

    // Any thread: a call has said the device is gone.
    void noteLost() noexcept { m_lost.store(true, std::memory_order_release); }
    bool lost() const noexcept { return m_lost.load(std::memory_order_acquire); }
    // On a drawing thread, without the device's lock held, before it draws: makes the device anew
    // when it was lost. False while there is no device to draw with.
    bool ready();

    void attach(DeviceDependent* dependent);
    void detach(DeviceDependent* dependent);
    void attach(CardDecoderHolder* holder);
    void detach(CardDecoderHolder* holder);
    void attach(HostLine* host);
    void detach(HostLine* host);

    DecodePool& decodePool() noexcept { return m_pool; }
    // Where a card still that is a key frame is handed in to the pool (Options::stillsAtOnce).
    StillsGate& stillsGate() noexcept { return m_stills; }
    DecodingChoice decodingChoice() const noexcept
    {
        return static_cast<DecodingChoice>(m_decoding.load(std::memory_order_acquire));
    }
    // How often the choice of decoding was changed: a stream that sees another number looks at
    // how it should be decoded now (StreamCore::run).
    std::uint64_t decodingChanges() const noexcept { return m_decodingChanges.load(std::memory_order_acquire); }

    // How many decoders on the card there are, and whether one more may be made.
    bool takeCardDecoder() noexcept;
    // Whether a decoder on the card could be made just now: the device decodes H.264 itself and
    // not every decoder it may have is taken. Any thread; what it says may be untrue a moment later.
    bool mayMakeCardDecoder() const noexcept;
    void giveBackCardDecoder() noexcept;

private:
    base::Result<void> makeDevice();
    void dropDevice();
    void tell(Fault fault);

    const Options m_options;
    DecodePool m_pool;
    StillsGate m_stills;

    mutable std::recursive_mutex m_lock;
    ComPtr<IDXGIFactory2> m_factory;
    ComPtr<IDXGIAdapter1> m_adapter;
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    BufferPtr m_decodingDevice;
    std::string m_adapterName;
    // (Set as the device is made, with the lock held; read without it.)
    std::atomic<bool> m_decodesH264{false};
    bool m_tearingAllowed = false;
    std::vector<DeviceDependent*> m_dependents;
    std::vector<HostLine*> m_hosts;

    std::mutex m_holdersLock;
    std::vector<CardDecoderHolder*> m_holders;

    std::atomic<bool> m_lost{false};
    std::atomic<std::uint64_t> m_recovered{0};
    std::atomic<int> m_cardDecoders{0};
    std::atomic<int> m_decoding;
    std::atomic<std::uint64_t> m_decodingChanges{0};
    std::atomic<int> m_texturesToFail{0};
    std::atomic<int> m_applyingMs{0};
    std::atomic<int> m_applyingHeld{0};
    std::atomic<std::uint64_t> m_packetsTaken{0};
    std::atomic<int> m_streams{0};
};

} // namespace qkvm::engine
