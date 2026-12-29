#include "FrontierStream.h"
#include "FrontierRayStream.h"
#include "FrontierDamage.h"

#include <chrono>
#include <cstdlib>
#include <thread>

namespace demo::host {
namespace {
using namespace rhi;
using Pool=FrontierPagePool;
Pool::Config capacity(const FrontierGeometry& archive,uint64_t budget) {
    uint64_t bytes=0,roots=0;
    uint32_t i=0,stride=0;
    for(auto& page:archive.pages()) {
        auto n=FrontierAdmission::bytes(page);
        bytes+=n;
        if(archive.residentRoot(i++))roots+=n;
        else stride=std::max(stride,uint32_t(n));
    }
    if(budget && budget<bytes)bytes=budget-budget%48;
    else stride=0;
    if(bytes<roots)throw std::runtime_error("Geometry arena below pinned root cost");
    if(!bytes || bytes>UINT32_MAX)throw std::runtime_error("Frontier stream exceeds the addressable arena");
    return {.bytes=uint32_t(bytes),.lanes=5,.workers=3,.detailStride=stride};
}

// Bound the operator norm with the row-sum norm of M^T M. Handles negative
// and non-uniform scales, including sheared instances, without inflating a
// pure rotation by sqrt(3).
float stretch(const glm::mat4& m) {
    auto a=glm::mat3(m);
    auto g=glm::transpose(a)*a;
    float largest=0;
    for(int i=0;i<3;++i)largest=std::max(largest,glm::dot(glm::abs(g[i]),glm::vec3(1)));
    return std::sqrt(largest);
}
glm::vec4 sphere(const glm::mat4& matrix,const FrontierGeometry::Page& p,float scale) {
    auto center=.5f*(p.low+p.high);
    return {glm::vec3(matrix*glm::vec4(center,1.f)),scale*glm::length(p.high-center)};
}
} // namespace

FrontierStream::FrontierStream(ISceneUpload& service,std::shared_ptr<const FrontierGeometry> data,uint64_t geometryBudget)
    :host(service),device(*host.frontierDevice()),archive(std::move(data)),pool(device,capacity(*archive,geometryBudget)),
     geometry(pool,archive),motion(device,pool,geometry,*archive),admission(*archive),traversal(device,FrontierCut::nodes(*archive),
        device.queryCapabilities().extensionAsyncCompute?QueueClass::compute:QueueClass::graphics) {
    auto& scene=*host.frontierBinding();
    states.resize(archive->pages().size());
    rows.assign(states.size(),UINT32_MAX);
    uint64_t count=0;
    for(auto& rec:scene.drawRecords) {
        auto& mesh=archive->meshes()[rec.meshIndex];
        bases.push_back(uint32_t(count));
        count+=mesh.end-mesh.begin;
    }
    if(!count || count!=host.frontierObjects().size() || count>0x3fffffu)
        throw std::runtime_error("Virtual geometry needs a complete cluster draw table");
    admission.refresh(motion);
    admission.budget(pool,{});
    geometry.pin();
    const auto started=std::chrono::steady_clock::now();
    while(!geometry.fill(states)) {
        pool.pump();
        auto stats=pool.stats();
        if(stats.failed || stats.pressure)throw std::runtime_error("Cannot load pinned geometry");
        if(std::chrono::steady_clock::now()-started>std::chrono::seconds(90))
            throw std::runtime_error("Timed out loading pinned geometry");
        std::this_thread::yield();
    }
    for(auto& m:archive->meshes())for(auto i=m.root;i<m.end;++i) {
        rows[i]=uint32_t(active.size());
        active.push_back(i);
    }
    desired=active;
}

FrontierStream::~FrontierStream() {
    for(auto& s:slots)s.owner.wait();
    try {host.bindFrontierPages({});}catch(...) {}
    for(auto& s:slots)if(!s.cull.isNull())device.destroyBuffer(s.cull);
}

void FrontierStream::feedback() {
    pool.pump();
    if(pool.stats().failed)throw std::runtime_error("Geometry stream IO failed");
    if(!inFlight)return;
    FrontierTraversal::Feedback result;
    if(!traversal.poll(result))return;
    inFlight=false;
    if(discardPending) {
        discardPending=false;
        return;
    }
    ++cuts;
    pendingRequests=uint32_t(result.requests.size());
    admission.filter(result,states,motion,rays.get());
    admission.reclaim(pool,geometry,rays.get(),active,motion);
    for(auto& s:states)s.history=0;
    for(auto i:result.refined)states[i].history=1;
    lastFallbacks=result.fallbacks;
    maxError=result.maxError;
    requests+=geometry.accept(result);
    desired=std::move(result.selected);
    motion.select(desired);
}

void FrontierStream::select(const shaderio::CameraUniforms& camera,uint32_t width,uint32_t height,float pixels) {
    if(inFlight)return;
    const auto& scene=*host.frontierBinding();
    if(!geometry.fill(states))throw std::runtime_error("Lost geometry root");
    const auto& proj=camera.projection;
    float x=std::abs(proj[0][0]),y=std::abs(proj[1][1]);
    const auto vp=camera.viewProjection;
    const float focal=.5f*std::max(x*float(width),y*float(height));
    FrontierTraversal::Projection view{vp,{focal,std::sqrt(1+x*x),std::sqrt(1+y*y),pixels}};
    for(uint32_t i=0;i<states.size();++i) {
        auto& s=states[i];
        auto& page=archive->pages()[i];
        s.scale=0;
        if(!transition || pixels<=0) {
            s.history=0;
            continue;
        }
        // Stagger complete groups over three *completed* traversal ticks.
        // Only descend one tier at a time, even with hot children. When
        // coarsening, drain the deepest tier before replacing its parents.
        bool visited=(s.history&1) || rows[i]!=UINT32_MAX;
        bool hold=!visited || ((i*2654435761u)^(i>>3))%3!=cuts%3;
        if(s.history&1)for(auto j=page.child;j<page.childEnd && !hold;++j)
            hold=(states[j].history&1)!=0;
        s.history=(s.history&1) | (hold?2:0) | (stationary<3?4:0);
    }
    for(auto& rec:scene.drawRecords) {
        auto& mesh=archive->meshes()[rec.meshIndex];
        float scale=stretch(rec.worldTransform);
        for(auto i=mesh.begin;i<mesh.end;++i) {
            auto& s=states[i];
            auto bound=sphere(rec.worldTransform,motion.bounds(i),scale);
            // Instances of the same mesh share pages. Use the tightest
            // visible depth bound before the GPU evaluates the whole group.
            if(s.scale>0) {
                auto distance=[&](glm::vec4 b,float stretch) {
                    auto c=vp*glm::vec4(glm::vec3(b),1.f);
                    if(std::abs(c.x)>c.w+view.factors.y*b.w || std::abs(c.y)>c.w+view.factors.z*b.w)
                        return std::numeric_limits<float>::max();
                    return (c.w-b.w)/std::max(1e-8f,stretch);
                };
                if(distance(bound,scale)>=distance(s.sphere,s.scale))continue;
            }
            s.scale=scale;
            s.sphere=bound;
        }
    }
    admission.rank(states,view);
    traversal.project(states,view,1024);
    inFlight=true;
}

void FrontierStream::populate(Slot& s) {
    const auto& scene=*host.frontierBinding();
    auto originals=host.frontierObjects();
    s.objects.assign(originals.begin(),originals.end());
    s.shadows.clear();
    levels={};
    triangles=shadowTriangles=0;
    for(uint32_t draw=0;draw<scene.drawRecords.size();++draw) {
        auto& rec=scene.drawRecords[draw];
        auto& mesh=archive->meshes()[rec.meshIndex];
        auto scale=stretch(rec.worldTransform);
        for(auto i=mesh.begin;i<mesh.end;++i) {
            auto& out=s.objects.at(bases[draw]+i-mesh.begin);
            if(rows[i]==UINT32_MAX) {
                out.firstIndex=out.indexCount=0;
                out.vertexOffset=0;
                continue;
            }
            const auto& p=motion.bounds(i);
            auto mapping=pool.row(s.view,rows[i]);
            if(!mapping || mapping->key!=geometry.key(i))throw std::runtime_error("Unpublished draw page");
            out.firstIndex=mapping->offset/4+12*p.vertices;
            out.vertexOffset=int32_t(mapping->offset/48);
            out.indexCount=p.indices;
            out.sphereCenterRadius=sphere(rec.worldTransform,p,scale);
            ++levels.at(p.level);
            triangles+=out.indexCount/3;
        }
    }
    for(auto& caster:scene.shadowPackedMeshes) {
        auto draw=caster.drawRecordIndex;
        if(draw>=scene.drawRecords.size())throw std::runtime_error("No shadow draw identity");
        auto& mesh=archive->meshes()[scene.drawRecords[draw].meshIndex];
        for(auto i=mesh.begin;i<mesh.end;++i)if(rows[i]!=UINT32_MAX) {
            const auto& object=s.objects.at(bases[draw]+i-mesh.begin);
            auto& shadow=s.shadows.emplace_back(caster);
            shadow.firstIndex=object.firstIndex;
            shadow.vertexOffset=object.vertexOffset;
            shadow.indexCount=object.indexCount;
            shadow.boundsSphere=object.sphereCenterRadius;
            shadowTriangles+=object.indexCount/3;
        }
    }
    const auto bytes=s.objects.size()*sizeof(shaderio::GPUCullObject);
    if(s.cull.isNull())s.cull=device.createBuffer({.size=bytes,.usage=BufferUsageFlags::storage,
        .memoryUsage=MemoryUsage::cpuToGpu,.allowGpuAddress=true,.allowArgumentTableBinding=true,
        .debugName="Frontier.FrameClusters",.structuredElementStride=sizeof(shaderio::GPUCullObject)});
    auto mapped=device.mapBuffer(s.cull);
    if(!mapped)throw std::runtime_error("Geometry table mapping failed");
    std::memcpy(mapped,s.objects.data(),bytes);
    device.unmapBuffer(s.cull);
    host.bindFrontierPages({pool.arena(),s.cull,s.objects,s.shadows,generation+pose});
}

void FrontierStream::edit(std::span<const RuntimeDeformation> poses) {
    for(auto& s:slots)s.owner.wait();
    auto ids=motion.resolve(poses);
    if(admission.preparePins(ids,motion)) {
        // Make room for a contiguous tail of exact vertices. Later poses
        // reuse the same slots, even when camera demand fills the arena.
        if(inFlight)discardPending=true;
        if(rays)rays->settleProxies();
        pool.pump();
        desired.clear();
        for(auto& m:archive->meshes())for(auto i=m.root;i<m.end;++i)desired.push_back(i);
        motion.select(desired);
        admission.reclaim(pool,geometry,rays.get(),desired,motion);
    }
    motion.edit(poses,ids);
    if(motion.promoted) {
        admission.refresh(motion);
        motion.select(desired);
    }
    ++pose;
}

glm::uvec3 FrontierStream::begin(const shaderio::CameraUniforms& camera,uint32_t width,uint32_t height,
                                 float pixels,bool stabilize,uint64_t cameraCut,
                                 bool trace,bool publish,uint64_t blasBudget) {
    auto& slot=slots[frame%slots.size()];
    slot.owner.wait(); // Only this reusable slot, never the whole device.
    auto size=glm::uvec2(width,height);
    bool reset=frame && (serial!=cameraCut || extent!=size || transition!=stabilize);
    if(reset && inFlight)discardPending=true;
    stationary=(!frame || reset || camera.viewProjection!=previous)?0:std::min(stationary+1,3u);
    transition=stabilize;
    delta.clear();
    feedback();
    if(trace && !rays)rays=std::make_unique<FrontierRayStream>(host,pool,geometry,*archive,motion,pose);
    if(rays)rays->update(desired,publish,blasBudget,pose);
    // Producer and renderer can use the same Metal queue. The event
    // still has to join the update before compute ray queries read it.
    sceneProducer=motion.pending?device.getQueue(QueueClass::graphics)->lastSubmittedToken():SubmissionToken{};
    motion.finish();
    const auto& selected=rays?rays->cut():desired;
    if(active!=selected) {
        ++changed;
        ++generation;
        std::set_symmetric_difference(active.begin(),active.end(),selected.begin(),selected.end(),
                                      std::back_inserter(delta));
        active=selected;
    }
    select(camera,width,height,pixels);

    FrontierDamage damage;
    if(!delta.empty())for(auto& draw:host.frontierBinding()->drawRecords) {
        auto& mesh=archive->meshes()[draw.meshIndex];
        for(auto it=std::lower_bound(delta.begin(),delta.end(),mesh.begin);
            it!=delta.end() && *it<mesh.end;++it) {
            const auto& page=archive->pages()[*it];
            damage.box(camera.viewProjection*draw.worldTransform,page.low,page.high,size);
            damage.box(previous*draw.worldTransform,page.low,page.high,extent);
        }
    }
    invalid=damage.mask();
    previous=camera.viewProjection;
    extent=size;
    serial=cameraCut;
    std::vector<Pool::Name> names;
    std::fill(rows.begin(),rows.end(),UINT32_MAX);
    for(auto id:active) {
        rows[id]=uint32_t(names.size());
        names.push_back(geometry.key(id).name);
    }
    if(rays)rays->reference(names);
    slot.view=pool.begin(names);
    if(!slot.view)throw std::runtime_error("No retired page table");
    populate(slot);
    return invalid;
}

void FrontierStream::submitted(SubmissionToken token) {
    auto& slot=slots[frame%slots.size()];
    slot.owner={device.getQueue(QueueClass::graphics),token};
    pool.submitted(slot.view,std::span{&slot.owner,1});
    ++frame;
}

void FrontierStream::usage(FrontierQuota::Usage& u,uint64_t blasBudget) const {
    auto stats=pool.stats();
    u.geometry=admission.demand(pool,stats.usedBytes);
    u.retired=stats.retiringBytes;
    if(rays)rays->usage(u,blasBudget);
}

nlohmann::json FrontierStream::metrics(ITelemetry* telemetry) const {
    auto s=pool.stats();
    auto& slot=slots[(frame-1)%slots.size()];
    nlohmann::json info{
        {"pose",pose},{"dynamic_uploads",motion.uploads},{"dynamic_bytes",motion.bytes},
        {"promotions",motion.promotions},{"deformations",motion.updates},{"settles",motion.settles},
        {"frame",frame},{"version",generation},{"cuts",cuts},{"changes",changed},
        {"transition",transition},{"delta",delta.size()},{"invalid",{invalid.x,invalid.y,invalid.z}},
        {"levels",levels},{"selected",active.size()},{"triangles",triangles},
        {"shadow_draws",slot.shadows.size()},{"shadow_triangles",shadowTriangles},
        {"resident",s.resident},{"requested",requests},{"last_misses",pendingRequests},
        {"pending",s.pending},{"pending_geometry",s.pendingGeometry},{"failed",s.failed},{"fallbacks",lastFallbacks},{"error",maxError},
        {"admission",admission.metrics()},{"pressure",s.pressure},{"bytes",s.usedBytes},{"arena",pool.capacity()},{"upload_bytes",s.uploaded},
        {"copies",s.copies},{"evictions",s.evicted},{"table_bytes",s.tableBytes},
        {"retired_frames",s.retiredFrames},{"table",slot.view.epoch}};
    if(std::getenv("MGIP_FRONTIER_STREAM_TRACE"))info["pages"]=active;
    if(rays) {
        info["rt"]=rays->metrics(generation);
        info["ready"]=active==desired;
    }
    shaderio::GPUCullStats c{};
    if(telemetry && telemetry->readCullingStats(slot.owner.token,c)) {
        info["culling"]={{"input",c.totalCount},{"visible",c.visibleCount},
            {"frame",frame},{"token",slot.owner.token.value},
            {"frustum",c.frustumCulledCount},{"occlusion",c.occlusionCulledCount},
            {"tested",c.hizTestedCount},{"candidates",c.hizCandidateCount}};
    }
    return info;
}
} // namespace demo::host
