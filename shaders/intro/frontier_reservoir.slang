// Streaming RIS in a common measure. A fresh draw contributes 1/q;
// a shifted donor contributes W_source * d(mu_destination)/d(mu_source).
// M is counted once for the entire donor, including zero-contribution draws.
struct PathReservoir {
    float weightSum;
    float target;
    float count;
};
float pathTarget(float3 f){
    // Black in a donor view does not imply black after replay. Keep support
    // throughout the primary sample domain, including absorbed paths.
    return .02f+dot(abs(f),float3(.2126,.7152,.0722));
}
bool offerPath(inout PathReservoir r,float target,float inverseDensity,float multiplicity,
               float jacobian,float u){
    if(!(inverseDensity>0 && multiplicity>0 && jacobian>0 && target>=0))return false;
    float w=target*inverseDensity*jacobian*multiplicity;
    float next=r.weightSum+w;
    if(!isfinite(next) || !isfinite(r.count+multiplicity))return false;
    r.count+=multiplicity;
    r.weightSum=next;
    if(w>0 && u*next<w){
        r.target=target;
        return true;
    }
    return false;
}
float proposalWeight(float pdf){
    return pdf>0 && isfinite(pdf)?1.f/pdf:0.f;
}
float pathWeight(PathReservoir r){
    return r.target>0 && r.count>0 ? r.weightSum/(r.count*r.target) : 0.f;
}

// The connected area element is the same in both views. The ratio of
// subtended solid angles transforms the old directional measure to the new.
float connectionJacobian(float3 source,float3 destination,float3 point,float3 ng){
    float3 old=source-point,now=destination-point;
    float a=dot(old,old),b=dot(now,now);
    if(min(a,b)<1.e-8)return 0;
    float x=dot(old,ng)*rsqrt(a),y=dot(now,ng)*rsqrt(b);
    if(min(x,y)<=1.e-5)return 0;
    float j=y*a/(x*b);
    return isfinite(j)?j:0;
}
float balanceConnection(float targetPdf,float sourcePdf,float jacobian){
    if(!(targetPdf>0))return 0;
    if(!(sourcePdf>0 && jacobian>0))return 1;
    float a=targetPdf*jacobian;
    return a/(a+sourcePdf);
}
