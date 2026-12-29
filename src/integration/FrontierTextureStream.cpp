#include "FrontierTextureStream.h"
#include "../rhi/RHICommandBuffer.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>

namespace demo::host {
using namespace rhi;
namespace {
using RS=ResourceState;
constexpr uint64_t maxPitch=FrontierVirtualTexture::maxPitch;
constexpr uint64_t pitchBytes=(maxPitch*maxPitch*4+255)&~255ull;
constexpr uint64_t rowBytes=FrontierVirtualTexture::tableWidth*4;
constexpr auto emptySlot=UINT32_MAX;
}

void FrontierTextureStream::Frame::wait() const {
    read.owner.wait();
    fence.owner.wait();
    upload.owner.wait();
}

CommandBuffer& FrontierTextureStream::Work::begin(Device& device,QueueClass lane) {
    if(!allocator) {
        owner.queue=device.getQueue(lane);
        allocator=device.createCommandAllocator(lane);
        cmd=allocator->createCommandBuffer();
    }
    if(owner.token.isValid())allocator->reset(owner.token);
    cmd->begin(*allocator);
    return *cmd;
}

void FrontierTextureStream::Work::submit(SubmissionToken wait) {
    cmd->end();
    CommandBuffer* work[]={cmd.get()};
    SubmitWaitPoint point{.submission=wait};
    owner.token=owner.queue->submit({.commandBuffers=work,
        .waitPoints=std::span(&point,wait.isValid()?1:0),.debugLabel="Frontier.VT"});
    if(!owner.token.isValid())throw std::runtime_error("Virtual texture queue submission failed");
}

FrontierTextureStream::FrontierTextureStream(ISceneUpload& host,VT& images,Pool* shared)
    :service(host),device(*host.frontierDevice()),vt(images),
     ownPool(shared?nullptr:std::make_unique<Pool>(device,Pool::Config{.bytes=48,.batchBytes=48,.lanes=1,.workers=2})),
     pool(shared?*shared:*ownPool),last(vt.pages.size()),loads(vt.pages.size()),wanted(vt.pages.size()),
     bytes(prefix+vt.pages.size()*sizeof(Histogram)),trace(std::getenv("MGIP_FRONTIER_STREAM_TRACE")!=nullptr) {
    if(bytes<=prefix || bytes>UINT32_MAX)throw std::runtime_error("Unsupported texture feedback range");
    try {
        for(unsigned k=0;k<2;++k)slots[k].assign(vt.atlases[k].capacity,emptySlot);
        budget(0);
        for(uint32_t i=0;i<vt.pages.size();++i) {
            const auto& p=vt.pages[i];
            if(p.slot!=emptySlot) {
                auto& slot=slots[vt.images[p.image].format].at(p.slot);
                // All mip-tail levels of one image alias a physical tile.
                if(slot==emptySlot)++occupied;
                slot=i;
            }
        }
        using B=BufferUsageFlags;
        feedback=device.createBuffer({.size=bytes,.usage=B::storage|B::transferSrc|B::transferDst,
            .allowArgumentTableBinding=true,.debugName="Frontier.VT.Histogram"});
        zero=device.createBuffer({.size=bytes,.usage=B::transferSrc,
            .memoryUsage=MemoryUsage::cpuToGpu,.debugName="Frontier.VT.Zero"});
        auto* dst=device.mapBuffer(zero);
        if(!dst || feedback.isNull())throw std::runtime_error("Cannot allocate texture feedback");
        std::memset(dst,0,bytes);
        device.unmapBuffer(zero);
        for(auto& f:frames) {
            f.staging=device.createBuffer({.size=prefix+maxJobs*(pitchBytes+2*rowBytes),.usage=B::transferSrc,
                .memoryUsage=MemoryUsage::cpuToGpu,.debugName="Frontier.VT.Patches"});
            f.readback=device.createBuffer({.size=bytes,.usage=B::transferDst,
                .memoryUsage=MemoryUsage::gpuToCpu,.debugName="Frontier.VT.Readback"});
            if(f.staging.isNull() || f.readback.isNull())throw std::runtime_error("VT staging allocation failed");
        }
        service.bindTextureFeedback(feedback);
    } catch(...) {release();throw;}
}

void FrontierTextureStream::release() {
    for(auto& f:frames) {
        f.wait();
        // Metal command buffers borrow allocator storage until destruction.
        for(auto* w:{&f.read,&f.fence,&f.upload}) {
            w->cmd.reset();
            w->allocator.reset();
        }
        if(!f.staging.isNull())device.destroyBuffer(f.staging);
        if(!f.readback.isNull())device.destroyBuffer(f.readback);
    }
    service.bindTextureFeedback({});
    for(auto h:{feedback,zero})if(!h.isNull())device.destroyBuffer(h);
}
FrontierTextureStream::~FrontierTextureStream(){release();}

FrontierTextureStream::Pool::Key FrontierTextureStream::key(uint32_t i) const {
    return {{Pool::Kind::texture,i+1ull},pool.scene(),1};
}

FrontierQuota::Demand FrontierTextureStream::usage() const {
    auto fixed=vt.direct+vt.tableBytes;
    return {fixed+vt.slotBytes*vt.images.size(),fixed+vt.slotBytes*(slots[0].size()+slots[1].size()),
            fixed+vt.slotBytes*occupied,vt.direct+vt.logical};
}
void FrontierTextureStream::budget(uint64_t bytes) {
    auto floor=usage().pinned;
    auto total=slots[0].size()+slots[1].size()-vt.images.size();
    auto free=bytes?std::min<uint64_t>(total,bytes>floor?(bytes-floor)/vt.slotBytes:0):total;
    for(size_t k=0;k<2;++k) {
        auto tails=vt.atlases[k].tails;
        auto room=slots[k].size()-tails;
        auto count=total?free*room/total:0;
        limits[k]=uint32_t(tails+count);
        free-=count;
        total-=room;
    }
}

void FrontierTextureStream::consume(Frame& f) {
    auto view=device.mapBufferRange(f.readback,{.size=bytes,.mode=BufferMapMode::read,.invalidateBeforeRead=true});
    if(!view.succeeded() || !view.value.data)throw std::runtime_error("Texture feedback map failed");
    std::memcpy(&readFloor,view.value.data,sizeof(readFloor));
    const auto* histogram=reinterpret_cast<const Histogram*>(static_cast<const std::byte*>(view.value.data)+prefix);
    std::array<uint32_t,2> screenDemand{},secondaryDemand{};
    fineHit=fineMiss=0;
    processed=f.id;
    previousScreen.swap(seenScreen);
    seenScreen.clear();seenRay.clear();requested.clear();
    std::fill(wanted.begin(),wanted.end(),false);
    lastPressure=lastHit=lastMiss=screenMiss=rayMiss=0;
    for(uint32_t i=0;i<vt.pages.size();++i) {
        auto [s,r,original]=histogram[i];
        const auto& page=vt.pages[i];
        if(s || original) {
            if(page.slot==emptySlot)++fineMiss;else ++fineHit;
            const auto k=vt.images[page.image].format;
            if(!page.pinned) {
                if(s)++screenDemand[k];else ++secondaryDemand[k];
            }
        }
        if(!s && !r)continue;
        if(s)seenScreen.push_back(i);
        if(r)seenRay.push_back(i);
        screen+=s;ray+=r;
        last[i]=processed;
        const auto& p=vt.pages[i];
        if(p.slot==emptySlot) {
            ++lastMiss;
            screenMiss+=s>0;
            rayMiss+=r>0;
        } else ++lastHit;
        if(!p.pinned)requested.push_back(i);
    }
    fineHits+=fineHit;
    fineMisses+=fineMiss;
    const auto previousFloor=rayFloor;
    rayFloor=0;
    // One coarser mip covers up to four child tiles. Use the original
    // unfiltered histogram, so pressure cannot oscillate due to our own
    // feedback decision or stick when the camera leaves a busy view.
    for(uint32_t k=0;k<2;++k) {
        const auto& a=vt.atlases[k];
        uint32_t budget=limits[k]-a.tails;
        if(!secondaryDemand[k] || screenDemand[k]+secondaryDemand[k]<=budget)continue;
        uint64_t room=budget>screenDemand[k]?budget-screenDemand[k]:1;
        uint32_t floor=0;
        while(room<secondaryDemand[k]){room*=4;++floor;}
        rayFloor=std::max(floor,rayFloor);
    }
    // Rank screen and ray hits together. Give visible samples priority but
    // retain off-screen textures used by mirrors even with no primary hit.
    auto score=[&](uint32_t i){
        const auto& h=histogram[i];
        return (uint64_t(h.screen)*2+h.ray)*(vt.pages[i].slot==emptySlot?8:9);
    };
    std::sort(requested.begin(),requested.end(),[&](auto a,auto b){
        // Primary visibility is the source of every later ray. Preserve
        // its footprint before distributing spare capacity to other hits.
        if(bool(histogram[a].screen)!=bool(histogram[b].screen))return histogram[a].screen!=0;
        auto x=score(a),y=score(b);
        return x==y?a<b:x>y;
    });
    if(trace) {
        priorities.clear();
        for(auto i:requested)priorities.push_back({i,vt.images[vt.pages[i].image].format,
            histogram[i].screen,histogram[i].ray,vt.pages[i].slot!=emptySlot});
    }
    device.unmapBuffer(f.readback);
    std::array<uint32_t,2> use{};
    for(auto i:requested) {
        auto k=vt.images[vt.pages[i].image].format;
        auto& a=vt.atlases[k];
        wanted[i]=use[k]++<limits[k]-a.tails;
        lastPressure+=!wanted[i];
    }
    // When a full set was installed at scene load, restore the same
    // residency after lifting a temporary quota. Otherwise one-off
    // secondary hits can keep cancelling the same page before its upload.
    // Screen and current ray misses always go first.
    if(occupied<slots[0].size()+slots[1].size()) {
        for(uint32_t i=0;i<vt.pages.size();++i) {
            const auto& p=vt.pages[i];
            if(p.slot!=emptySlot || wanted[i])continue;
            auto k=vt.images[p.image].format;
            if(vt.atlases[k].full && limits[k]==vt.atlases[k].capacity) {
                wanted[i]=true;
                requested.push_back(i);
            }
        }
    }
    // Anisotropic footprints, disjoint emitters and odd extents do not
    // necessarily achieve the ideal four-to-one page reduction. Confirm
    // contention on completed samples before backing off again. Never
    // evict usable detail just to hit a target level.
    const bool stationary=rayFloor && seenScreen==previousScreen;
    if(stationary)rayFloor=std::max(rayFloor,previousFloor);
    if(stationary && readFloor==rayFloor && lastPressure && rayMiss) {
        if(++congested>=3) {
            rayFloor=std::min(14u,rayFloor+1);
            congested=0;
        }
    } else congested=0;
    hits+=lastHit;misses+=lastMiss;oversubscribed+=lastPressure;
}

void FrontierTextureStream::schedule() {
    pool.pump();
    for(auto i:pending) {
        if(pool.status(key(i))==Pool::Stage::failed)
            throw std::runtime_error("Cannot decode texture page: "+pool.error(key(i)));
        if(!wanted[i])pool.cancel(key(i));
    }
    pending.clear();
    for(auto i:requested) {
        if(!wanted[i] || vt.pages[i].slot!=emptySlot)continue;
        if(pending.size()>=maxJobs*2)break;
        // Capture immutable source and coordinates, never the session.
        uint32_t priority=uint32_t(maxJobs*2-pending.size());
        requests+=pool.requestImage(key(i),priority,vt.slotBytes,
            [source=&vt,page=vt.pages[i]](const std::atomic_bool& cancelled) {
                if(cancelled)return Pool::Data{};
                Pool::Data pixels(source->slotBytes);
                source->extract(page,reinterpret_cast<uint8_t*>(pixels.data()),source->pitch*4);
                return pixels;
            });
        pending.push_back(i);
    }
}

void FrontierTextureStream::publish(Frame& f,bool allowUpdates) {
    std::set<std::pair<uint32_t,uint32_t>> dirty;
    auto change=[&](uint32_t id,uint32_t value){
        auto& image=vt.images[vt.pages[id].image];
        uint32_t index=VT::header+id-image.first;
        image.table[index]=value;
        dirty.emplace(vt.pages[id].image,index/VT::tableWidth);
    };
    latest.clear();removed.clear();
    auto* dst=static_cast<uint8_t*>(device.mapBuffer(f.staging));
    if(!dst)throw std::runtime_error("Cannot map VT staging buffer");
    std::vector<BufferTextureCopyDesc> copies;
    std::vector<TextureBarrier> barriers;
    std::array<std::vector<SparseTextureMapping>,2> mappings;
    auto target=[&](uint32_t i) {
        auto t=service.frontierTexture(i);
        if(t.isNull())throw std::runtime_error("Unbound page table or physical atlas");
        if(std::none_of(barriers.begin(),barriers.end(),[&](auto& b){return b.texture==t;}))
            barriers.push_back({t,RS::ShaderRead,RS::TransferDst});
        return t;
    };
    uint64_t cursor=0;
    // Both uploads and shrink-only removals patch tables in this submission.
    // Prepopulated all-resident atlases have no IO job until first eviction.
    auto canRelease=[&](uint32_t i) {
        return !loads[i] || pool.status(key(i))==Pool::Stage::published;
    };
    auto retire=[&](uint32_t k,uint32_t j) {
        auto& slot=slots[k][j];
        if(loads[slot] && !pool.evict(key(slot)))throw std::runtime_error("Invalid VT replacement");
        auto& page=vt.pages[slot];
        if(vt.atlases[k].placed)mappings[k].push_back({page.address,UINT32_MAX});
        page.slot=emptySlot;
        change(slot,0);
        removed.push_back(slot);
        ++evictions;
        --occupied;
        slot=emptySlot;
    };
    uint32_t jobs=0;
    if(allowUpdates)for(uint32_t k=0;k<slots.size();++k) {
        const auto& a=vt.atlases[k];
        const bool restore=a.full && !a.placed && limits[k]==a.capacity && rearranged[k];
        if(restore)rearranged[k]=false;
        for(uint32_t j=restore?a.tails:limits[k];j<slots[k].size();++j) {
            auto id=slots[k][j];
            if(id==emptySlot || (restore && vt.pages[id].address==j))continue;
            if(jobs<maxJobs && canRelease(id)) {
                retire(k,j);
                ++jobs;
            } else if(restore)rearranged[k]=true;
        }
    }
    for(auto i:pending) {
        if(!allowUpdates || jobs==maxJobs)break;
        auto data=pool.texels(key(i));
        if(data.empty())continue;
        auto& p=vt.pages[i];
        auto k=vt.images[p.image].format;
        const auto& a=vt.atlases[k];
        auto& set=slots[k];
        uint32_t slot=emptySlot;
        // Returning to a full atlas must restore the original sampling
        // coordinates. Moving a page changes the rounding of normalized
        // physical UVs even when the texels and virtual gradients agree.
        if(a.full && !a.placed && limits[k]==a.capacity) {
            if(set[p.address]==emptySlot)slot=p.address;
        } else for(uint32_t j=a.tails;j<limits[k];++j) {
            auto other=set[j];
            if(other==emptySlot){slot=j;break;}
            if(wanted[other] || !canRelease(other))continue;
            if(slot==emptySlot || last[other]<last[set[slot]])slot=j;
        }
        if(slot==emptySlot)continue;
        if(set[slot]!=emptySlot)retire(k,slot);
        ++jobs;
        ++occupied;
        if(a.full && !a.placed && slot!=p.address)rearranged[k]=true;
        set[slot]=i;
        p.slot=slot;
        const auto address=a.address(p);
        if(a.placed)mappings[k].push_back({address,slot});
        change(i,vt.origin(p,slot));
        if(loads[i]++)++revisits;
        latest.push_back(i);
        std::memcpy(dst+cursor,data.data(),data.size());
        copies.push_back({.buffer=f.staging,.bufferOffset=cursor,.texture=target(a.texture),
            .textureOffset={int32_t(address%a.columns*a.pitch),int32_t(address/a.columns*a.pitch),0},
            .width=a.pitch,.height=a.pitch});
        cursor+=pitchBytes;
    }
    if(!latest.empty() || !removed.empty())++version;
    for(auto [index,row]:dirty) {
        const auto& image=vt.images[index];
        std::memcpy(dst+cursor,image.table.data()+row*VT::tableWidth,rowBytes);
        copies.push_back({.buffer=f.staging,.bufferOffset=cursor,.texture=target(image.texture),
            .textureOffset={0,int32_t(row),0},.width=VT::tableWidth,.height=1});
        cursor+=rowBytes;
        tableBytes+=rowBytes;
    }
    std::memset(dst+cursor,0,prefix);
    std::memcpy(dst+cursor,&rayFloor,sizeof(rayFloor));
    device.unmapBuffer(f.staging);
    for(size_t k=0;k<mappings.size();++k) {
        if(mappings[k].empty())continue;
        auto atlas=service.frontierTexture(vt.atlases[k].texture);
        if(!device.updateSparseTexture(atlas,mappings[k]))
            throw std::runtime_error("Cannot update sparse atlas mapping");
    }
    // Graphics observes every previous graphics submission. Its frame
    // token covers the async visibility join. Publish atlas data and the
    // table patches in one submission, before either lane starts sampling.
    auto& cmd=f.upload.begin(device,QueueClass::graphics);
    cmd.beginEvent("Frontier.VT.Publish");
    const BufferBarrier before[]={{feedback,frame?RS::TransferSrc:RS::Undefined,RS::TransferDst}};
    cmd.resourceBarrier(barriers,before);
    auto* copy=cmd.beginComputePass();
    copy->copyBuffer(f.staging,cursor,feedback,0,prefix);
    copy->copyBuffer(zero,prefix,feedback,prefix,bytes-prefix);
    for(auto& region:copies)copy->copyBufferToTexture(region);
    cmd.endEncoding();
    const BufferBarrier after[]={{feedback,RS::TransferDst,RS::ShaderWrite}};
    for(auto& b:barriers)std::swap(b.before,b.after);
    cmd.resourceBarrier(barriers,after);
    cmd.endEvent();
    f.upload.submit();
    for(auto i:latest)pool.submittedImage(key(i),vt.pages[i].slot,f.upload.owner);
    transfers+=latest.size();
    if(device.queryCapabilities().extensionAsyncCompute) {
        f.fence.begin(device,QueueClass::compute);
        f.fence.submit(f.upload.owner.token);
    }
}

bool FrontierTextureStream::begin(bool allowUpdates) {
    auto& f=frames[frame%frames.size()];
    f.wait(); // Wait only when recycling this frame's staging/readback.
    while(oldest<frame) {
        auto& r=frames[oldest%frames.size()];
        if(!r.read.owner.complete())break;
        if(r.sampled)consume(r);
        ++oldest;
    }
    schedule();
    publish(f,allowUpdates);
    const bool changed=!latest.empty() || !removed.empty();
    if(changed)service.frontierMaterialChanged();
    return changed;
}

void FrontierTextureStream::submitted(SubmissionToken rendered,bool sampled) {
    auto& f=frames[frame%frames.size()];
    auto& cmd=f.read.begin(device,QueueClass::graphics);
    cmd.beginEvent("Frontier.VT.Readback");
    const BufferBarrier before[]={{feedback,RS::ShaderWrite,RS::TransferSrc}};
    cmd.resourceBarrier({},before);
    auto* copy=cmd.beginComputePass();
    copy->copyBuffer(feedback,0,f.readback,0,bytes);
    cmd.endEncoding();
    cmd.endEvent();
    f.read.submit(rendered);
    f.id=++frame;
    f.sampled=sampled;
}

nlohmann::json FrontierTextureStream::metrics() const {
    auto r=vt.metrics();
    r.update({{"slot_limits",limits},{"active_slots",occupied},{"maps",vt.sparse?transfers:0},{"unmaps",vt.sparse?evictions:0},
              {"frame",frame},{"feedback",processed},{"version",version},
              {"screen",screen},{"rays",ray},{"last_screen",seenScreen.size()},{"last_ray",seenRay.size()},
              {"requests",requests},{"hits",hits},{"misses",misses},{"last_hits",lastHit},
              {"fine_misses",fineMisses},{"fine_hits",fineHits},{"last_fine_misses",fineMiss},
              {"last_fine_hits",fineHit},{"ray_floor",rayFloor},{"feedback_floor",readFloor},
              {"screen_misses",screenMiss},{"ray_misses",rayMiss},
              {"last_misses",lastMiss},{"evictions",evictions},{"revisits",revisits},
              {"uploads",transfers},{"transfer_bytes",transfers*vt.slotBytes},
              {"table_updates",tableBytes},{"pressure",oversubscribed},{"last_pressure",lastPressure},
              {"staging_bytes",frames.size()*(prefix+maxJobs*(pitchBytes+2*rowBytes))},
              {"feedback_bytes",(frames.size()+2)*bytes}});
    if(trace) {
        r["screen_ids"]=seenScreen;r["ray_ids"]=seenRay;
        r["added"]=latest;r["removed"]=removed;
        r["mapped"]=slots;r["priorities"]=priorities;
    }
    return r;
}
} // namespace demo::host
