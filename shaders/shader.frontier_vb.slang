// GPU-driven, reverse-Z visibility. The compacted MDI commands select the LOD,
// index range and material. No CPU-side list of visible triangles is needed.
#include "shader_io.h"
#include "material_surface.h"

struct Params { float4x4 vp; uint width,height,capacity,phase; float4 lightBias; uint2 origin; uint pitch; uint shadow; };
[[vk::push_constant]] ConstantBuffer<Params> pc;
[[vk::binding(0,0)]] Sampler2D textures[LMaterialTextureCapacity];
[[vk::binding(0,1)]] ByteAddressBuffer vertices;
[[vk::binding(1,1)]] ByteAddressBuffer indices;
[[vk::binding(2,1)]] ByteAddressBuffer commands;
[[vk::binding(3,1)]] ByteAddressBuffer counts;
[[vk::binding(4,1)]] StructuredBuffer<DrawUniformsStorage> draws;
[[vk::binding(5,1)]] RWByteAddressBuffer bins;
[[vk::binding(6,1)]] RWStructuredBuffer<uint64_t> visibility;

static const uint tileSize=16;
static const uint maxBin=256;
uint2 grid() { return (uint2(pc.width,pc.height)+tileSize-1)/tileSize; }
uint binAddress(uint2 xy) { return (xy.y*grid().x+xy.x)*(maxBin+1)*4; }
uint pixelAddress(uint2 xy) { xy+=pc.origin; return (xy.y*pc.pitch+xy.x)*8; }
uint cmdAddress(uint ordinal) { return pc.shadow!=0 ? ordinal*32+16 : (pc.capacity+ordinal)*24; }
struct Triangle {
    float4 a,b,c;
    uint3 offsets;
    uint draw;
};
float3 pos(uint addr) { return asfloat(vertices.Load3(addr)); }
float2 uv(uint addr) { return asfloat(vertices.Load2(addr+24)); }
float4 casterVertex(uint addr,float4x4 model) {
    float3x3 m=(float3x3)model;
    float3x3 cofactor=float3x3(cross(m[1],m[2]),cross(m[2],m[0]),cross(m[0],m[1]));
    float3 n=mul(cofactor,pos(addr+12));
    n*=rsqrt(max(dot(n,n),1e-16));
    float cosine=dot(n,pc.lightBias.xyz);
    float3 offset=(cosine>=0?-n:n)*pc.lightBias.w*sqrt(saturate(1-cosine*cosine));
    return mul(pc.vp,mul(model,float4(pos(addr),1))+float4(offset,0));
}
Triangle fetch(uint ordinal,uint tri) {
    uint addr=cmdAddress(ordinal);
    Triangle t;
    t.draw=pc.shadow!=0?ordinal:commands.Load(addr);
    uint range=addr+(pc.shadow!=0?4:12);
    uint first=commands.Load(range)+3*tri;
    t.offsets=(indices.Load3(4*first)+commands.Load(range+4))*48;
    if(pc.shadow!=0){
        float4x4 model=draws[ordinal].modelMatrix;
        t.a=casterVertex(t.offsets.x,model);
        t.b=casterVertex(t.offsets.y,model);
        t.c=casterVertex(t.offsets.z,model);
        if(dot(t.a.xyw,cross(t.b.xyw,t.c.xyw))<0){
            float4 temp=t.b; t.b=t.c; t.c=temp;
            t.offsets=t.offsets.xzy;
        }
        return t;
    }
    float4x4 m=mul(pc.vp,draws[t.draw].modelMatrix);
    t.a=mul(m,float4(pos(t.offsets.x),1));
    t.b=mul(m,float4(pos(t.offsets.y),1));
    t.c=mul(m,float4(pos(t.offsets.z),1));
    return t;
}
Triangle lookup(uint id) {
    uint n=pc.capacity*2;
    return fetch((id-1)%n,(id-1)/n);
}
float2 screen(float4 c) {
    return (c.xy/c.w*float2(.5,-.5)+.5)*float2(pc.width,pc.height);
}
// Homogeneous edge equations are valid even for triangles crossing w=0.
float3 weights(Triangle t,float2 p) {
    float2 ndc=p*float2(2.0/pc.width,-2.0/pc.height)+float2(-1,1);
    float2 a=t.a.xy-ndc*t.a.w,b=t.b.xy-ndc*t.b.w,c=t.c.xy-ndc*t.c.w;
    return float3(b.x*c.y-b.y*c.x,c.x*a.y-c.y*a.x,a.x*b.y-a.y*b.x);
}
float2 texcoord(Triangle t,float3 w) {
    return (uv(t.offsets.x)*w.x+uv(t.offsets.y)*w.y+uv(t.offsets.z)*w.z)/(w.x+w.y+w.z);
}
struct Grad { float2 value,dx,dy; };
Grad gradient(Triangle t,float2 p,float3 w) {
    Grad g;
    g.value=texcoord(t,w);
    g.dx=texcoord(t,weights(t,p+float2(1,0)))-g.value;
    g.dy=texcoord(t,weights(t,p+float2(0,1)))-g.value;
    return g;
}
float4 sampleMap(int index,Grad g) {
    if(index<0) return 1.0;
    return textures[DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(index))].SampleGrad(g.value,g.dx,g.dy);
}
void raster(Triangle t,uint id,uint2 tile,bool alpha) {
    uint2 lo=tile*tileSize,hi=min(lo+tileSize,uint2(pc.width,pc.height));
    if(min(t.a.w,min(t.b.w,t.c.w))>0) {
        float2 a=screen(t.a),b=screen(t.b),c=screen(t.c);
        lo=max(lo,uint2(max(0.0,floor(min(a,min(b,c))))));
        hi=min(hi,uint2(max(0.0,ceil(max(a,max(b,c))))));
    }
    for(uint y=lo.y;y<hi.y;++y) for(uint x=lo.x;x<hi.x;++x) {
        float2 p=float2(x,y)+.5;
        float3 w=weights(t,p);
        if(any(w<0) || all(w==0)) continue;
        float z=dot(w,float3(t.a.z,t.b.z,t.c.z));
        float q=dot(w,float3(t.a.w,t.b.w,t.c.w));
        if(!(q>0 && z>0 && z<=q)) continue;
        if(alpha || (pc.shadow!=0 && draws[t.draw].alphaMode==LAlphaMask)) {
            DrawUniformsStorage d=draws[t.draw];
            float a=sampleMap(d.baseColorTextureIndex,gradient(t,p,w)).a*d.baseColorFactor.a;
            if(!materialAlphaPass(a,d.alphaCutoff)) continue;
        }
        uint64_t key=(uint64_t(asuint(z/q))<<32)|uint64_t(id);
        uint64_t old;
        InterlockedMax(visibility[pixelAddress(uint2(x,y))/8],key,old);
    }
}
void filterTriangle(uint ordinal,uint tri) {
    Triangle t=fetch(ordinal,tri);
    float4 a=t.a,b=t.b,c=t.c;
    if(max(a.w,max(b.w,c.w))<=0 || max(a.z,max(b.z,c.z))<0 ||
       min(a.z-a.w,min(b.z-b.w,c.z-c.w))>0) return;
    if(dot(a.xyw,cross(b.xyw,c.xyw))<=0) return;
    uint2 lo=0,hi=grid()-1;
    if(min(a.w,min(b.w,c.w))>0) {
        float2 pa=screen(a),pb=screen(b),pcc=screen(c);
        float2 l=max(float2(0),ceil(min(pa,min(pb,pcc))-.5));
        float2 h=min(float2(pc.width-1,pc.height-1),floor(max(pa,max(pb,pcc))-.5));
        if(any(l>h)) return;
        lo=uint2(l)/tileSize;
        hi=uint2(h)/tileSize;
        // Tiny primitives are common at Bistro street depth. Avoid a bin
        // append and a second vertex transform when coverage is bounded.
        if(all(lo==hi) && all(h-l<=2)){
            raster(t,tri*(pc.capacity*2)+ordinal+1,lo,ordinal>=pc.capacity);
            return;
        }
    }
    // Each homogeneous edge is affine in screen coordinates. Maximise it
    // over a tile to reject empty bins even when a vertex is behind the eye.
    float3 ex=float3(c.y*b.w-b.y*c.w,a.y*c.w-c.y*a.w,b.y*a.w-a.y*b.w);
    float3 ey=float3(c.x*b.w-b.x*c.w,a.x*c.w-c.x*a.w,b.x*a.w-a.x*b.w);
    float3 radius=tileSize*(abs(ex)/pc.width+abs(ey)/pc.height);
    uint id=tri*(pc.capacity*2)+ordinal+1;
    for(uint y=lo.y;y<=hi.y;y++) for(uint x=lo.x;x<=hi.x;x++) {
        uint2 tile=uint2(x,y);
        if(any(lo!=hi) && any(weights(t,(float2(tile)+.5)*tileSize)+radius<0)) continue;
        uint addr=binAddress(tile),slot;
        bins.InterlockedAdd(addr,1,slot);
        if(slot<maxBin) bins.Store(addr+4*(slot+1),id);
        else raster(t,id,tile,ordinal>=pc.capacity);
    }
}
[shader("compute")]
[numthreads(64,1,1)]
void frontierVisibility(uint3 group:SV_GroupID,uint lane:SV_GroupIndex) {
    if(pc.phase==0) {
        uint i=(group.x+group.y*65535)*64+lane;
        if(i<pc.width*pc.height) visibility[pc.shadow!=0?pixelAddress(uint2(i%pc.width,i/pc.width))/8:i]=0;
        if(i<grid().x*grid().y) bins.Store(i*(maxBin+1)*4,0);
    } else if(pc.phase==1) {
        // Split large draws across independent waves. With meshlet-sized
        // streams the dispatch already contains enough independent groups.
        uint batches=pc.capacity<=8192?16:1;
        uint item=batches==1?group.x+group.y*65535:group.x;
        uint firstLane=lane+(batches==1?0:group.y*64);
        if(pc.shadow!=0){
            if(item>=pc.capacity) return;
            uint triangles=commands.Load(cmdAddress(item))/3;
            for(uint k=firstLane;k<triangles;k+=64*batches)filterTriangle(item,k);
            return;
        }
        uint opaque=counts.Load(0),cutout=counts.Load(4);
        if(item>=opaque+cutout) return;
        uint ordinal=item<opaque?item:pc.capacity+(item-opaque);
        uint addr=cmdAddress(ordinal);
        if(commands.Load(addr+8)==0) return;
        uint n=commands.Load(addr+4)/3;
        for(uint j=firstLane;j<n;j+=64*batches) filterTriangle(ordinal,j);
    } else {
        uint addr=binAddress(group.xy);
        uint n=min(bins.Load(addr),maxBin);
        for(uint j=lane;j<n;j+=64) {
            uint id=bins.Load(addr+4*(j+1));
            raster(lookup(id),id,group.xy,((id-1)%(2*pc.capacity))>=pc.capacity);
        }
    }
}
[shader("vertex")]
float4 frontierFullscreen(uint i:SV_VertexID):SV_Position {
    return float4(i==1?3:-1,i==2?3:-1,0,1);
}
[shader("fragment")]
float frontierShadowDepth(float4 pixel:SV_Position):SV_Depth {
    uint2 p=uint2(pixel.xy);
    if(pc.phase==3) p+=pc.origin;
    return asfloat(uint(visibility[p.y*pc.pitch+p.x]>>32));
}
struct Output {
    float4 base:SV_Target0;
    float4 packed:SV_Target1;
    float4 emission:SV_Target2;
    float depth:SV_Depth;
};
[shader("fragment")]
Output frontierResolve(float4 pixel:SV_Position) {
    uint64_t key=visibility[pixelAddress(uint2(pixel.xy))/8]; uint2 hit=uint2(uint(key),uint(key>>32));
    if(hit.x==0) discard;
    Triangle t=lookup(hit.x);
    float3 w=weights(t,pixel.xy);
    Grad g=gradient(t,pixel.xy,w);
    w/=w.x+w.y+w.z;
    DrawUniformsStorage d=draws[t.draw];
    float3 n=0;
    float4 tangent=0;
    [unroll] for(int k=0;k<3;k++) {
        uint o=t.offsets[k];
        n+=w[k]*normalize(mul(d.modelMatrix,float4(pos(o+12),0)).xyz);
        float4 v=asfloat(vertices.Load4(o+32));
        tangent+=w[k]*float4(normalize(mul(d.modelMatrix,float4(v.xyz,0)).xyz),v.w);
    }
    n=normalize(n);
    if(d.normalTextureIndex>=0) {
        float2 xy=(sampleMap(d.normalTextureIndex,g).rg*2-1)*d.normalScale;
        float s=dot(xy,xy);
        if(s>.85) xy*=rsqrt(s/.85);
        float3 T=tangent.xyz-n*dot(n,tangent.xyz);
        if(dot(T,T)>1e-6) {
            T=normalize(T);
            n=normalize(T*xy.x+cross(n,T)*(tangent.w<0?-xy.y:xy.y)+n*sqrt(max(0.,1-dot(xy,xy))));
        }
    }
    float4 mrSample=sampleMap(d.metallicRoughnessTextureIndex,g);
    float2 mr=materialMetalRough(uint(d.materialWorkflow),float2(d.metallicFactor,d.roughnessFactor),
                              mrSample);
    float ao=lerp(1.,sampleMap(d.occlusionTextureIndex,g).r,d.occlusionStrength);
    float3 du=ddx_fine(n),dv=ddy_fine(n);
    float rough=sqrt(saturate(mr.y*mr.y+min(.5*(dot(du,du)+dot(dv,dv)),.4)));
    n/=max(1e-6,abs(n.x)+abs(n.y)+abs(n.z));
    if(n.z<0) n.xy=(1-abs(n.yx))*float2(n.x<0?-1:1,n.y<0?-1:1);
    Output o;
    o.base=float4(d.baseColorFactor.rgb*sampleMap(d.baseColorTextureIndex,g).rgb,rough);
    o.packed=float4(n.xy*.5+.5,mr.x,ao);
    o.emission=float4(d.emissiveFactor.rgb*sampleMap(d.emissiveTextureIndex,g).rgb,surfaceAux(uint(d.materialWorkflow),mrSample.rgb,d.emissiveFactor.w));
    o.depth=asfloat(hit.y);
    return o;
}
