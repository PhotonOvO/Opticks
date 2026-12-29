// Reconnection in primary sample space. The depth and neighbor are chosen
// independently of the paths. Prefix, event selection, and suffix coordinates
// are unchanged. Only the two coordinates sampling the anchor direction move.
struct ShiftAnchor {
    float3 origin, V, N, Ng, direction;
    float alpha;
    uint kind, dimension, instance;
};
static const uint blockedShift=230, invalidShift=231, unsupportedShift=232, earlyShift=233;
uint shiftAnchor(uint2 p,IntroHit h,bool spec,uint seed,uint k,out ShiftAnchor a,inout uint classes){
    a=(ShiftAnchor)0;
    IntroRng stream;stream.state=seed;
    TraceState s=newPath(p,0,normalize(introConst.cameraPosition.xyz-h.position),stream);
    [loop]for(uint i=0;i<k;i++){
        s.depth=i;
        if(!scatterPath(p,spec,h,s,(PathShift)0))return earlyShift;
        if(crossesSurface(s.kind))classes|=1;
        else if(reflectsSurface(s.kind) && h.roughness<.3)classes|=2;
        IntroHit hit=introTraceClosest(s.origin,s.direction,i+1);
        if(!hit.hit)return earlyShift;
        PathSample discarded=(PathSample)0;
        shadePath(spec,h,hit,s,discarded);
        h=hit;
        // Consume the exact light sample dimensions. Prefix visibility is
        // evaluated when replaying the complete contribution at the receiver.
        generateShadows(h,s);
        if(!continuePath(h,s))return earlyShift;
    }
    if(h.transmission>0 || h.coat>0 || h.roughness<.3 || s.media.count ||
       dot(h.shadingNormal,s.V)<.001)return unsupportedShift;
    // Invert the actual proposal used by scatterPath at this depth.
    if(k>0)h=secondaryKernel(h,s.minPdf);
    float energy;
    float prob=introSpecProbability(h,s.V,introF0(h),energy);
    if(energy<=1e-6)return earlyShift;
    SurfaceChoice choice=chooseSurface(h,prob,k==0,spec,s.rng);
    if(choice.kind!=surfaceGlossy && choice.kind!=surfaceDiffuse)return unsupportedShift;
    a.kind=choice.kind;
    a.dimension=s.rng.state;
    float mixWeight,guidePdf;
    a.direction=proposeDirection(p,h,s.V,a.kind,k,s.rng,mixWeight,guidePdf);
    // A mixture draw must be inverted in its own coordinate system. Keep
    // the full-support replay estimator for guided vertices.
    if(mixWeight>0)return unsupportedShift;
    a.origin=originOf(h);
    a.V=s.V; a.N=h.shadingNormal; a.Ng=h.geoNormal;
    a.alpha=introAlpha(h);
    a.instance=h.instance;
    return 0;
}

uint evaluateShift(uint2 src,uint2 dst,IntroHit hs,IntroHit ht,bool spec,uint seed,uint k,
                   out PathShift shift,out float balance,out uint classes){
    shift=(PathShift)0;balance=0;classes=0;
    ShiftAnchor a,b;
    uint first=shiftAnchor(src,hs,spec,seed,k,a,classes);
    if(first)return first;
    uint second=shiftAnchor(dst,ht,spec,seed,k,b,classes);
    if(second)return second;
    if(a.kind!=b.kind || a.dimension!=b.dimension)return unsupportedShift;
    if(k>0 && (a.instance!=b.instance || dot(a.V,b.V)<.99999))classes|=8;
    float3 L=a.direction;
    if(dot(a.Ng,L)<=0 || dot(a.N,L)<=0)return unsupportedShift;
    countEvent(225);
    IntroHit endpoint=introTraceClosest(a.origin,L,k+1);
    if(!endpoint.hit)return earlyShift;
    if(any(endpoint.emissive>0))classes|=4;
    float3 X=endpoint.position,N=endpoint.geoNormal;
    float j=connectionJacobian(a.origin,b.origin,X,N);
    float inv=connectionJacobian(b.origin,a.origin,X,N);
    if(!(j>0 && inv>0))return unsupportedShift;
    float3 D=normalize(X-b.origin);
    if(dot(b.Ng,D)<=0 || dot(b.N,D)<=0)return unsupportedShift;
    // Test the whole segment, including alpha-tested geometry at either end.
    countEvent(225);
    IntroHit connected=introTraceClosest(b.origin,D,k+1);
    if(!connected.hit || endpoint.instance!=connected.instance || endpoint.primitive!=connected.primitive ||
       length(connected.position-X)>1e-4*max(1.,connected.t))return blockedShift;
    float ps=continuationPdf(a.V,L,a.N,a.alpha,a.kind==surfaceGlossy?1:0);
    float pt=continuationPdf(b.V,D,b.N,b.alpha,b.kind==surfaceGlossy?1:0);
    if(!(ps>0 && pt>0))return unsupportedShift;
    // dU_dst/dU_src = J_omega * pdf_dst / pdf_src. After multiplication
    // by this Jacobian the donor coefficient is J/(1+J). The reciprocal
    // mapping of a receiver sample supplies its complementary coefficient.
    float f=balanceConnection(pt,ps,j),r=balanceConnection(ps,pt,inv);
    if(!isfinite(f+r) || abs(j*inv-1)>1e-3 || abs(f+r-1)>1e-4)return invalidShift;
    shift.direction=D;shift.vertex=k+1;
    balance=f;
    return 0;
}

float mapShift(uint2 fromPixel,uint2 toPixel,IntroHit a,IntroHit b,bool spec,uint seed,
               uint k,bool reverse,out PathShift shift){
    float balance;uint classes;
    uint error=evaluateShift(fromPixel,toPixel,a,b,spec,seed,k,shift,balance,classes);
    countEvent(error?error:reverse?229u:228u);
    countEvent((error?248u:238u)+k);
    if(classes&1)countEvent(error?242u:234u);
    if(classes&2)countEvent(error?243u:235u);
    if(classes&4)countEvent(error?244u:236u);
    if(!error && (classes&8))countEvent(245);
    return balance;
}
