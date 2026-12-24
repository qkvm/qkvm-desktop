#include <memory>
#include <utility>

#include <qkvm/engine/gpu.h>
#include <qkvm/engine/scene.h>

#include "endings.h"
#include "gpu_core.h"

namespace qkvm::engine {

namespace {

// The Gpu that whoever made it holds: a door to the device and all that goes with it (GpuCore), which it owns. It is
// there for its own end. A picture may still be being decoded then, by a stream whose scene has ended, and a decoder's
// call cannot be stopped partway; the stream needs the whole of the GpuCore until it is over. The interface thread,
// which ends a window and its Gpu, does not wait for that (9-C1): the GpuCore goes to Endings, and ends there.
class GpuDoor final : public Gpu {
public:
    explicit GpuDoor(std::unique_ptr<GpuCore> core) : m_core(std::move(core)) {}
    ~GpuDoor() override
    {
        if (m_core->decodePool().close()) {
            return; // nothing is being decoded: the device ends here and now, with this
        }
        m_core->forgetWhatWasLetGo();
        Endings::ofTheProgram().end(std::move(m_core));
    }
    GpuDoor(const GpuDoor&) = delete;
    GpuDoor& operator=(const GpuDoor&) = delete;

    std::string adapterName() const override { return m_core->adapterName(); }
    bool decodesH264() const override { return m_core->decodesH264(); }
    void setDecoding(DecodingChoice decoding) override { m_core->setDecoding(decoding); }
    DecodingChoice decoding() const override { return m_core->decoding(); }
    void* nativeDevice() const override { return m_core->nativeDevice(); }
    void* nativeContext() const override { return m_core->nativeContext(); }
    std::unique_ptr<Scene> makeScene(Host host) override { return m_core->makeScene(std::move(host)); }
    base::Result<std::unique_ptr<Surface>> makeSurface(void* window) override { return m_core->makeSurface(window); }
    base::Result<std::unique_ptr<Canvas>> makeCanvas(SizePx size) override { return m_core->makeCanvas(size); }
    Memory memory() const override { return m_core->memory(); }
    void loseDevice() override { m_core->loseDevice(); }
    void failTextures(int count) override { m_core->failTextures(count); }
    void slowApplying(int ms) override { m_core->slowApplying(ms); }
    int applyingHeld() const override { return m_core->applyingHeld(); }
    std::uint64_t packetsTaken() const override { return m_core->packetsTaken(); }
    int streams() const override { return m_core->streams(); }
    std::uint64_t timesRecovered() const override { return m_core->timesRecovered(); }
    Stills stillsSeen() override { return m_core->stillsSeen(); }
    std::vector<std::string> objections() override { return m_core->objections(); }

private:
    std::unique_ptr<GpuCore> m_core;
};

} // namespace

base::Result<std::unique_ptr<Gpu>> Gpu::create(const Options& options)
{
    // (First: what is made before the first device goes after the last.)
    static_cast<void>(Endings::ofTheProgram());
    auto core = std::make_unique<GpuCore>(options);
    if (base::Result<void> started = core->start(); !started) {
        return started.error();
    }
    return std::unique_ptr<Gpu>(std::make_unique<GpuDoor>(std::move(core)));
}

int Gpu::endingsUnderWay() noexcept
{
    return Endings::ofTheProgram().underWay();
}

} // namespace qkvm::engine
