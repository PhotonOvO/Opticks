#pragma once
#include "FrontierVirtualTexture.h"
#include "FrontierQuota.h"
#include "../render/gpu_scene/FrontierPagePool.h"
#include "../render/renderer/RendererCapabilities.h"

namespace demo::host {

class FrontierTextureStream {
    using Pool=FrontierPagePool;
    using VT=FrontierVirtualTexture;
    struct Work {
        Pool::Owner owner;
        std::unique_ptr<rhi::CommandAllocator> allocator;
        std::unique_ptr<rhi::CommandBuffer> cmd;
        rhi::CommandBuffer& begin(rhi::Device&,rhi::QueueClass);
        void submit(rhi::SubmissionToken wait={});
    };
    struct Frame {
        Work upload,fence,read;
        rhi::BufferHandle staging{},readback{};
        uint64_t id{};
        bool sampled{};
        void wait() const;
    };
    static constexpr unsigned maxJobs=32;
    static constexpr uint32_t prefix=16;
    struct Histogram {uint32_t screen,ray,fine;};
    ISceneUpload& service;
    rhi::Device& device;
    VT& vt;
    std::unique_ptr<Pool> ownPool;
    Pool& pool;
    std::array<Frame,5> frames;
    std::array<std::vector<uint32_t>,2> slots;
    std::array<uint32_t,2> limits{};
    uint32_t occupied{};
    std::array<bool,2> rearranged{};
    std::vector<uint64_t> last;
    std::vector<uint32_t> loads;
    std::vector<bool> wanted;
    std::vector<std::array<uint64_t,5>> priorities;
    std::vector<uint32_t> requested,pending,seenScreen,seenRay,latest,removed;
    rhi::BufferHandle feedback{},zero{};
    uint64_t bytes{},frame{},processed{},version{1},requests{},hits{},misses{},revisits{};
    uint64_t transfers{},tableBytes{},evictions{},screen{},ray{},oversubscribed{},oldest{};
    uint32_t lastMiss{},lastHit{},lastPressure{},screenMiss{},rayMiss{};
    uint32_t rayFloor{},readFloor{},fineMiss{},fineHit{},congested{};
    std::vector<uint32_t> previousScreen;
    uint64_t fineMisses{},fineHits{};
    bool trace{};
    void release();
    Pool::Key key(uint32_t) const;
    void consume(Frame&);
    void schedule();
    void publish(Frame&,bool);
public:
    FrontierTextureStream(ISceneUpload&,VT&,Pool*);
    ~FrontierTextureStream();
    FrontierTextureStream(const FrontierTextureStream&)=delete;
    FrontierTextureStream& operator=(const FrontierTextureStream&)=delete;
    FrontierQuota::Demand usage() const;
    void budget(uint64_t bytes);
    bool begin(bool allowUpdates);
    void submitted(rhi::SubmissionToken,bool sampled);
    nlohmann::json metrics() const;
};
} // namespace demo::host
