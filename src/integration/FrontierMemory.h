#pragma once
#include "../rhi/RHIDevice.h"
#include <json.hpp>
#include <array>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace demo::host {

// One observer for one live render session. The observer sees actual
// committed resources, including overlap during compaction and replacement.
// Imports, bindless aliases and texture views do not own backing storage.
class FrontierMemory final : private rhi::AllocationObserver {
public:
    enum Group : uint32_t {
        geometry, texture, blas, tlas, scratch, sceneTables, history, queue,
        signals, traversal, uploads, feedback, other, groupCount
    };
    struct Cost {
        uint64_t requested{}, physical{}, retiring{}, peak{}, count{};
    };
    struct Snapshot {
        std::array<Cost, groupCount> groups{};
        Cost total;
        uint64_t failures{}, device{}, devicePeak{}, allocations{}, releases{};
    };
    explicit FrontierMemory(rhi::Device&);
    ~FrontierMemory();
    FrontierMemory(const FrontierMemory&)=delete;
    FrontierMemory& operator=(const FrontierMemory&)=delete;
    Snapshot sample();
    static nlohmann::json report(const Snapshot&);

private:
    rhi::Device& device;
    rhi::AllocationObserver* previous{};
    struct Record {
        Group group{};
        uint64_t requested{}, physical{};
        bool retiring{};
    };
    std::mutex mutex;
    std::unordered_map<const void*, Record> records;
    Snapshot state;
    static Group classify(Kind, std::string_view);
    void allocated(const void*,Kind,const char*,uint64_t,uint64_t) noexcept override;
    void retiring(const void*) noexcept override;
    void released(const void*) noexcept override;
};
} // namespace demo::host
