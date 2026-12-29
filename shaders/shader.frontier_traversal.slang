// One work item owns all pages of a refinement group. Even if several
// coarse pages point at the same children, no child has two group owners.
// The compact queue is bounded. The dense map is authoritative on overflow.
struct TraversalParams { uint count, phase, capacity, rowStride; float4x4 clip; float4 factors; };
[[vk::binding(0,0)]] ByteAddressBuffer graph;
[[vk::binding(1,0)]] ByteAddressBuffer state;
[[vk::binding(2,0)]] RWByteAddressBuffer result;
[[vk::push_constant]] ConstantBuffer<TraversalParams> pc;

static const uint selected=1, requested=2, refined=3;
uint pageSlot(uint id){return 32+4*id;}
void bump(uint word,uint amount) {
    uint unused;
    result.InterlockedAdd(4*word,amount,unused);
}

// Return an object-space tolerance from the nearest depth of the
// conservative group sphere. Outside the view retain the shadow/RT proxy.
// A zero pixel threshold requests the complete surface, including flat faces.
float projectedTolerance(uint id,uint4 s) {
    float scale=asfloat(s.z);
    if(scale<=0)return asfloat(s.x);
    if(pc.factors.w<=0)return -1;
    float4 sphere=asfloat(state.Load4(32*id+16));
    float4 c=mul(pc.clip,float4(sphere.xyz,1));
    if(any(abs(c.xy)>c.w+sphere.w*pc.factors.yz))return 3.402823e38;
    float nearZ=max(1.e-6,c.w-sphere.w);
    return pc.factors.w*nearZ/max(1.e-8,pc.factors.x*scale);
}

[shader("compute")]
[numthreads(64,1,1)]
void frontierTraverse(uint3 tid : SV_DispatchThreadID) {
    const uint id=tid.x+pc.rowStride*tid.y;
    if(pc.phase==0) {
        if(id<8)result.Store(4*id,0);
        if(id<pc.count) {
            result.Store(pageSlot(id),0);
            result.Store(pageSlot(pc.count+id),0xffffffffu);
        }
        return;
    }
    if(id>=pc.count)return;
    uint4 link=graph.Load4(32*id);    // group, groupEnd, child, childEnd
    uint4 data=graph.Load4(32*id+16); // parent, level, error, mesh
    if(link.x!=id || data.y!=4-pc.phase)return;
    if(data.x!=0xffffffffu) {
        if(result.Load(pageSlot(data.x))!=refined)return;
    }
    bump(0,1);
    // Each cohort can replace an entire dependency group. Neither a
    // parent/child overlap nor a partially promoted sibling is drawable.
    uint history=state.Load(32*id+12);
    bool wasRefined=(history&1)!=0;
    bool hold=(history&2)!=0;
    bool moving=(history&4)!=0;
    float band=moving ? (wasRefined?0.80:1.10) : 1.0;
    bool refine=false;
    for(uint i=id;i<link.y;++i) {
        uint4 s=state.Load4(i*32);
        if(!s.y){bump(6,1);return;}
        refine=refine || projectedTolerance(i,s)*band<asfloat(data.z);
    }
    if(hold && wasRefined)refine=true;
    if(refine && link.w!=0) {
        uint misses=0;
        for(uint j=link.z;j<link.w;++j) {
            if(state.Load(j*32+4)==0) {
                ++misses;
                result.Store(pageSlot(j),requested);
                uint slot;
                result.InterlockedAdd(8,1,slot);
                if(slot<pc.capacity)result.Store(pageSlot(pc.count+slot),j);
                else bump(5,1);
            }
        }
        // Fetch children while their parent waits for its transition.
        if(!misses && (!hold || wasRefined)) {
            result.Store(pageSlot(id),refined);
            return;
        }
        if(misses)bump(1,1);
    }
    for(uint j=id;j<link.y;++j)result.Store(pageSlot(j),selected);
    bump(3,link.y-id);
    uint previous;
    result.InterlockedMax(16,data.z,previous);
}
