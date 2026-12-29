#pragma once

#include "FrontierRayStream.h"

namespace demo::host {

// GPU traversal supplies the visible cut and outstanding refinement jobs.
// Budget admission can withhold a refinement but may never choose a child
// the GPU did not visit, remove a single sibling, or retire a live binding.
class FrontierAdmission {
    using Pool=FrontierPagePool;
    const FrontierGeometry& archive;
    std::vector<uint32_t> parent;
    std::vector<uint8_t> keep,requested,refined,admit;
    std::vector<float> ranks;
    uint64_t full{},pinned{},limit{},blasLimit{};
    uint64_t reclaims{},denied{},activeDenied{},conflicts{},admittedBytes{},cap{};
    bool throttled{};
    uint32_t stride{};
public:
    explicit FrontierAdmission(const FrontierGeometry& a):archive(a),parent(a.pages().size(),UINT32_MAX),
        keep(parent.size()),requested(parent.size()),refined(parent.size()),admit(parent.size()),ranks(parent.size()) {
        for(const auto& p:a.pages()) {
            full+=bytes(p);
            if(p.childEnd)for(uint32_t i=p.child;i<p.childEnd;++i)parent[i]=p.group;
        }
    }
    static uint64_t bytes(const FrontierGeometry::Page& p) {
        return Pool::aligned(FrontierGeometryStream::size(p));
    }
    void refresh(const FrontierMotion& motion) {
        pinned=0;
        for(uint32_t i=0;i<parent.size();++i)if(fixed(i,motion))pinned+=bytes(archive.pages()[i]);
    }
    bool fixed(uint32_t i,const FrontierMotion& motion) const {
        const auto& p=archive.pages()[i];
        return archive.residentRoot(i) || (motion.dynamic(p.mesh) && p.leaf());
    }
    FrontierQuota::Demand demand(const Pool& pool,uint64_t used) const {
        return {pinned,pool.capacity(),used,full};
    }
    // Only the first transition to exact (deformed) vertices can need a
    // larger guaranteed minimum. Validate all affected meshes atomically.
    bool preparePins(std::span<const uint32_t> meshes,const FrontierMotion& motion) {
        if(cap>=full || std::none_of(meshes.begin(),meshes.end(),
                [&](auto mesh){return !motion.dynamic(mesh);}))return false;
        uint64_t need=pinned;
        for(uint32_t i=0;i<parent.size();++i) {
            const auto& p=archive.pages()[i];
            if(!fixed(i,motion) && p.leaf() &&
               std::find(meshes.begin(),meshes.end(),p.mesh)!=meshes.end())need+=bytes(p);
        }
        if(need>cap)throw std::runtime_error("Geometry arena below pinned deformation cost: need "+
            std::to_string(need)+" bytes, have "+std::to_string(cap));
        if(need==pinned)return false;
        std::fill(keep.begin(),keep.end(),0);
        return true;
    }
    void budget(const Pool& pool, FrontierQuota::Limits limits) {
        cap=pool.capacity();
        stride=pool.detailStride();
        limit=limits.geometry?std::min(limits.geometry,cap):cap;
        limit=std::max(pinned,limit);
        blasLimit=limits.blas;
        throttled=limit<full || (blasLimit && blasLimit<2*full+4096ull*parent.size());
        if(!throttled)activeDenied=0;
    }

    // Tie-break equally deep requests by projected error, then stable ID.
    // Projection and frame data here belong to the same queued traversal.
    void rank(std::span<const FrontierTraversal::State> states,const FrontierTraversal::Projection& v) {
        if(!throttled)return;
        for(uint32_t i=0;i<parent.size();++i) {
            const auto& p=archive.pages()[i];
            const auto& s=states[i];
            if(p.group==i)ranks[i]=0;
            const auto d=v.clip*glm::vec4(glm::vec3(s.sphere),1);
            const float r=s.sphere.w;
            if(std::abs(d.x)>d.w+r*v.factors.y || std::abs(d.y)>d.w+r*v.factors.z)continue;
            ranks[p.group]=std::max(ranks[p.group],p.error*s.scale/std::max(d.w-r,1e-6f));
        }
    }

    void filter(FrontierTraversal::Feedback& result,std::span<const FrontierTraversal::State> states,
                const FrontierMotion& motion,FrontierRayStream* rays) {
        auto pages=archive.pages();
        auto dynamic=[&](uint32_t i){return motion.dynamic(pages[i].mesh);};
        if(motion.promotions) {
            std::erase_if(result.requests,dynamic);
            std::erase_if(result.queue,dynamic);
        }
        if(!throttled)return;
        std::fill(requested.begin(),requested.end(),0);
        std::fill(refined.begin(),refined.end(),0);
        std::fill(admit.begin(),admit.end(),0);
        for(auto i:result.refined)requested[i]=refined[i]=1;
        for(auto i:result.requests)requested.at(parent[i])=1;
        // A GPU hold tick may have pulled its last missing page, but
        // has not yet been allowed to advance to the next detail tier.
        for(auto i:result.selected)if(pages[i].group==i && !pages[i].leaf() &&
            (states[i].history&2) && keep[pages[i].child])requested[i]=1;
        std::vector<uint32_t> order;
        for(uint32_t i=0;i<parent.size();++i) {
            keep[i]=fixed(i,motion);
            if(requested[i] && !dynamic(i))order.push_back(i);
        }
        std::sort(order.begin(),order.end(),[&](auto i,auto j){
            if(pages[i].level!=pages[j].level)return pages[i].level>pages[j].level;
            return ranks[i]!=ranks[j]?ranks[i]>ranks[j]:i<j;
        });
        uint64_t reserved=0;
        if(rays && blasLimit) {
            FrontierQuota::Usage usage;
            rays->usage(usage,0);
            reserved=usage.blas.pinned;
        }
        admittedBytes=pinned;
        activeDenied=0;
        for(auto i:order) {
            auto& p=pages[i];
            if(!keep[i])continue;
            uint64_t payload=0,as=0;
            for(uint32_t j=p.child;j<p.childEnd;++j) {
                payload+=stride?stride:bytes(pages[j]);
                if(rays && blasLimit)as+=rays->estimate(j);
            }
            if(admittedBytes+payload>limit || (blasLimit && reserved+as>blasLimit)) {
                ++activeDenied;
                continue;
            }
            admittedBytes+=payload;
            reserved+=as;
            admit[i]=1;
            std::fill(keep.begin()+p.child,keep.begin()+p.childEnd,1);
        }
        denied+=activeDenied;
        std::erase_if(result.selected,[&](auto i){return !keep[i];});
        // Only roots of rejected subtrees are substituted. Their children
        // are absent from keep, including all further descendants.
        for(auto i:result.refined)if(keep[i] && !admit[i] && !dynamic(i))
            for(auto j=i;j<pages[i].groupEnd;++j)result.selected.push_back(j);
        std::sort(result.selected.begin(),result.selected.end());
        std::erase_if(result.refined,[&](auto i){return !admit[i];});
        std::erase_if(result.requests,[&](auto i){return !keep[i];});
        std::erase_if(result.queue,[&](auto i){return !keep[i];});
    }
    void reclaim(Pool& pool,FrontierGeometryStream& geometry,FrontierRayStream* rays,
                 std::span<const uint32_t> active,const FrontierMotion& motion) {
        if(!throttled)return;
        // An AS being built may read geometry across submissions. Reclaim
        // its geometry only after the AS has detached from that allocation.
        auto protectedPages=keep;
        for(auto i:active)protectedPages[i]=1;
        if(rays)rays->trim(protectedPages);
        for(uint32_t i=0;i<parent.size();++i) {
            if(protectedPages[i] || fixed(i,motion))continue;
            auto key=geometry.key(i);
            if(pool.status(key)==Pool::Stage::published) {
                if(pool.evict(key))++reclaims;
                else ++conflicts;
            } else pool.cancel(key);
        }
    }
    nlohmann::json metrics() const {
        return {{"limit",limit},{"pinned",pinned},{"logical",full},{"throttled",throttled},{"stride",stride},
                {"denied",denied},{"last_denied",activeDenied},{"reclaimed",reclaims},
                {"committed",throttled?admittedBytes:0},{"conflicts",conflicts}};
    }
};
} // namespace demo::host
