#include "../../src/integration/FrontierGeometryStream.h"
#include "../../src/integration/FrontierQuota.h"
#include "../../src/render/renderer/RendererSettings.h"
#include "../../src/rhi/RHICommandBuffer.h"
#include "../../src/rhi/RHIFactory.h"

#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace demo;
using namespace demo::rhi;
using namespace demo::host;
using Pool=FrontierPagePool;
using Kind=Pool::Kind;
using Stage=Pool::Stage;
void require(bool ok,const char* why) {if(!ok)throw std::runtime_error(why);}

template<class F> void until(F condition,const char* why) {
    const auto started=std::chrono::steady_clock::now();
    while(!condition()) {
        if(std::chrono::steady_clock::now()-started>std::chrono::seconds(20))
            throw std::runtime_error(why);
        std::this_thread::yield();
    }
}
void drain(Pool& p) {
    until([&]{p.pump();return p.stats().pending==0;},"pending work did not converge");
}
auto reader(unsigned n,unsigned char value) {
    return [=](const std::atomic_bool&){return Pool::Data(n,std::byte(value));};
}

struct Commands {
    Device& d;
    Queue* queue;
    std::unique_ptr<CommandAllocator> allocator;
    std::unique_ptr<CommandBuffer> cmd;
    BufferHandle buffer{};
    explicit Commands(Device& device,QueueClass type=QueueClass::graphics)
        :d(device),queue(d.getQueue(type)),allocator(d.createCommandAllocator(type)),
         cmd(allocator->createCommandBuffer()) {}
    ~Commands() {
        cmd.reset();
        if(!buffer.isNull())d.destroyBuffer(buffer);
    }
    Pool::Owner send() {
        cmd->end();
        CommandBuffer* list[]={cmd.get()};
        return {queue,queue->submit({.commandBuffers=list})};
    }
    Pool::Data read(BufferHandle arena,uint32_t bytes) {
        buffer=d.createBuffer({bytes,BufferUsageFlags::transferDst,MemoryUsage::gpuToCpu});
        cmd->begin(*allocator);
        const BufferBarrier before[]={{arena,ResourceState::ShaderRead,ResourceState::TransferSrc}};
        cmd->resourceBarrier({},before);
        cmd->beginComputePass()->copyBuffer(arena,0,buffer,0,bytes);
        cmd->endEncoding();
        const BufferBarrier after[]={{arena,ResourceState::TransferSrc,ResourceState::ShaderRead}};
        cmd->resourceBarrier({},after);
        send().wait();
        Pool::Data result(bytes);
        auto mapped=d.mapBuffer(buffer);
        require(mapped,"no readback");
        std::memcpy(result.data(),mapped,bytes);
        d.unmapBuffer(buffer);
        return result;
    }
};

struct AS {
    Device& device;
    AccelerationStructureHandle object{};
    explicit AS(Device& d):device(d){}
    ~AS(){if(!object.isNull())device.destroyAccelerationStructure(object);}
};

uint64_t acceleration(Device& device,Pool& p,Pool::Mapping m,uint32_t vertices,uint32_t indices,Pool::Owner* token=nullptr) {
    RTTriangleGeometryDesc geometry{
        .vertexBuffer=p.arena(),.vertexOffset=m.offset,.vertexCount=vertices,.vertexStride=48,
        .indexBuffer=p.arena(),.indexOffset=m.offset+48ull*vertices,.indexCount=indices};
    AccelerationStructureBuildDesc desc{.geometries=std::span{&geometry,1}};
    auto sizes=device.queryAccelerationStructureSizes(desc);
    const auto bytes=sizes.accelerationStructureSize;
    require(bytes && sizes.buildScratchSize,"missing native RT support");
    const Pool::Key key{{Kind::blas,m.key.name.id},m.key.scene,m.key.version};
    require(p.build(key,10,bytes,[&]() -> Pool::Native {
        auto owner=std::make_shared<AS>(device);
        owner->object=device.createAccelerationStructure({.sizeBytes=bytes,.debugName="PageTest.BLAS"});
        require(!owner->object.isNull(),"BLAS allocation");
        auto build=std::make_shared<Commands>(device);
        build->buffer=device.createBuffer({std::max<uint64_t>(sizes.buildScratchSize,4096),
            BufferUsageFlags::storage|BufferUsageFlags::shaderDeviceAddress,MemoryUsage::gpuOnly,true});
        build->cmd->begin(*build->allocator);
        auto* e=build->cmd->beginComputePass();
        e->buildAccelerationStructure(owner->object,desc,build->buffer,0);
        build->cmd->endEncoding();
        auto submitted=build->send();
        if(token)*token=submitted;
        return {submitted,owner->object,owner,build};
    }),"identical ID across kinds aliased");
    p.pump();
    require(p.status(key)==Stage::uploading && !p.find(key.name),"AS published at record time");
    drain(p);
    auto n=p.find(key.name);
    require(n && !n->acceleration.isNull() && p.stats().nativeBytes==bytes,"AS not published");
    if(token)return bytes;
    Pool::Key fail=key;
    ++fail.version;
    require(p.build(fail,20,bytes,[]()->Pool::Native{throw std::runtime_error("injected allocation failure");}),
            "AS failure injection");
    drain(p);
    require(p.status(fail)==Stage::failed && p.find(key.name)->serial==n->serial &&
            p.stats().nativeBytes==bytes,"failed AS replaced live object");
    require(p.evict(key) && !p.stats().nativeBytes,"AS not reclaimed");
    return bytes;
}

// Delay observed completion, not the commands. Tokens from real readback and
// BLAS build submissions still have to signal. Any wait from the pool is a
// failure, including waits hidden inside eviction or allocation.
struct Gate final:Queue {
    Queue& q;
    bool open{};
    uint32_t waits{},polls{};
    explicit Gate(Queue& queue):q(queue){}
    QueueIdentity identity() const noexcept override{return q.identity();}
    QueueInfo info() const noexcept override{return q.info();}
    SubmissionToken submit(const SubmitBatch& b) override{return q.submit(b);}
    bool isComplete(SubmissionToken t) const override{return open && q.isComplete(t);}
    void wait(SubmissionToken t) override{++waits;q.wait(t);}
    void waitIdle() override{++waits;q.waitIdle();}
    SubmissionToken lastSubmittedToken() const noexcept override{return q.lastSubmittedToken();}
};

// A live queue may wait on its peers. Its destructor must still be able to
// drain its own work after those peers have been destroyed.
void metalQueueLifetime(Device& device) {
    if(device.getBackendInfo().type!=BackendType::metal)return;
    constexpr std::array classes={QueueClass::graphics,QueueClass::compute,QueueClass::transfer};
    auto submit=[&](QueueClass type) {
        Commands c(device,type);
        c.cmd->begin(*c.allocator);
        auto token=c.send().token;
        require(token.isValid(),"missing Metal submission");
        auto* reader=device.getQueue(type==QueueClass::graphics?QueueClass::compute:QueueClass::graphics);
        reader->wait(token);
        require(reader->isComplete(token),"cross-queue completion");
        return token;
    };
    std::array<SubmissionToken,classes.size()> previous{};
    for(size_t i=0;i<classes.size();++i)previous[i]=submit(classes[i]);
    device.deinit();
    device.init({.enableValidationLayers=true,.enablePresentation=false});
    for(size_t i=0;i<classes.size();++i) {
        auto current=submit(classes[i]);
        require(previous[i].queue!=current.queue,"Metal queue identity recycled on device restart");
        auto* reader=device.getQueue(classes[i]);
        bool rejected=false;
        try { (void)reader->isComplete(previous[i]); }
        catch(const std::invalid_argument&) { rejected=true; }
        require(rejected,"stale completion accepted");
        rejected=false;
        try { reader->wait(previous[i]); }
        catch(const std::invalid_argument&) { rejected=true; }
        require(rejected,"stale wait accepted");
    }
    std::cout<<"Metal queue lifetime crossQueueWaits=6 staleRejections=6\n";
}

void lifetime(Device& device) {
    FrontierMemory observer(device);
    Gate draw(*device.getQueue(QueueClass::graphics)),compute(*device.getQueue(QueueClass::compute)),ray(draw.q);
    Commands a(device),b(device,QueueClass::compute);
    Pool p(device,{.bytes=576,.batchBytes=512,.lanes=3,.workers=2});
    Pool::Key root{{Kind::geometry,5},p.scene(),1},mesh{{Kind::geometry,6},p.scene(),1};
    Pool::Key tex{{Kind::texture,6},p.scene(),1},as{{Kind::blas,6},p.scene(),1};
    auto triangle=[](const std::atomic_bool&) {
        Pool::Data bytes(156);
        const std::array<float,3> v[3]={{0,0,0},{1,0,0},{0,1,0}};
        const uint32_t indices[]={0,1,2};
        for(size_t i=0;i<3;++i)std::memcpy(bytes.data()+i*48,v[i].data(),12);
        std::memcpy(bytes.data()+144,indices,12);
        return bytes;
    };
    p.request(root,4,156,triangle,true);
    p.request(mesh,3,156,triangle);
    p.request(tex,2,192,reader(192,21));
    drain(p);
    const std::array names={root.name,mesh.name,tex.name,as.name};
    const auto initial=p.find(mesh.name).value();
    auto rayView=p.begin(names);
    Pool::Owner build;
    auto nativeBytes=acceleration(device,p,initial,3,3,&build);
    auto drawView=p.begin(names),computeView=p.begin(names);
    require(p.row(drawView,3).has_value() && !p.row(rayView,3) && !p.begin(names),
            "changed an immutable table or reused a busy slot");
    auto snapshot=[&](Commands& c,Pool::View v,Gate& gate) {
        const auto bytes=sizeof(Pool::Row)*v.count;
        c.buffer=device.createBuffer({bytes,BufferUsageFlags::transferDst,MemoryUsage::gpuToCpu});
        c.cmd->begin(*c.allocator);
        c.cmd->beginComputePass()->copyBuffer(v.table,0,c.buffer,0,bytes);
        c.cmd->endEncoding();
        auto owner=c.send();
        return Pool::Owner{&gate,owner.token};
    };
    auto gfx=snapshot(a,drawView,draw),async=snapshot(b,computeView,compute);
    std::array consumers={gfx,async};
    p.submitted(drawView,std::span{&gfx,1});
    p.submitted(computeView,consumers);
    build.queue=&ray;
    p.submitted(rayView,std::span{&build,1});
    require(!p.evict(root) && p.evict(mesh) && p.evict(tex) && p.evict(as),"pinning");
    auto version=mesh;
    ++version.version;
    p.request(version,4,156,triangle);
    until([&]{p.pump();return p.stats().pressure>0;},"did not reach page pressure");
    auto s=p.stats();
    require(s.usedBytes==576 && s.frames==3 && s.resident==1 && s.tablePressure &&
            s.tableBytes==sizeof(Pool::Row)*12 && s.retiringBytes==384+nativeBytes &&
            s.copies==3 && s.nativeBytes==nativeBytes,"reused or miscounted a live page");
    auto physical=observer.sample();
    const auto& asMemory=physical.groups[FrontierMemory::blas];
    require(!physical.failures && asMemory.count==1 && asMemory.requested==nativeBytes &&
            physical.groups[FrontierMemory::geometry].requested==576 &&
            physical.groups[FrontierMemory::sceneTables].requested==s.tableBytes,
            "shared page or pending AS counted twice");
    FrontierQuota q;
    FrontierQuota::Usage usage{{192,576,576},{},{0,UINT64_MAX,nativeBytes,nativeBytes},s.retiringBytes,0};
    q.plan(0,usage,physical);
    q.record(usage,physical);
    auto memory=q.report(usage);
    require(memory["retiring_pages"]==384+nativeBytes && memory["mapped"]==576+nativeBytes,
            "retirement is a subset of charged page leases");
    // Retire the first table. Reusing it must not let a stale CPU view
    // address the new version. Two other frames still hold its resources.
    draw.open=true;
    until([&]{p.pump();return p.stats().frames==2;},"first reader did not retire");
    auto reuse=p.begin(names);
    require(reuse && reuse.epoch!=drawView.epoch && !p.row(reuse,1),"retired row still visible");
    bool rejected=false;
    try{(void)p.row(drawView,1);}catch(const std::logic_error&){rejected=true;}
    require(rejected,"stale table accepted");
    p.discard(reuse);
    auto inspect=[&](Commands& c) {
        auto* rows=static_cast<const Pool::Row*>(device.mapBuffer(c.buffer));
        require(rows && rows[0].flags==3 && rows[1].flags==1 && rows[1].serial==initial.serial &&
                rows[1].version==1 && rows[1].offset==initial.offset && rows[2].version==1 &&
                rows[2].kind==uint32_t(Kind::texture) && rows[3].bytes==nativeBytes &&
                rows[3].flags==1 && rows[3].accelerationId,"torn GPU page table");
        device.unmapBuffer(c.buffer);
    };
    inspect(a);
    compute.open=true;
    until([&]{p.pump();return p.stats().frames==1;},"second reader did not retire");
    inspect(b);
    require(p.stats().copies==3 && p.stats().usedBytes==576 && !p.stats().nativeBytes &&
            p.stats().retiringBytes==384 && p.row(rayView,1)->serial==initial.serial,"ignored BLAS reader");
    ray.open=true;
    drain(p);
    auto after=p.find(mesh.name);
    s=p.stats();
    require(after && after->key==version && after->serial!=initial.serial &&
            s.retiredFrames==3 && s.frames==0 && s.usedBytes==384 && !s.retiringBytes &&
            s.peakBytes==576 && s.copies==4 && !p.evict(root) && p.find(root.name) &&
            !draw.waits && !compute.waits && !ray.waits,"did not resume safely");
    std::cout<<"retired frames=3 held=3 pinned=1 waits=0 bytes="<<s.peakBytes<<"\n";
}

void lifecycle(Device& device) {
    Pool p(device,{.bytes=4096,.batchBytes=512,.lanes=2,.workers=1});
    Pool::Key old{{Kind::geometry,8},p.scene(),1};
    auto later=old;
    later.name.id=9;
    p.request(old,20,240,[&](const std::atomic_bool& stop){
        until([&]{return stop.load();},"scene cancellation not signalled");
        // Deliver data anyway to simulate late IO completion.
        return Pool::Data(240,std::byte{7});
    });
    until([&]{return p.status(old)==Stage::reading;},"read did not start");
    p.request(later,5,96,reader(96,9));
    require(p.cancel(later) && p.status(later)==Stage::cancelled,"queued cancel");
    p.newScene();
    auto key=old;
    key.scene=p.scene();
    require(!p.request(old,100,240,reader(240,4)),"old scene accepted");
    p.request(key,1,240,reader(240,12));
    drain(p);
    require(p.stats().stale>=2 && p.stats().copies==1 && !p.find(later.name),"late IO survived scene change");
    auto previous=p.find(key.name);
    require(previous && previous->key==key,"new page not published");
    auto pending=key;
    pending.version++;
    p.request(pending,20,240,reader(240,13));
    until([&]{p.pump();return p.status(pending)==Stage::uploading;},"missing upload stage");
    require(p.cancel(pending) && !p.cancel(pending),"upload cancellation");
    until([&]{p.pump();return p.stats().usedBytes==240;},"cancelled allocation leaked");
    require(p.find(key.name)->serial==previous->serial,"cancelled page became live");
    require(!p.request(key,10,240,reader(240,44)),"stale version accepted");
    p.request(pending,20,240,[](const std::atomic_bool&)->Pool::Data{throw std::runtime_error("injected IO");});
    drain(p);
    require(p.status(pending)==Stage::failed && p.error(pending)=="injected IO" &&
            p.find(key.name)->serial==previous->serial,"bad read replaced live page");
    p.request(pending,20,240,reader(128,20));
    drain(p);
    require(p.status(pending)==Stage::failed && p.error(pending)=="Incomplete page read","accepted short read");
    p.request(pending,20,240,reader(240,14));
    drain(p);
    require(p.find(key.name)->key==pending && p.stats().retries==2,"version retry failed");

    // Same numeric ID for unrelated resources. Priority promotion changes
    // the next actual upload, not just the recorded request.
    auto texture=pending;
    texture.name.kind=Kind::texture;
    later.scene=p.scene();
    p.request(texture,2,112,reader(112,88));
    p.request(later,3,96,reader(96,17));
    require(!p.request(texture,4,112,reader(112,0)),"duplicate queued");
    until([&]{p.pump(0);return p.status(texture)==Stage::ready && p.status(later)==Stage::ready;},"IO deadline");
    p.pump(1);
    require(p.status(texture)==Stage::uploading && p.status(later)==Stage::ready,"priority ignored");
    drain(p);
    auto data=Commands(device).read(p.arena(),p.capacity());
    for(auto& [id,value]:std::array{std::pair{pending,14},std::pair{texture,88},std::pair{later,17}}) {
        auto r=p.find(id.name).value();
        for(size_t i=r.offset;i<r.offset+r.bytes;++i)require(data[i]==std::byte(value),"GPU payload mismatch");
    }
    p.newScene();
    auto s=p.stats();
    require(s.cancelled==3 && s.coalesced==1 && s.failed==2 && !s.usedBytes && !s.stagedBytes,
            "invalid cancellation or cleanup counters");
    std::cout<<"Lifecycle stale="<<s.stale<<" cancelled="<<s.cancelled<<" retried="<<s.retries
             <<" texture=112 verified=448\n";
}

void damage(Device& device,const std::filesystem::path& good,const std::filesystem::path& bad) {
    auto a=std::make_shared<FrontierGeometry>(FrontierGeometry::open(good));
    auto b=std::make_shared<FrontierGeometry>(FrontierGeometry::open(bad));
    require(a->sourceId()==b->sourceId(),"wrong recovery source");
    Pool p(device,{.bytes=65536,.batchBytes=65536});
    FrontierGeometryStream before(p,b),after(p,a);
    const auto first=a->meshes()[0].root;
    auto key=before.key(first);
    before.request(first,10);
    drain(p);
    require(!p.stats().copies && p.status(key)==Stage::failed &&
            p.error(key).find("page checksum")!=std::string::npos,"bad page published");
    after.request(first,10);
    drain(p);
    require(p.stats().copies==1 && p.stats().retries==1 && p.status(key)==Stage::published,
            "failed page recovery");
    std::cout<<"Archive checksum rejection and retry passed\n";
}

void stream(Device& device,const std::filesystem::path& file) {
    auto archive=std::make_shared<FrontierGeometry>(FrontierGeometry::open(file));
    auto pages=archive->pages();
    uint64_t total=0,aligned=0;
    for(auto& page:pages) {
        total+=FrontierGeometryStream::size(page);
        aligned+=Pool::aligned(FrontierGeometryStream::size(page));
    }
    require(aligned<=UINT32_MAX,"fixture too large");
    Pool p(device,{.bytes=uint32_t(aligned),.batchBytes=256*1024,.lanes=3,.workers=3});
    FrontierGeometryStream geo(p,archive);
    FrontierTraversal traversal(device,FrontierCut::nodes(*archive));
    std::vector<FrontierCut::State> state(pages.size(),{-1,0});
    require(!geo.fill(state),"empty pool marked ready");
    geo.pin();
    drain(p);
    const auto pinned=archive->stats().roots;
    require(p.stats().resident==pinned && geo.fill(state),"missing roots");
    auto first=archive->meshes()[0].root;
    require(!p.evict(geo.key(first)),"evicted root");
    uint32_t steps=0,overflows=0,requests=0;
    for(;;) {
        traversal.submit(state,7);
        auto feedback=traversal.wait();
        if(!feedback.requests.size()) {
            for(auto id:feedback.selected)require(pages[id].leaf(),"not converged to full");
            break;
        }
        overflows+=feedback.overflow!=0;
        require(geo.accept(feedback)==feedback.requests.size() && !geo.accept(feedback),
                "lost or duplicated requests");
        requests+=uint32_t(feedback.requests.size());
        drain(p);
        require(geo.fill(state) && ++steps<=4,"refinement did not converge");
    }
    auto stats=p.stats();
    require(steps>=2 && overflows && requests+pinned==pages.size() && stats.copies==pages.size() &&
            stats.published==pages.size() && stats.submitted<stats.copies && stats.uploaded==total &&
            stats.coalesced==requests && !stats.failed && !stats.pressure && !stats.stagedBytes &&
            stats.usedBytes==aligned && stats.peakBytes==aligned,"incorrect page accounting");
    auto bytes=Commands(device).read(p.arena(),p.capacity());
    std::vector<bool> busy(p.capacity()/48);
    for(uint32_t i=0;i<pages.size();++i) {
        auto m=p.find(geo.key(i).name).value();
        auto data=archive->read(i);
        require(m.offset%48==0 && m.bytes==FrontierGeometryStream::size(pages[i]) &&
                m.bytes+m.offset<=p.capacity() && m.pinned==archive->residentRoot(i),"pool mapping");
        for(auto b=m.offset/48;b<(m.offset+m.bytes+47)/48;++b) {
            require(!busy[b],"overlapping page");
            busy[b]=true;
        }
        auto* start=bytes.data()+m.offset;
        auto v=48*data.vertices.size();
        require(!std::memcmp(start,data.vertices.data(),v) &&
                !std::memcmp(start+v,data.indices.data(),4*data.indices.size()),"decoded contents mismatch");
    }
    auto native=acceleration(device,p,p.find(geo.key(first).name).value(),pages[first].vertices,pages[first].indices);
    p.newScene();
    require(!geo.fill(state) && !geo.request(first,1) && !p.stats().usedBytes,"stale stream still active");
    std::cout<<"{\"pages\":"<<pages.size()<<",\"roots\":"<<pinned<<",\"verified\":"<<total
             <<",\"aligned\":"<<aligned<<",\"batches\":"<<stats.submitted<<",\"levels\":"<<steps
             <<",\"requests\":"<<requests<<",\"overflows\":"<<overflows<<",\"blas\":"<<native<<"}\n";
}
} // namespace

int main(int argc,char** argv) {
    try {
        auto device=rhi::createDevice(backendFor(RendererType::frontier,rhi::defaultBackend()));
        device->init({.enableValidationLayers=true,.enablePresentation=false});
        std::cout<<device->getDeviceName()<<std::endl;
        lifecycle(*device);
        lifetime(*device);
        metalQueueLifetime(*device);
        if(argc>2)damage(*device,argv[1],argv[2]);
        if(argc>1)stream(*device,argv[1]);
        device->deinit();
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<"\n";return 1;}
}
