#include "../../src/render/renderer/HMobilePerformance.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <limits>

int main()
{
    using namespace demo;
    using T = HMobileTier;
    static_assert(hmobileContentRatio(T::sustainable, .67f) == 1.f);
    static_assert(hmobileContentRatio(T::hot, .75f) == .60f/.75f);
    static_assert(hmobileContentRatio(T::critical, .75f) == .55f/.75f);
    HMobilePerformance p;
    assert(p.tier() == T::sustainable);
    for (int i=0; i<2; ++i) assert(p.sample(0,54,0)==T::sustainable);
    assert(p.sample(0,54,0)==T::reduced);
    assert(p.sample(2,60,8)==T::hot);
    for (int i=0; i<60; ++i) assert(p.sample(2,60,8)==T::hot);
    for (int i=0; i<29; ++i) assert(p.sample(0,60,8)==T::hot);
    assert(p.sample(0,60,8)==T::reduced);
    for (int i=0; i<3; ++i) p.sample(0,60,14);
    assert(p.tier()==T::hot);
    assert(p.sample(3,60,8)==T::critical);
    for (int i=0; i<90; ++i) p.sample(0,60,std::numeric_limits<double>::quiet_NaN());
    assert(p.tier()==T::sustainable);
    for (int i=0; i<216000; ++i) p.sample(0,60,10.5);
    assert(p.tier()==T::sustainable);
    static_assert(hmobileBudget(T::hot).probes==48 && !hmobileBudget(T::hot).multiBounce);
}
