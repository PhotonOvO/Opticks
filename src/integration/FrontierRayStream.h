#pragma once
#include "FrontierMotion.h"
#include "FrontierQuota.h"
#include "../render/renderer/RendererCapabilities.h"
#include <json.hpp>

namespace demo::host {

// A stream owns all BLAS versions for a scene. Raster switches cuts only
// when the TLAS, bindings and all of the pages it names are publishable.
class FrontierRayStream {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    FrontierRayStream(ISceneUpload&, FrontierPagePool&, FrontierGeometryStream&, const FrontierGeometry&,
                      const FrontierMotion&, uint64_t pose);
    ~FrontierRayStream();
    void update(const std::vector<uint32_t>& desired, bool publish, uint64_t budget, uint64_t pose);
    const std::vector<uint32_t>& cut() const;
    void usage(FrontierQuota::Usage&,uint64_t maximum) const;
    void settleProxies();
    void trim(std::span<uint8_t> keep);
    uint64_t estimate(uint32_t page) const;
    void reference(std::vector<FrontierPagePool::Name>&) const;
    nlohmann::json metrics(uint64_t version) const;
};

} // namespace demo::host
