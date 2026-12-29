#include "../frontier_guide_layout.h"

// Each cell represents the direction of scattering contributions, in a
// deterministic world-normal frame. Four radial rings x eight sectors have
// equal mass under the cosine distribution. Never read this frame's training
// observations while drawing directions.
uint guideAddress(uint slot,uint previous){
    uint gen=(uint(introConst.params0.y)^previous)&1u;
    return guideBase()+guideBytes*(slot+guideSlots*gen);
}
uint trialAddress(uint id){
    uint extra=flags()&4u?32*sizePx().x*sizePx().y:0;
    return pixelStorage()+max(8192u,extra)+guideTrialBytes*id;
}
bool guideKey(IntroHit h,out uint4 key,out uint features){
    float3 cell=floor(h.position*2);
    key=0;features=0;
    if(h.transmission>0 || h.coat>0 || h.roughness<.35 || h.metallic>.5 ||
       !all(isfinite(cell)) || any(abs(cell)>=4194304.f))return false;
    key=uint4(asuint(int3(cell)),h.instance);
    uint3 n=uint3(saturate(.5+.5*h.shadingNormal)*31+.5);
    features=0x80000000u|n.x|(n.y<<5)|(n.z<<10);
    return true;
}
uint guideHash(uint4 key,uint features){
    return scrambleCell(key.x*73856093u^key.y*19349663u^key.z*83492791u^
                        scrambleCell(key.w+features))&(guideSlots-1u);
}
uint guideBin(float3 normal,float3 d){
    float3 T,B;
    introBranchlessONB(normal,T,B);
    float x=dot(T,d),y=dot(B,d);
    float z=saturate(dot(normal,d));
    uint ring=min(uint(4*(1-z*z)),3u);
    // Compare with the octant diagonals directly. A fast atan2 can round
    // across the boundary even when x and y are distinguishable.
    uint sector=uint(abs(y)>abs(x));
    if(x<0)sector=3-sector;
    if(y<0)sector=7-sector;
    return ring*8+sector;
}
struct GuideDistribution {
    float4 mass[8];
    float total;
    float fraction;
};
float guideWeight(GuideDistribution g,uint i){return g.mass[i>>2][i&3];}
float guideDensity(GuideDistribution g,float3 N,float3 L){
    float z=dot(N,L);
    if(!(g.total>0 && z>0))return 0;
    return (z/kIntroPi)*(guideBins*guideWeight(g,guideBin(N,L))/g.total);
}
float3 drawGuide(GuideDistribution g,float3 N,float2 u){
    float v=u.x*g.total;
    uint bin=0;
    float t=0;
    // Guard both an RNG returning zero and a product rounding to the sum.
    [loop]for(uint i=0;i<guideBins;i++){
        float w=guideWeight(g,i);
        if(w>0){
            bin=i;t=min(v/w,.99999988);
            if(v<w)break;
            v-=w;
        }
    }
    float r2=(float(bin>>3)+t)*.25;
    float phi=(float(bin&7)+u.y)*(kIntroPi*.25);
    float3 T,B;
    introBranchlessONB(N,T,B);
    float3 L=N*sqrt(saturate(1-r2))+sqrt(r2)*(T*cos(phi)+B*sin(phi));
    if(guideBin(N,L)!=bin){
        // A representable zero radius has no azimuth. At sector/ring
        // boundaries the float world transform can also lose the last bit.
        // Move only misclassified boundary draws into their generating bin.
        r2=(float(bin>>3)+clamp(t,1.e-5,.99999))*.25;
        phi=(float(bin&7)+clamp(u.y,.00025,.99975))*(kIntroPi*.25);
        L=N*sqrt(saturate(1-r2))+sqrt(r2)*(T*cos(phi)+B*sin(phi));
    }
    return L;
}

void chooseGuide(GuideDistribution g,float3 N,uint kind,float2 u,inout IntroRng rng,
                 inout float3 L,out bool selected){
    selected=false;
    // Fork the mixture decision. A changing guide population must not
    // shift the random coordinates of later light and BSDF samples.
    IntroRng branch;
    branch.state=introHashCombine(rng.state,0x7f4a7c15u);
    if(g.fraction>0 && kind==surfaceDiffuse && introRngNext(branch)<g.fraction){
        selected=true;
        L=drawGuide(g,N,u);
    }
}

void guideEvent(uint i){if(!pathPass())countEvent(guideCounters+i);}
GuideDistribution readGuide(uint address,uint count){
    GuideDistribution g=(GuideDistribution)0;
    [unroll]for(uint i=0;i<8;i++){
        g.mass[i]=unpackWeights(history.Load2(address+32+8*i));
        g.total+=dot(g.mass[i],float4(1));
    }
    if(g.total>0 && count>=2){
        // Sparse histograms overfit individual light hits. Diffuse mass
        // only in the proposal, never recursively in the training data.
        // The angular axis wraps and the radial boundaries reflect.
        float confidence=float(count)/(float(guideBins)+float(count));
        float step=(1.f-confidence)*.25f;
        float4 ring[8];
        [unroll]for(uint j=0;j<8;j++){
            float4 center=g.mass[j], opposite=g.mass[j^1u];
            float4 left=float4(opposite.w,center.xyz);
            float4 right=float4(center.yzw,opposite.x);
            ring[j]=(1.f-2.f*step)*center+step*(left+right);
        }
        [unroll]for(uint k=0;k<8;k++){
            float4 inner=ring[k<2?k:k-2];
            float4 outer=ring[k>=6?k:k+2];
            g.mass[k]=(1.f-2.f*step)*ring[k]+step*(inner+outer);
        }
        g.fraction=.5f*confidence;
    }
    return g;
}
GuideDistribution guideAt(IntroHit h,bool record){
    GuideDistribution empty=(GuideDistribution)0;
    uint4 key;
    uint features;
    if(!(flags()&32768u) || !guideKey(h,key,features))return empty;
    if(record)guideEvent(16);
    if(!(flags()&8388608u)){if(record)guideEvent(17);return empty;}
    uint address=guideAddress(guideHash(key,features),1);
    uint3 m=history.Load3(address+16);
    if(m.x!=features || m.z>=guideLifetime || any(history.Load4(address)!=key)){
        if(record)guideEvent(18);
        return empty;
    }
    GuideDistribution g=readGuide(address,m.y);
    if(record && !g.fraction)guideEvent(19);
    return g;
}

// Limit training traffic independently of the viewport. Each selected
// (pixel,depth) owns a distinct trial. Rotate the subset every frame.
uint trainingTrial(uint pixel,uint depth){
    uint n=sizePx().x*sizePx().y;
    uint stride=(n*uint(introConst.params2.w)+guideTrials-1)/guideTrials;
    uint flat=depth*n+pixel;
    return flat%stride==randomFrame()%stride ? flat/stride:guideTrials;
}
void prepareGuide(uint i){
    if(i<guideSlots)history.Store(guideAddress(i,0)+28,0);
    if(i<guideTrials)candidates.Store(trialAddress(i)+16,0);
}
void beginGuide(uint pixel,uint depth,IntroHit h,float3 L,float3 prefix,float3 throughput){
    uint id=trainingTrial(pixel,depth);
    uint4 key;
    uint features;
    if(id>=guideTrials || !guideKey(h,key,features) || dot(h.shadingNormal,L)<=0)return;
    uint a=trialAddress(id);
    candidates.Store4(a,key);
    candidates.Store4(a+16,uint4(features,guideBin(h.shadingNormal,L),0,0));
    candidates.Store4(a+32,asuint(float4(prefix,0)));
    candidates.Store4(a+48,asuint(float4(throughput,0)));
}
void finishGuide(uint pixel,uint lastDepth,float3 total,bool fromCache){
    // Train only fresh, fully traced paths. A cache hit or RIS replay can
    // neither feed itself nor get a second opportunity to train the guide.
    if(fromCache){guideEvent(15);return;}
    [loop]for(uint k=0;k<=lastDepth;k++){
        uint i=trainingTrial(pixel,k);
        if(i>=guideTrials)continue;
        uint a=trialAddress(i);
        uint features=candidates.Load(a+16);
        if(!features)continue;
        float3 prefix=asfloat(candidates.Load3(a+32));
        float3 beta=asfloat(candidates.Load3(a+48));
        // Remove the common prefix, retaining local f*cos/pdf and the
        // measured radiance of the entire remaining suffix.
        float3 rgb=max(total-prefix,0)/max(beta,1e-8);
        float y=luminanceRt(rgb);
        if(!isfinite(y)){guideEvent(13);continue;}
        // Quantize only the training histogram. Image weights are untouched.
        if(y>65535./16384.)guideEvent(14);
        uint value=uint(min(65535.,y*16384.+.5));
        uint slot=guideHash(candidates.Load4(a),features);
        uint next;
        history.InterlockedExchange(guideAddress(slot,0)+28,i+1,next);
        candidates.Store2(a+24,uint2(next,value));
        guideEvent(k);
    }
}

// Resolve per-slot lists after a UAV barrier. Integer accumulation and a
// deterministic priority make results invariant to queue and thread order.
void publishGuide(uint slot){
    uint address=guideAddress(slot,0),prior=guideAddress(slot,1);
    uint head=history.Load(address+28);
    uint3 m=uint3(0);
    uint4 key=uint4(0);
    if(flags()&8388608u){
        m=history.Load3(prior+16);
        if(m.x && m.z>=guideLifetime){guideEvent(12);m.x=0;}
        if(m.x)key=history.Load4(prior);
    }
    uint4 winner=key;
    uint feature=m.x;
    uint priority=0;
    if(!feature || m.z>=4){
        uint node=head;
        [loop]while(node){
            if(node>guideTrials){guideEvent(13);return;}
            uint a=trialAddress(node-1);
            uint rank=scrambleCell(node^randomFrame());
            if(!feature || rank>priority){
                priority=rank;
                winner=candidates.Load4(a);
                feature=candidates.Load(a+16);
            }
            node=candidates.Load(a+24);
        }
    }
    if(!feature){
        history.Store4(address+16,uint4(0));
        return;
    }
    uint sums[32];
    [unroll]for(uint j=0;j<32;j++)sums[j]=0;
    uint count=0;
    [loop]while(head){
        if(head>guideTrials){guideEvent(13);return;}
        uint a=trialAddress(head-1);
        uint4 v=candidates.Load4(a+16);
        if(v.x==feature && all(candidates.Load4(a)==winner)){
            if(v.y>=guideBins){guideEvent(13);return;}
            sums[v.y]+=v.w;
            count++;
        }else guideEvent(9);
        head=v.z;
    }
    uint n=m.x==feature && all(key==winner) ? m.y : 0;
    history.Store4(address,winner);
    history.Store4(address+16,uint4(feature,min(guideHistory,n+count),count?0:m.z+1,0));
    [unroll]for(uint i=0;i<8;i++){
        float4 old=n?unpackWeights(history.Load2(prior+32+8*i)):float4(0);
        float4 sample=float4(sums[i*4],sums[i*4+1],sums[i*4+2],sums[i*4+3]);
        float4 next=(old*n+sample)*(1./float(n+count));
        history.Store2(address+32+8*i,packWeights(next));
    }
    if(count){
        uint old;
        metrics.InterlockedAdd(4*(guideCounters+8),count,old);
        guideEvent(10);
    }else guideEvent(11);
}
float3 inspectGuide(uint slot,uint view){
    if(!(flags()&32768u) || slot>=guideSlots)return 0;
    uint a=guideAddress(slot,0);
    uint3 m=history.Load3(a+16);
    if(!m.x)return 0;
    if(view==32)return float3(asint(history.Load3(a)));
    GuideDistribution g=readGuide(a,m.y);
    if(view==31)return float3(m.y,m.z,g.total/16384.);
    float3 dir=0;
    [unroll]for(uint i=0;i<32;i++){
        float phi=(float(i&7)+.5)*(.25*kIntroPi);
        float w=guideWeight(g,i);
        dir+=w*float3(cos(phi),sin(phi),float(i>>3));
    }
    return g.total>0 ? dir/g.total:float3(0);
}
