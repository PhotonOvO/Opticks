#include "FrontierRayStream.h"
#include "../render/features/RTScene/RTSceneFeature.h"
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstdio>
#include <stdexcept>

namespace demo::host {
using namespace rhi;
using Pool=FrontierPagePool;
namespace {
using Flags=AccelerationStructureBuildFlags;
using AS=AccelerationStructureHandle;
using Type=AccelerationStructureType;
using Draw=SceneUploadResult::SceneDrawRecord;

struct Work {
    std::unique_ptr<CommandAllocator> allocator;
    std::unique_ptr<CommandBuffer> cmd;
    Pool::Owner owner;
    ~Work() {owner.wait();}
    CommandBuffer& begin(Device& device) {
        owner.queue=device.getQueue(QueueClass::graphics);
        allocator=device.createCommandAllocator(QueueClass::graphics);
        cmd=allocator->createCommandBuffer();
        cmd->begin(*allocator);
        return *cmd;
    }
    void submit(SubmissionToken dependency={}) {
        cmd->end();
        CommandBuffer* list[]={cmd.get()};
        SubmitWaitPoint wait{.submission=dependency};
        owner.token=owner.queue->submit({.commandBuffers=list,
            .waitPoints=std::span{&wait,dependency.isValid()?1u:0u},.debugLabel="Frontier.GeometryAS"});
        if(!owner.token.isValid())throw std::runtime_error("Geometry AS submission failed");
    }
};

struct Bottom {
    Device& device;
    Pool::Key key{};
    AS handle{};
    uint32_t id{};
    uint64_t source{},bytes{};
    RTTriangleGeometryDesc geometry;
    Flags flags{};
    bool dynamic{},bound{};
    explicit Bottom(Device& d):device(d) {}
    ~Bottom(){if(!handle.isNull())device.destroyAccelerationStructure(handle);}
    AccelerationStructureBuildDesc desc() const {
        return {.type=Type::bottomLevel,.buildFlags=flags,.geometries=std::span{&geometry,1}};
    }
    void allocate(uint64_t size) {
        bytes=size;
        handle=device.createAccelerationStructure({.type=Type::bottomLevel,.sizeBytes=bytes,
            .debugName="Frontier.Page.BLAS"});
        if(!handle.isValid())throw std::runtime_error("BLAS allocation failed");
    }
};

struct Batch {
    Device& device;
    std::vector<std::shared_ptr<Bottom>> pages,original;
    BufferHandle sizes{},scratch{};
    uint64_t scratchBytes{},rawBytes{};
    std::shared_ptr<Work> work;
    bool recorded{};
    explicit Batch(Device& d):device(d) {}
    ~Batch() {
        if(work)work->owner.wait();
        work.reset();
        if(!scratch.isNull())device.destroyBuffer(scratch);
        if(!sizes.isNull())device.destroyBuffer(sizes);
    }
    void build(bool compact,SubmissionToken producer) {
        work=std::make_shared<Work>();
        scratch=device.createBuffer({.size=scratchBytes,
            .usage=BufferUsageFlags::storage|BufferUsageFlags::shaderDeviceAddress,
            .memoryUsage=MemoryUsage::gpuOnly,.allowGpuAddress=true,.debugName="Frontier.BLAS.Scratch"});
        if(!scratch.isValid())throw std::runtime_error("BLAS scratch allocation failed");
        if(compact) {
            sizes=device.createBuffer({.size=sizeof(uint64_t)*pages.size(),
                .usage=BufferUsageFlags::storage|BufferUsageFlags::transferDst,
                .memoryUsage=MemoryUsage::gpuToCpu,.debugName="Frontier.BLAS.CompactSize"});
            if(!sizes.isValid())throw std::runtime_error("BLAS size allocation failed");
        }
        auto& cmd=work->begin(device);
        auto* enc=cmd.beginComputePass();
        for(size_t i=0;i<pages.size();++i) {
            auto& b=*pages[i];
            enc->buildAccelerationStructure(b.handle,b.desc(),scratch,0);
            cmd.barrier(StageFlags::accelerationStructureBuild,StageFlags::accelerationStructureBuild,
                        HazardFlags::accelerationStructure);
            if(!b.dynamic && compact)enc->writeCompactedAccelerationStructureSize(b.handle,sizes,i*8);
        }
        cmd.endEncoding();
        work->submit(producer);
    }
    uint64_t compact() {
        uint64_t saved=0;
        if(sizes.isNull())return saved;
        std::vector<uint64_t> bytes(pages.size());
        void* src=device.mapBuffer(sizes);
        if(!src)throw std::runtime_error("BLAS size readback failed");
        std::memcpy(bytes.data(),src,bytes.size()*sizeof(uint64_t));
        device.unmapBuffer(sizes);
        std::vector<std::shared_ptr<Bottom>> destinations;
        for(size_t i=0;i<bytes.size();++i) {
            auto& b=pages[i];
            if(b->dynamic || !bytes[i] || bytes[i]>=b->bytes)continue;
            auto dest=std::make_shared<Bottom>(device);
            dest->id=b->id;
            dest->key=b->key;
            dest->geometry=b->geometry;
            dest->source=b->source;
            dest->flags=b->flags;
            dest->allocate(bytes[i]);
            saved+=b->bytes-bytes[i];
            original.push_back(b);
            destinations.push_back(dest);
            b=std::move(dest);
        }
        if(saved) {
            work=std::make_shared<Work>();
            auto& cmd=work->begin(device);
            auto* enc=cmd.beginComputePass();
            for(size_t i=0;i<original.size();++i)
                enc->copyAndCompactAccelerationStructure(original[i]->handle,destinations[i]->handle);
            cmd.endEncoding();
            work->submit();
        }
        return saved;
    }
};

struct Version {
    Device& device;
    Pool::Key key{};
    AccelerationStructureManager as;
    GPUGeometryMaterialDB db;
    std::vector<uint32_t> cut,sourceDraw,sourcePage;
    std::vector<std::shared_ptr<Bottom>> pages;
    std::shared_ptr<Work> producer;
    uint64_t tlasBytes{},triangles{};
    std::shared_ptr<uint64_t> retired;
    explicit Version(Device& d):device(d) {}
    ~Version() {
        if(producer)producer->owner.wait();
        producer.reset();
        as.shutdown(device);
        db.shutdown(device);
        if(retired)++*retired;
    }
    void exchange(RTSceneFeature& scene) {
        as.swap(scene.asManager);
        db.swap(scene.geometryMaterialDB);
    }
};
} // namespace

struct FrontierRayStream::Impl {
    ISceneUpload& host;
    Device& device;
    Pool& pool;
    FrontierGeometryStream& geometry;
    const FrontierGeometry& archive;
    const FrontierMotion& motion;
    FrontierRayInput input;
    std::unique_ptr<Work> refit;
    uint64_t refits{},blasRefits{},materialPatches{},affected{},pose{},refitRows{},edits{};
    uint64_t lastRefit{},lastUpdated{},lastReplaced{};
    std::vector<uint64_t> sizes,estimates;
    std::vector<glm::mat4> lastWorld;
    std::vector<bool> dynamic,opaque;
    std::vector<std::weak_ptr<Bottom>> cache;
    std::vector<uint32_t> roots,buildCounts;
    uint64_t rebuilt{},knownBytes{};
    std::shared_ptr<Version> current,candidate;
    std::unique_ptr<Batch> batch;
    bool compaction{},injected{};
    uint32_t serial{},lastBuilds{},delay{};
    uint64_t builds{},batches{},compacted{},saved{},published{},reused{},failures{},pressure{},frozen{};
    uint64_t peakScratch{},peakBatch{},budget{},resident{},discarded{},evicted{},pinnedBytes{};
    std::string lastFailure;
    std::shared_ptr<uint64_t> retired=std::make_shared<uint64_t>();
    Impl(ISceneUpload& h,Pool& p,FrontierGeometryStream& g,const FrontierGeometry& a,const FrontierMotion& movement)
        :host(h),device(*h.frontierDevice()),pool(p),geometry(g),archive(a),motion(movement),sizes(a.pages().size()),estimates(a.pages().size()),
         dynamic(a.meshes().size()),opaque(a.meshes().size(),true),cache(a.pages().size()),buildCounts(a.pages().size()) {
        if(!host.frontierRays(input))throw std::runtime_error("No ray scene for virtual geometry");
        auto& draws=host.frontierBinding()->drawRecords;
        for(size_t i=0;i<draws.size();++i) {
            lastWorld.push_back(draws[i].worldTransform);
            uint32_t m=draws[i].meshIndex;
            if(input.dynamic.at(i))dynamic.at(m)=true;
            if(draws[i].alphaMode)opaque.at(m)=false;
        }
        for(size_t i=0;i<dynamic.size();++i)if(motion.dynamic(uint32_t(i)))dynamic[i]=true;
        compaction=device.queryCapabilities().accelerationStructureCompaction;
        for(auto& m:a.meshes())for(auto id=m.root;id<m.end;++id)roots.push_back(id);
        motion.select(roots);
        // Only startup may wait for the minimum viable proxy on the GPU.
        // Later frames always have a complete, independently owned version.
        while(!current) {
            step(roots,true);
            if(batch)batch->work->owner.wait();
            if(candidate)candidate->producer->owner.wait();
            pool.pump();
        }
    }
    ~Impl() {
        refit.reset();
        if(current) {
            current->exchange(*input.scene);
            input.scene->pageDraws.clear();
            input.scene->rtgiInstanceCount=0;
            input.scene->topology=0;
        }
    }

    Pool::Mapping source(uint32_t id) const {
        auto key=geometry.key(id);
        auto m=pool.find(key.name);
        if(!m || m->key!=key)throw std::runtime_error("Missing ray geometry");
        return *m;
    }
    std::shared_ptr<Bottom> lookup(uint32_t id) const {
        auto b=cache.at(id).lock();
        if(!b || b->dynamic!=dynamic[archive.pages()[id].mesh])return {};
        auto row=pool.find(b->key.name);
        return row && row->key==b->key && b->source==source(id).serial ? b : nullptr;
    }
    void start(std::span<const uint32_t> missing);
    bool finish();
    void prepare(const std::vector<uint32_t>& target);
    void activate();
    void edit();
    void patch(bool merge);
    void step(const std::vector<uint32_t>& target,bool publish);
};

void FrontierRayStream::Impl::start(std::span<const uint32_t> missing) {
    constexpr size_t maxPages=256;
    auto pending=std::make_unique<Batch>(device);
    auto alignment=std::max<uint64_t>(1,device.queryCapabilities().accelerationStructureScratchAlignment);
    for(uint32_t id:missing.first(std::min(maxPages,missing.size()))) {
        auto& p=archive.pages()[id];
        auto row=source(id);
        auto b=std::make_shared<Bottom>(device);
        b->key={{Pool::Kind::blas,p.id},pool.scene(),++serial};
        b->source=row.serial;
        b->id=id;
        b->geometry={.vertexBuffer=pool.arena(),.vertexOffset=row.offset,.vertexCount=p.vertices,
            .vertexStride=48,.indexBuffer=pool.arena(),.indexOffset=row.offset+48ull*p.vertices,
            .indexCount=p.indices,.indexFormat=IndexFormat::uint32,
            .flags=opaque[p.mesh]?RTGeometryFlags::opaque:RTGeometryFlags::noDuplicateAnyHitInvocation};
        b->dynamic=dynamic[p.mesh];
        b->flags=Flags::preferFastTrace|(b->dynamic?Flags::allowUpdate:
                                        compaction?Flags::allowCompaction:Flags::none);
        auto sizes=device.queryAccelerationStructureSizes(b->desc());
        auto bytes=sizes.accelerationStructureSize;
        if(!bytes)throw std::runtime_error("No BLAS size");
        knownBytes-=estimates[id];
        estimates[id]=bytes;
        knownBytes+=bytes;
        if(current && budget && resident+pending->rawBytes+bytes>budget) {
            ++pressure;
            break;
        }
        b->allocate(bytes);
        pending->rawBytes+=bytes;
        pending->pages.push_back(std::move(b));
        auto& scratch=pending->scratchBytes;
        scratch=std::max({scratch,uint64_t(4096),uint64_t(sizes.buildScratchSize)});
        scratch=(scratch+alignment-1)/alignment*alignment;
    }
    if(pending->pages.empty())return;
    pending->build(compaction,motion.producer());
    batch=std::move(pending);
    ++batches;
    for(auto& b:batch->pages)rebuilt+=(buildCounts[b->id]++!=0);
    lastBuilds+=uint32_t(batch->pages.size());
    builds+=batch->pages.size();
    peakBatch=std::max(peakBatch,uint64_t(batch->pages.size()));
    peakScratch=std::max(peakScratch,batch->scratchBytes);
}

bool FrontierRayStream::Impl::finish() {
    if(!batch)return true;
    if(!batch->work->owner.complete())return false;
    if(!batch->recorded) {
        // Failure injection discards a *real* completed, unpublished build.
        if(current && !injected && std::getenv("MGIP_FRONTIER_FAIL_BLAS")) {
            injected=true;
            throw std::runtime_error("Injected streamed BLAS failure");
        }
        saved+=batch->compact();
        compacted+=batch->original.size();
        for(auto& b:batch->pages) {
            auto owner=batch->work->owner;
            if(!pool.build(b->key,10,b->bytes,[b,owner] {
                return Pool::Native{owner,b->handle,b,{}};
            },b->dynamic || archive.residentRoot(b->id)))throw std::runtime_error("BLAS version already exists");
        }
        batch->recorded=true;
        pool.pump();
    }
    if(!batch->work->owner.complete())return false;
    pool.pump();
    for(auto& b:batch->pages) {
        if(pool.status(b->key)!=Pool::Stage::published)throw std::runtime_error("BLAS publication failed");
        resident-=sizes[b->id];
        auto previous=cache[b->id].lock();
        if(archive.residentRoot(b->id) || (previous && previous->dynamic))pinnedBytes-=sizes[b->id];
        sizes[b->id]=b->bytes;
        cache[b->id]=b;
        resident+=b->bytes;
        if(b->dynamic || archive.residentRoot(b->id))pinnedBytes+=b->bytes;
    }
    batch.reset();
    return true;
}

void FrontierRayStream::Impl::prepare(const std::vector<uint32_t>& target) {
    auto v=std::make_shared<Version>(device);
    v->key={{Pool::Kind::tlas,(published&1)+1},pool.scene(),++serial};
    v->cut=target;
    auto& original=host.frontierBinding()->drawRecords;
    std::vector<MeshRecord> meshes(target.size());
    std::vector<AS> handles;
    for(size_t j=0;j<target.size();++j) {
        auto id=target[j];
        auto b=lookup(id);
        if(!b)throw std::runtime_error("Incomplete streamed BLAS set");
        auto& m=meshes[j];
        m.vertexBufferOffset=b->geometry.vertexOffset;
        m.indexBufferOffset=b->geometry.indexOffset;
        m.vertexCount=b->geometry.vertexCount;
        m.indexCount=b->geometry.indexCount;
        m.triangleAreaVectors=geometry.triangleAreas(id);
        m.deformable=b->dynamic;
        if(!m.triangleAreaVectors || m.triangleAreaVectors->size()!=m.indexCount/3)
            throw std::runtime_error("Missing emissive area vectors");
        handles.push_back(b->handle);
        v->pages.push_back(std::move(b));
    }
    std::vector<Draw> draws;
    std::vector<RTInstanceDesc> instances;
    std::vector<RTTriangleGeometryDesc> deform;
    for(uint32_t i=0;i<original.size();++i) {
        const auto& rec=original[i];
        const auto& mesh=archive.meshes()[rec.meshIndex];
        for(auto it=std::lower_bound(target.begin(),target.end(),mesh.begin);
            it!=target.end() && *it<mesh.end;++it) {
            auto j=uint32_t(it-target.begin());
            auto& bottom=*v->pages[j];
            bool solid=rec.alphaMode==0;
            auto& inst=instances.emplace_back();
            std::memcpy(inst.transform,glm::value_ptr(rec.worldTransform),sizeof(inst.transform));
            inst.instanceCustomIndex=uint32_t(draws.size());
            inst.mask=solid?0xfdu:0xfeu;
            inst.flags=RTInstanceFlags::triangleCullDisable|
                (solid?RTInstanceFlags::forceOpaque:RTInstanceFlags::forceNonOpaque);
            inst.blas=bottom.handle;
            deform.push_back(bottom.dynamic?bottom.geometry:RTTriangleGeometryDesc{});
            draws.emplace_back(rec).meshHandle=MeshHandle{j+1,1};
            v->sourceDraw.push_back(i);
            v->sourcePage.push_back(*it);
            v->triangles+=meshes[j].indexCount/3;
        }
    }
    if(draws.empty() || draws.size()>(1u<<24))throw std::runtime_error("Invalid RT page instance count");
    auto getMesh=[&](MeshHandle h) {return &meshes.at(h.index-1);};
    auto material=[&](const Draw& d,const MeshRecord&) {
        return input.materials.at(v->sourceDraw.at(size_t(&d-draws.data())));
    };
    if(!v->db.rebuild(device,{},draws,getMesh,material,pool.arena(),pool.arena(),input.views,true) ||
       v->db.getGeometryValidInstanceCount()!=draws.size())throw std::runtime_error("Incomplete RT page table");
    const auto& rows=v->db.getCpuInstanceShading();
    for(size_t j=0;j<draws.size();++j) {
        const auto* m=getMesh(draws[j].meshHandle);
        if(rows[j].geometry.x!=m->vertexBufferOffset || rows[j].geometry.y!=m->indexBufferOffset ||
           v->db.instanceForDraw(uint32_t(j))!=j)throw std::runtime_error("RT geometry index mismatch");
    }
    auto work=std::make_shared<Work>();
    v->producer=work;
    v->tlasBytes=v->as.buildPageTLAS(device,[&](auto record) {
        record(work->begin(device));
        work->submit(refit?refit->owner.token:motion.producer());
    },std::move(handles),std::move(instances),std::move(deform));
    if(!v->tlasBytes || !v->as.isValid())throw std::runtime_error("No streamed TLAS");
    if(!pool.build(v->key,20,v->tlasBytes,[v] {
        return Pool::Native{v->producer->owner,v->as.getTLAS(),v,{}};
    }))throw std::runtime_error("TLAS version already exists");
    candidate=std::move(v);
    pool.pump();
}

void FrontierRayStream::Impl::activate() {
    auto& scene=*input.scene;
    auto& v=*candidate;
    if(!v.producer->owner.complete() || pool.status(v.key)!=Pool::Stage::published)
        throw std::runtime_error("TLAS producer not complete");
    if(current && !injected && std::getenv("MGIP_FRONTIER_FAIL_TLAS")) {
        injected=true;
        throw std::runtime_error("Injected streamed TLAS failure");
    }
    RTSceneFeature::UpdateStats update{scene.lastUpdate.revision+1,
        uint64_t(v.db.getInstanceCount())*device.getRTInstanceStride(),v.as.scratchBytes(),lastBuilds,1,0};
    if(current) {
        std::vector<uint32_t> delta;
        std::set_symmetric_difference(current->cut.begin(),current->cut.end(),v.cut.begin(),v.cut.end(),
                                      std::back_inserter(delta));
        const auto& draws=host.frontierBinding()->drawRecords;
        for(size_t i=0;i<draws.size();++i) {
            auto& draw=draws[i];
            auto& mesh=archive.meshes()[draw.meshIndex];
            auto it=std::lower_bound(delta.begin(),delta.end(),mesh.begin);
            for(;it!=delta.end() && *it<mesh.end;++it) {
                auto& p=archive.pages()[*it];
                auto& m=draw.worldTransform;
                auto c=glm::vec3(m*glm::vec4((p.low+p.high)*.5f,1));
                auto e=(p.high-p.low)*.5f;
                auto half=glm::abs(glm::vec3(m[0]))*e.x+glm::abs(glm::vec3(m[1]))*e.y+
                          glm::abs(glm::vec3(m[2]))*e.z;
                update.dirtyMin=update.hasDirtyBounds?glm::min(update.dirtyMin,c-half):c-half;
                update.dirtyMax=update.hasDirtyBounds?glm::max(update.dirtyMax,c+half):c+half;
                update.hasDirtyBounds=true;
                auto emission=glm::vec3(input.materials[i].emissiveFactor);
                update.emitterChanged|=glm::any(glm::greaterThan(emission,glm::vec3(0)));
            }
        }
        current->exchange(scene);
        current->retired=retired;
        pool.evict(current->key); // Submitted frame tables still own this version.
    } else if(scene.asManager.isValid()) {
        // A previous mode can already have installed the bootstrap proxy.
        scene.shutdown(device);
    }
    v.producer.reset();
    v.exchange(scene);
    scene.topology=input.topology;
    scene.pageDraws=std::move(v.sourceDraw);
    scene.rtgiInstanceCount=scene.geometryMaterialDB.getInstanceCount();
    if(!current)++scene.materialRevision;
    scene.refitToken={};
    scene.lastUpdate=update;
    // Builds of intermediate cuts can finish without ever reaching a TLAS.
    // Account for actual repeated references, independently of batch timing.
    for(auto& b:v.pages) {
        reused+=b->bound;
        b->bound=true;
    }
    lastBuilds=0;
    if(current)++discarded;
    current=std::move(candidate);
    ++published;
}

void FrontierRayStream::Impl::edit() {
    if(refit)refit.reset();
    // A queued TLAS still references the pre-edit transforms. Finish its
    // producer before mapping any shared instance or geometry resources.
    bool merge=false;
    if(candidate) {
        candidate->producer->owner.wait();
        pool.pump();
        if(motion.promoted) {
            pool.evict(candidate->key);
            candidate.reset();
        } else {
            activate();
            merge=true;
        }
    }
    if(motion.promoted) {
        while(batch) {
            batch->work->owner.wait();
            finish();
        }
        for(uint32_t i=0;i<dynamic.size();++i)
            if(motion.dynamic(i))dynamic[i]=true;
        motion.select(roots);
        auto target=current->cut;
        motion.select(target);
        // Static, compacted geometry cannot be refitted. Replace only the
        // newly deformable mesh's BLASes once, even when the IDs are unchanged.
        const auto cap=budget;
        budget=0;
        std::vector<uint32_t> missing;
        for(auto id:target)if(!lookup(id))missing.push_back(id);
        lastReplaced=missing.size();
        while(!missing.empty()) {
            start(missing);
            const auto n=batch->pages.size();
            while(batch) {
                batch->work->owner.wait();
                finish();
            }
            missing.erase(missing.begin(),missing.begin()+n);
        }
        budget=cap;
        prepare(target);
        candidate->producer->owner.wait();
        pool.pump();
        activate();
        merge=true;
    }
    patch(merge);
}

void FrontierRayStream::Impl::patch(bool merge) {
    FrontierRayInput next;
    if(!host.frontierRays(next) || next.scene!=input.scene || next.topology!=input.topology)
        throw std::runtime_error("Topology changed during page refit");
    auto& scene=*input.scene;
    auto& db=scene.geometryMaterialDB;
    const auto& draws=host.frontierBinding()->drawRecords;
    auto instances=scene.asManager.instances();
    if(instances.size()!=scene.pageDraws.size())throw std::runtime_error("Invalid page instances");
    RTSceneFeature::UpdateStats change=merge?scene.lastUpdate:RTSceneFeature::UpdateStats{};
    std::vector<GPUGeometryMaterialDB::Patch> patches;
    std::vector<AccelerationStructureManager::TransformPatch> moves;
    std::vector<glm::vec3> emission(draws.size());
    bool materialChanged=false;
    auto include=[&](const glm::mat4& m,const FrontierGeometry::Page& p) {
        auto c=glm::vec3(m*glm::vec4((p.low+p.high)*.5f,1));
        auto e=(p.high-p.low)*.5f;
        auto half=glm::abs(glm::vec3(m[0]))*e.x+glm::abs(glm::vec3(m[1]))*e.y+glm::abs(glm::vec3(m[2]))*e.z;
        change.dirtyMin=change.hasDirtyBounds?glm::min(change.dirtyMin,c-half):c-half;
        change.dirtyMax=change.hasDirtyBounds?glm::max(change.dirtyMax,c+half):c+half;
        change.hasDirtyBounds=true;
    };
    for(uint32_t j=0;j<instances.size();++j) {
        auto i=scene.pageDraws[j];
        auto p=current->sourcePage[j];
        auto& rec=draws.at(i);
        auto& old=input.materials.at(i);
        auto& mat=next.materials.at(i);
        // A newly built TLAS may already contain the current pose. The
        // swept bounds must start at the last *submitted* source pose.
        const auto& previous=lastWorld.at(i);
        bool deformed=motion.changed(rec.meshIndex);
        bool moved=previous!=rec.worldTransform || deformed;
        bool light=mat.emissiveFactor!=old.emissiveFactor;
        bool material=light || mat.baseColorFactor!=old.baseColorFactor ||
                      mat.metallicFactor!=old.metallicFactor || mat.roughnessFactor!=old.roughnessFactor;
        if(!moved && !material)continue;
        include(previous,motion.bounds(p,deformed));
        include(rec.worldTransform,motion.bounds(p));
        emission[i]=glm::vec3(mat.emissiveFactor);
        change.emitterChanged|=light || (moved && glm::any(glm::greaterThan(emission[i],glm::vec3(0))));
        auto& row=patches.emplace_back();
        row.instance=j;
        if(moved) {
            row.transform=&rec.worldTransform;
            if(deformed) {
                row.areas=geometry.triangleAreas(p);
                ++lastRefit;
            }
            moves.push_back({j,rec.worldTransform,deformed});
        }
        if(material) {
            materialChanged=true;
            ++materialPatches;
            row.baseColor=&mat.baseColorFactor;
            if(light)row.emissive=&emission[i];
            row.metallic=mat.metallicFactor;
            row.roughness=mat.roughnessFactor;
        }
    }
    if(patches.empty())return;
    for(size_t i=0;i<draws.size();++i)lastWorld[i]=draws[i].worldTransform;
    if(!db.patchInstances(device,patches,[&] {
        if(moves.empty())return true;
        refit=std::make_unique<Work>();
        auto& cmd=refit->begin(device);
        if(!scene.asManager.refitChanged(device,cmd,moves))return false;
        refit->submit(motion.producer());
        scene.refitToken=refit->owner.token;
        return true;
    }))throw std::runtime_error("Failed to refit changed geometry pages");
    if(!moves.empty()) {
        ++scene.poseRevision;
        ++refits;
        change.tlasUpdates=1;
        change.blasRefits=uint32_t(lastRefit);
    }
    if(materialChanged)++scene.materialRevision;
    lastUpdated=patches.size();
    affected+=lastUpdated;
    refitRows+=moves.size();
    blasRefits+=lastRefit;
    ++edits;
    change.revision=scene.lastUpdate.revision+!merge;
    change.instanceUploadBytes+=moves.size()*device.getRTInstanceStride();
    change.peakScratchBytes=scene.asManager.scratchBytes();
    scene.lastUpdate=change;
    input=std::move(next);
}


void FrontierRayStream::Impl::step(const std::vector<uint32_t>& target,bool publish) {
    if(delay){--delay;return;}
    if(!finish())return;
    if(candidate) {
        if(!publish){++frozen;return;}
        if(!candidate->producer->owner.complete())return;
        pool.pump();
        activate();
        return;
    }
    if(current && budget && resident>budget) {
        ++pressure;
        if(current->cut!=roots) {
            prepare(roots);
            return;
        }
        // Keep mandatory proxies and drop cold detail. Already submitted
        // versions may still hold its native allocation until retirement.
        for(size_t i=0;i<cache.size();++i)if(!archive.residentRoot(uint32_t(i))) {
            if(auto b=cache[i].lock();b && pool.evict(b->key)) {
                ++evicted;
                resident-=b->bytes;
                sizes[i]=0;
                cache[i].reset();
            }
        }
        if(resident>=budget)return;
    }
    if(current && current->cut==target)return;
    std::vector<uint32_t> missing;
    for(auto id:target)if(!lookup(id))missing.push_back(id);
    if(!missing.empty())start(missing);
    else prepare(target);
}

FrontierRayStream::FrontierRayStream(ISceneUpload& h,Pool& p,FrontierGeometryStream& g,const FrontierGeometry& a,const FrontierMotion& movement,uint64_t pose)
    :impl(std::make_unique<Impl>(h,p,g,a,movement)) { impl->pose=pose; }
FrontierRayStream::~FrontierRayStream()=default;

void FrontierRayStream::update(const std::vector<uint32_t>& desired,bool publish,uint64_t budget,uint64_t pose) {
    auto& s=*impl;
    s.budget=budget;
    s.lastUpdated=s.lastRefit=s.lastReplaced=0;
    if(s.pose!=pose) {
        if(!s.motion.pending)throw std::runtime_error("Missed scene pose");
        s.edit();
        s.pose=pose;
    }
    try {
        s.step(desired,publish);
    } catch(const std::exception& e) {
        // Failed allocations, builds or rejected versions never invalidate
        // the last committed scene. Cancel only unpublished native products.
        s.lastFailure=e.what();
        std::fprintf(stderr,"[Frontier.GeometryAS] retained prior version (%s)\n",e.what());
        ++s.failures;
        s.delay=2;
        if(s.candidate) {
            s.pool.cancel(s.candidate->key);
            s.pool.evict(s.candidate->key);
            s.candidate.reset();
        }
        if(s.batch) {
            for(auto& b:s.batch->pages)s.pool.cancel(b->key);
            s.batch.reset();
        }
    }
}

const std::vector<uint32_t>& FrontierRayStream::cut() const {return impl->current->cut;}

void FrontierRayStream::usage(FrontierQuota::Usage& u,uint64_t maximum) const {
    auto& s=*impl;
    // Not-yet-requested AS sizes are unknown. Report the high-detail
    // size discovered so far, never a fabricated total for unseen pages.
    u.blas={s.pinnedBytes,maximum?maximum:UINT64_MAX,s.resident,s.knownBytes};
    u.pendingBuild=s.batch?s.batch->rawBytes:0;
}
uint64_t FrontierRayStream::estimate(uint32_t id) const {
    auto& s=*impl;
    if(s.sizes[id])return s.sizes[id];
    if(s.estimates[id])return s.estimates[id];
    // Only rank yet-unseen candidates with this estimate. The actual
    // RHI size is always checked before making a native allocation.
    return std::max<uint64_t>(4096,FrontierGeometryStream::size(s.archive.pages()[id]));
}
void FrontierRayStream::settleProxies() {
    // First promotion in a constrained arena. Readers have retired, but
    // an unpublished AS can still own an in-flight build on another queue.
    auto& s=*impl;
    s.refit.reset();
    if(s.candidate) {
        s.candidate->producer->owner.wait();
        s.pool.pump();
        s.pool.evict(s.candidate->key);
        s.candidate.reset();
    }
    while(s.batch) {
        s.batch->work->owner.wait();
        s.finish();
    }
    if(s.current->cut==s.roots)return;
    s.prepare(s.roots);
    s.candidate->producer->owner.wait();
    s.pool.pump();
    s.activate();
}
void FrontierRayStream::trim(std::span<uint8_t> keep) {
    auto& s=*impl;
    for(const auto& v:{s.current,s.candidate})if(v)
        for(auto id:v->cut)keep[id]=1;
    if(s.batch)for(auto& b:s.batch->pages)keep[b->id]=1;
    for(uint32_t i=0;i<keep.size();++i)if(!keep[i] && s.sizes[i]) {
        auto b=s.cache[i].lock();
        if(!b || !s.pool.evict(b->key)) {
            keep[i]=1;
            continue;
        }
        ++s.evicted;
        s.resident-=s.sizes[i];
        s.sizes[i]=0;
        s.cache[i].reset();
    }
}

void FrontierRayStream::reference(std::vector<Pool::Name>& names) const {
    auto& s=*impl;
    for(auto& b:s.current->pages) {
        auto row=s.pool.find(b->key.name);
        if(!row || row->key!=b->key || row->acceleration!=b->handle)
            throw std::runtime_error("Stale BLAS mapping");
        names.push_back(b->key.name);
    }
    auto row=s.pool.find(s.current->key.name);
    if(!row || row->key!=s.current->key || row->acceleration!=s.input.scene->asManager.getTLAS())
        throw std::runtime_error("Stale TLAS mapping");
    names.push_back(s.current->key.name);
}

nlohmann::json FrontierRayStream::metrics(uint64_t version) const {
    auto& s=*impl;
    auto& a=s.input.scene->asManager;
    auto& db=s.input.scene->geometryMaterialDB;
    nlohmann::json out{
        {"pose",s.pose},{"edits",s.edits},{"refits",s.refits},{"blas_refits",s.blasRefits},
        {"affected",s.affected},{"material_patches",s.materialPatches},{"refit_rows",s.refitRows},
        {"last_refit",s.lastRefit},{"last_affected",s.lastUpdated},{"last_replaced",s.lastReplaced},
        {"version",version},{"tlas",a.getTlasGpuId(s.device)},{"serial",s.current->key.version},
        {"publishes",s.published},{"detached",s.discarded},{"retired",*s.retired},{"pending",bool(s.candidate || s.batch)},
        {"frozen",s.frozen},{"instances",a.getInstanceCount()},{"materials",db.getInstanceCount()},
        {"emitters",db.getEmissiveLightCount()},{"triangles",s.current->triangles},
        {"active",a.getBlasCount()},{"roots",s.roots.size()},{"builds",s.builds},{"rebuilt",s.rebuilt},{"batches",s.batches},
        {"max_batch",s.peakBatch},{"reused",s.reused},{"compaction",s.compaction},
        {"compacted",s.compacted},{"saved",s.saved},{"scratch",s.peakScratch},
        {"blas_bytes",s.resident},{"pinned",s.pinnedBytes},{"evicted",s.evicted},{"tlas_bytes",s.current->tlasBytes},{"budget",s.budget},
        {"failures",s.failures},{"error",s.lastFailure},{"pressure",s.pressure}};
    if(std::getenv("MGIP_FRONTIER_STREAM_TRACE")) {
        out["pages"]=s.current->cut;
        out["build_counts"]=s.buildCounts;
        out["source_draw"]=s.input.scene->pageDraws;
        out["source_page"]=s.current->sourcePage;
        auto& lights=out["emitter_distribution"]=nlohmann::json::array();
        for(const auto& e:db.getCpuEmissiveLights())lights.push_back({
            {"draw",s.input.scene->pageDraws.at(e.meta.x)},{"triangles",e.meta.y},
            {"probability",std::bit_cast<float>(e.meta.z)},{"cdf",std::bit_cast<float>(e.meta.w)}});
        if(auto& u=s.input.scene->lastUpdate;u.hasDirtyBounds) {
            out["bounds"]={{u.dirtyMin.x,u.dirtyMin.y,u.dirtyMin.z},
                           {u.dirtyMax.x,u.dirtyMax.y,u.dirtyMax.z}};
            out["emitter_changed"]=u.emitterChanged;
        }
    }
    return out;
}
} // namespace demo::host
