#include "../../src/render/features/FrontierHybridRT/FrontierBudget.h"
#include "../../src/rhi/RHITimestamp.h"
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

using Budget=demo::FrontierBudget;
static void require(bool ok,const char* what){
    if(!ok)throw std::runtime_error(what);
}
static void timestampTests(){
    using Clock=demo::rhi::TimestampCorrelation;
    using Mode=Clock::Mode;
    constexpr uint64_t epoch=uint64_t(1)<<61;
    Clock clock{};
    uint64_t t=0;
    require(clock.toGraphics(epoch+7,t) && t==epoch+7,"shared clock lost low bits");
    clock.mode=Mode::unavailable;
    require(!clock.toGraphics(100,t),"missing calibration treated as shared");
    // The other queue's sample is 2 us before the graphics sample.
    // A 250 MHz queue runs for 4 us starting 1 us before the latter.
    clock={Mode::calibrated,{epoch+17,epoch-20,250'000'000},
                            {epoch+103,epoch,1'000'000'000},10'000'000};
    uint64_t a=0,b=0;
    require(clock.toGraphics(epoch+267,a) && clock.toGraphics(epoch+1267,b) &&
            a==epoch+103-1000 && b==epoch+103+3000,"queue frequency or host correlation");
    // A graphics interval of [0,6] us overlaps the other by 3 us.
    const auto begin=clock.graphics.gpu;
    require(b-begin==3000 && begin+6000-a==7000,"cross-queue span or overlap");
    clock.source.host+=40;
    require(clock.toGraphics(epoch+16,t) && t==begin+1996,"negative GPU delta");
    for(unsigned i=0;i!=3;++i){
        auto bad=clock;
        if(i==0)bad.hostFrequency=0;
        if(i==1)bad.graphics.frequency=0;
        if(i==2)bad.source.frequency=0;
        require(!bad.toGraphics(epoch,t),"invalid calibration rate");
    }
    clock.graphics.gpu=std::numeric_limits<uint64_t>::max();
    require(!clock.toGraphics(clock.source.gpu,t),"clock overflow");
    clock.graphics.gpu=1;
    require(!clock.toGraphics(0,t),"clock underflow");
    clock.graphics.frequency=std::numeric_limits<uint64_t>::max();
    require(!clock.toGraphics(0,t),"out of range conversion");
}
int main(){
    timestampTests();
    Budget b;
    Budget::Policy policy{16,10,16,1,8,true,true,true};
    b.configure(policy);
    const auto initial=b.current();
    auto step=[&](double graph,double light=9.){return b.observe({b.version(),graph,light,graph});};
    auto heavy=[&](int n){for(int i=0;i<n;++i)step(35,22);};
    auto easy=[&](int n){for(int i=0;i<n;++i)step(5,3);};
    for(int i=0;i<200;++i)step(i%8?15:150);
    require(initial==b.current(),"isolated stall");
    const auto old=b.version();
    heavy(14);
    require(b.current().samples<8 && b.current().pressure>0 && b.current().scale==1,"first response");
    for(int i=0;i<100;++i)
        require(b.observe({old,70,50,55})==Budget::Status::stale,"old generation consumed");
    heavy(128);
    const auto floor=b.current();
    require(floor==Budget::Quality{1,3,.5f},"minimum quality");
    for(double v:{0.,-1.,std::numeric_limits<double>::infinity(),std::nan("")})
        require(step(v)==Budget::Status::missing,"bad timestamp");
    require(b.missing()==4 && b.current()==floor,"missing raised quality");
    for(int i=0;i<120;++i){
        if(i%7==0)b.discontinuity();
        step(i%2?6:34,5);
    }
    require(b.current()==floor,"cut reset the controller");
    easy(16);
    require(b.current()==floor,"premature recovery");
    easy(600);
    require(b.current()==initial,"failed to recover full quality");
    for(int i=0;i<1000;++i)step(i%2?15.7:16.5,9.8);
    require(b.current()==initial,"limit cycle inside hysteresis");

    // Synthetic workload with a large marginal cost for one extra sample.
    // A failed upgrade must not repeat at constant load.
    b.configure({16,0,16,1,2,true,false,false});
    int changes=0;
    for(int i=0;i<500;++i){
        auto prev=b.current();
        step(prev.samples==1?9:18);
        changes+=b.current()!=prev;
    }
    std::printf("step toggles %d\n",changes);
    require(changes<=3 && b.current().samples==1,"repeated failed upgrade");
    easy(120);
    require(b.current().samples==2,"lost recovery after load drop");
    b.configure({0,0,0,1,5,true,true,true});
    heavy(400);
    require(b.current()==Budget::Quality{5,0,1},"fixed quality changed");
    b.configure({0,8,0,.75f,4,true,true,true});
    heavy(200);
    require(b.current()==Budget::Quality{1,0,.75f},"lighting-only leaked to other controls");
    b.configure({0,0,10,.875f,4,false,true,true});
    heavy(200);
    require(b.current()==Budget::Quality{4,0,.5f},"resolution-only changed proposals");
    easy(512);
    require(b.current()==Budget::Quality{4,0,.875f},"exceeded user scale");
    std::puts("budget step, recovery, cut, noise, delayed and missing timestamps passed");
}
