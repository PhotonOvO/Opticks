#include "../../src/integration/FrontierCut.h"
#include "../../src/integration/FrontierEnvelope.h"
#include "../../src/scene/SceneAssetBuilder.h"

#include "../../src/rhi/RHIFactory.h"
#include "../../src/render/renderer/RendererSettings.h"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <string_view>

namespace {
namespace fs=std::filesystem;
using namespace demo::host;
using Geometry=FrontierGeometry;
using Cut=FrontierCut;
void require(bool ok,const char* what) {if(!ok)throw std::runtime_error(what);}

// A curved surface with a hole and a UV seam. No glTF, external assets,
// viewer, dependency on a GPU or hardcoded archive needed for CTest.
void fixture(const fs::path& path) {
    demo::GltfModel model;
    model.nodes.emplace_back();
    auto& mesh=model.meshes.emplace_back();
    constexpr unsigned width=64;
    for(unsigned x:{0,32}) {
        auto start=uint32_t(mesh.positions.size()/3);
        for(unsigned j=0;j<=width;++j)for(unsigned i=0;i<=32;++i) {
            float u=float(x+i)/width,v=float(j)/width;
            mesh.positions.insert(mesh.positions.end(),{u,v,.12f*std::sin(16*u)*std::cos(18*v)});
            mesh.normals.insert(mesh.normals.end(),{0,0,1});
            mesh.texCoords.insert(mesh.texCoords.end(),{float(i)/32,v});
            mesh.tangents.insert(mesh.tangents.end(),{1,0,0,1});
            if(j==width || i==32 || (x==0 && j>=14 && j<24 && i>=10 && i<20))continue;
            const auto v0=start+33*j+i;
            mesh.indices.insert(mesh.indices.end(),{v0,v0+1,v0+33,v0+1,v0+34,v0+33});
        }
    }
    Geometry::build(demo::SceneAssetBuilder::build(model,{.buildMeshlets=true}),path);
}

// Independent bottom-up parent index and a signed count for each unique
// mesh edge. Compare the assembled topology on every cut, including seams.
struct Coverage {
    std::vector<std::vector<int32_t>> edges;
    std::vector<int32_t> reference;
    std::vector<uint32_t> parent,leaves;
    uint32_t shared{},mixed{};
    explicit Coverage(const Geometry& a) {
        auto pages=a.pages();
        parent.assign(pages.size(),UINT32_MAX);
        edges.resize(pages.size());
        reference.push_back(0);
        for(auto& m:a.meshes()) {
            std::map<std::pair<uint32_t,uint32_t>,int32_t> ids;
            for(uint32_t id=m.begin;id<m.end;++id) {
                auto& p=pages[id];
                if(p.leaf())leaves.push_back(id);
                if(p.group==id && !p.leaf()) {
                    shared+=p.groupEnd>id+1;
                    for(auto j=p.child;j<p.childEnd;++j) {
                        require(j<id && parent[j]==UINT32_MAX,"cycle or double-owned child range");
                        parent[j]=id;
                    }
                }
                auto data=a.read(id);
                auto vertex=[&](size_t i){return data.source.at(data.indices.at(i));};
                std::map<int32_t,int> count;
                for(size_t i=0;i<data.indices.size();i+=3)for(int k=0;k<3;++k) {
                    auto x=vertex(i+k),y=vertex(i+(k+1)%3);
                    if(x==y)continue;
                    auto [it,added]=ids.emplace(std::minmax(x,y),int32_t(reference.size()));
                    if(added)reference.push_back(0);
                    auto key=it->second;
                    count[key]+=x<y?1:-1;
                }
                for(auto [key,n]:count) {
                    if(p.leaf())reference[key]+=n;
                    for(int j=0;j<std::abs(n);++j)edges[id].push_back(n>0?key:-key);
                }
            }
            for(auto id=m.begin;id<m.end;++id)require((parent[id]==UINT32_MAX)==(id>=m.root),"bad root");
        }
    }

    void check(const Geometry& a,std::span<const Cut::State> state,const Cut::Result& result) {
        auto pages=a.pages();
        std::vector<uint8_t> present(pages.size());
        std::vector<int32_t> current(reference.size());
        float error=0;
        bool multilevel=false;
        for(auto id:result.selected) {
            require(!present.at(id) && state[id].resident,"duplicate or missing draw");
            present[id]=1;
            error=std::max(error,pages[id].error);
            for(auto k:edges[id])current[std::abs(k)]+=k>0?1:-1;
        }
        require(error==result.maxError,"wrong maximum error");
        require(current==reference,"boundary gap, including hole or seam");
        for(auto& m:a.meshes()) {
            int level=-1;
            for(auto i=m.begin;i<m.end;++i) {
                auto& p=pages[i];
                require(present[p.group]==present[i],"partial group");
                if(present[i]) {
                    if(level>=0 && uint32_t(level)!=p.level)multilevel=true;
                    level=int(p.level);
                }
            }
        }
        mixed+=multilevel;
        for(auto leaf:leaves) {
            unsigned owners=0;
            for(auto id=leaf;id!=UINT32_MAX;id=parent[id])owners+=present[id];
            require(owners==1,"leaf missing or multiply covered");
        }
        for(auto id:result.requests) {
            require(!present.at(id) && !state[id].resident && parent[id]!=UINT32_MAX &&
                    present[parent[id]]==1,"duplicate, resident or unreachable request");
            present[id]=2;
        }
    }
};

void run(const Geometry& archive,bool useGPU) {
    archive.verify();
    // Exact separation 2.5 of two parallel triangles, plus 1.25 inherited.
    std::vector<glm::vec3> points={{0,0,0},{1,0,0},{0,1,0},{0,0,2.5},{1,0,2.5},{0,1,2.5}};
    std::vector<uint32_t> a{0,1,2},b{3,4,5};
    auto separation=geometry::envelope(a,b,points,1.25f);
    require(separation>=3.75 && separation<3.75001,"geometric displacement");
    Coverage audit(archive);
    auto pages=archive.pages();
    std::vector<Cut::State> state(pages.size(),{-1,1});
    std::mt19937 rng(123456);
    float maxError=0;
    uint32_t cuts=0,missing=0;
    uint32_t overflows=0,maxQueue=0,gpuCuts=0;
    const char* backend="CPU";
#ifdef DEMO_FRONTIER_VB2
    std::unique_ptr<demo::rhi::Device> device;
    std::unique_ptr<demo::FrontierTraversal> gpu;
    if(useGPU) {
        using namespace demo;
        device=rhi::createDevice(backendFor(RendererType::frontier,rhi::defaultBackend()));
        device->init({.enableValidationLayers=true,.enablePresentation=false});
        backend=device->getBackendInfo().type==rhi::BackendType::metal?"Metal":"D3D12";
        std::cout<<device->getDeviceName()<<"\n";
        gpu=std::make_unique<FrontierTraversal>(*device,Cut::nodes(archive));
    }
#else
    require(!useGPU,"No GPU traversal backend");
#endif
    auto check=[&]{
        auto ref=Cut::select(archive,state);
        audit.check(archive,state,ref);
#ifdef DEMO_FRONTIER_VB2
        if(gpu) {
            const uint32_t caps[]={0,1,7,UINT32_MAX};
            const uint32_t cap=caps[cuts%4];
            auto submitted=gpu->submit(state,cap);
            require(submitted.isValid(),"invalid token");
            if(!cuts) {
                bool early=false;
                try {gpu->submit(state,1);}catch(const std::runtime_error&){early=true;}
                require(early,"overwrote active slot");
            }
            auto feedback=gpu->wait();
            auto same=[](auto a,auto b) {
                std::sort(a.begin(),a.end());std::sort(b.begin(),b.end());
                return a==b;
            };
            require(same(feedback.selected,ref.selected) && same(feedback.requests,ref.requests),
                    "CPU and GPU selected different pages");
            require(feedback.maxError==ref.maxError && feedback.visits==ref.visits &&
                    feedback.fallbacks==ref.fallbacks,"CPU and GPU cut metrics disagree");
            auto& q=feedback.queue;
            std::sort(q.begin(),q.end());
            require(std::adjacent_find(q.begin(),q.end())==q.end() &&
                    std::includes(feedback.requests.begin(),feedback.requests.end(),q.begin(),q.end()),
                    "duplicate or unexpected GPU work");
            require(q.size()==std::min<size_t>(cap,ref.requests.size()) &&
                    feedback.overflow==ref.requests.size()-q.size(),"GPU queue capacity");
            if(feedback.overflow) {
                ++overflows;
                gpu->submit(state);
                auto all=gpu->wait();
                require(!all.overflow && same(all.queue,ref.requests) &&
                        same(all.selected,ref.selected),"overflow did not recover");
            }
            maxQueue=std::max(maxQueue,uint32_t(q.size()));
            ++gpuCuts;
        }
#endif
        maxError=std::max(maxError,ref.maxError);
        missing+=ref.fallbacks;
        ++cuts;
        return ref;
    };
    require(check().selected==audit.leaves,"full cut not in source leaf order");
    for(auto& s:state)s.tolerance=std::numeric_limits<float>::max();
    require(check().selected.size()==archive.stats().roots,"coarse cut");
    const auto root=archive.meshes()[0].root;
    state[root].resident=0;
    bool rejected=false;
    try {Cut::select(archive,state);}catch(const std::invalid_argument&){rejected=true;}
    require(rejected,"accepted unpinned root");

    // Exercise partial sibling sets and asynchronous delivery. Only supply a
    // shuffled prefix, and require eventual convergence without skipped tiers.
    for(uint32_t j=0;j<state.size();++j)state[j]={-1,uint32_t(archive.residentRoot(j))};
    for(unsigned step=0;;++step) {
        auto r=check();
        if(r.requests.empty()) {
            require(r.selected==audit.leaves,"incomplete refinement");
            break;
        }
        require(step<128,"refinement stalled");
        std::shuffle(r.requests.begin(),r.requests.end(),rng);
        for(size_t i=0;i<(r.requests.size()+1)/2;++i)state[r.requests[i]].resident=1;
    }
    for(unsigned trial=0;trial<160;++trial) {
        for(uint32_t i=0;i<pages.size();++i) {
            const auto& p=pages[i];
            const bool allow=trial<80 || archive.residentRoot(i) || (rng()%100<trial-60);
            float tolerance=(trial%4==0)?maxError*float(trial)/160.f:
                (trial%4==1)?-1.f:((p.group*311u+trial*31u)%7u<4u)?-1.f:maxError;
            state[i]={tolerance,uint32_t(allow)};
        }
        check();
    }
    require(audit.mixed && audit.shared && missing && maxError>0,"degenerate DAG");
#ifdef DEMO_FRONTIER_VB2
    gpu.reset();
    if(device)device->deinit();
#endif
    std::cout<<std::setprecision(9)<<"{\"pages\":"<<pages.size()<<",\"leaves\":"<<audit.leaves.size()
             <<",\"shared\":"<<audit.shared<<",\"mixed\":"<<audit.mixed<<",\"cuts\":"<<cuts
             <<",\"gpuCuts\":"<<gpuCuts<<",\"backend\":\""<<backend<<"\",\"overflows\":"<<overflows
             <<",\"maxQueue\":"<<maxQueue
             <<",\"fallbacks\":"<<missing<<",\"maxError\":"<<maxError<<"}\n";
}
} // namespace

int main(int argc,char** argv) {
    fs::path temp;
    try {
        const bool gpu=argc>=2 && std::string_view(argv[argc-1])=="--gpu";
        if(argc-int(gpu)==1) {
            auto base=fs::temp_directory_path()/("frontier-cut-"+std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
            require(fs::create_directory(base),"temp directory");
            temp=base;
            fixture(temp/"test.fvg");
        }
        run(Geometry::open(temp.empty()?fs::path(argv[1]):temp/"test.fvg"),gpu);
        if(!temp.empty())fs::remove_all(temp);
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<e.what()<<" "<<temp<<"\n";
        return 1;
    }
}
