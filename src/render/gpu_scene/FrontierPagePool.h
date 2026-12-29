#pragma once
#include "../../rhi/RHIDevice.h"
#include <atomic>
#include <compare>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace demo {

// Render-thread interface. Only Read runs on the IO workers. A new version
// becomes visible after its own submission, without hiding the older one.
class FrontierPagePool {
public:
    enum class Kind : uint32_t { geometry, texture, blas, tlas };
    struct Name {
        Kind kind{};
        uint64_t id{};
        auto operator<=>(const Name&) const=default;
    };
    struct Key {
        Name name;
        uint64_t scene{};
        uint32_t version{};
        auto operator<=>(const Key&) const=default;
    };
    enum class Stage { absent, queued, reading, ready, uploading, published, failed, cancelled };
    struct Config {
        uint32_t bytes{},batchBytes{1u<<20},lanes{3},workers{2};
        uint64_t readyBytes{8u<<20};
        // Optional fixed stride for evictable geometry. Never applied to
        // the contiguous proxy and deformable prefix, images, or AS.
        uint32_t detailStride{};
    };
    struct Owner {
        rhi::Queue* queue{};
        rhi::SubmissionToken token{};
        bool complete() const;
        void wait() const;
    };
    struct Mapping {
        Key key{};
        uint64_t serial{},bytes{};
        uint32_t offset{};
        bool pinned{};
        rhi::AccelerationStructureHandle acceleration{};
    };
    // Native objects use the same publication and retirement protocol. The
    // first lease protects the object, the second only the build inputs.
    struct Native {
        Owner producer;
        rhi::AccelerationStructureHandle handle{};
        std::shared_ptr<void> object,temporary;
    };
    // Fixed 64-byte GPU ABI. Invalid rows carry a name and scene, with
    // flags bit zero clear. No pointer or CPU object handle crosses the ABI.
    struct alignas(16) Row {
        uint64_t id{},scene{},serial{},bytes{};
        uint32_t kind{},version{},offset{},flags{};
        uint64_t accelerationId{},reserved{};
    };
    static_assert(sizeof(Row)==64);
    struct View {
        uint64_t epoch{};
        rhi::BufferHandle table{};
        uint32_t count{};
        explicit operator bool() const {return epoch!=0;}
    };
    struct Stats {
        uint64_t requests{},coalesced{},reads{},failed{},cancelled{},stale{},retries{};
        uint64_t copies{},uploaded{},submitted{},published{},evicted{},pressure{};
        uint64_t usedBytes{},residentBytes{},stagedBytes{},nativeBytes{},peakBytes{};
        uint64_t tableBytes{},retiringBytes{},retiredFrames{},tablePressure{};
        uint32_t pending{},resident{},frames{},pendingGeometry{};
    };
    // Buffers are read into private staging ranges. AS ownership is supplied
    // by a native builder and follows the builder's real completion token.
    using Data=std::vector<std::byte>;
    using Read=std::function<Data(const std::atomic_bool& cancelled)>;
    using Build=std::function<Native()>;

    FrontierPagePool(rhi::Device&,Config);
    ~FrontierPagePool();
    FrontierPagePool(const FrontierPagePool&)=delete;
    FrontierPagePool& operator=(const FrontierPagePool&)=delete;

    uint64_t scene() const;
    uint64_t newScene();
    bool request(Key,uint32_t priority,uint32_t bytes,Read,bool pinned=false,
                 uint32_t home=UINT32_MAX);
    // Atlas clients coalesce decoded tiles into a single RHI image upload.
    // The ready span lives until cancellation or publication on this thread.
    bool requestImage(Key,uint32_t priority,uint32_t bytes,Read);
    std::span<const std::byte> texels(Key) const;
    void submittedImage(Key,uint32_t slot,Owner);
    bool build(Key,uint32_t priority,uint64_t bytes,Build,bool pinned=false);
    bool cancel(Key);
    bool evict(Key);
    void pump(uint32_t maxJobs=UINT32_MAX);
    Stage status(Key) const;
    std::string error(Key) const;
    std::optional<Mapping> find(Name) const;
    // Empty means all table slots have readers. Never wait on a frame
    // inside begin(), pump(), eviction, or publication.
    View begin(std::span<const Name>);
    std::optional<Mapping> row(View,uint32_t index) const;
    void submitted(View,std::span<const Owner>);
    void discard(View);
    Stats stats() const;
    rhi::BufferHandle arena() const;
    uint32_t capacity() const;
    uint32_t detailStride() const;
    static uint32_t aligned(uint32_t bytes);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace demo
