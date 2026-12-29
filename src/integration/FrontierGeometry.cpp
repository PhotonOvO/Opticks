#include "FrontierGeometry.h"
#include "FrontierClusters.h"

#include <meshoptimizer.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <stdexcept>

namespace demo::host {
namespace {
using Archive=FrontierGeometry;
using Bytes=std::vector<uint8_t>;
using Triangle=std::array<uint32_t,3>;
namespace fs=std::filesystem;
static_assert(std::endian::native==std::endian::little);
constexpr uint32_t magic=0x50475646; // FVGP
constexpr uint64_t headerSize=64, meshSize=40, instanceSize=12, pageSize=88;
constexpr uint64_t initialHash=14695981039346656037ull;

void check(bool ok,const char* what) {
    if(!ok)throw std::runtime_error(std::string("Frontier geometry: ")+what);
}
uint32_t word(size_t n) {
    check(n<=UINT32_MAX,"32-bit range exceeded");
    return static_cast<uint32_t>(n);
}
uint64_t checksum(std::span<const uint8_t> data,uint64_t h=initialHash) {
    for(uint8_t b:data)h=(h^b)*1099511628211ull;
    return h;
}
struct Writer {
    Bytes bytes;
    void u32(uint32_t n) {
        for(int i=0;i<4;++i)bytes.push_back(uint8_t(n>>(i*8)));
    }
    void u64(uint64_t n) {u32(uint32_t(n));u32(uint32_t(n>>32));}
    void f32(float n) {u32(std::bit_cast<uint32_t>(n));}
    void vec(glm::vec3 v) {for(int i=0;i<3;++i)f32(v[i]);}
};
struct Reader {
    std::span<const uint8_t> data;
    size_t cursor{};
    uint32_t u32() {
        check(cursor+4<=data.size(),"short record");
        uint32_t v;
        std::memcpy(&v,data.data()+cursor,4);
        cursor+=4;
        return v;
    }
    uint64_t u64() {auto lo=u32();return lo|(uint64_t(u32())<<32);}
    float f32() {return std::bit_cast<float>(u32());}
    glm::vec3 vec() {return {f32(),f32(),f32()};}
};
uint64_t tableBytes(uint64_t meshes,uint64_t instances,uint64_t pages) {
    return headerSize+meshSize*meshes+instanceSize*instances+pageSize*pages;
}
uint64_t pageId(uint32_t mesh,uint32_t local) {
    return (uint64_t(mesh+1)<<32)|(local+1);
}
uint64_t sourceHash(const SceneAsset& asset) {
    Writer w;
    w.u32(word(asset.meshes.size()));
    w.u32(word(asset.materials.size()));
    w.u32(word(asset.primitives.size()));
    for(auto& mesh:asset.meshes) {
        w.u32(mesh.vertexOffset);w.u32(mesh.vertexCount);
        w.u32(mesh.indexOffset);w.u32(mesh.indexCount);
        w.u32(mesh.sourceMeshIndex);w.u32(mesh.sourcePrimitiveIndex);
        w.u32(mesh.sourceNodeIndex);w.u32(mesh.materialIndex);
        w.u32(mesh.skinned);w.u32(mesh.dynamicShadowCaster);w.u32(mesh.alphaMode);
    }
    for(auto& p:asset.primitives) {
        w.u32(p.meshIndex);w.u32(p.nodeIndex);w.u32(uint32_t(p.materialIndex));
    }
    for(auto& mat:asset.materials) {
        w.u32(mat.alphaMode);w.u32(mat.transmissionFactor>0);w.u32(glm::dot(mat.emissiveFactor,mat.emissiveFactor)>0);
    }
    auto h=checksum(w.bytes);
    for(auto& payload:{&asset.vertexPayload,&asset.indexPayload})
        for(auto chunk:payload->chunks())h=checksum(chunk,h);
    return h;
}

Triangle canonical(Triangle t) {
    return std::min({t,Triangle{t[1],t[2],t[0]},Triangle{t[2],t[0],t[1]}});
}

// Meshlet construction can rotate or permute faces. Undo cyclic rotation
// and record each original face occurrence, including duplicate triangles.
struct SourceFaces {
    std::vector<Triangle> faces;
    std::map<Triangle,std::vector<uint32_t>> ids;

    SourceFaces(const SceneMesh& m,const SceneAsset& asset) {
        faces.resize(m.indexCount/3);
        std::memcpy(faces.data(),asset.indexPayload.data()+m.indexOffset,size_t(m.indexCount)*4);
        for(size_t i=faces.size();i>0;--i)
            ids[canonical(faces[i-1])].push_back(word(i-1));
    }
    uint32_t consume(Triangle& t) {
        auto it=ids.find(canonical(t));
        check(it!=ids.end(),"meshlet face not in source");
        auto ordinal=it->second.back();
        it->second.pop_back();
        if(it->second.empty())ids.erase(it);
        t=faces[ordinal];
        return ordinal;
    }
};

Bytes encode(const Archive::Payload& p,const Archive::Mesh& mesh) {
    std::vector<uint32_t> ids=p.source;
    ids.insert(ids.end(),p.indices.begin(),p.indices.end());
    ids.insert(ids.end(),p.triangles.begin(),p.triangles.end());
    size_t v=meshopt_encodeVertexBufferBound(p.vertices.size(),sizeof(Archive::Vertex));
    size_t n=meshopt_encodeIndexSequenceBound(ids.size(),std::max(mesh.vertices,mesh.indices/3));
    Bytes result(4+v+n);
    const auto vs=meshopt_encodeVertexBuffer(result.data()+4,v,p.vertices.data(),p.vertices.size(),48);
    check(vs>0,"vertex compression");
    const auto size=word(vs);
    std::memcpy(result.data(),&size,4);
    const auto ns=meshopt_encodeIndexSequence(result.data()+4+vs,n,ids.data(),ids.size());
    check(ns>0,"index compression");
    result.resize(4+vs+ns);
    return result;
}

Archive::Payload assemble(Archive::Page& page,std::span<const uint32_t> indices,
                          const uint8_t* vertices,SourceFaces& source) {
    Archive::Payload payload;
    std::map<uint32_t,uint32_t> lookup;
    page.low=glm::vec3(std::numeric_limits<float>::max());
    page.high=-page.low;
    for(size_t i=0;i<indices.size();i+=3) {
        Triangle t{indices[i],indices[i+1],indices[i+2]};
        if(page.leaf())payload.triangles.push_back(source.consume(t));
        for(auto id:t) {
            auto [pos,inserted]=lookup.emplace(id,word(lookup.size()));
            if(inserted) {
                payload.source.push_back(id);
                auto& v=payload.vertices.emplace_back();
                std::memcpy(v.data(),vertices+48ull*id,48);
                for(float a:v)check(std::isfinite(a),"non-finite vertex");
                for(int j=0;j<3;++j) {
                    page.low[j]=std::min(page.low[j],v[j]);
                    page.high[j]=std::max(page.high[j],v[j]);
                }
            }
            payload.indices.push_back(pos->second);
        }
    }
    page.vertices=word(payload.vertices.size());
    page.indices=word(payload.indices.size());
    return payload;
}

std::ifstream stream(const fs::path& path) {
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    check(bool(f),"cannot open geometry file");
    return f;
}
Bytes readBytes(std::istream& f,uint64_t offset,uint64_t n) {
    check(n<=uint64_t(std::numeric_limits<std::streamsize>::max()),"read size overflow");
    Bytes buf(static_cast<size_t>(n));
    f.seekg(std::streamoff(offset));
    check(bool(f.read(reinterpret_cast<char*>(buf.data()),std::streamsize(n))),"short geometry read");
    return buf;
}
// Evaluate the decoded topology, including any cyclic reordering performed
// by the meshlet converter. This is also run independently after reopening.
struct MeshProof {
    uint32_t first;
    std::vector<glm::vec3> points;
    std::vector<Archive::Vertex> attributes;
    std::vector<uint8_t> seen;
    std::vector<uint32_t> indices;
    std::vector<size_t> offsets{0};
    explicit MeshProof(const Archive::Mesh& mesh)
        :first(mesh.begin),points(mesh.vertices),attributes(mesh.vertices),seen(mesh.vertices) {}
    void add(const Archive::Payload& payload,bool leaf) {
        for(size_t i=0;i<payload.source.size();++i) {
            const auto v=payload.source[i];
            auto& a=payload.vertices[i];
            if(seen[v])check(std::memcmp(attributes[v].data(),a.data(),48)==0,"split boundary attribute");
            else {
                check(leaf,"coarse vertex missing from leaves");
                points[v]=glm::vec3(a[0],a[1],a[2]);
                attributes[v]=a;
                seen[v]=1;
            }
        }
        for(auto v:payload.indices)indices.push_back(payload.source[v]);
        offsets.push_back(indices.size());
    }
    std::span<const uint32_t> range(uint32_t lo,uint32_t hi) const {
        const auto i=offsets.at(lo-first);
        return std::span<const uint32_t>(indices).subspan(i,offsets.at(hi-first)-i);
    }
    float bound(const Archive::Page& p,std::span<const Archive::Page> pages) const {
        if(p.leaf())return 0;
        auto a=range(p.child,p.childEnd),b=range(p.group,p.groupEnd);
        check(geometry::boundary(a)==geometry::boundary(b),"boundary mismatch");
        float inherited=0;
        for(auto i=p.child;i<p.childEnd;++i)inherited=std::max(inherited,pages[i].error);
        return geometry::envelope(a,b,points,inherited);
    }
};
} // namespace


FrontierGeometry FrontierGeometry::build(const SceneAsset& asset,const fs::path& path) {
    check(!fs::exists(path),"output already exists");
    Archive a;
    a.m_path=path;
    a.m_source=sourceHash(asset);
    a.m_materials=word(asset.materials.size());
    a.m_nodes=word(asset.nodes.size());
    const auto count=word(asset.meshes.size());
    check(count && asset.meshletPayloads.size()==count,"missing meshlets");
    std::vector<std::vector<Instance>> associations(count);
    for(uint32_t i=0;i<asset.primitives.size();++i) {
        auto& p=asset.primitives[i];
        associations.at(p.meshIndex).push_back({i,p.nodeIndex,p.materialIndex});
    }
    std::vector<Bytes> encoded;
    for(uint32_t i=0;i<count;++i) {
        const auto& src=asset.meshes[i];
        check(src.vertexCount && src.vertexCount<=UINT32_MAX/48 && src.indexCount && !(src.indexCount%3) &&
              src.vertexOffset+48ull*src.vertexCount<=asset.vertexPayload.size() &&
              src.indexOffset+4ull*src.indexCount<=asset.indexPayload.size(),"source geometry range");
        auto& m=a.m_meshes.emplace_back();
        m.id=i+1;
        m.vertices=src.vertexCount;
        m.indices=src.indexCount;
        m.firstInstance=word(a.m_instances.size());
        m.instanceCount=word(associations[i].size());
        bool locked=src.skinned || src.dynamicShadowCaster || src.alphaMode;
        for(auto instance:associations[i]) {
            a.m_instances.push_back(instance);
            if(instance.material<0)continue;
            const auto& mat=asset.materials.at(instance.material);
            locked |= mat.alphaMode || mat.transmissionFactor>0 ||
                      glm::dot(mat.emissiveFactor,mat.emissiveFactor)>0;
        }
        m.flags=uint32_t(locked);
        m.begin=word(a.m_pages.size());
        const auto* base=asset.vertexPayload.data()+src.vertexOffset;
        FrontierClusters dag;
        dag.build(asset.meshletPayloads[i],reinterpret_cast<const float*>(base),src.vertexCount,locked?0:3,true);
        auto nodes=dag.clusters();
        check(!nodes.empty() && nodes.size()<=UINT32_MAX-m.begin,"invalid meshlet count");
        m.end=m.begin+word(nodes.size());
        m.root=m.begin+dag.firstRoot();
        SourceFaces source(src,asset);
        MeshProof proof(m);
        for(uint32_t j=0;j<nodes.size();) {
            const auto& first=nodes[j];
            uint32_t end=j+1;
            while(first.childEnd && end<nodes.size() &&
                  nodes[end].childBegin==first.childBegin && nodes[end].childEnd==first.childEnd)++end;
            for(uint32_t k=j;k<end;++k) {
                const auto& n=nodes[k];
                auto& p=a.m_pages.emplace_back();
                p.id=pageId(i,k);
                p.mesh=i;
                p.group=m.begin+j;
                p.groupEnd=m.begin+end;
                if(n.childEnd) {
                    p.child=m.begin+n.childBegin;
                    p.childEnd=m.begin+n.childEnd;
                    p.level=a.m_pages.at(p.child).level+1;
                }
                p.error=n.error;
                auto payload=assemble(p,dag.triangles(k),base,source);
                proof.add(payload,p.leaf());
                for(auto refine=p.child;refine<p.childEnd;++refine) {
                    p.low=glm::min(p.low,a.m_pages[refine].low);
                    p.high=glm::max(p.high,a.m_pages[refine].high);
                }
                auto& bytes=encoded.emplace_back(encode(payload,m));
                p.bytes=word(bytes.size());
                p.checksum=checksum(bytes);
            }
            auto& head=a.m_pages[m.begin+j];
            auto error=std::max(head.error,proof.bound(head,a.m_pages));
            for(uint32_t k=j;k<end;++k)a.m_pages[m.begin+k].error=error;
            j=end;
        }
        check(source.ids.empty(),"meshlets missed source faces");
    }
    a.m_bytes=tableBytes(a.m_meshes.size(),a.m_instances.size(),a.m_pages.size());
    for(bool roots:{true,false})for(uint32_t i=0;i<a.m_pages.size();++i)if(a.residentRoot(i)==roots) {
        a.m_pages[i].offset=a.m_bytes;
        a.m_bytes+=a.m_pages[i].bytes;
    }
    a.validateDirectory();
    const auto data=a.directory();
    auto temp=path;
    temp+=".writing";
    check(fs::create_directory(temp),"output busy");
    try {
        std::ofstream out(temp/"pages",std::ios::binary);
        auto put=[&](const Bytes& bytes) {
            check(bool(out.write(reinterpret_cast<const char*>(bytes.data()),
                                 std::streamsize(bytes.size()))),"cannot write geometry");
        };
        put(data);
        for(bool roots:{true,false})
            for(uint32_t i=0;i<a.m_pages.size();++i)if(a.residentRoot(i)==roots)put(encoded[i]);
        out.close();
        check(bool(out),"geometry write failed");
        // Validate even the cold pages before publishing a new archive.
        open(temp/"pages").verify();
        check(!fs::exists(path),"output already exists");
        fs::rename(temp/"pages",path);
        fs::remove(temp);
    } catch(...) {
        std::error_code ignored;
        fs::remove(temp/"pages",ignored);
        fs::remove(temp,ignored);
        throw;
    }
    return a;
}

Bytes FrontierGeometry::directory() const {
    Writer w;
    w.u32(magic); w.u32(formatVersion); w.u32(headerSize); w.u32(48);
    w.u64(m_source); w.u32(word(m_meshes.size())); w.u32(word(m_instances.size()));
    w.u32(word(m_pages.size())); w.u32(m_materials); w.u64(0); w.u64(m_bytes);
    w.u32(m_nodes);w.u32(0);
    for(const auto& m:m_meshes) {
        w.u64(m.id); w.u32(m.vertices); w.u32(m.indices); w.u32(m.begin); w.u32(m.end);
        w.u32(m.root); w.u32(m.firstInstance); w.u32(m.instanceCount); w.u32(m.flags);
    }
    for(const auto& a:m_instances) {
        w.u32(a.primitive); w.u32(a.node); w.u32(uint32_t(a.material));
    }
    for(const auto& p:m_pages) {
        w.u64(p.id); w.u64(p.offset); w.u64(p.checksum); w.u32(p.mesh);w.u32(p.level);
        w.u32(p.group); w.u32(p.groupEnd);w.u32(p.child); w.u32(p.childEnd);
        w.u32(p.vertices); w.u32(p.indices); w.u32(p.bytes);
        w.f32(p.error); w.vec(p.low); w.vec(p.high);
    }
    check(w.bytes.size()==tableBytes(m_meshes.size(),m_instances.size(),m_pages.size()),"record sizes");
    auto hash=checksum(w.bytes);
    std::memcpy(w.bytes.data()+40,&hash,8);
    return std::move(w.bytes);
}


FrontierGeometry FrontierGeometry::open(const fs::path& file) {
    Archive a;
    a.m_path=file;
    auto f=stream(file);
    const auto size=f.tellg();
    check(size>=std::streamoff(headerSize),"invalid file size");
    auto header=readBytes(f,0,headerSize);
    Reader h{header};
    check(h.u32()==magic,"bad magic");
    check(h.u32()==formatVersion,"unsupported geometry version, rebuild from the source");
    check(h.u32()==headerSize && h.u32()==48,"unsupported vertex format");
    a.m_source=h.u64();
    auto meshes=h.u32(),instances=h.u32(),pages=h.u32();
    a.m_materials=h.u32();
    auto hash=h.u64();
    a.m_bytes=h.u64();
    a.m_nodes=h.u32();
    check(h.u32()==0,"unsupported flags");
    const uint64_t length=tableBytes(meshes,instances,pages);
    check(a.m_bytes==uint64_t(size) && length<=a.m_bytes && length<=UINT32_MAX,"bad file or directory size");
    auto bytes=readBytes(f,0,length);
    std::fill_n(bytes.begin()+40,8,0);
    check(checksum(bytes)==hash,"directory checksum mismatch");
    Reader r{bytes,headerSize};
    a.m_meshes.resize(meshes);
    for(auto& m:a.m_meshes) {
        m.id=r.u64(); m.vertices=r.u32();m.indices=r.u32();m.begin=r.u32();m.end=r.u32();
        m.root=r.u32();m.firstInstance=r.u32();m.instanceCount=r.u32();m.flags=r.u32();
    }
    a.m_instances.resize(instances);
    for(auto& binding:a.m_instances) {
        binding.primitive=r.u32();binding.node=r.u32();binding.material=std::bit_cast<int32_t>(r.u32());
    }
    a.m_pages.resize(pages);
    for(auto& p:a.m_pages) {
        p.id=r.u64();p.offset=r.u64();p.checksum=r.u64();p.mesh=r.u32();p.level=r.u32();
        p.group=r.u32();p.groupEnd=r.u32();p.child=r.u32();p.childEnd=r.u32();
        p.vertices=r.u32();p.indices=r.u32();p.bytes=r.u32();p.error=r.f32();
        p.low=r.vec();p.high=r.vec();
    }
    a.validateDirectory();
    return a;
}

void FrontierGeometry::validateDirectory() const {
    check(!m_meshes.empty(),"empty directory");
    uint32_t next=0,nextInstance=0;
    std::vector<uint8_t> seen(m_instances.size());
    for(size_t i=0;i<m_meshes.size();++i) {
        const auto& m=m_meshes[i];
        check(m.id==i+1 && m.vertices && m.vertices<=UINT32_MAX/48 && m.indices && !(m.indices%3) && m.flags<=1 &&
              m.begin==next && m.begin<=m.root && m.root<m.end && m.end<=m_pages.size(),"mesh bounds");
        check(m.firstInstance==nextInstance && m.instanceCount<=m_instances.size()-nextInstance,
              "instance range");
        nextInstance+=m.instanceCount;
        next=m.end;
        for(uint32_t j=m.firstInstance;j<nextInstance;++j) {
            const auto& b=m_instances[j];
            check(b.primitive<seen.size() && !seen[b.primitive]++ && b.node<m_nodes &&
                  (b.material==-1 || uint32_t(b.material)<m_materials),"invalid instance binding");
        }
        uint64_t leafIndices=0;
        uint32_t childCursor=m.begin;
        for(uint32_t id=m.begin;id<m.end;) {
            auto& first=m_pages[id];
            check(first.group==id && first.groupEnd>id && first.groupEnd<=m.end &&
                  !(id<m.root && first.groupEnd>m.root),"split or empty group");
            if(first.leaf()) {
                check(first.child==0 && !first.childEnd && first.error==0 &&
                      first.groupEnd==id+1 && childCursor==m.begin,"invalid leaf");
                leafIndices+=first.indices;
            } else {
                check(first.level<=3 && !m.flags && first.child==childCursor && first.child<first.childEnd && first.childEnd<=id &&
                      m_pages[first.child].group==first.child &&
                      m_pages[first.childEnd-1].groupEnd==first.childEnd,"invalid dependency");
                childCursor=first.childEnd;
            }
            for(uint32_t j=id;j<first.groupEnd;++j) {
                const auto& p=m_pages[j];
                check(p.id==pageId(word(i),j-m.begin) && p.mesh==i && p.indices && p.indices<=maxIndices &&
                      !(p.indices%3) && p.vertices && p.vertices<=std::min(p.indices,m.vertices) &&
                      p.bytes>4 && p.bytes<=65536 && p.group==id && p.groupEnd==first.groupEnd &&
                      p.child==first.child && p.childEnd==first.childEnd && p.level==first.level &&
                      p.error==first.error && std::isfinite(p.error) && p.error>=0,"page metadata");
                for(int axis=0;axis<3;++axis)
                    check(std::isfinite(p.low[axis]) && std::isfinite(p.high[axis]) &&
                          p.low[axis]<=p.high[axis],"invalid page bounds");
                for(auto k=p.child;k<p.childEnd;++k) {
                    const auto& c=m_pages[k];
                    check(c.level+1==p.level && c.error<=p.error &&
                          glm::all(glm::lessThanEqual(p.low,c.low)) &&
                          glm::all(glm::greaterThanEqual(p.high,c.high)),"non-conservative hierarchy");
                }
            }
            id=first.groupEnd;
        }
        check(leafIndices==m.indices && childCursor==m.root,"incomplete root or leaf coverage");
    }
    check(next==m_pages.size() && nextInstance==m_instances.size(),"unreferenced directory records");
    uint64_t offset=tableBytes(m_meshes.size(),m_instances.size(),m_pages.size());
    for(bool pinned:{true,false})for(uint32_t i=0;i<m_pages.size();++i)if(residentRoot(i)==pinned) {
        check(m_pages[i].offset==offset,"invalid page offset");
        offset+=m_pages[i].bytes;
    }
    check(offset==m_bytes,"invalid total page size");
}


FrontierGeometry::Payload FrontierGeometry::read(std::istream& in,uint32_t id) const {
    const auto& p=m_pages.at(id);
    auto data=readBytes(in,p.offset,p.bytes);
    check(checksum(data)==p.checksum,"page checksum mismatch");
    uint32_t vs=Reader{data}.u32();
    check(vs && vs<data.size()-4,"invalid stream length");
    Payload out;
    out.vertices.resize(p.vertices);
    std::vector<uint32_t> ids(p.vertices+p.indices+(p.leaf()?p.indices/3:0));
    check(meshopt_decodeVertexBuffer(out.vertices.data(),p.vertices,48,data.data()+4,vs)==0,
          "vertex decoding failed");
    check(meshopt_decodeIndexSequence(ids.data(),ids.size(),4,data.data()+4+vs,data.size()-4-vs)==0,
          "index decoding failed");
    auto split=ids.begin()+p.vertices;
    out.source.assign(ids.begin(),split);
    out.indices.assign(split,split+p.indices);
    out.triangles.assign(split+p.indices,ids.end());
    auto& m=m_meshes[p.mesh];
    for(auto index:out.source)check(index<m.vertices,"invalid vertex reference");
    for(auto index:out.indices)check(index<p.vertices,"invalid local index");
    for(auto ordinal:out.triangles)check(ordinal<m.indices/3,"invalid face ID");
    for(auto& v:out.vertices) {
        for(float f:v)check(std::isfinite(f),"non-finite page attribute");
        for(int k=0;k<3;++k)check(v[k]>=p.low[k] && v[k]<=p.high[k],"vertex outside bounds");
    }
    return out;
}

FrontierGeometry::Payload FrontierGeometry::read(uint32_t id) const {
    auto in=stream(m_path);
    return read(in,id);
}

void FrontierGeometry::checkSource(const SceneAsset& asset) const {
    check(m_source==sourceHash(asset) && m_nodes==asset.nodes.size() && m_meshes.size()==asset.meshes.size() &&
          m_instances.size()==asset.primitives.size() && m_materials==asset.materials.size(),"wrong geometry source");
    for(size_t i=0;i<m_meshes.size();++i) {
        const auto& m=m_meshes[i];
        check(m.vertices==asset.meshes[i].vertexCount && m.indices==asset.meshes[i].indexCount,
              "source mesh mismatch");
        for(uint32_t k=m.firstInstance;k<m.firstInstance+m.instanceCount;++k) {
            const auto& b=m_instances[k];
            const auto& primitive=asset.primitives.at(b.primitive);
            check(primitive.meshIndex==i && primitive.nodeIndex==b.node && primitive.materialIndex==b.material,
                  "source instance mismatch");
        }
    }
}

void FrontierGeometry::verify() const {
    auto in=stream(m_path);
    for(auto& mesh:m_meshes) {
        std::vector<bool> faces(mesh.indices/3);
        MeshProof proof(mesh);
        for(uint32_t id=mesh.begin;id<mesh.end;++id) {
            auto payload=read(in,id);
            const auto& page=m_pages[id];
            proof.add(payload,page.leaf());
            if(id+1==page.groupEnd)
                check(page.error>=proof.bound(page,m_pages),"underestimated error");
            for(auto f:payload.triangles) {
                check(!faces[f],"duplicate source triangle");
                faces[f]=true;
            }
        }
        check(std::find(faces.begin(),faces.end(),false)==faces.end(),"missing source triangle");
    }
}

FrontierGeometry::Stats FrontierGeometry::stats() const {
    Stats result{};
    for(const auto& m:m_meshes)result.triangles+=m.indices/3;
    for(uint32_t i=0;i<m_pages.size();++i) {
        const auto& p=m_pages[i];
        result.levels=std::max(result.levels,p.level+1);
        result.encoded+=p.bytes;
        result.decoded+=p.payloadSize();
        if(residentRoot(i)) {
            ++result.roots;
            result.rootBytes+=p.bytes;
            result.rootTriangles+=p.indices/3;
        }
    }
    return result;
}
} // namespace demo::host
