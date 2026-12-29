#include "frontier_shift.slang"

// Persistent generations contain only temporal reservoirs. The spatial
// pass reads immutable results from this frame, then writes a separate
// scratch row. History is never recursively propagated through neighbors.
struct ReusedPath {
    float3 color;
    uint seed;
    PathReservoir r;
    uint age;
};
ReusedPath initialPath(uint scratch){
    uint4 src=history.Load4(scratch);
    ReusedPath y=(ReusedPath)0;
    y.color=asfloat(src.xyz);y.seed=src.w;
    offerPath(y.r,pathTarget(y.color),1,1,1,0);
    return y;
}
void storeProposal(uint at,ReusedPath y){
    history.Store4(at,uint4(asuint(y.color),y.seed));
    history.Store4(at+16,uint4(asuint(y.r.weightSum),asuint(y.r.count),y.age,0));
}
ReusedPath loadProposal(uint at){
    uint4 bytes=history.Load4(at);
    uint4 state=history.Load4(at+16);
    ReusedPath y;
    y.color=asfloat(bytes.xyz);y.seed=bytes.w;
    y.r.weightSum=asfloat(state.x);y.r.count=asfloat(state.y);
    y.r.target=pathTarget(y.color);y.age=state.z;
    return y;
}
uint proposalIndex(uint2 p,bool spec,uint previous){
    return pathOffset(p,spec,previous);
}
bool donorAllowed(uint2 p,int2 q,bool spec,bool temporal,IntroHit h,out uint at){
    at=0;
    if(temporal){
        // Fixed-length epochs limit lineage independent of the chosen
        // contribution. Never condition a rejection on reservoir brightness.
        if(introConst.params3.x==0 || (uint(introConst.params0.y)&15u)==0){
            countEvent(215);return false;
        }
        if(flags()&16u){countEvent((flags()&256u)?217u:216u);return false;}
    }
    if(any(q<0)||any(q>=int2(sizePx()))){countEvent(218);return false;}
    at=proposalIndex(uint2(q),spec,uint(temporal));
    uint4 surface=history.Load4(at);
    uint instance=history.Load(at+44);
    if(!surface.w || instance!=h.instance){countEvent(219);return false;}
    float3 n=float3(surface.w&255u,(surface.w>>8)&255u,(surface.w>>16)&255u)/127.5-1;
    if(dot(h.shadingNormal,n)<=.95 || (packGuide(h)>>24)!=(surface.w>>24)){
        countEvent(220);return false;
    }
    float3 delta=asfloat(surface.xyz)-h.position;
    if(abs(dot(h.geoNormal,delta))>max(.005,h.t*.01) || length(delta)>max(.01,h.t*.05)){
        countEvent(221);return false;
    }
    return true;
}
// Choose entire 8x4 blocks so adjacent lanes take the same expensive
// branch. One block in each four stays eligible even at maximum load.
// Rotate every two frames: every receiver gets consecutive temporal
// proposals, independent of its radiance, normal or reservoir contents.
bool deferReuse(uint2 p,bool spec){
    uint pressure=reuseOptions()>>5;
    if(!pressure)return false;
    uint block=(p.y/4)*((sizePx().x+7u)/8u)+p.x/8;
    uint turn=(randomFrame()>>1u)^scrambleCell((block>>2u)^(spec?193u:313u));
    return ((turn^block)&3u)<pressure;
}
// A replay and its validation each cost a new path. Scale their
// frequency with the assigned fresh path budget. Use one rotating
// decision for both donor stages and always validate accepted paths.
bool deferAdaptiveReplay(uint2 p,bool spec,uint scratch){
    if(!(flags()&8u))return false;
    uint cap=uint(introConst.params2.z);
    uint assigned=history.Load(scratch+28u);
    if(assigned>=cap)return false;
    uint block=(p.y/4u)*((sizePx().x+7u)/8u)+p.x/8u;
    uint phase=scrambleCell(block^(spec?1877u:3463u))%cap;
    return (phase+(randomFrame()>>1u))%cap>=assigned;
}
void runPathReuse(uint2 p,uint phase,bool spec){
    if(any(p>=sizePx()))return;
    uint scratch=reuseScratch(p);
    uint current=proposalIndex(p,spec,0);
    IntroHit h=primaryHit(p);
    if(!h.hit){
        if(phase==27)history.Store4(current,uint4(0));
        return;
    }
    float3 V=normalize(introConst.cameraPosition.xyz-h.position);
    bool temporal=phase==27,finalPass=phase==29;
    ReusedPath y;
    if(temporal)y=initialPath(scratch);
    else y=loadProposal(finalPass?scratch+64:current+16);
    IntroRng pick;
    introRngInit(pick,p,randomFrame(),(spec?1187u:2579u)+phase*151u);
    ReusedPath donor=(ReusedPath)0;
    bool evaluate=false;
    int2 q=int2(p);
    PathShift chosen=(PathShift)0;
    if(finalPass){
        evaluate=(reuseOptions()&4u)!=0 && y.r.count>1;
        donor=y;
        uint4 token=history.Load4(scratch+96);
        chosen.direction=asfloat(token.xyz);chosen.vertex=token.w;
    }else if((reuseOptions()&(temporal?1u:2u)) && deferReuse(p,spec)){
        // Never drop the fresh sample, downweight a retained sample or
        // bypass final visibility for a path that actually used a donor.
        countEvent(budgetCounters+(temporal?18u:17u));
    }else if((reuseOptions()&(temporal?1u:2u)) && deferAdaptiveReplay(p,spec,scratch)){
        countEvent(budgetCounters+21u);
    }else if(reuseOptions()&(temporal?1u:2u)){
        countEvent(16);
        // Visit the entire ring before returning to a donor. In temporal
        // reuse this prevents a static pixel from continually resampling
        // its own history. Reproject first, then test surface compatibility.
        uint frame=uint(introConst.params3.x);
        uint key=scrambleCell((p.y*sizePx().x+p.x)^scrambleCell(frame>>3));
        uint j=(key+((key>>8)|1u)*frame)&7u;
        if(temporal){
            q=int2(floor(float2(p)+.5+motionGuide[p].xy*sizePx()));
            j=7u-j;
        }else introRngNext(pick);
        j+=uint(j>=4);
        q+=int2(j%3,j/3)-1;
        uint at;
        if(donorAllowed(p,q,spec,temporal,h,at)){
            donor=loadProposal(at+16);
            evaluate=donor.r.count>0 && pathWeight(donor.r)>0;
            if(evaluate){countEvent(17);countEvent(18);}
        }
    }
    float3 first=asfloat(history.Load3(scratch));
    float3 estimate=y.color*pathWeight(y.r);
    if(evaluate){
        uint mapping=temporal || finalPass ? 0 : (reuseOptions()>>3)&3u;
        if(mapping==2 && (reuseOptions()>>5)>=2){
            // Both the replay estimator and the paired reconnect estimator
            // have unit support (including the unmappable center). Evaluate
            // one, selected before tracing and independent of the samples,
            // instead of enumerating the 50:50 mixture under load. Alternate
            // across complete block rotations so no tile loses either map.
            uint key=(p.y/4)*((sizePx().x+7u)/8u)+p.x/8;
            mapping=(scrambleCell(key^(spec?173u:293u))^(randomFrame()>>3u))&1u;
            countEvent(budgetCounters+19u+mapping);
        }
        PathShift forward=(PathShift)0;
        float geo=0,identity=1;
        if(mapping){
            countEvent(227);
            IntroHit neighbor=primaryHit(uint2(q));
            uint k=reuseMode()==1 ? 0 : min(uint(introConst.params2.w)-1,
                                         uint(introRngNext(pick)*introConst.params2.w));
            // Forward and reverse support are evaluated on DIFFERENT samples.
            // An unmappable receiver keeps its full connection coefficient,
            // whether or not the donor happens to have a valid connection.
            PathShift reverse;
            float f=mapShift(uint2(q),p,neighbor,h,spec,donor.seed,k,false,forward);
            float r=mapShift(p,uint2(q),h,neighbor,spec,y.seed,k,true,reverse);
            if((f>0)!=(r>0))countEvent(246);
            if(!r && !f)countEvent(247);
            float fraction=mapping==1 ? 1.f : .5f;
            identity=(1-fraction)*.5f;
            geo=fraction*f;
            float center=identity+fraction*(1-r);
            float weight=pathWeight(y.r);
            y.r=(PathReservoir)0;
            offerPath(y.r,pathTarget(y.color),weight,1,2*center,0);
        }
        if(!finalPass){countEvent(19);countEvent(temporal?212u:213u);}
        // All identity replays use J=1 in the space of random coordinates.
        // The connected proposal replays the same prefix and suffix with
        // the transformed middle direction, recomputing all visibility.
        [loop]for(uint pass=0;pass<(geo>0?2u:1u);pass++){
            if(!pass && identity==0)continue;
            PathShift transform=pass?forward:chosen;
            IntroRng stream;stream.state=donor.seed;
            float dist;float3 area,delta;
            PathSample path;
            float3 value=traceLobe(p,0,h,V,spec,stream,dist,area,delta,path,transform);
            if(finalPass){
                countEvent(214);
                if(any(!isfinite(value)) || any(abs(value-y.color)>1e-5*(1+abs(value)))){
                    countEvent(222);
                    estimate=first;
                }else estimate=value*pathWeight(y.r);
            }else{
                if(path.firstAnchor>1u)countEvent(28);
                // Cap represented histories independently of the chosen target.
                // Never truncate the normalization of the input reservoir.
                // A temporal reservoir represents a single replayable path.
                // When additional fresh paths are available, cap recursive
                // amplification to limit correlation across frame averages.
                float cap=temporal ? max(1.f,4.f/float(history.Load(scratch+28))) : 2.f;
                float m=mapping?1.f:min(donor.r.count,cap);
                float scale=mapping?2*(pass?geo:identity):1.f;
                if(offerPath(y.r,pathTarget(value),pathWeight(donor.r),m,scale,introRngNext(pick))){
                    y.color=value;y.seed=donor.seed;chosen=transform;
                    y.age=donor.age+uint(temporal);
                    countEvent(spec?21u:20u);
                    if(path.firstAnchor>1u)countEvent(29);
                }
            }
        }
        // Two independent input reservoirs. Identity and geometric versions
        // of the same donor are a partition, not extra independent samples.
        if(mapping)y.r.count=2;
    }
    if(temporal){
        history.Store4(current,uint4(asuint(h.position),packGuide(h)));
        storeProposal(current+16,y);
        history.Store(current+44,h.instance);
    }else if(!finalPass){
        storeProposal(scratch+64,y);
        history.Store4(scratch+96,uint4(asuint(chosen.direction),chosen.vertex));
        if(chosen.vertex)countEvent(237);
    }else{
        countEvent(223);
        uint old;
        metrics.InterlockedMax(224*4,y.age,old);
        uint4 sum=history.Load4(scratch+16);
        float3 signal=asfloat(sum.xyz);
        if(y.r.count>1)signal=max(0.,signal-first)+estimate;
        float4 motion=asfloat(history.Load4(scratch+32));
        float3 area=asfloat(history.Load3(scratch+48));
        float2 moments=(flags()&8u)?readMoments(p,spec):float2(-1);
        outputLobe(p,h,V,spec,sum.w,moments,signal,motion.w,motion.xyz,area);
    }
}
