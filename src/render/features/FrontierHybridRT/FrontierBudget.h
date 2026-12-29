#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace demo {

// Inputs are GPU durations from completed submissions, never CPU presentation
// times. A decision advances the generation so pending frames from the old
// quality level cannot drive another correction.
class FrontierBudget {
public:
    struct Policy {
        float frameMs{}, lightMs{}, resolutionMs{}, maximum{1};
        unsigned samples{1};
        bool adaptive{}, cache{}, reuse{};
        bool operator==(const Policy&) const = default;
    };
    struct Quality {
        unsigned samples{1};
        unsigned pressure{};
        float scale{1};
        bool operator==(const Quality&) const = default;
    };
    struct Reading {
        uint64_t generation{};
        double graph{}, lighting{}, hybrid{};
    };
    enum class Status { disabled, stale, missing, warming, measuring, stable, reduce, recover, floor };
    static const char* name(Status s){
        constexpr const char* names[]={"disabled","stale","missing","warming","measuring",
                                       "stable","reduce","recover","floor"};
        return names[static_cast<unsigned>(s)];
    }
    void configure(Policy policy){
        if(configured && policy==target)return;
        configured=true;
        probing=blocked=false;
        target=policy;
        quality={policy.samples,0,policy.maximum};
        resetWindow(true);
    }
    // Preserve the working quality across cuts, scene changes and resize.
    // New resources contribute no observations until they have warmed up.
    void discontinuity(){resetWindow(true);}
    uint64_t version() const {return generation;}
    Quality current() const {return quality;}
    unsigned missing() const {return missingReadings;}
    float rayScale() const {return float(quality.samples)/float(target.samples);}
    bool enabled() const {
        return target.frameMs>0 || target.resolutionMs>0 || (target.adaptive && target.lightMs>0);
    }
    Status observe(Reading r){
        if(!enabled())return Status::disabled;
        if(r.generation!=generation)return Status::stale;
        const bool whole=target.frameMs>0;
        const bool scale=target.resolutionMs>0;
        const bool rays=target.adaptive && (whole || target.lightMs>0);
        const bool shared=whole && (target.cache || target.reuse);
        auto valid=[](double t){return t>0 && std::isfinite(t);};
        if((whole && !valid(r.graph)) || (!whole && scale && !valid(r.hybrid)) ||
           (rays && target.lightMs>0 && !valid(r.lighting))){
            ++missingReadings;
            count=stableWindows=0;
            return Status::missing;
        }
        if(cooldown){--cooldown;return Status::warming;}
        const double total=whole?r.graph/target.frameMs:scale?r.hybrid/target.resolutionMs:0;
        overall[count]=total;
        lighting[count]=rays && target.lightMs>0?r.lighting/target.lightMs:0;
        if(++count<overall.size())return Status::measuring;
        count=0;
        // A single compilation stall must not resize a viewport. Use both
        // the median and sustained tail cost to detect overload.
        const auto score=[](auto& values){
            std::sort(values.begin(),values.end());
            return std::max(.5*(values[3]+values[4]),values[6]/1.08);
        };
        const double frame=score(overall),light=score(lighting);
        const bool heavy=frame>1.02;
        const bool expensive=rays && (light>1.05 || (whole && heavy));
        Quality next=quality;
        if(heavy || expensive){
            if(probing){
                // Learn the marginal cost of a failed recovery. Do not try
                // this setting again until the cheaper level is 15% lighter.
                blocked=true;
                failed=quality;
                retryBelow=.85*preUpgrade;
            }
            probing=false;
            stableWindows=0;
            if(expensive && next.samples>1){
                const double ratio=std::max(light,frame);
                next.samples=std::clamp(unsigned(double(next.samples)/ratio),1u,next.samples-1);
            }
            if(heavy && shared && next.pressure<3)
                next.pressure=std::min(3u,next.pressure+(frame>1.5 ? 2u:1u));
            if(heavy && scale && (!rays || quality.samples==1) && (!shared || quality.pressure==3)){
                const float floor=std::min(.5f,target.maximum);
                const float predicted=quality.scale*float(std::clamp(std::sqrt(.92/frame),.75,.97));
                next.scale=std::max(floor,std::min(quality.scale-step,std::round(predicted/step)*step));
            }
            if(quality==next)return Status::floor;
            quality=next;
            resetWindow(false);
            return Status::reduce;
        }
        // Recover resolution before extra proposals. Require three windows
        // of headroom, including the predicted cost of the new pixel count.
        probing=false;
        if(frame>.72 || light>.75){stableWindows=0;return Status::stable;}
        if(++stableWindows<3)return Status::stable;
        stableWindows=0;
        if(scale && quality.scale<target.maximum){
            // Merge safe upward steps under large headroom. A long chain
            // of tiny viewport resizes repeatedly discards screen history.
            const float predicted=quality.scale*float(std::min(1.5,std::sqrt(.8/std::max(.001,frame))));
            const float proposed=std::min(target.maximum,std::max(quality.scale+step,
                                              std::floor(predicted/step)*step));
            const float growth=proposed/quality.scale;
            if(frame*growth*growth<.9)next.scale=proposed;
        }else if(shared && next.pressure){
            --next.pressure;
        }else if(rays && next.samples<target.samples){
            ++next.samples;
        }
        if(quality==next)return Status::stable;
        preUpgrade=std::max(frame,light);
        if(blocked && next==failed){
            if(preUpgrade>=retryBelow)return Status::stable;
            blocked=false;
        }
        probing=true;
        quality=next;
        resetWindow(false);
        return Status::recover;
    }
private:
    static constexpr float step=1.f/16;
    Policy target{};
    Quality quality{};
    bool configured{},probing{},blocked{};
    Quality failed{};
    double preUpgrade{},retryBelow{};
    uint64_t generation{};
    unsigned count{},stableWindows{},cooldown{},missingReadings{};
    std::array<double,8> overall{},lighting{};
    void resetWindow(bool warm){
        ++generation;
        count=stableWindows=0;
        cooldown=warm?3u:1u;
    }
};
}
