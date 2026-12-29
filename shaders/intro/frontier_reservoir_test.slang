// Four finite path strata. One interval emits zero in one view and is
// bright after the permutation. Rows are independent across trial IDs.
float trialMeasure(uint k){return k==0 ? .125 : k==2 ? .375 : .25;}
float trialPdf(uint k){return (k==0 ? .5 : k==1 ? .25 : .125)/trialMeasure(k);}
float3 trialValue(uint k){
    return k==0 ? float3(0) : k==1 ? float3(.25,.5,1) :
           k==2 ? float3(1,2,.125) : float3(2,.25,.5);
}
uint trialDraw(inout IntroRng rng){
    float u=introRngNext(rng);
    return u<.5 ? 0u : u<.75 ? 1u : u<.875 ? 2u : 3u;
}
float3 reservoirTrial(uint2 p){
    uint row=p.y%6u;
    IntroRng rng;
    introRngInit(rng,uint2(p.x,p.y/6),randomFrame(),853u);
    PathReservoir donor=(PathReservoir)0;
    uint id=0;
    for(uint i=0;i<3;++i){
        uint k=trialDraw(rng);
        if(offerPath(donor,pathTarget(trialValue(k)),proposalWeight(trialPdf(k)),1,1,introRngNext(rng)))
            id=k;
    }
    if(row==0)return float3(id,donor.weightSum,donor.count);
    if(row==1)return trialValue(id)*pathWeight(donor);
    PathReservoir r=(PathReservoir)0;
    uint k=trialDraw(rng);
    offerPath(r,pathTarget(trialValue(k)),proposalWeight(trialPdf(k)),1,1,0);
    uint shifted=(id+2u)&3u;
    float j=trialMeasure(shifted)/trialMeasure(id);
    if(offerPath(r,pathTarget(trialValue(shifted)),pathWeight(donor),donor.count,j,introRngNext(rng)))
        k=shifted;
    if(row==2)return float3(k,r.weightSum,r.count);
    if(row==3)return trialValue(k)*pathWeight(r);
    if(row==4){
        PathReservoir test=(PathReservoir)0;
        offerPath(test,1,proposalWeight(0),1,1,0);
        offerPath(test,1,1,1,0,0);
        offerPath(test,1,1,0,1,0);
        offerPath(test,0,1,1,1,0);
        return float3(test.count,test.weightSum,pathWeight(test));
    }
    float3 a=float3(.1,.2,1.75),b=float3(.6,.3,.9),n=float3(0,0,1);
    float f=connectionJacobian(a,b,0,n),g=connectionJacobian(b,a,0,n);
    return float3(f,f*g,balanceConnection(.6,.7,f)+balanceConnection(.7,.6,g));
}
