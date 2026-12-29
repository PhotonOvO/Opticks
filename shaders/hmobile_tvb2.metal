#include <metal_stdlib>
using namespace metal;

// Shared layout with TVB2Pass.h. Clip space uses Metal's 0 <= z <= w.
struct Triangle { float4 a, b, c; uint id, pad0, pad1, pad2; };
struct Params
{
    uint width, height, count, capacity;
    uint base, stride, vertexCount, firstID;
    float4x4 clipFromLocal;
};
struct Polygon { float4 v[5]; uint count, id, pad0, pad1; };
constant uint tile = 32;

uint columns(constant Params& p) { return (p.width + tile - 1) / tile; }

// A triangle clipped against two parallel depth planes has at most five vertices.
uint clipDepth(thread float4* src, uint n, thread float4* dst, bool nearPlane)
{
    uint written = 0;
    float4 a = src[n - 1];
    float da = nearPlane ? a.w - a.z : a.z;
    for (uint i = 0; i < n; ++i)
    {
        float4 b = src[i];
        float db = nearPlane ? b.w - b.z : b.z;
        if ((da < 0) != (db < 0))
            dst[written++] = (a * db - b * da) / (db - da);
        if (db >= 0) dst[written++] = b;
        a = b;
        da = db;
    }
    return written;
}

float edge(float2 a, float2 b, float2 xy)
{
    float2 d = b - a, q = xy - a;
    return d.x * q.y - d.y * q.x;
}

bool covered(float e, float2 d)
{
    return e > 0 || (e == 0 && (d.y < 0 || (d.y == 0 && d.x > 0)));
}

ulong samplePolygon(thread const Polygon& poly, uint2 pixel)
{
    float2 xy = float2(pixel) + 0.5f;
    float3 a = poly.v[0].xyz;
    for (uint i = 2; i < poly.count; ++i)
    {
        float3 b = poly.v[i-1].xyz, c = poly.v[i].xyz;
        float area = edge(a.xy, b.xy, c.xy);
        if (area == 0) continue;
        if (area < 0) { float3 tmp = b; b = c; c = tmp; }
        float u = edge(b.xy, c.xy, xy);
        float v = edge(c.xy, a.xy, xy);
        float w = edge(a.xy, b.xy, xy);
        if (!covered(u, c.xy-b.xy) || !covered(v, a.xy-c.xy) || !covered(w, b.xy-a.xy)) continue;
        float z = saturate(a.z + ((b.z-a.z)*v + (c.z-a.z)*w) / abs(area));
        return (ulong(as_type<uint>(z == 0 ? 0.0f : z)) << 32) | poly.id;
    }
    return 0;
}

kernel void tvbClear(constant Params& p [[buffer(0)]],
                     device ulong* visibility [[buffer(2)]],
                     device uint* counts [[buffer(3)]],
                     uint tid [[thread_position_in_grid]])
{
    if (tid < p.width*p.height) visibility[tid] = 0;
    if (tid < columns(p)*((p.height+tile-1)/tile)) counts[tid] = 0;
}

void rasterRect(thread const Polygon& poly, uint2 lo, uint2 hi, uint width,
                device atomic_ulong* visibility)
{
    for (uint y = lo.y; y < hi.y; ++y)
        for (uint x = lo.x; x < hi.x; ++x)
        {
            ulong value = samplePolygon(poly, uint2(x,y));
            if (value) atomic_max_explicit(visibility + y*width+x, value, memory_order_relaxed);
        }
}

kernel void tvbFilter(constant Params& p [[buffer(0)]],
                      device const uchar* inputBytes [[buffer(1)]],
                      device atomic_ulong* visibility [[buffer(2)]],
                      device atomic_uint* counts [[buffer(3)]],
                      device uint* bins [[buffer(4)]],
                      device Polygon* polygons [[buffer(5)]],
                      device const uint* indices [[buffer(6)]],
                      uint tid [[thread_position_in_grid]])
{
    if (tid >= p.count) return;
    float4 input[3], tmp[4];
    uint key;
    if (p.stride)
    {
        for (uint i = 0; i < 3; ++i)
        {
            uint index = indices[tid*3+i];
            if (index >= p.vertexCount) return;
            auto pos = (device const packed_float3*)(inputBytes + ulong(index)*p.stride);
            input[i] = p.clipFromLocal * float4(float3(*pos),1);
        }
        key = p.firstID + tid;
    }
    else
    {
        Triangle tri = ((device const Triangle*)inputBytes)[tid];
        input[0] = tri.a;
        input[1] = tri.b;
        input[2] = tri.c;
        key = tri.id;
    }
    if (key < 1024 || !all(isfinite(input[0])) || !all(isfinite(input[1])) ||
        !all(isfinite(input[2]))) return;
    tid += p.base;
    uint n = clipDepth(input, 3, tmp, false);
    if (n < 3) return;
    Polygon poly = {};
    poly.count = clipDepth(tmp, n, poly.v, true);
    if (poly.count < 3) return;
    poly.id = key;
    float2 size = float2(p.width,p.height), lower = size, upper = 0;
    for (uint i = 0; i < poly.count; ++i)
    {
        float4 v = poly.v[i];
        if (!(v.w > 0)) return;
        float3 ndc = v.xyz / v.w;
        float2 pos = (ndc.xy * float2(0.5f,-0.5f) + 0.5f) * size;
        poly.v[i] = float4(pos,ndc.z,0);
        lower = min(lower,pos);
        upper = max(upper,pos);
    }
    uint2 lo = uint2(floor(max(lower,0.0f))), hi = uint2(ceil(min(upper,size)));
    if (any(hi <= lo)) return;
    if ((hi.x-lo.x)*(hi.y-lo.y) < tile*tile)
    {
        rasterRect(poly,lo,hi,p.width,visibility);
        return;
    }
    polygons[tid] = poly;
    for (uint y = lo.y/tile; y <= (hi.y-1)/tile; ++y)
        for (uint x = lo.x/tile; x <= (hi.x-1)/tile; ++x)
        {
            uint bin = y*columns(p)+x;
            uint slot = atomic_fetch_add_explicit(counts+bin,1u,memory_order_relaxed);
            if (slot < p.capacity) bins[bin*p.capacity+slot] = tid;
            else
            {
                // Keep exact coverage on overflow. Counts retain the true high-water mark.
                uint2 origin = uint2(x,y)*tile;
                rasterRect(poly,max(lo,origin),min(hi,origin+tile),p.width,visibility);
            }
        }
}

// After the filter barrier each pixel has exactly one writer.
kernel void tvbRaster(constant Params& p [[buffer(0)]],
                      device ulong* visibility [[buffer(2)]],
                      device const uint* counts [[buffer(3)]],
                      device const uint* bins [[buffer(4)]],
                      device const Polygon* polygons [[buffer(5)]],
                      uint tid [[thread_position_in_grid]])
{
    if (tid >= p.width*p.height) return;
    uint2 pixel = uint2(tid%p.width,tid/p.width);
    uint bin = pixel.y/tile*columns(p) + pixel.x/tile;
    uint n = min(counts[bin],p.capacity);
    if (!n) return;
    ulong winner = visibility[tid];
    for (uint i = 0; i < n; ++i)
    {
        Polygon poly = polygons[bins[bin*p.capacity+i]];
        winner = max(winner,samplePolygon(poly,pixel));
    }
    visibility[tid] = winner;
}

// The frame slot owns this sorted range table. The original (unclipped)
// triangle remains the source of interpolation even after depth clipping.
struct SurfaceDraw
{
    float4x4 clipFromLocal, model;
    float4 baseColor, emissive, factors;
    int4 textures;
    int emissiveIndex, workflow;
    uint firstID, stride;
    device const uchar* vertices;
    device const uint* indices;
};

struct SurfaceVertex
{
    packed_float3 position, normal;
    float2 uv;
    float4 tangent;
};

struct SurfaceOutput
{
    float4 baseRoughness [[color(0)]];
    float4 normalMetalAO [[color(1)]];
    float4 emission [[color(2)]];
    float depth [[depth(any)]];
};

vertex float4 tvbFullscreen(uint i [[vertex_id]])
{
    return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1);
}

float3 weights(float3 x, float3 y, float3 w, float2 ndc)
{
    float3 e = cross(x - ndc.x*w, y - ndc.y*w);
    return e / dot(e,float3(1));
}

struct TVBMaterialResources
{
    array<texture2d<float>,512> maps [[id(0)]];
    sampler materialSampler [[id(512)]];
};

fragment SurfaceOutput tvbResolve(float4 position [[position]],
                                  constant TVBMaterialResources& materials [[buffer(0)]],
                                  constant uint4& info [[buffer(1)]],
                                  device const ulong* visibility [[buffer(2)]],
                                  device const SurfaceDraw* draws [[buffer(3)]])
{
    ulong packed = visibility[uint(position.y)*info.x + uint(position.x)];
    uint key = uint(packed);
    if (!key) { discard_fragment(); return {}; }
    uint lo = 0, hi = info.z;
    while (hi-lo > 1)
    {
        uint mid = lo+(hi-lo)/2;
        if (draws[mid].firstID <= key) lo = mid;
        else hi = mid;
    }
    device const SurfaceDraw& draw = draws[lo];
    float3 x,y,z,w;
    float3x3 normals, tangents;
    float3 handed;
    float3x2 uv;
    for (uint i=0; i<3; ++i)
    {
        uint idx = draw.indices[ulong(key-draw.firstID)*3+i];
        device const SurfaceVertex& v = *(device const SurfaceVertex*)(draw.vertices + ulong(idx)*draw.stride);
        float4 clip = draw.clipFromLocal * float4(float3(v.position),1);
        x[i] = clip.x;
        y[i] = clip.y;
        z[i] = clip.z;
        w[i] = clip.w;
        uv[i] = v.uv;
        normals[i] = normalize((draw.model * float4(float3(v.normal),0)).xyz);
        tangents[i] = normalize((draw.model * float4(v.tangent.xyz,0)).xyz);
        handed[i] = v.tangent.w;
    }
    float2 step = float2(2,-2)/float2(info.xy);
    float2 ndc = position.xy*step + float2(-1,1);
    float3 b = weights(x,y,w,ndc);
    float2 st = uv*b;
    // Differentiate the homogeneous edge equations on this triangle only.
    float3 ex = x-ndc.x*w, ey = y-ndc.y*w;
    float sum = dot(cross(ex,ey),float3(1));
    float3 dx = cross(-step.x*w,ey), dy = cross(ex,-step.y*w);
    float2 du = uv*((dx-b*dot(dx,float3(1)))/sum);
    float2 dv = uv*((dy-b*dot(dy,float3(1)))/sum);
    gradient2d grad(du,dv);
    int4 t = draw.textures;
    float3 color = draw.baseColor.rgb;
    if (t.x >= 0) color *= materials.maps[t.x].sample(materials.materialSampler,st,grad).rgb;
    float3 n = normalize(normals*b);
    if (t.y >= 0)
    {
        float2 nXY = (materials.maps[t.y].sample(materials.materialSampler,st,grad).rg*2-1) * draw.factors.z;
        float xy2 = dot(nXY, nXY);
        if (xy2 > 0.85f) nXY *= rsqrt(xy2 / 0.85f);
        float3 ts = normalize(float3(nXY, sqrt(max(1.0f - dot(nXY, nXY), 1e-4f))));
        float3 tRaw = tangents*b;
        tRaw -= n * dot(n, tRaw);
        float tLen2 = dot(tRaw, tRaw);
        if (tLen2 > 1e-6f)
        {
            float3 tangent = tRaw * rsqrt(tLen2);
            float3 bitangent = cross(n,tangent) * (dot(handed,b) < 0.0f ? -1.0f : 1.0f);
            n = normalize(float3x3(tangent,bitangent,n)*ts);
        }
    }
    if (sum < 0) n = -n;
    float4 mr = 1;
    if (t.z >= 0) mr = materials.maps[t.z].sample(materials.materialSampler,st,grad);
    float2 material = ((draw.workflow & 0x200000) != 0 || (draw.workflow & 0x7fffff)==1) ? float2(0,saturate(1-draw.factors.y*mr.a))
                                         : saturate(draw.factors.xy*mr.bg);
    // Match surfaceAux in material_surface.h for Frontier's signed FP16 MRT.
    float aux = draw.emissive.w;
    if ((draw.workflow & 0x1000000) != 0) aux = -8.f;
    else if ((draw.workflow & 0x700000) == 0x100000)
        aux = -float(as_type<half>(ushort(0x5c00u + (uint(draw.workflow)&4095u))));
    else if ((draw.workflow & 0x200000) != 0 && aux == 0) {
        uint tag = uint(draw.workflow);
        float3 f = float3(tag & 127u, (tag >> 7) & 127u, (tag >> 14) & 127u) / 127.0f;
        float3 root = sqrt(saturate(mr.rgb*f*f));
        uint3 q = uint3(round(root*float3(31,31,15)));
        uint code = root.r == root.g && root.g == root.b
            ? 0x4c00u + uint(round(root.r * 4095.f))
            : 1024u + q.r + (q.g << 5) + (q.b << 10);
        aux = -float(as_type<half>(ushort(code)));
    }
    float ao = 1;
    if (t.w >= 0) ao = mix(1.0f,materials.maps[t.w].sample(materials.materialSampler,st,grad).r,draw.factors.w);
    float3 emission = draw.emissive.rgb;
    if (draw.emissiveIndex >= 0)
        emission *= materials.maps[draw.emissiveIndex].sample(materials.materialSampler,st,grad).rgb;
    float3 nx = dfdx(n), ny = dfdy(n);
    float r2 = material.y*material.y;
    float roughness = sqrt(sqrt(saturate(r2*r2 + min(.5f*(dot(nx,nx)+dot(ny,ny)),.4f))));
    n /= max(dot(abs(n),float3(1)),1e-6f);
    float2 oct = n.z >= 0 ? n.xy : (1-abs(n.yx))*select(float2(-1),float2(1),n.xy >= 0);
    // The clipped polygon can extend thousands of pixels offscreen. Its
    // interpolated depth loses precision near grazing angles. Re-evaluate
    // the winning triangle at the sample in homogeneous coordinates.
    float depth = dot(z,b) / dot(w,b);
    if (!isfinite(depth) || depth < 0 || depth > 1)
        depth = as_type<float>(uint(packed >> 32));
    return {float4(color,roughness),float4(oct*.5f+.5f,material.x,ao),
            float4(emission,aux),depth};
}
