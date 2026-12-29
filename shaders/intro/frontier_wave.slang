#include "frontier_wave_storage.slang"

// Header words 0..3: two alternating pairs of diffuse / non-diffuse
// counts. Words 4 and 5 count hits and misses. Word 6 counts shadow pairs.
// Queues refer to immutable lane IDs. This permits atomic append in any
// order while the sum and the random stream stay in sample order.
uint waveIndex(uint column,uint i){return waveHeaderBytes+waveIndexBytes*i+column*4u;}
uint waveMetrics(bool spec,uint depth){
    return waveCounterBase+((spec?4u:0u)+depth)*waveDepthCounters;
}
uint2 wavePixel(uint id){return uint2(id%sizePx().x,id/sizePx().x);}
void wavePush(uint column,uint head,uint limit,uint lane,bool back,uint stats){
    uint index;
#ifdef FRONTIER_METAL_FX
    // Reserve disjoint runs for both ends of this queue. The head is
    // uniform for a phase, while material and miss buckets can diverge.
    uint frontCount=WaveActiveCountBits(!back);
    uint backCount=WaveActiveCountBits(back);
    uint frontBase=0,backBase=0;
    if(WaveIsFirstLane()){
        if(frontCount)tiles.InterlockedAdd(head,frontCount,frontBase);
        if(backCount)tiles.InterlockedAdd(head+4u,backCount,backBase);
    }
    uint first=WaveReadLaneFirst(frontBase)+WavePrefixCountBits(!back);
    uint last=WaveReadLaneFirst(backBase)+WavePrefixCountBits(back);
    index=back?last:first;
#else
    tiles.InterlockedAdd(head+(back?4u:0u),1u,index);
#endif
    if(index>=limit){countEvent(stats+15);return;}
    tiles.Store(waveIndex(column,back?limit-1-index:index),lane);
}

// A per-path visit mask makes duplicate consumption visible even when
// missing and duplicated paths would cancel in aggregate counts.
void waveVisit(uint a,uint bit,uint stats){
    uint old;
    tiles.InterlockedOr(a+waveVisitOffset,1u<<bit,old);
    if(old&(1u<<bit))countEvent(stats+14);
}
void waveStop(uint a,uint stats){
    countEvent(stats+1);
    waveVisit(a,30,stats);
}
void waveScatter(uint lane,uint a,uint limit,bool spec,IntroHit h,inout TraceState s){
    uint stats=waveMetrics(spec,s.depth);
    countEvent(stats);
    if(scatterPath(wavePixel(s.pixel),spec,h,s,(PathShift)0)){
        bool transmit=crossesSurface(s.kind);
        if(transmit){
            countEvent(stats+8);
            if(!s.depth)countEvent(23);
        }
        if(reflectsSurface(s.kind))countEvent(stats+9);
        uint parity=s.depth&1u;
        wavePush(parity,8*parity,limit,lane,s.kind!=surfaceDiffuse,stats);
        // A continued vertex is already stored by waveShade.
        if(!s.depth)storeVertex(a+waveVertexOffset,h);
    }else{
        countEvent(stats+7);
        waveStop(a,stats);
    }
    storePath(a,s);
}
void waveStart(uint lane,uint a,uint limit,uint pixel,uint sampleId,bool spec){
    uint2 p=wavePixel(pixel);
    WaveSum sum=(WaveSum)0;
    if(sampleId>0){
        sum=loadSum(a+waveSumOffset);
        if(sampleId>=sum.samples)return;
    }
    IntroHit h=primaryHit(p);
    if(!sampleId){
        if(!h.hit){
            storeSum(a+waveSumOffset,sum);
            if(spec){specularGI[p]=0;specularInput[p]=0;}
            else {diffuseGI[p]=0;diffuseInput[p]=0;}
            return;
        }
        introRngInit(sum.rng,p,randomFrame(),(spec?3u:5u)*117u);
        float2 unused;
        sum.samples=scheduleRays(p,h.roughness,spec,sum.rng,unused);
        storeSum(a+waveSumOffset,sum);
    }
    tiles.Store(a+waveVisitOffset,0);
    countEvent(waveMetrics(spec,0)+6);
    TraceState s=newPath(p,sampleId,normalize(introConst.cameraPosition.xyz-h.position),sum.rng);
    waveScatter(lane,a,limit,spec,h,s);
}
void waveFinish(uint a,uint pixel,uint sampleId,bool spec,bool reuse){
    WaveSum sum=loadSum(a+waveSumOffset);
    if(sampleId>=sum.samples)return;
    TraceState s=loadPath(a);
    uint stats=waveMetrics(spec,0);
    if((tiles.Load(a+waveVisitOffset)&(1u<<30))==0 || s.pixel!=pixel || s.sampleIndex!=sampleId)
        countEvent(stats+14);
    waveVisit(a,31,stats);
    countEvent(stats+10);
    uint2 p=wavePixel(pixel);
    float3 fresh=finishTrace(s,spec);
    bool last=sampleId+1==sum.samples;
    IntroHit h=(IntroHit)0;
    float3 V=0;
    if(last){
        h=primaryHit(p);
        V=normalize(introConst.cameraPosition.xyz-h.position);
    }
    if(reuse)recordCandidate(p,spec,sum.rng.state,fresh);
    sum.signal+=fresh;
    sum.area+=s.areaDirect;
    sum.displacement+=s.displacement;
    sum.distance+=s.firstDistance;
    sum.rng=s.rng;
    if(last){
        float2 moments=(flags()&8u) ? readMoments(p,spec) : float2(-1);
        outputLobe(p,h,V,spec,sum.samples,moments,sum.signal,sum.distance,sum.displacement,sum.area);
        countEvent(stats+11);
    }else storeSum(a+waveSumOffset,sum);
}

void waveIndirect(uint args,uint count,uint limit,uint stats){
    if(count>limit)countEvent(stats+15);
    uint groups=(min(count,limit)+waveGroupSize-1u)/waveGroupSize;
    arguments.Store3(args,uint3(groups,1,1));
    uint slot=(stats-waveCounterBase)/waveDepthCounters;
    uint old;
    metrics.InterlockedAdd(4*(waveDispatchBase+4*slot+args/16),groups,old);
}

void runWave(uint op,uint index){
    uint phase=op&31u;
#if defined(FRONTIER_PROGRAM_RAYS)
    phase=phase==waveIntersect ? waveIntersect : waveShadow;
#elif defined(FRONTIER_PROGRAM_WAVE)
    if(phase==waveIntersect || phase==waveShadow)return;
#endif
    uint depth=(op>>5)&3u, sampleId=(op>>7)&7u;
    bool spec=(op&1024u)!=0;
    uint limit=((op>>11)+1u)*waveGroupSize;
    uint base=uint(-introConst.cameraPosition.w);
    uint parity=depth&1u;
    uint stats=waveMetrics(spec,depth);
    if(phase==waveClear){
        if(!index){tiles.Store4(0,uint4(0));tiles.Store4(16,uint4(0));}
        return;
    }
    if(phase==wavePrepare){
        if(!index){
            uint2 active=tiles.Load2(8*parity);
            uint count=active.x+active.y;
            waveIndirect(waveTraceArgs,count,limit,stats);
            tiles.Store2(8*(1u-parity),uint2(0));
            tiles.Store4(16,uint4(0));
        }
        return;
    }
    if(phase==wavePrepareHits){
        if(!index){
            waveIndirect(waveHitArgs,tiles.Load(16),limit,stats);
            waveIndirect(waveMissArgs,tiles.Load(20),limit,stats);
        }
        return;
    }
    if(phase==wavePrepareShadows){
        if(!index)waveIndirect(waveShadowArgs,tiles.Load(24),limit,stats);
        return;
    }
    bool reuse=!sampleId && reuseLobes()>(spec?1u:0u);
    if(phase==waveGenerate || phase==waveReduce){
        if(base+index>=sizePx().x*sizePx().y || index>=limit)return;
        uint a=waveSlot(limit,index);
        if(phase==waveGenerate)waveStart(index,a,limit,base+index,sampleId,spec);
        else waveFinish(a,base+index,sampleId,spec,reuse);
        return;
    }
    uint lane;
    if(phase==waveIntersect){
        uint2 active=tiles.Load2(8*parity);
        if(index>=active.x+active.y)return;
        uint i=index<active.x ? index : limit-1u-(index-active.x);
        lane=tiles.Load(waveIndex(parity,i));
    }else if(phase==waveMiss){
        if(index>=tiles.Load(20))return;
        lane=tiles.Load(waveIndex(3,limit-1-index));
    }else if(phase==waveShadow){
        if(index>=tiles.Load(24))return;
        lane=tiles.Load(waveIndex(2,index));
    }else{
        if(index>=tiles.Load(16))return;
        lane=tiles.Load(waveIndex(3,index));
    }
    if(lane>=limit){countEvent(stats+15);return;}
    uint a=waveSlot(limit,lane);
    uint bit=depth*4u;
    TraceState s=loadPath(a);
    if(s.pixel!=base+lane || s.depth!=depth || s.sampleIndex!=sampleId){
        countEvent(stats+14);return;
    }
    if(phase==waveIntersect){
        waveVisit(a,bit,stats);
        countEvent(26);
        FrontierIntersection hit=traceIntersection(s.origin,s.direction,depth+1);
        bool missed=hit.instance==0xffffffffu;
        if(!missed)storeIntersection(a+waveHitOffset,hit);
        wavePush(3,16,limit,lane,missed,stats);
        countEvent(stats+12);
        return;
    }
    if(phase==waveMiss){
        waveVisit(a,bit+1,stats);
        missPath(s);
        storeRadiance(a,s);
        countEvent(stats+5);
        waveStop(a,stats);
        return;
    }
    IntroHit h=loadVertex(a+waveVertexOffset);
    if(phase==waveShade){
        waveVisit(a,bit+1,stats);
        IntroHit hit=shadeIntersection(loadIntersection(a+waveHitOffset),s.origin,s.direction,depth+1);
        PathSample unused=(PathSample)0;
        shadePath(spec,h,hit,s,unused);
        ShadowPair work=generateShadows(hit,s);
        if(work.sun.factor!=0 || work.localLight.factor!=0 || needsTerminalVisibility(hit,s)){
            storeLight(a+waveLightOffset,work.sun);
            storeLight(a+waveLightOffset+32,work.localLight);
            wavePush(2,24,limit,lane,false,stats);
            countEvent(stats+3);
        }
        storeVertex(a+waveVertexOffset,hit);
        storeShadedPath(a,s);
        countEvent(stats+4);
        return;
    }
    if(phase==waveShadow){
        waveVisit(a,bit+2,stats);
        resolveShadow(h,loadLight(a+waveLightOffset),s);
        resolveShadow(h,loadLight(a+waveLightOffset+32),s);
        terminalVisibility(h,s);
        storeRadiance(a,s);
        countEvent(stats+13);
        return;
    }
    waveVisit(a,bit+3,stats);
    if(continuePath(h,s)){
        countEvent(stats+2);
        ++s.depth;
        waveScatter(lane,a,limit,spec,h,s);
    }else{
        waveStop(a,stats);
        storePath(a,s);
    }
}
