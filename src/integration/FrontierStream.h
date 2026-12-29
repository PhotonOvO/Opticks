#pragma once
#include "FrontierAdmission.h"
#include "../render/renderer/RendererCapabilities.h"
#include <json.hpp>
#include <array>

namespace demo::host {

// Owned by one host render session. The GPU determines a complete cut and
// feedback asynchronously. Until its completion draw the last published cut.
class FrontierRayStream;
class FrontierStream {
    using Pool=FrontierPagePool;
    using State=FrontierTraversal::State;
    struct Slot {
        std::vector<shaderio::GPUCullObject> objects;
        std::vector<ShadowPackedMesh> shadows;
        rhi::BufferHandle cull{};
        Pool::Owner owner;
        Pool::View view;
    };
    ISceneUpload& host;
    rhi::Device& device;
    std::shared_ptr<const FrontierGeometry> archive;
    Pool pool;
    FrontierGeometryStream geometry;
    FrontierMotion motion;
    FrontierAdmission admission;
    uint64_t pose{};
    rhi::SubmissionToken sceneProducer{};
    FrontierTraversal traversal;
    std::array<Slot,5> slots;
    std::vector<State> states;
    std::unique_ptr<FrontierRayStream> rays;
    std::vector<uint32_t> active,desired;
    std::vector<uint32_t> rows;
    std::vector<uint32_t> bases;
    std::array<uint32_t,4> levels{};
    uint64_t frame{},generation{1},requests{},cuts{},changed{},triangles{},shadowTriangles{};
    uint32_t lastFallbacks{},pendingRequests{};
    bool inFlight{},transition{},discardPending{};
    uint32_t stationary{};
    uint64_t serial{};
    glm::uvec2 extent{};
    glm::mat4 previous{1.f};
    glm::uvec3 invalid{};
    std::vector<uint32_t> delta;
    float maxError{};
    void feedback();
    void select(const shaderio::CameraUniforms&,uint32_t width,uint32_t height,float pixels);
    void populate(Slot&);
public:
    FrontierStream(ISceneUpload&,std::shared_ptr<const FrontierGeometry>,uint64_t geometryBudget=0);
    void usage(FrontierQuota::Usage&,uint64_t blasBudget) const;
    void budget(FrontierQuota::Limits limits) {admission.budget(pool,limits);}
    ~FrontierStream();
    FrontierStream(const FrontierStream&)=delete;
    FrontierStream& operator=(const FrontierStream&)=delete;

    void edit(std::span<const RuntimeDeformation>);
    glm::uvec3 begin(const shaderio::CameraUniforms&,uint32_t width,uint32_t height,
                     float pixels,bool stabilize,uint64_t cameraCut,
                     bool trace,bool publish,uint64_t blasBudget);
    uint64_t version() const {return generation;}
    rhi::SubmissionToken producer() const {return sceneProducer;}
    void submitted(rhi::SubmissionToken);
    FrontierPagePool& pagePool(){return pool;}
    nlohmann::json metrics(ITelemetry*) const;
};
} // namespace demo::host
