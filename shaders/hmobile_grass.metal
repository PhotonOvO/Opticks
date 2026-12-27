#include <metal_stdlib>
using namespace metal;

struct GrassCamera
{
    float4x4 view, projection, viewProjection, inverseViewProjection;
    float4x4 prevView, prevProjection, prevViewProjection, stableVP;
    float4x4 stableInverse, prevStableVP, prevStableInverse, prevJitterVP;
    float4 eyeTime, previousTimeAndFlags;
};

vertex float4 staticDepthVertex(uint id [[vertex_id]], constant GrassCamera& cam [[buffer(0)]],
                                device const float4* vertices [[buffer(1)]])
{
    return cam.viewProjection * vertices[id];
}

struct GrassTile
{
    float4 bounds;
    half4 field[36];
};
static_assert(sizeof(GrassTile)==304 && sizeof(GrassCamera)==800, "Grass buffer layout");

// World-anchored sun projection. A texel stores the highest intercepted
// blade segment and its sub-texel coverage. The origin moves in whole texels.
constant int contactSize = 1024;
constant float contactScale = 80.f;

float2 contactPosition(float3 p, float2 slope)
{
    return (p.xz + p.y*slope) * contactScale;
}

float2 contactOrigin(float3 eye, float2 slope)
{
    return floor(contactPosition(eye,slope)) - float(contactSize/2);
}

void castSegment(float2 a, float2 b, float2 heights, float2 widths, float2 facing,
                 int samples, device atomic_uint* contact)
{
    float2 axis = b-a;
    float len = length(axis);
    // A screen-independent line integral along the tapered midrib.
    float extent = max(len, .0001f);
    float2 normal = float2(-axis.y,axis.x)/extent;
    float span = max(abs(dot(normal,float2(-facing.y,facing.x))),
                     abs(dot(normal,facing)) / 4.8f);
    for (int i=0; i<samples; ++i)
    {
        float t=(float(i)+.5f)/float(samples);
        float2 q=a+axis*t-.5f;
        int2 base=int2(floor(q));
        float2 f=fract(q);
        float w=mix(widths.x,widths.y,t)*contactScale;
        float opacity=saturate(2.f*w*span + .4f*w*w/float(samples));
        uint z=uint(clamp((mix(heights.x,heights.y,t)+64.f)*65536.f,1.f,16777215.f));
        for (int j=0;j<4;++j)
        {
            int2 xy=base+int2(j&1,j>>1);
            if (any(xy<0) || any(xy>=contactSize)) continue;
            float area=opacity*(j&1 ? f.x : 1.f-f.x)*(j&2 ? f.y : 1.f-f.y);
            uint alpha=uint(round(255.f*area));
            if (alpha)
                atomic_fetch_max_explicit(contact+xy.y*contactSize+xy.x,(z<<8)|alpha,memory_order_relaxed);
        }
    }
}

float soilShadow(float3 p, float3 eye, float2 slope, device const uint* contact)
{
    float2 q=contactPosition(p,slope)-contactOrigin(eye,slope)-.5f;
    int2 base=int2(floor(q));
    if (any(base<0) || any(base>=contactSize-1)) return 0.f;
    float2 f=fract(q);
    float result=0.f;
    for (int j=0; j<4; ++j)
    {
        int2 xy=base+int2(j&1,j>>1);
        uint key=contact[xy.y*contactSize+xy.x];
        float gap=float(key>>8)/65536.f-64.f-p.y;
        float weight=(j&1 ? f.x : 1.f-f.x)*(j&2 ? f.y : 1.f-f.y);
        result+=smoothstep(.001f,.013f,gap)*float(key&255u)*(weight/255.f);
    }
    return result*(1.f-smoothstep(4.5f,6.2f,distance(eye,p)));
}

kernel void grassClear(constant uint4& info [[buffer(0)]],
                       device ulong* visibility [[buffer(3)]],
                       device uint* contact [[buffer(4)]],
                       uint id [[thread_position_in_grid]])
{
    if (id < info.x * info.y) visibility[id]=0;
    if (id < info.z) contact[id]=0;
}

// Hash the permanent world cell, never the compacted visible tile index.
uint grassHash(uint x)
{
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return x ^ (x >> 16);
}
float4 randomBytes(uint x)
{
    return (float4((uint4(x) >> uint4(0,8,16,24)) & 255u)+.5f)/256.f;
}

// Continuous world-space variation across metre boundaries. A common
// growth direction in each clump leaves the root stratification untouched.
float tuftNoise(float2 p)
{
    uint2 base = uint2(int2(floor(p)));
    float2 f = smoothstep(0.f,1.f,fract(p));
    uint h = base.x*0x9e3779b9u + base.y*0x85ebca6bu;
    float2 a = float2(grassHash(h),grassHash(h+0x9e3779b9u));
    float2 b = float2(grassHash(h+0x85ebca6bu),grassHash(h+0x85ebca6bu+0x9e3779b9u));
    float2 v = mix(a,b,f.y);
    return mix(v.x,v.y,f.x)*2.32830643654e-10f;
}

struct Blade
{
    float3 root;
    float2 facing;
    float height, width, lean, tint;
};

Blade bladeAt(device const GrassTile& tile, uint id, float3 eye)
{
    int2 meter = int2(tile.bounds.xz);
    uint seed = grassHash(uint(meter.x)*0x9e3779b9u ^ uint(meter.y)*0x85ebca6bu ^ id);
    float4 a = randomBytes(seed), b = randomBytes(grassHash(seed+23u));
    float2 uv = (float2(id&31,id>>5)+a.xy)/32.f;
    float2 q = uv*5.f;
    uint2 base = uint2(q);
    uint k = base.x + 6*base.y;
    float2 f = fract(q);
    bool upper = f.x + f.y > 1;
    float4 h = float4(tile.field[k+(upper?7:0)]);
    float2 w = upper ? 1.f-f.yx : f;
    h += (float4(tile.field[k+1])-h)*w.x + (float4(tile.field[k+6])-h)*w.y;
    Blade blade;
    blade.root = float3(tile.bounds.x + uv.x,h.x-.008f,tile.bounds.z + uv.y);
    float dist = distance(blade.root,eye);
    // No density or size falloff inside 30 metres. Only the guard ring fades.
    float fade = 1.f-smoothstep(30.f,35.f,dist);
    float tuft = tuftNoise(blade.root.xz*5.8f);
    float patch = tuftNoise(blade.root.xz*1.68f);
    float vigor = smoothstep(.19f,.8f,.57f*tuft+.43f*patch);
    float edge = .18f+.82f*smoothstep(0.f,.5f,h.y+.19f*(tuft-.5f));
    float length = h.z*(.68f+.62f*b.x)*(.38f+.76f*vigor);
    blade.height = h.y > 0.f ? length*edge*fade : 0.f;
    blade.width = (.0034f+.0039f*b.y)*fade*(.65f+.35f*edge);
    blade.tint = saturate(h.w+.21f*(b.w-.5f)+.37f*(patch-.5f));
    blade.lean = .21f+.69f*b.z;
    float angle = (tuftNoise(blade.root.xz*4.2f+21.f)*1.85f+a.z*.72f)*6.2831853f;
    blade.facing = float2(cos(angle),sin(angle));
    return blade;
}

float2 bladeBend(Blade b, float t)
{
    float phase = dot(b.root.xz,float2(.91f,.48f));
    float gust = .7f+.3f*sin(.83f*t-.5f*phase);
    float wave = sin(1.9f*t-phase)+.26f*sin(3.7f*t+b.root.z*2.1f);
    return b.height*(b.facing*b.lean + float2(.15f,.055f)*gust*wave);
}

// Each segment is a closed tapered prism with a ridged diamond section.
// Intersect the pixel ray with four side planes and the two horizontal caps.
// The ray is parameterized by positive view depth in metres.
float hitBlade(float3 origin, float3 ray, float2 side, float2 face,
               float2 bend, float rise, float2 radii)
{
    float2 axial = float2(origin.y,ray.y)/rise;
    float2 p = origin.xz - bend*axial.x;
    float2 d = ray.xz - bend*axial.y;
    float2 x = float2(dot(p,side),dot(d,side));
    float2 z = float2(dot(p,face),dot(d,face))*4.8f;
    float2 width = float2(radii.x,0) + (radii.y-radii.x)*axial;
    float4 a = float4(x.x+z.x,x.x-z.x,-x.x+z.x,-x.x-z.x)-width.x;
    float4 b = float4(x.y+z.y,x.y-z.y,-x.y+z.y,-x.y-z.y)-width.y;
    float4 t = -a/select(min(b,-1.e-9f),max(b,1.e-9f),b>=0.f);
    float4 lo = select(t,float4(0),b>=0.f);
    float4 hi = select(float4(64),t,b>=0.f);
    float2 caps = (float2(0,1)-axial.x)/(axial.y<0 ? min(-1.e-9f,axial.y) : max(1.e-9f,axial.y));
    float nearZ = max(max(max(lo.x,lo.y),max(lo.z,lo.w)),min(caps.x,caps.y));
    float farZ = min(min(min(hi.x,hi.y),min(hi.z,hi.w)),max(caps.x,caps.y));
    return nearZ<=farZ ? nearZ : 0.f;
}

// Bound the projected solid by a strip along its dominant screen axis.
// Bounds only accelerate traversal. Coverage and depth come from the volume.
void rasterSegment(constant GrassCamera& cam, uint2 size, float3 root, float3 end,
                   float4 a, float4 b, float2 face, float2 radii, uint id,
                   device atomic_ulong* visibility)
{
    // Reject off-screen blades in homogeneous coordinates, before dividing
    // by w. A tile beside the eye can straddle w=0 while all of its grass
    // lies below the view. Projecting it first can produce a screen-sized box.
    float2 focalScale = abs(float2(cam.projection[0].x,cam.projection[1].y));
    float2 guard = max(radii.x,radii.y)*(1.01f+focalScale);
    if (max(a.w,b.w)+max(radii.x,radii.y)<=0.f ||
        any(max(a.xy+a.w,b.xy+b.w)<-guard) ||
        any(min(a.xy-a.w,b.xy-b.w)>guard)) return;
    float2 scale = float2(size)*float2(.5f,-.5f);
    float2 start = a.xy/max(.001f,a.w)*scale+float2(size)*.5f;
    float2 finish = b.xy/max(.001f,b.w)*scale+float2(size)*.5f;
    bool vertical = abs(finish.y-start.y)>abs(finish.x-start.x);
    if (vertical) {start=start.yx;finish=finish.yx;size=size.yx;}
    float2 delta = finish-start;
    float slope = abs(delta.x)>.00001f ? delta.y/delta.x : 0.f;
    float2 side = float2(-face.y,face.x);
    // Project both diamond axes. For either sign of an axis D the pixel
    // offset is r*(D.xy - ndc*D.w)*scale / (w +/- r*D.w). Bounding its
    // denominator by w-r encloses all four corners at both caps. The
    // projected convex hull is then enclosed by the same three intervals.
    float4 across = cam.viewProjection[0]*side.x + cam.viewProjection[2]*side.y;
    float4 along = (cam.viewProjection[0]*face.x + cam.viewProjection[2]*face.y)/4.8f;
    float2 width = radii / max(float2(.001f),float2(a.w,b.w)-radii);
    float2 ndcA = a.xy/max(.001f,a.w), ndcB = b.xy/max(.001f,b.w);
    float4 dx = float4(across.x - across.w*float2(ndcA.x,ndcB.x),
                       along.x - along.w*float2(ndcA.x,ndcB.x)) * scale.x * width.xyxy;
    float4 dy = float4(across.y - across.w*float2(ndcA.y,ndcB.y),
                       along.y - along.w*float2(ndcA.y,ndcB.y)) * scale.y * width.xyxy;
    if (vertical) {float4 tmp=dx;dx=dy;dy=tmp;}
    float2 pad = float2(max(max(abs(dx.x),abs(dx.y)),max(abs(dx.z),abs(dx.w))),
                        max(max(abs(dy.x),abs(dy.y)),max(abs(dy.z),abs(dy.w)))) + .01f;
    float4 span = abs(dy-slope*dx);
    float halfSpan = max(max(span.x,span.y),max(span.z,span.w))+.01f;
    float2 lb = min(start,finish)-pad-.5f;
    float2 ub = max(start,finish)+pad-.5f;
    int2 lower = int2(ceil(max(lb,0.f)));
    int2 upper = int2(floor(min(ub,float2(size)-1.f)));
    if (any(lower>upper)) return;
    float3 eye = cam.eyeTime.xyz;
    float3 axis = end-root;
    uint stride = vertical ? size.y : size.x;
    for (int i=lower.x; i<=upper.x; ++i)
    {
        float center = start.y + (float(i)+.5f-start.x)*slope-.5f;
        int first = max(lower.y,int(ceil(center-halfSpan)));
        int last = min(upper.y,int(floor(center+halfSpan)));
        for (int j=first; j<=last; ++j)
        {
            uint2 px = vertical ? uint2(j,i) : uint2(i,j);
            float2 ndc = (float2(px)+.5f)/scale-float2(1,-1);
            float4 world = cam.inverseViewProjection*float4(ndc,0,1);
            float3 ray = world.xyz-eye*world.w;
            float t = hitBlade(eye-root,ray,side,face,axis.xz,axis.y,radii);
            if (t<=0.f) continue;
            float depth = cam.projection[3].z/t-cam.projection[2].z;
            if (depth<=0.f || depth>1.f) continue;
            ulong key = (ulong(as_type<uint>(depth))<<32) | id;
            atomic_max_explicit(visibility+px.y*stride+px.x,key,memory_order_relaxed);
        }
    }
}

kernel void grassRaster(constant uint4& info [[buffer(0)]],
                        constant GrassCamera& cam [[buffer(1)]],
                        device const GrassTile* field [[buffer(2)]],
                        device atomic_ulong* visibility [[buffer(3)]],
                        device atomic_uint* contact [[buffer(4)]],
                        uint2 tid [[thread_position_in_grid]])
{
    // Map each group of 64 to an 8x8 patch instead of two 32-wide rows.
    // Keep the original cell ID for both generation and the depth tie break.
    uint cell = (tid.x & 0x307u) | ((tid.x & 0x38u) << 2) | ((tid.x & 0xc0u) >> 3);
    Blade blade = bladeAt(field[tid.y],cell,cam.eyeTime.xyz);
    if (blade.height<=0.f) return;
    float2 bend = bladeBend(blade,cam.eyeTime.w);
    float3 a = blade.root;
    float4 clip = cam.viewProjection*float4(a,1);
    uint id = (tid.y<<10)|cell;
    bool cast = info.z && distance(a,cam.eyeTime.xyz)<7.f;
    float2 slope = float2(as_type<half2>(info.w));
    float2 origin = contactOrigin(cam.eyeTime.xyz,slope);
    // Derive the segment sample count from the rest blade and maximum
    // wind bend. A gust must not add or remove samples mid-animation.
    float projectedHeight = blade.height*contactScale;
    float maxBend = blade.lean + .21f;
    float slopeLength = length(slope);
    // The two frusta share the same midrib cross section.
    for (uint i=0;i<2;i++)
    {
        float t = i==0 ? .56f : 1.f;
        float2 offset = bend*(t*t);
        float3 b = blade.root+float3(offset.x,t*blade.height,offset.y);
        float4 next = cam.viewProjection*float4(b,1);
        float2 radii = blade.width*(i==0 ? float2(1.f,.76f) : float2(.76f,0.f));
        if (cast)
        {
            float span = i==0 ? .3136f*maxBend+.56f*slopeLength : .6864f*maxBend+.44f*slopeLength;
            int samples = max(1, int(ceil(projectedHeight*span)));
            castSegment(contactPosition(a,slope)-origin, contactPosition(b,slope)-origin,
                        float2(a.y,b.y),radii,blade.facing,samples,contact);
        }
        rasterSegment(cam,info.xy,a,b,clip,next,blade.facing,radii,id,visibility);
        clip=next;
        a=b;
    }
}

vertex float4 grassFullscreen(uint i [[vertex_id]])
{
    return float4(i==1 ? 3 : -1,i==2 ? 3 : -1,0,1);
}

struct GrassSurface
{
    float4 color [[color(0)]];
    float4 material [[color(1)]];
    float4 emission [[color(2)]];
    float4 depthBytes [[color(3)]];
    float depth [[depth(any)]];
};

fragment GrassSurface grassResolve(float4 position [[position]],
                                    constant uint4& info [[buffer(0)]],
                                    constant GrassCamera& cam [[buffer(1)]],
                                    device const GrassTile* field [[buffer(2)]],
                                    device const ulong* visibility [[buffer(3)]],
                                    device const uint* contact [[buffer(4)]],
                                    float4 base [[color(0)]], float4 material [[color(1)]],
                                    float4 depthBytes [[color(3)]])
{
    ulong key = visibility[uint(position.y)*info.x+uint(position.x)];
    // The opaque soil has no emission or AO map. Its tag uses the
    // otherwise unused range above 1 in the material AO channel.
    const bool soil = info.z && material.a==2.f && material.b==0.f;
    if (!key && !soil) discard_fragment();
    uint4 bytes = uint4(depthBytes) & 255u;
    uint z = bytes.x | (bytes.y<<8) | (bytes.z<<16) | (bytes.w<<24);
    if (uint(key>>32) < z)
    {
        float depth = as_type<float>(z);
        if (soil)
        {
            float2 uv=position.xy/float2(info.xy)*float2(2,-2)+float2(-1,1);
            float4 world=cam.inverseViewProjection*float4(uv,depth,1);
            float occ=soilShadow(world.xyz/world.w,cam.eyeTime.xyz,float2(as_type<half2>(info.w)),contact);
            if (occ<=0.f) discard_fragment();
            material.a+=occ;
            return {base,material,float4(0),depthBytes,depth};
        }
        // Opaque depth is already in tile memory. Leave close ties to the
        // greater-or-equal depth test, including the zero-depth clear value.
        if (as_type<float>(uint(key>>32)) + 1.e-6f < depth) discard_fragment();
    }
    if (!key) discard_fragment();
    uint id = uint(key);
    uint bits = uint(key>>32);
    float depth = as_type<float>(bits);
    Blade blade = bladeAt(field[id>>10],id&1023u,cam.eyeTime.xyz);
    float2 ndc = position.xy/float2(info.xy)*float2(2,-2)+float2(-1,1);
    float4 world = cam.inverseViewProjection*float4(ndc,depth,1);
    float3 p = world.xyz/world.w;
    float along = saturate((p.y-blade.root.y)/max(.0001f,blade.height));
    float curve = along<.56f ? .56f*along : 1.56f*along-.56f;
    float2 bend = bladeBend(blade,cam.eyeTime.w);
    float2 prev = bladeBend(blade,cam.previousTimeAndFlags.x);
    float3 prior = p;
    prior.xz += (prev-bend)*curve;
    float4 currClip = cam.stableVP*float4(p,1);
    float4 prevClip = cam.prevStableVP*float4(prior,1);
    float2 motion = (currClip.xy/currClip.w-prevClip.xy/max(.001f,prevClip.w))*float2(.5f,-.5f);

    float2 side = float2(-blade.facing.y,blade.facing.x);
    float2 local = p.xz-blade.root.xz-bend*curve;
    float ridge = clamp(dot(local,side)/max(blade.width,.0001f),-1.f,1.f);
    float2 face = blade.facing*(dot(blade.facing,local)>0 ? 1.f : -1.f)+side*(ridge*.32f);
    float3 normal = float3(face.x,-dot(face,bend)*2.f*along/max(.001f,blade.height),face.y);
    normal = normalize(normalize(normal)+float3(0,1.27f,0));
    normal /= dot(abs(normal),float3(1));
    float2 oct = normal.xy;
    if (normal.z<0.f) oct=(1.f-abs(oct.yx))*select(float2(-1),float2(1),oct>=0.f);
    float variation = randomBytes(grassHash(as_type<uint>(blade.root.x))).w;
    float3 color = mix(float3(.022f,.075f,.012f),float3(.107f,.134f,.024f),blade.tint);
    // Denser occlusion at the base, with some dry tips in mature clumps.
    color = mix(color,float3(.156f,.106f,.033f),smoothstep(.7f,.95f,blade.tint)*along);
    color *= (.19f+.94f*along*along)*(.65f+.58f*variation)*(1.f-.14f*abs(ridge));
    GrassSurface out;
    out.color=float4(color,.69f+.13f*variation);
    out.material=float4(oct*.5f+.5f,5.f+clamp(motion.x*16.f,-.99f,.99f),motion.y);
    out.emission=0;
    out.depthBytes=float4((uint4(bits)>>uint4(0,8,16,24))&255u);
    out.depth=depth;
    return out;
}
