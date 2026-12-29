#include "FrontierPagePool.h"
#include "../../rhi/RHICommandBuffer.h"
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>

namespace demo {
using namespace rhi;
namespace {
void check(bool condition,const char* why) {
    if(!condition)throw std::runtime_error(why);
}
}

bool FrontierPagePool::Owner::complete() const {
    return queue && token.isValid() && queue->isComplete(token);
}
void FrontierPagePool::Owner::wait() const {
    if(queue && token.isValid() && !queue->isComplete(token))queue->wait(token);
}
uint32_t FrontierPagePool::aligned(uint32_t bytes) {
    // An allocation can be bound both as raw bytes and as a 48-byte
    // interleaved vertex stream with an integral indirect base vertex.
    check(bytes && bytes<=UINT32_MAX-47,"Invalid page extent");
    return ((bytes+47)/48)*48;
}

struct FrontierPagePool::Impl {
    struct Lease {
        Impl& pool;
        Mapping data;
        std::shared_ptr<void> object;
        uint32_t reservation{};
        bool externalImage{};
        explicit Lease(Impl& owner):pool(owner){}
        ~Lease() {
            if(!data.bytes)return;
            if(!object && !externalImage)pool.recycle(data.offset,reservation);
            else pool.totals.nativeBytes-=data.bytes;
        }
    };
    using Page=std::shared_ptr<Lease>;
    struct Job {
        Key key{};
        uint32_t priority{};
        uint64_t bytes{},serial{};
        uint32_t home{UINT32_MAX};
        bool pinned{},image{};
        std::atomic_bool cancelled{};
        std::atomic<Stage> stage{Stage::queued};
        Read read;
        Build build;
        Data data;
        std::string error;
        Page target;
    };
    using Work=std::shared_ptr<Job>;
    struct Task {
        uint32_t priority;
        Work work;
        bool operator<(const Task& other) const {
            if(priority!=other.priority)return priority<other.priority;
            return work->serial>other.work->serial;
        }
    };
    struct Slot {Work job;Page visible;};
    struct Frame {
        View view;
        uint64_t capacity{};
        std::vector<Page> pages;
        std::vector<Owner> readers;
        void retire() {
            pages.clear();
            readers.clear();
            view.epoch=0;
            view.count=0;
        }
    };
    struct Batch {
        BufferHandle staging{};
        std::unique_ptr<CommandAllocator> allocator;
        std::unique_ptr<CommandBuffer> cmd;
        Owner producer;
        std::vector<Work> jobs;
    };
    struct BuildFlight {Work job;Owner producer;std::shared_ptr<void> scratch;};

    Device& device;
    Queue* lane{};
    Config config;
    uint64_t scene{1},serial{};
    Stats totals;
    BufferHandle arena{};
    std::map<uint32_t,uint32_t> free;
    std::map<Name,Slot> slots;
    std::vector<Batch> batches;
    std::vector<Frame> frames;
    std::vector<BuildFlight> building;
    std::vector<Work> ready;
    std::mutex lock;
    std::condition_variable wake;
    bool quit{};
    std::vector<std::thread> workers;
    std::priority_queue<Task> todo;
    std::vector<Work> finished;
    uint64_t staged{};

    Impl(Device& dev,Config cfg):device(dev),config(cfg) {
        check(cfg.bytes>=48 && cfg.batchBytes>=4 && cfg.lanes && cfg.workers && cfg.readyBytes,
              "Invalid page pool configuration");
        lane=device.getQueue(QueueClass::graphics);
        check(lane!=nullptr,"No page upload queue");
        try {
            using U=BufferUsageFlags;
            arena=device.createBuffer({.size=cfg.bytes,
                .usage=U::storage|U::vertex|U::index|U::shaderDeviceAddress|U::transferDst|U::transferSrc,
                .allowGpuAddress=true,.allowArgumentTableBinding=true,.debugName="Frontier.PagePool"});
            check(!arena.isNull(),"Page arena allocation failed");
            free.emplace(0,cfg.bytes);
            batches.resize(cfg.lanes);
            frames.resize(cfg.lanes);
            for(auto& b:batches) {
                b.staging=device.createBuffer({.size=cfg.batchBytes,.usage=U::transferSrc,
                    .memoryUsage=MemoryUsage::cpuToGpu,.debugName="Frontier.PageStaging"});
                check(!b.staging.isNull(),"Page staging allocation failed");
                b.allocator=device.createCommandAllocator(QueueClass::graphics);
                b.cmd=b.allocator->createCommandBuffer();
            }
            for(uint32_t i=0;i<cfg.workers;++i)workers.emplace_back([this]{reader();});
        } catch(...) {shutdown();throw;}
    }
    ~Impl(){shutdown();}

    void shutdown() {
        for(auto& [name,s]:slots)if(s.job)s.job->cancelled=true;
        {
            std::scoped_lock guard(lock);
            quit=true;
        }
        wake.notify_all();
        for(auto& t:workers)t.join();
        for(auto& b:batches) {
            b.producer.wait();
            b.jobs.clear();
            b.cmd.reset();
            b.allocator.reset();
            if(!b.staging.isNull())device.destroyBuffer(b.staging);
        }
        for(auto& f:frames) {
            for(auto& use:f.readers)use.wait();
            f.retire();
            if(!f.view.table.isNull())device.destroyBuffer(f.view.table);
        }
        for(auto& b:building)b.producer.wait();
        building.clear();
        slots.clear();
        if(!arena.isNull())device.destroyBuffer(arena);
    }

    void reader() {
        for(;;) {
            Work task;
            {
                std::unique_lock guard(lock);
                wake.wait(guard,[&]{return quit || (!todo.empty() && staged<config.readyBytes);});
                if(quit)return;
                task=todo.top().work;
                todo.pop();
                auto initial=Stage::queued;
                if(task->cancelled || !task->stage.compare_exchange_strong(initial,Stage::reading))continue;
            }
            try {
                task->data=task->read(task->cancelled);
                check(task->data.size()==task->bytes,"Incomplete page read");
            } catch(const std::exception& e) {task->error=*e.what()?e.what():"Page read failed";}
              catch(...) {task->error="Page reader failed";}
            task->read={};
            std::scoped_lock guard(lock);
            staged+=task->data.size();
            finished.push_back(std::move(task));
        }
    }

    void collectReads() {
        std::vector<Work> done;
        {
            std::scoped_lock guard(lock);
            done.swap(finished);
        }
        for(auto& j:done) {
            ++totals.reads;
            if(j->cancelled || !j->error.empty()) {
                if(j->cancelled)++totals.stale;
                else {j->stage=Stage::failed;++totals.failed;}
                drop(j);
                continue;
            }
            j->stage=Stage::ready;
            ready.push_back(j);
        }
    }

    void drop(const Work& j) {
        const auto size=j->data.size();
        if(!size)return;
        Data{}.swap(j->data);
        {
            std::scoped_lock guard(lock);
            staged-=size;
        }
        wake.notify_all();
    }
    void enqueue(const Work& j) {
        {
            std::scoped_lock guard(lock);
            todo.push({j->priority,j});
        }
        wake.notify_one();
    }

    static bool busy(Stage s) {
        return s==Stage::queued || s==Stage::reading || s==Stage::ready || s==Stage::uploading;
    }
    void stop(const Work& j) {
        if(!j || !busy(j->stage))return;
        j->cancelled=true;
        j->stage=Stage::cancelled;
        ++totals.cancelled;
    }
    bool add(Key key,uint32_t priority,uint64_t bytes,Read read,Build build,bool pinned,
             bool image=false,uint32_t home=UINT32_MAX) {
        check(key.version,"Missing resource version");
        ++totals.requests;
        if(scene!=key.scene){++totals.stale;return false;}
        auto& slot=slots[key.name];
        auto& j=slot.job;
        if(j && key.version<j->key.version){++totals.stale;return false;}
        if(j && j->key==key) {
            if(busy(j->stage)) {
                check(j->bytes==bytes,"Size changed within one resource version");
                j->pinned|=pinned;
                if(priority>j->priority) {
                    j->priority=priority;
                    if(j->stage==Stage::queued)enqueue(j);
                }
                ++totals.coalesced;
                return false;
            }
            if(j->stage==Stage::failed)++totals.retries;
        }
        if(slot.visible && slot.visible->data.key==key) {
            check(slot.visible->data.bytes==bytes,"Published page extent changed without a version");
            slot.visible->data.pinned|=pinned;
            ++totals.coalesced;
            return false;
        }
        stop(j);
        j=std::make_shared<Job>();
        j->key=key;
        j->serial=++serial;
        j->priority=priority;
        j->home=home;
        j->pinned=pinned || (slot.visible && slot.visible->data.pinned);
        j->bytes=bytes;
        j->read=std::move(read);
        j->image=image;
        j->build=std::move(build);
        if(j->build) {
            j->stage=Stage::ready;
            ready.push_back(j);
        } else enqueue(j);
        return true;
    }

    Page reserve(const Work& j) {
        const auto bytes=(!j->pinned && config.detailStride && j->key.name.kind==Kind::geometry)?
            config.detailStride:aligned(uint32_t(j->bytes));
        auto best=free.end();
        if(j->home!=UINT32_MAX) {
            // A full-size arena can give each page a permanent address.
            // An older version may still occupy it until its table retires.
            best=free.upper_bound(j->home);
            if(best==free.begin())return {};
            --best;
            if(best->first+best->second<j->home+bytes)return {};
        } else {
            // Best fit, then lowest offset. In a constrained arena every
            // evictable page fits in every vacated detail slot.
            for(auto i=free.begin();i!=free.end();++i)if(i->second>=bytes) {
                if(best==free.end() || i->second<best->second)best=i;
                if(i->second==bytes)break;
            }
            if(best==free.end())return {};
        }
        auto [base,length]=*best;
        const uint32_t offset=j->home!=UINT32_MAX?j->home:base;
        auto page=std::make_shared<Lease>(*this);
        free.erase(best);
        if(base<offset)free.emplace(base,offset-base);
        if(base+length>offset+bytes)free.emplace(offset+bytes,base+length-offset-bytes);
        page->reservation=bytes;
        page->data={j->key,j->serial,j->bytes,offset,j->pinned};
        totals.usedBytes+=bytes;
        totals.peakBytes=std::max(totals.peakBytes,totals.usedBytes);
        return page;
    }

    void recycle(uint32_t offset,uint32_t bytes) {
        totals.usedBytes-=bytes;
        auto next=free.lower_bound(offset);
        if(next!=free.begin()) {
            auto before=std::prev(next);
            if(before->first+before->second==offset) {
                offset=before->first;
                bytes+=before->second;
                free.erase(before);
            }
        }
        if(next!=free.end() && next->first==offset+bytes) {
            bytes+=next->second;
            free.erase(next);
        }
        free.emplace(offset,bytes);
    }

    void publish(const Work& j) {
        auto it=slots.find(j->key.name);
        if(j->cancelled || j->key.scene!=scene || it==slots.end() || it->second.job!=j) {
            ++totals.stale;
            j->target.reset();
            return;
        }
        j->target->data.pinned=j->pinned;
        it->second.visible=std::move(j->target);
        j->stage=Stage::published;
        ++totals.published;
    }
    void collectUploads() {
        for(auto& b:batches)if(!b.jobs.empty() && b.producer.complete()) {
            for(auto& j:b.jobs)publish(j);
            b.jobs.clear();
        }
        std::erase_if(building,[&](auto& b){
            if(!b.producer.complete())return false;
            publish(b.job);
            return true;
        });
    }

    void submit(Batch& b) {
        auto* dst=static_cast<std::byte*>(device.mapBuffer(b.staging));
        check(dst,"Staging map failed");
        uint32_t cursor=0;
        for(auto& j:b.jobs) {
            std::memcpy(dst+cursor,j->data.data(),j->data.size());
            cursor+=uint32_t(j->bytes);
            drop(j);
        }
        device.unmapBuffer(b.staging);
        if(b.producer.token.isValid())b.allocator->reset(b.producer.token);
        auto& cmd=*b.cmd;
        cmd.begin(*b.allocator);
        cmd.beginEvent("Frontier.PageUpload");
        using RS=ResourceState;
        const BufferBarrier incoming[]={{arena,totals.copies?RS::ShaderRead:RS::Undefined,RS::TransferDst}};
        cmd.resourceBarrier({},incoming);
        auto* copy=cmd.beginComputePass();
        cursor=0;
        for(auto& j:b.jobs) {
            j->stage=Stage::uploading;
            copy->copyBuffer(b.staging,cursor,arena,j->target->data.offset,j->bytes);
            cursor+=uint32_t(j->bytes);
        }
        cmd.endEncoding();
        const BufferBarrier outgoing[]={{arena,RS::TransferDst,RS::ShaderRead}};
        cmd.resourceBarrier({},outgoing);
        cmd.endEvent();
        cmd.end();
        CommandBuffer* batch[]={&cmd};
        b.producer={lane,lane->submit({.commandBuffers=batch})};
        check(b.producer.token.isValid(),"Invalid upload token");
        totals.uploaded+=cursor;
        totals.copies+=b.jobs.size();
        ++totals.submitted;
    }

    void submitNative(const Work& j) {
        try {
            auto page=std::make_shared<Lease>(*this);
            auto n=j->build();
            if(n.handle.isNull() || !n.object || !n.producer.queue || !n.producer.token.isValid()) {
                n.producer.wait();
                throw std::runtime_error("Native page did not supply a valid object and producer");
            }
            page->object=std::move(n.object);
            page->data={j->key,j->serial,j->bytes,0,j->pinned,n.handle};
            totals.nativeBytes+=j->bytes;
            j->target=std::move(page);
            building.push_back({j,n.producer,std::move(n.temporary)});
            j->stage=Stage::uploading;
            ++totals.submitted;
        } catch(const std::exception& e) {
            j->stage=Stage::failed;
            j->error=e.what();
            ++totals.failed;
        }
        j->build={};
    }

    void retireFrames() {
        for(auto& f:frames) {
            if(f.readers.empty())continue;
            if(std::all_of(f.readers.begin(),f.readers.end(),[](auto& use){return use.complete();})) {
                f.retire();
                ++totals.retiredFrames;
            }
        }
    }
    Frame& lookup(View v) {
        for(auto& f:frames)if(v.epoch && f.view.epoch==v.epoch && f.view.table==v.table && f.view.count==v.count)
            return f;
        throw std::logic_error("Stale Frontier page table");
    }
    View begin(std::span<const Name> names) {
        check(!names.empty() && names.size_bytes()<=UINT32_MAX &&
              names.size()<=UINT32_MAX/sizeof(Row),"Invalid page table size");
        retireFrames();
        auto it=std::find_if(frames.begin(),frames.end(),[](auto& f){return !f.view;});
        if(it==frames.end()) {++totals.tablePressure;return {};}
        auto& frame=*it;
        const auto bytes=names.size()*sizeof(Row);
        if(frame.capacity<bytes) {
            auto table=device.createBuffer({.size=bytes,
                .usage=BufferUsageFlags::storage|BufferUsageFlags::transferSrc,
                .memoryUsage=MemoryUsage::cpuToGpu,.allowArgumentTableBinding=true,
                .debugName="Frontier.FramePages"});
            check(!table.isNull(),"Page table allocation");
            if(!frame.view.table.isNull())device.destroyBuffer(frame.view.table);
            frame.view.table=table;
            totals.tableBytes+=bytes-frame.capacity;
            frame.capacity=bytes;
        }
        std::vector<Row> rows(names.size());
        std::vector<Page> references(names.size());
        for(size_t i=0;i<names.size();++i) {
            auto& r=rows[i];
            r.kind=uint32_t(names[i].kind);r.id=names[i].id;r.scene=scene;
            auto found=slots.find(names[i]);
            if(found==slots.end() || !found->second.visible)continue;
            auto& p=references[i]=found->second.visible;
            auto& m=p->data;
            r.serial=m.serial;
            r.bytes=m.bytes;
            r.version=m.key.version;
            r.offset=m.offset;
            r.flags=1u|(m.pinned?2u:0u);
            if(!m.acceleration.isNull())r.accelerationId=device.getAccelerationStructureGpuId(m.acceleration);
        }
        auto* dst=device.mapBuffer(frame.view.table);
        check(dst,"Page table map");
        std::memcpy(dst,rows.data(),bytes);
        device.unmapBuffer(frame.view.table);
        frame.pages=std::move(references);
        frame.view.epoch=++serial;
        frame.view.count=uint32_t(rows.size());
        return frame.view;
    }

    void pump(uint32_t limit) {
        retireFrames();
        collectUploads();
        collectReads();
        if(ready.empty())return;
        std::sort(ready.begin(),ready.end(),[](auto& a,auto& b) {
            if(a->pinned!=b->pinned)return a->pinned;
            if(a->priority!=b->priority)return a->priority>b->priority;
            return a->serial<b->serial;
        });
        std::vector<Batch*> available;
        for(auto& b:batches)if(b.jobs.empty())available.push_back(&b);
        std::vector<uint32_t> left(available.size(),config.batchBytes);
        std::erase_if(ready,[&](auto& j){
            if(j->cancelled) {
                drop(j);
                j->build={};
                return true;
            }
            if(j->image)return j->stage!=Stage::ready;
            if(!limit)return false;
            if(j->build) {
                submitNative(j);
            } else {
                auto slot=std::find_if(left.begin(),left.end(),[&](auto bytes){return bytes>=j->bytes;});
                if(slot==left.end())return false;
                j->target=reserve(j);
                if(!j->target){++totals.pressure;return false;}
                available[slot-left.begin()]->jobs.push_back(j);
                *slot-=uint32_t(j->bytes);
            }
            --limit;
            return true;
        });
        for(auto* batch:available)if(!batch->jobs.empty())submit(*batch);
    }
};

FrontierPagePool::FrontierPagePool(Device& device,Config config)
    :impl(std::make_unique<Impl>(device,config)) {}
FrontierPagePool::~FrontierPagePool()=default;
uint64_t FrontierPagePool::scene() const {return impl->scene;}
uint64_t FrontierPagePool::newScene() {
    for(auto& [id,s]:impl->slots)impl->stop(s.job);
    impl->slots.clear();
    return ++impl->scene;
}
bool FrontierPagePool::request(Key key,uint32_t priority,uint32_t bytes,Read read,bool pinned,uint32_t home) {
    check((key.name.kind==Kind::texture || key.name.kind==Kind::geometry) && read &&
          bytes%4==0 && bytes<=impl->config.batchBytes && aligned(bytes)<=impl->config.bytes,
          "Invalid page size, kind or reader");
    auto stride=impl->config.detailStride;
    if(stride && !pinned && key.name.kind==Kind::geometry)
        check(stride%48==0 && stride>=bytes && stride<=impl->config.bytes,"Invalid detail slot");
    if(home!=UINT32_MAX)
        check(!stride && home%48==0 && home<=impl->config.bytes-aligned(bytes),"Invalid page address");
    return impl->add(key,priority,bytes,std::move(read),{},pinned,false,home);
}
bool FrontierPagePool::requestImage(Key key,uint32_t priority,uint32_t bytes,Read read) {
    check(key.name.kind==Kind::texture && bytes && bytes<=impl->config.readyBytes && read,
          "Invalid image page");
    return impl->add(key,priority,bytes,std::move(read),{},false,true);
}
std::span<const std::byte> FrontierPagePool::texels(Key key) const {
    auto it=impl->slots.find(key.name);
    if(it==impl->slots.end())return {};
    const auto& j=it->second.job;
    if(!j || j->key!=key || !j->image || j->stage!=Stage::ready)return {};
    return j->data;
}
void FrontierPagePool::submittedImage(Key key,uint32_t slot,Owner owner) {
    check(!texels(key).empty() && owner.queue && owner.token.isValid(),"Missing staged image or producer");
    auto& j=impl->slots.at(key.name).job;
    auto page=std::make_shared<Impl::Lease>(*impl);
    page->externalImage=true;
    page->data={j->key,j->serial,j->bytes,slot,false,{}};
    impl->totals.nativeBytes+=j->bytes;
    impl->totals.uploaded+=j->bytes;
    ++impl->totals.copies;
    j->target=std::move(page);
    j->stage=Stage::uploading;
    impl->building.push_back({j,owner,{}});
    impl->drop(j);
}
bool FrontierPagePool::build(Key key,uint32_t priority,uint64_t bytes,Build build,bool pinned) {
    check((key.name.kind==Kind::blas || key.name.kind==Kind::tlas) && bytes && build,
          "Invalid AS builder or identity");
    return impl->add(key,priority,bytes,{},std::move(build),pinned);
}
bool FrontierPagePool::cancel(Key key) {
    auto it=impl->slots.find(key.name);
    if(it==impl->slots.end() || !it->second.job || it->second.job->key!=key ||
       !Impl::busy(it->second.job->stage))return false;
    impl->stop(it->second.job);
    return true;
}
bool FrontierPagePool::evict(Key key) {
    auto it=impl->slots.find(key.name);
    if(it==impl->slots.end())return false;
    auto& s=it->second;
    if(!s.visible || s.visible->data.key!=key || s.visible->data.pinned)return false;
    s.visible.reset();
    if(s.job && s.job->stage==Stage::published)s.job->stage=Stage::absent;
    ++impl->totals.evicted;
    return true;
}
void FrontierPagePool::pump(uint32_t maxJobs){impl->pump(maxJobs);}
FrontierPagePool::Stage FrontierPagePool::status(Key key) const {
    auto it=impl->slots.find(key.name);
    if(it!=impl->slots.end()) {
        if(auto& j=it->second.job;j && j->key==key)return j->stage;
        if(auto& p=it->second.visible;p && p->data.key==key)return Stage::published;
    }
    return Stage::absent;
}
std::string FrontierPagePool::error(Key key) const {
    return status(key)==Stage::failed?impl->slots.at(key.name).job->error:std::string{};
}
std::optional<FrontierPagePool::Mapping> FrontierPagePool::find(Name id) const {
    auto i=impl->slots.find(id);
    if(i!=impl->slots.end() && i->second.visible)return i->second.visible->data;
    return {};
}
FrontierPagePool::View FrontierPagePool::begin(std::span<const Name> names) {return impl->begin(names);}
std::optional<FrontierPagePool::Mapping> FrontierPagePool::row(View v,uint32_t index) const {
    auto& p=impl->lookup(v).pages.at(index);
    if(p)return p->data;
    return {};
}
void FrontierPagePool::submitted(View v,std::span<const Owner> uses) {
    auto& f=impl->lookup(v);
    check(f.readers.empty() && !uses.empty(),"Missing or duplicate page table submission");
    for(auto& use:uses)check(use.queue && use.token.isValid() && use.token.queue==use.queue->identity(),
                            "Invalid page table reader token");
    f.readers.assign(uses.begin(),uses.end());
}
void FrontierPagePool::discard(View v) {
    auto& f=impl->lookup(v);
    check(f.readers.empty(),"Page table still in flight");
    f.retire();
}
FrontierPagePool::Stats FrontierPagePool::stats() const {
    auto s=impl->totals;
    std::vector<const Impl::Lease*> retiring;
    for(auto& frame:impl->frames)if(frame.view) {
        ++s.frames;
        for(auto& page:frame.pages)if(page) {
            auto i=impl->slots.find(page->data.key.name);
            if(i==impl->slots.end() || i->second.visible!=page)retiring.push_back(page.get());
        }
    }
    std::sort(retiring.begin(),retiring.end(),std::less<>{});
    retiring.erase(std::unique(retiring.begin(),retiring.end()),retiring.end());
    for(auto p:retiring)s.retiringBytes+=p->reservation?p->reservation:p->data.bytes;
    for(auto& [name,slot]:impl->slots) {
        if(slot.visible) {
            ++s.resident;
            s.residentBytes+=slot.visible->data.bytes;
        }
        if(slot.job && Impl::busy(slot.job->stage)) {
            ++s.pending;
            s.pendingGeometry+=name.kind==Kind::geometry;
        }
    }
    {
        std::scoped_lock guard(impl->lock);
        s.stagedBytes=impl->staged;
    }
    return s;
}
BufferHandle FrontierPagePool::arena() const {return impl->arena;}
uint32_t FrontierPagePool::detailStride() const {return impl->config.detailStride;}
uint32_t FrontierPagePool::capacity() const {return impl->config.bytes;}

} // namespace demo
