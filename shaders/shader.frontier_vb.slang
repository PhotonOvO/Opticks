// GPU-driven, reverse-Z visibility. Compact commands schedule work, while the
// raw command at each draw index retains the same selected LOD and index range.
// Use stable draw indices for the depth tie-breaker and all material lookups.
#include "shader_io.h"
#include "material_surface.h"

struct Params { float4x4 vp; uint width,height,capacity,phase; float4 lightBias; uint2 origin; uint pitch; uint shadow; float4x4 previousVP; };
#ifdef DEMO_METAL
struct MaterialResources {
    Texture2D<float4> textures[LMaterialTextureCapacity];
    SamplerState sampler;
#ifdef FRONTIER_VT_FEEDBACK
    RWByteAddressBuffer pageFeedback;
#endif
};
ParameterBlock<MaterialResources> materials;
// Metal's 64-bit maximum updates memory without returning the old value.
__target_intrinsic(metal, "atomic_max_explicit((device atomic_ulong*)($0 + $1), $2, memory_order_relaxed)")
void storeMax(RWStructuredBuffer<uint64_t> data, uint addr, uint64_t value);
#else
[[vk::push_constant]] ConstantBuffer<Params> pc;
[[vk::binding(0,0)]] Sampler2D textures[LMaterialTextureCapacity];
#endif
[[vk::binding(0,1)]] ByteAddressBuffer vertices;
[[vk::binding(1,1)]] ByteAddressBuffer indices;
[[vk::binding(2,1)]] ByteAddressBuffer commands;
[[vk::binding(3,1)]] ByteAddressBuffer counts;
[[vk::binding(4,1)]] StructuredBuffer<DrawUniformsStorage> draws;
[[vk::binding(5,1)]] RWByteAddressBuffer bins;
[[vk::binding(6,1)]] RWStructuredBuffer<uint64_t> visibility;

#ifdef DEMO_METAL
// Native Metal root data follows the materials and seven storage buffers.
[[vk::push_constant]] ConstantBuffer<Params> pc;
static const uint commandStride=20;
#else
static const uint commandStride=24;
#endif

static const uint tileSize=16;
// The light bias is only used by shadow passes. Camera passes use
// its fourth lane for the number of IDs that fit in each tile.
uint maxBin() { return pc.shadow!=0 ? 256u : uint(pc.lightBias.w); }
uint2 grid() { return (uint2(pc.width,pc.height)+tileSize-1)/tileSize; }
uint binAddress(uint2 xy) { return (xy.y*grid().x+xy.x)*(maxBin()+1)*4; }
uint pixelAddress(uint2 xy) { xy+=pc.origin; return (xy.y*pc.pitch+xy.x)*8; }
uint cmdAddress(uint ordinal) { return pc.shadow!=0 ? ordinal*32+16 : (ordinal%pc.capacity)*commandStride; }
struct Triangle {
    float4 a,b,c;
    uint3 offsets;
    uint draw;
    bool back;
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
    t.back=false;
    t.draw=ordinal%pc.capacity;
    uint range=addr+(pc.shadow!=0?4:commandStride-12);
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
    bool reverse=dot(t.a.xyw,cross(t.b.xyw,t.c.xyw))<0;
    t.back=reverse!=(orientation((float3x3)draws[t.draw].modelMatrix)<0);
    if(reverse && (!t.back || twoSided(uint(draws[t.draw].materialWorkflow)))){
        float4 temp=t.b; t.b=t.c; t.c=temp;
        t.offsets=t.offsets.xzy;
    }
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
    // Match the paired lanes used by a raster quad, including its odd pixels.
    float2 stepPx=1.0-2.0*float2(uint2(p)&1u);
    g.dx=(texcoord(t,weights(t,p+float2(stepPx.x,0)))-g.value)*stepPx.x;
    g.dy=(texcoord(t,weights(t,p+float2(0,stepPx.y)))-g.value)*stepPx.y;
    return g;
}
#define FRONTIER_VB_MATERIALS
#include "frontier_virtual.h"
float4 sampleMap(int index,Grad g,bool coverageOnly=false) {
    if(index<0) return 1.0;
    if(vtImage(uint(index)))return vtSample(uint(index),g.value,g.dx,g.dy,-1,coverageOnly);
#ifdef DEMO_METAL
    return materials.textures[index].SampleGrad(materials.sampler,g.value,g.dx,g.dy);
#else
    return textures[DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(index))].SampleGrad(g.value,g.dx,g.dy);
#endif
}
float4 baseMap(int index,Grad g,uint tag){
    if(index>=0 && pagedBase(tag)){
        Grad table=g;
        table.dx=table.dy=0;
        table.value=pageTableUV(tag,g.value);
        float page=sampleMap(index,table).a;
        table.value=pageUV(tag,g.value,page);
        return sampleMap(index,table);
    }
    return sampleMap(index,g);
}
#ifdef DEMO_METAL
float fixedEdge(float ax,float ay,float bx,float by) {
    // At 8 bits of subpixel precision an ordinary 32px diagonal can
    // already exceed the exact product range of a float. Contracted
    // multiply-adds may then exclude the same sample on both sides.
    int64_t det=int64_t(ax)*int64_t(by)-int64_t(ay)*int64_t(bx);
    return det<0 ? -1.0 : (det>0 ? 1.0 : 0.0);
}
bool coversSample(Triangle t,float2 p,float3 edge){
    float3 x=float3(t.a.x,t.b.x,t.c.x);
    float3 y=float3(t.a.y,t.b.y,t.c.y);
    float3 w=float3(t.a.w,t.b.w,t.c.w);
    if(all(w>0)){
        // Coverage uses subpixel coordinates. Keep the unsnapped
        // homogeneous equations for depth, UVs and the shading frame.
        x=round((x/w*.5+.5)*pc.width*256)-p.x*256;
        y=p.y*256-round((.5-y/w*.5)*pc.height*256);
        w=1;
        float3 magnitude=max(abs(x),abs(y));
        if(all(magnitude<32768.0)){
            int3 u=int3(x),v=int3(y);
            edge=float3(u.yzx*v.zxy-v.yzx*u.zxy);
        }else if(all(magnitude<1073741824.0)){
            edge=float3(fixedEdge(x.y,y.y,x.z,y.z),fixedEdge(x.z,y.z,x.x,y.x),fixedEdge(x.x,y.x,x.y,y.y));
        }else{
            // A vertex arbitrarily close to w=0 can exceed integer range.
            float3 lhs=x.yzx*y.zxy,rhs=y.yzx*x.zxy;
            edge=select(abs(lhs-rhs)<=(abs(lhs)+abs(rhs))*1.e-6,float3(0),lhs-rhs);
        }
    }else{
        // Eye-plane crossings need a homogeneous left/top predicate.
        // Classify ties within the forward error of the two products.
        float2 uv=p*float2(2.0/pc.width,-2.0/pc.height)+float2(-1,1);
        float3 u=abs(x-uv.x*w),v=abs(y-uv.y*w);
        float3 uncertainty=(u.yzx*v.zxy+v.yzx*u.zxy)*1.e-6;
        edge=select(abs(edge)<=uncertainty,float3(0),edge);
    }
    float3 dx=x.zxy*w.yzx-x.yzx*w.zxy;
    float3 dy=y.zxy*w.yzx-y.yzx*w.zxy;
    bool3 inclusive=(dy<0) | ((dy==0) & (dx<0));
    return all((edge>0) | ((edge==0) & inclusive));
}
#endif
float triangleDepth(Triangle t,float3 w) {
    float z=dot(w,float3(t.a.z,t.b.z,t.c.z));
    float q=dot(w,float3(t.a.w,t.b.w,t.c.w));
    return q>0 && z>0 && z<=q ? z/q : 0;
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
#ifdef DEMO_METAL
        if(!pc.shadow){
            if(!coversSample(t,p,w))continue;
        }else
#endif
        if(any(w<0) || all(w==0)) continue;
        float depth=triangleDepth(t,w);
        if(depth<=0)continue;
        if(alpha) {
            DrawUniformsStorage d=draws[t.draw];
            float a=sampleMap(d.baseColorTextureIndex,gradient(t,p,w),true).a*d.baseColorFactor.a;
            if(!materialAlphaPass(a,d.alphaCutoff)) continue;
        }
        uint64_t key=(uint64_t(asuint(depth))<<32)|uint64_t(id);
#ifdef DEMO_METAL
        storeMax(visibility,pixelAddress(uint2(x,y))/8,key);
#else
        uint64_t old;
        InterlockedMax(visibility[pixelAddress(uint2(x,y))/8],key,old);
#endif
    }
}
void filterTriangle(uint ordinal,uint tri,bool alpha) {
    Triangle t=fetch(ordinal,tri);
    float4 a=t.a,b=t.b,c=t.c;
    if(max(a.w,max(b.w,c.w))<=0 || max(a.z,max(b.z,c.z))<0 ||
       min(a.z-a.w,min(b.z-b.w,c.z-c.w))>0) return;
    if(t.back && !twoSided(uint(draws[t.draw].materialWorkflow))) return;
    if(dot(a.xyw,cross(b.xyw,c.xyw))<=0) return;
    uint2 lo=0,hi=grid()-1;
    if(min(a.w,min(b.w,c.w))>0) {
        float2 pa=screen(a),pb=screen(b),pcc=screen(c);
#ifdef DEMO_METAL
        // Bin bounds must be conservative for the same subpixel grid.
        if(!pc.shadow){
            pa=round(pa*256)/256;
            pb=round(pb*256)/256;
            pcc=round(pcc*256)/256;
        }
#endif
        float2 l=max(float2(0),ceil(min(pa,min(pb,pcc))-.5));
        float2 h=min(float2(pc.width-1,pc.height-1),floor(max(pa,max(pb,pcc))-.5));
        if(any(l>h)) return;
        lo=uint2(l)/tileSize;
        hi=uint2(h)/tileSize;
        // Tiny primitives are common at Bistro street depth. Avoid a bin
        // append and a second vertex transform when coverage is bounded.
        if(all(lo==hi) && all(h-l<=2)){
            raster(t,tri*(pc.capacity*2)+ordinal+1,lo,alpha);
            return;
        }
    }
    else {
        // A triangle crossing the eye plane can still be wholly outside
        // the viewport. Reject it before walking every tile of the grid.
        float2 leftBottom=max(a.xy+a.w,max(b.xy+b.w,c.xy+c.w));
        float2 rightTop=max(a.w-a.xy,max(b.w-b.xy,c.w-c.xy));
        if(any(min(leftBottom,rightTop)<0))return;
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
        if(slot<maxBin()) bins.Store(addr+4*(slot+1),id);
        else raster(t,id,tile,alpha);
    }
}
// Keep the large virtual alpha sampler out of the opaque Metal kernel.
// Both lists emit IDs into the same tile bins.
void filterDraw(uint ordinal,uint firstLane,uint stride,bool alpha) {
    uint args=(pc.capacity+ordinal)*commandStride+commandStride-20;
    if(commands.Load(args+4)==0) return;
    uint n=commands.Load(args)/3;
#ifdef DEMO_METAL
    // Equal-depth winners must not depend on the atomic append order
    // of the culling pass. Preserve the mask bit across bin overflow.
    uint draw=commands.Load(args+16);
#else
    uint draw=commands.Load(args-4);
#endif
    if(draw>=pc.capacity)return;
    uint identity=draw+(alpha?pc.capacity:0u);
    for(uint j=firstLane;j<n;j+=stride) filterTriangle(identity,j,alpha);
}
#ifdef DEMO_METAL
[shader("compute")]
[numthreads(64,1,1)]
void frontierOpaqueTriangles(uint3 group:SV_GroupID,uint lane:SV_GroupIndex) {
    uint batches=pc.capacity<=8192?16:1;
    uint item=batches==1?group.x+group.y*65535:group.x;
    if(item>=counts.Load(0)) return;
    filterDraw(item,lane+(batches==1?0:group.y*64),64*batches,false);
}
#endif
void materialPhase(uint i);
[shader("compute")]
[numthreads(64,1,1)]
void frontierVisibility(uint3 group:SV_GroupID,uint lane:SV_GroupIndex) {
    if(pc.phase>=4){materialPhase((group.x+group.y*65535)*64+lane);return;}
    if(pc.phase==0) {
        uint i=(group.x+group.y*65535)*64+lane;
        if(i<pc.width*pc.height) visibility[pc.shadow!=0?pixelAddress(uint2(i%pc.width,i/pc.width))/8:i]=0;
        if(i<grid().x*grid().y) bins.Store(i*(maxBin()+1)*4,0);
    } else if(pc.phase==1) {
        // Split large draws across independent waves. With meshlet-sized
        // streams the dispatch already contains enough independent groups.
        uint batches=pc.capacity<=8192?16:1;
        uint item=batches==1?group.x+group.y*65535:group.x;
        uint firstLane=lane+(batches==1?0:group.y*64);
        if(pc.shadow!=0){
            if(item>=pc.capacity) return;
            uint triangles=commands.Load(cmdAddress(item))/3;
            bool alpha=draws[item].alphaMode==LAlphaMask;
            for(uint k=firstLane;k<triangles;k+=64*batches)filterTriangle(item,k,alpha);
            return;
        }
#ifdef DEMO_METAL
        if(item>=counts.Load(4)) return;
        filterDraw(pc.capacity+item,firstLane,64*batches,true);
#else
        uint opaque=counts.Load(0),cutout=counts.Load(4);
        if(item>=opaque+cutout) return;
        uint ordinal=item<opaque?item:pc.capacity+(item-opaque);
        filterDraw(ordinal,firstLane,64*batches,item>=opaque);
#endif
    } else {
        uint addr=binAddress(group.xy);
        uint n=min(bins.Load(addr),maxBin());
        for(uint j=lane;j<n;j+=64) {
            uint id=bins.Load(addr+4*(j+1));
            Triangle t=lookup(id);
            bool alpha=pc.shadow!=0 ? draws[t.draw].alphaMode==LAlphaMask : ((id-1)%(2*pc.capacity))>=pc.capacity;
            raster(t,id,group.xy,alpha);
        }
    }
}
[shader("vertex")]
float4 frontierFullscreen(uint i:SV_VertexID):SV_Position {
    return float4(i==1?3:-1,i==2?3:-1,0,1);
}
// A scalar SV_Depth return is lowered to color(0) by Slang's Metal backend.
// A named field preserves the depth semantic in the generated fragment stage.
struct ShadowOutput { float depth:SV_Depth; };
[shader("fragment")]
ShadowOutput frontierShadowDepth(float4 pixel:SV_Position) {
    uint2 p=uint2(pixel.xy);
    if(pc.phase==3) p+=pc.origin;
    ShadowOutput result;
    result.depth=asfloat(uint(visibility[p.y*pc.pitch+p.x]>>32));
    return result;
}
struct Output {
    float4 base:SV_Target0;
    float4 packed:SV_Target1;
    float4 emission:SV_Target2;
    float depth:SV_Depth;
};
struct Surface {
    float4 base,packed,emission;
    float3 normal;
};
float3 triangleNormal(Triangle t,float3 w,Grad g,DrawUniformsStorage d){
    float3 n=0;
    float4 tangent=0;
    float3x3 m=(float3x3)d.modelMatrix;
    float winding=orientation(m);
    [unroll] for(int k=0;k<3;k++) {
        uint o=t.offsets[k];
        n+=w[k]*pos(o+12);
        float4 v=asfloat(vertices.Load4(o+32));
        tangent+=w[k]*materialTangent(v);
    }
    float3x3 cofactor=materialCofactor(m);
    n=unitOrZero(mul(cofactor,n)*winding);
    // fetch() already put the covered triangle in front-facing order.
    // Undo its backface swap to match the ray hit's local normal frame.
    float3 a=pos(t.offsets.x);
    float3 face=mul(cofactor,cross(pos(t.offsets.y)-a,pos(t.offsets.z)-a));
    n=materialOrientNormal(n,t.back ? -face : face);
    if(d.normalTextureIndex>=0) {
        float2 xy=(sampleMap(d.normalTextureIndex,g).rg*2-1)*d.normalScale;
        n=materialMappedNormal(n,float4(mul(m,tangent.xyz),tangent.w*winding),xy);
    }
    if(t.back) n=-n;
    return n;
}

// A helper lane samples the current primitive at its quad partner's
// location. Only the normal map contributes to the specular filter.
float3 helperNormal(float2 p,uint id,float3 center){
    Triangle t=lookup(id);
    float3 w=weights(t,p);
    float sum=w.x+w.y+w.z;
    if(abs(sum)<1e-30)return center;
    return triangleNormal(t,w/sum,gradient(t,p,w),draws[t.draw]);
}
Surface evaluateMaterial(float2 pixel,uint2 hit){
    Triangle t=lookup(hit.x);
    float3 w=weights(t,pixel.xy);
    Grad g=gradient(t,pixel.xy,w);
    w/=w.x+w.y+w.z;
    DrawUniformsStorage d=draws[t.draw];
    float3 n=triangleNormal(t,w,g,d);
    float4 mrSample=sampleMap(d.metallicRoughnessTextureIndex,g);
    float2 mr=materialMetalRough(uint(d.materialWorkflow),float2(d.metallicFactor,d.roughnessFactor),
                              mrSample);
    float ao=lerp(1.,sampleMap(d.occlusionTextureIndex,g).r,d.occlusionStrength);
    Surface o;
    o.normal=n;
    o.base=float4(d.baseColorFactor.rgb*baseMap(d.baseColorTextureIndex,g,uint(d.materialWorkflow)).rgb,mr.y);
    if(pc.lightBias.x>0){
        float3 obj=0,oldObj=0;
        [unroll] for(int j=0;j<3;j++){
            float3 current=pos(t.offsets[j]);
            float4 aux=asfloat(vertices.Load4(t.offsets[j]+32));
            obj+=w[j]*current;
            oldObj+=w[j]*(hasPreviousPosition(aux.w) ? aux.xyz : current);
        }
        ao=motionAux(ao,mul(pc.previousVP,mul(d.modelMatrix,float4(obj,1))),
                         mul(pc.previousVP,mul(d.prevModelMatrix,float4(oldObj,1))));
    }
    o.packed=float4(0,0,mr.x,ao);
    o.emission=float4(d.emissiveFactor.rgb*sampleMap(d.emissiveTextureIndex,g).rgb,surfaceAux(uint(d.materialWorkflow),mrSample.rgb,d.emissiveFactor.w));
    return o;
}

// Group similar workflows and texture sets. A collision affects coherence
// only: every invocation still fetches its own draw and texture indices.
uint materialClass(uint id){
    uint draw=(id-1)%pc.capacity;
    DrawUniformsStorage d=draws[draw];
    return (uint(d.baseColorTextureIndex+1)*31u+uint(d.normalTextureIndex+1)*7u+
            uint(d.metallicRoughnessTextureIndex+1)*11u+uint(d.materialWorkflow))&255u;
}
uint surfaceAddress(uint pixel){return 1028+4*pc.width*pc.height+16*pixel;}
uint encodeEmission(float3 c){
    c=clamp(c,0,65408);
    float peak=max(c.x,max(c.y,c.z));
    uint exponent=uint(clamp(int(asuint(peak)>>23)-111,0,31));
    float scale=asfloat((151u-exponent)<<23);
    if(peak*scale>=511.5 && exponent<31){++exponent;scale*=.5;}
    uint3 v=uint3(c*scale+.5);
    return v.x|(v.y<<9)|(v.z<<18)|(exponent<<27);
}
Surface loadMaterial(uint pixel);
// Reuse the binned result within a primitive. A neighboring pixel on
// another triangle (including an empty lane) cannot supply its derivative.
float3 binnedNormal(uint2 p,uint id,float3 center){
    if(p.x<pc.width && p.y<pc.height){
        uint i=p.y*pc.width+p.x;
        if(uint(visibility[i])==id)return loadMaterial(i).normal;
    }
    return helperNormal(float2(p)+.5,id,center);
}
void materialPhase(uint i){
    if(pc.phase==4){bins.Store(i*4,0);return;}
    if(pc.phase==6){
        if(i!=0)return;
        uint sum=0;
        for(uint k=0;k<256;k++){
            uint count=bins.Load(4*k);
            bins.Store(4*k,sum);
            sum+=count;
        }
        bins.Store(1024,sum);
        return;
    }
    if(i>=pc.width*pc.height)return;
    if(pc.phase==9){
        uint id=uint(visibility[i]);
        if(!id){bins.Store(1028+4*i,0);return;}
        uint draw=(id-1)%pc.capacity;
        // Phase 8 has finished scattering. Reuse only the index list
        // for compact output. Neighbor lookups read immutable surfaces.
        Surface m=loadMaterial(i);
        uint2 p=uint2(i%pc.width,i/pc.width);
        float3 du=binnedNormal(p^uint2(1,0),id,m.normal)-m.normal;
        float3 dv=binnedNormal(p^uint2(0,1),id,m.normal)-m.normal;
        float rough=materialFilteredRoughness(m.base.w,du,dv);
        bins.Store(1028+4*i,((draw+1)&0xffffffu)|(uint(rough*255+.5)<<24));
        return;
    }
    if(pc.phase==5 || pc.phase==7){
        uint id=uint(visibility[i]);
        if(id==0)return;
        uint offset;
        bins.InterlockedAdd(4*materialClass(id),1,offset);
        if(pc.phase==7)bins.Store(1028+4*offset,i);
        return;
    }
    if(i>=bins.Load(1024))return;
    uint pixel=bins.Load(1028+4*i);
    uint64_t key=visibility[pixel];
    Surface o=evaluateMaterial(float2(pixel%pc.width,pixel/pc.width)+.5,uint2(uint(key),uint(key>>32)));
    float3 n=o.normal;
    n/=max(1e-6,abs(n.x)+abs(n.y)+abs(n.z));
    if(n.z<0)n.xy=(1-abs(n.yx))*float2(n.x<0?-1:1,n.y<0?-1:1);
    uint2 oct=uint2(saturate(n.xy*.5+.5)*4095+.5);
    uint4 base=uint4(saturate(o.base)*255+.5);
    bins.Store4(surfaceAddress(pixel),uint4(base.x|(base.y<<8)|(base.z<<16)|(base.w<<24),
        oct.x|(oct.y<<12)|(uint(saturate(o.packed.z)*255+.5)<<24),
        encodeEmission(o.emission.rgb),f32tof16(o.packed.w)|(f32tof16(o.emission.w)<<16)));
}
Surface loadMaterial(uint pixel){
    uint4 v=bins.Load4(surfaceAddress(pixel));
    Surface o;
    o.base=float4(v.x&255,(v.x>>8)&255,(v.x>>16)&255,v.x>>24)/255.;
    float2 f=float2(v.y&4095,(v.y>>12)&4095)*(2./4095.)-1;
    float3 n=float3(f,1-abs(f.x)-abs(f.y));
    if(n.z<0)n.xy=(1-abs(n.yx))*float2(n.x<0?-1:1,n.y<0?-1:1);
    o.normal=normalize(n);
    o.packed=float4(0,0,float(v.y>>24)/255.,f16tof32(v.w&65535));
    float3 rgb=float3(v.z&511,(v.z>>9)&511,(v.z>>18)&511)*asfloat((103u+(v.z>>27))<<23);
    o.emission=float4(rgb,f16tof32(v.w>>16));
    return o;
}
Output finishSurface(Surface surface,float4 pixel,uint2 hit) {
    float3 n=surface.normal;
    // A fullscreen quad can contain unrelated triangles or empty lanes.
    // Both APIs need the derivatives of this primitive, even there.
    uint2 p=uint2(pixel.xy);
    float3 du,dv;
    if(pc.phase==8){
        du=binnedNormal(p^uint2(1,0),hit.x,n)-n;
        dv=binnedNormal(p^uint2(0,1),hit.x,n)-n;
    }else{
        float2 step=1-2*float2(p&1u);
        du=helperNormal(pixel.xy+float2(step.x,0),hit.x,n)-n;
        dv=helperNormal(pixel.xy+float2(0,step.y),hit.x,n)-n;
    }
    float rough=materialFilteredRoughness(surface.base.w,du,dv);
    n/=max(1e-6,abs(n.x)+abs(n.y)+abs(n.z));
    if(n.z<0) n.xy=(1-abs(n.yx))*float2(n.x<0?-1:1,n.y<0?-1:1);
    Output o;
    o.base=float4(surface.base.rgb,rough);
    o.packed=float4(n.xy*.5+.5,surface.packed.zw);
    o.emission=surface.emission;
    o.depth=asfloat(hit.y);
    return o;
}

[shader("fragment")]
Output frontierResolve(float4 pixel:SV_Position) {
    uint i=pixelAddress(uint2(pixel.xy))/8;
    uint64_t key=visibility[i]; uint2 hit=uint2(uint(key),uint(key>>32));
    if(hit.x==0)discard;
    Surface surface;
    if(pc.phase==9){
        Output o=(Output)0;
        o.packed.w=f16tof32(bins.Load(surfaceAddress(i)+12)&65535);
        o.depth=asfloat(hit.y);
        return o;
    }
    if(pc.phase==8)surface=loadMaterial(i);
    else surface=evaluateMaterial(pixel.xy,hit);
    return finishSurface(surface,pixel,hit);
}

#ifdef DEMO_METAL
// Preserve fixed-function coverage, clipping and the depth test. Fetch
// triangle data from the same GPU-selected LOD used by the indexed draw.
struct NativeVertex {
    float4 position:SV_Position;
    nointerpolation uint draw:TEXCOORD0;
};
[shader("vertex")]
NativeVertex frontierHardwareVertex(uint index:SV_VertexID,uint draw:DEMO_DRAW_INSTANCE_SEMANTIC) {
    NativeVertex v;
    v.draw=draw;
    v.position=mul(mul(pc.vp,draws[draw].modelMatrix),float4(pos(48*index),1));
    return v;
}
[shader("fragment")]
Output frontierHardwareFragment(NativeVertex v,uint tri:SV_PrimitiveID) {
    uint draw=v.draw;
    Triangle t=fetch(draw,tri);
    DrawUniformsStorage d=draws[draw];
    if(d.alphaMode==LAlphaBlend || (t.back && !twoSided(uint(d.materialWorkflow))))discard;
    float3 w=weights(t,v.position.xy);
    float z=triangleDepth(t,w);
    if(z<=0)discard;
    if(d.alphaMode==LAlphaMask){
        float a=sampleMap(d.baseColorTextureIndex,gradient(t,v.position.xy,w),true).a*d.baseColorFactor.a;
        if(!materialAlphaPass(a,d.alphaCutoff))discard;
    }
    uint2 hit=uint2(tri*(pc.capacity*2)+draw+1,asuint(z));
    return finishSurface(evaluateMaterial(v.position.xy,hit),v.position,hit);
}
#endif
