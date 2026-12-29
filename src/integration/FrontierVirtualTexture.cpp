#include "FrontierVirtualTexture.h"
#include "../scene/RgbaMip.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace demo::host {
namespace {
constexpr uint32_t maxExtent=16384;
uint32_t pack(uint32_t x,uint32_t y){return x|(y<<16);}
uint32_t divUp(uint32_t n,uint32_t d){return (n+d-1)/d;}
}

bool FrontierVirtualTexture::canPlace(const SceneAsset& asset) {
    // Fixed logical addresses can cover at most a 256 x 256 grid per
    // format. Larger sets can still use the compact translated atlas.
    std::array<uint64_t,2> total{},tails{};
    for(const auto& t:asset.textures) {
        if(!t.payloadSize || t.isKtx2 || std::max(t.width,t.height)<=tailSize)continue;
        auto k=uint32_t(t.format==SceneTextureFormat::rgba8Srgb);
        if(++tails[k]>256 || t.width>maxExtent || t.height>maxExtent)return false;
        ++total[k];
        for(auto w=t.width,h=t.height;std::max(w,h)>tailSize;w=std::max(1u,w/2),h=std::max(1u,h/2))
            total[k]+=divUp(w,62)*divUp(h,62);
    }
    return std::max(total[0],total[1])<=256*256;
}

void FrontierVirtualTexture::add(const SceneTexture& src,const uint8_t* input,uint32_t index) {
    const auto id=uint32_t(images.size());
    auto& image=images.emplace_back();
    image.texture=index;
    image.format=uint32_t(src.format==SceneTextureFormat::rgba8Srgb);
    auto& atlas=atlases[image.format];
    image.first=uint32_t(pages.size());
    image.pixels.assign(input,input+src.payloadSize);
    uint32_t w=src.width,h=src.height,mip=0;
    size_t offset=0;
    image.table.resize(header);
    image.table[0]=pack(w,h);
    image.table[3]=image.first|(sparse?0x80000000u:0u);
    // Shelf pack the <=32x32 levels into one pinned slot. The gutters
    // of each level wrap independently, including the final 1x1 level.
    uint32_t x=0,y=0,row=0;
    for(;;) {
        image.levels.push_back({w,h,uint32_t(pages.size()),offset});
        image.table[4+mip]=uint32_t(pages.size())-image.first+header;
        const bool tail=std::max(w,h)<=tailSize;
        for(uint32_t v=0;v<h;v+=tile)for(uint32_t u=0;u<w;u+=tile) {
            auto& page=pages.emplace_back(Page{id,mip,u,v,tail});
            if(tail) {
                if(x+w+2>pitch){x=0;y+=row;row=0;}
                if(y+h+2>pitch)throw std::logic_error("Invalid mip tail packing");
                page.address=page.slot=atlas.tails;
                page.tailX=x;page.tailY=y;
                x+=w+2;
                row=std::max(row,h+2);
                ++pinned;
            } else ++atlas.fine;
        }
        if(w==1 && h==1)break;
        const auto nw=std::max(1u,w/2),nh=std::max(1u,h/2);
        const auto pos=image.pixels.size();
        image.pixels.resize(pos+size_t(nw)*nh*4);
        filterRgbaMip(image.pixels.data()+offset,w,h,image.pixels.data()+pos,nw,nh,image.format!=0);
        w=nw;h=nh;offset=pos;
        ++mip;
    }
    ++atlas.tails;
    image.end=uint32_t(pages.size());
    image.table.resize(divUp(image.end-image.first+header,tableWidth)*tableWidth);
    logical+=image.pixels.size();
    tableBytes+=image.table.size()*4;
}

// Cutout visibility must not change with the streaming color LOD. Encode
// the existing 8-bit mip chain losslessly, using a small palette per mip
// where possible. Store it with the table so shadows never need to fault in
// off-screen color pages just to test coverage.
void FrontierVirtualTexture::addCoverage(Image& image) {
    ++masks;
    const uint64_t fixed=direct+tableBytes+slotBytes*images.size();
    const size_t maxWords=tableWidth*maxExtent;
    const size_t base=image.table.size();
    std::vector<uint32_t> words(5*image.levels.size());
    for(size_t m=0;m<image.levels.size();++m) {
        const auto& level=image.levels[m];
        auto* pixel=image.pixels.data()+level.offset;
        const uint32_t size=level.width*level.height;
        if(base+words.size()+divUp(size,32)>maxWords)return;
        std::array<uint32_t,256> palette;
        palette.fill(UINT32_MAX);
        uint32_t colors=0;
        for(uint32_t i=0;i<size && colors<=16;++i) {
            auto value=pixel[i*4+3];
            if(palette[value]==UINT32_MAX)palette[value]=colors++;
        }
        const auto bits=colors<=2?1u:colors<=4?2u:colors<=16?4u:8u;
        auto data=words.size();
        auto length=divUp(size,32/bits);
        if(base+data+length>maxWords || (budget && fixed+(data+length)*4>budget))return;
        words.resize(data+length);
        words[5*m]=(uint32_t(base+data)<<4)|bits;
        if(bits<8) {
            for(uint32_t i=0;i<palette.size();++i) {
                auto k=palette[i];
                if(k!=UINT32_MAX)words[5*m+1+k/4]|=i<<((k%4)*8);
            }
        }
        for(uint32_t i=0;i<size;++i) {
            uint32_t value=pixel[i*4+3];
            uint32_t ordinal=bits==8?value:palette[value];
            words[data+i/(32/bits)]|=ordinal<<((i*bits)%32);
        }
    }
    auto size=divUp(uint32_t(words.size()),tableWidth)*tableWidth;
    if(base+size>maxWords || (budget && fixed+size*4>budget))return;
    image.table[2]=uint32_t(base)<<10;
    image.table.insert(image.table.end(),words.begin(),words.end());
    image.table.resize(base+size);
    maskBytes+=size*4;
    tableBytes+=size*4;
    ++packedMasks;
}

void FrontierVirtualTexture::layout() {
    const uint32_t maxAxis=maxExtent/pitch;
    uint64_t fixed=direct+tableBytes+slotBytes*images.size();
    if(budget && fixed>budget)throw std::runtime_error("Virtual texture budget below tables and pinned mip tails");
    uint64_t free=budget?(budget-fixed)/slotBytes:UINT64_MAX;
    uint64_t total=atlases[0].fine+atlases[1].fine;
    uint64_t available=std::min(free,total);
    // A textured light is sampled by explicit proposals in addition to
    // BSDF hits. Include one trilinear pair in its demand estimate. Keep
    // the allocation proportional even when the budget is very tight.
    uint64_t weight=total+atlases[0].emitterSlots+atlases[1].emitterSlots;
    allocated=direct+tableBytes;
    for(auto& a:atlases) {
        if(!a.tails)continue;
        const auto demand=a.fine+a.emitterSlots;
        auto estimate=weight?available*demand/weight:0;
        weight-=demand;
        total-=a.fine;
        const auto lower=available>total?available-total:0;
        auto share=uint32_t(std::clamp<uint64_t>(estimate,lower,a.fine));
        available-=share;
        uint32_t target=a.tails+share;
        if(target>maxAxis*maxAxis)throw std::runtime_error("Virtual texture atlas exceeds device extent");
        a.pitch=pitch;
        a.placed=sparse;
        if(sparse) {
            // Every logical page has its own virtual tile. Until it becomes
            // resident its table entry is zero and the tile is left unmapped.
            uint32_t logicalTiles=a.tails+a.fine;
            a.columns=std::max(a.tails,uint32_t(std::ceil(std::sqrt(double(logicalTiles)))));
            a.rows=divUp(logicalTiles,a.columns);
            a.full=target==logicalTiles && (!budget || a.columns*a.rows<=free-available+a.tails);
            a.physical=a.full?a.columns*a.rows:target;
            a.capacity=target;
            if(budget)free-=a.physical-a.tails;
            allocated+=a.bytes();
            continue;
        }
        // Include unused cells in the last row in the physical budget.
        // Choose a near-square shape, reducing unpinned capacity if needed.
        auto width=uint32_t(std::ceil(std::sqrt(double(target))));
        uint32_t height=divUp(target,width);
        const auto limit=budget?free-available+a.tails:UINT64_MAX;
        if(width*height>limit) {
            uint32_t best=0;
            for(uint32_t i=1;i<=maxAxis;++i) {
                auto j=uint32_t(std::min<uint64_t>(maxAxis,limit/i));
                if(i*j>best || (i*j==best && (i+j)<(width+height))){best=i*j;width=i;height=j;}
            }
            if(best<a.tails)throw std::runtime_error("Virtual texture budget cannot fit pinned atlas");
        }
        a.columns=width;a.rows=height;
        a.capacity=std::min(target,width*height);
        a.physical=width*height;
        a.full=a.capacity==a.tails+a.fine;
        if(budget)free-=width*height-a.tails;
        allocated+=a.bytes();
    }
}

uint32_t FrontierVirtualTexture::origin(const Page& page,uint32_t slot) const {
    const auto& a=atlases[images[page.image].format];
    if(slot>=a.capacity)throw std::out_of_range("Virtual texture slot");
    auto address=a.placed?page.address:slot;
    return pack(address%a.columns*pitch+page.tailX+1,address/a.columns*pitch+page.tailY+1);
}

void FrontierVirtualTexture::extract(const Page& page,uint8_t* dest,uint32_t stride) const {
    const auto& image=images[page.image];
    auto& level=image.levels[page.mip];
    const uint8_t* src=image.pixels.data()+level.offset;
    uint32_t w=page.pinned?level.width:tile,h=page.pinned?level.height:tile;
    for(uint32_t y=0;y<h+2;++y) {
        auto sy=(page.y+y+level.height-1)%level.height;
        for(uint32_t x=0;x<w+2;++x) {
            auto sx=(page.x+x+level.width-1)%level.width;
            std::memcpy(dest+4*x,src+4*(size_t(sy)*level.width+sx),4);
        }
        dest+=stride;
    }
}

void FrontierVirtualTexture::prepare(SceneAsset& asset,uint64_t bytes,bool placed) {
    budget=bytes;
    sparse=placed;
    pitch=sparse?64:maxPitch;
    tile=pitch-2;
    slotBytes=pitch*pitch*4;
    roles.assign(asset.textures.size(),Role::ordinary);
    auto& source=asset.texturePayload;
    std::vector<uint8_t> payload;
    for(uint32_t i=0;i<asset.textures.size();++i) {
        auto& t=asset.textures[i];
        if(!t.payloadSize)continue;
        if(t.payloadOffset>source.size() || t.payloadSize>source.size()-t.payloadOffset)
            throw std::runtime_error("Virtual texture payload out of range");
        const auto* in=source.data()+t.payloadOffset;
        auto w=t.width,h=t.height;
        if(!t.isKtx2 && (!w || !h || w>maxExtent || h>maxExtent || t.payloadSize!=uint64_t(w)*h*4 ||
            (t.format!=SceneTextureFormat::rgba8Unorm && t.format!=SceneTextureFormat::rgba8Srgb)))
            throw std::runtime_error("Invalid virtual RGBA8 source");
        if(t.isKtx2 || std::max(w,h)<=tailSize) {
            // Small maps fit entirely in the tail. Keeping their native
            // texture avoids allocating an almost empty tile per swatch.
            t.payloadOffset=payload.size();
            payload.insert(payload.end(),in,in+t.payloadSize);
            direct+=t.payloadSize;
            if(!t.isKtx2)while(w>1 || h>1) {
                w=std::max(1u,w/2);h=std::max(1u,h/2);direct+=w*h*4;
            }
            continue;
        }
        add(t,in,i);
        roles[i]=Role::table;
    }
    for(auto& image:images) {
        if(std::any_of(asset.materials.begin(),asset.materials.end(),[&](const auto& m) {
            return m.alphaMode==1 && m.baseColorTexture==int(image.texture);
        }))addCoverage(image);
        if(std::any_of(asset.materials.begin(),asset.materials.end(),[&](const auto& m) {
            return m.emissiveTexture==int(image.texture) &&
                (m.emissiveFactor.x>0 || m.emissiveFactor.y>0 || m.emissiveFactor.z>0);
        })) {
            auto& a=atlases[image.format];
            auto fine=std::count_if(pages.begin()+image.first,pages.begin()+image.end,
                                    [](auto& p){return !p.pinned;});
            a.emitterSlots+=std::min<uint32_t>(uint32_t(fine),2u);
        }
    }
    layout();
    std::array<uint32_t,2> next{};
    for(uint32_t k=0;k<2;++k) {
        auto& a=atlases[k];
        if(!a.tails)continue;
        if(asset.textures.size()+2>=512)throw std::runtime_error("Not enough bindless slots for virtual atlases");
        a.texture=uint32_t(asset.textures.size());
        auto& t=asset.textures.emplace_back();
        t.width=a.initialWidth();t.height=a.initialHeight();
        t.format=k?SceneTextureFormat::rgba8Srgb:SceneTextureFormat::rgba8Unorm;
        t.payloadOffset=payload.size();
        t.payloadSize=uint64_t(t.width)*t.height*4;
        t.uri=k?"frontier/color":"frontier/data";
        payload.resize(payload.size()+t.payloadSize);
        roles.push_back(Role::atlas);
        next[k]=a.tails;
    }
    for(auto& image:images) {
        const auto& a=atlases[image.format];
        auto& atlas=asset.textures[a.texture];
        auto& t=asset.textures[image.texture];
        image.table[1]=pack(a.width(),a.height());
        image.table[2]|=a.texture-image.texture;
        for(uint32_t id=image.first;id<image.end;++id) {
            auto& page=pages[id];
            if(!page.pinned) {
                page.address=next[image.format]++;
                if(!a.full)continue;
                page.slot=page.address;
            }
            auto xy=origin(page,page.slot);
            image.table[header+id-image.first]=xy;
            auto pos=uint64_t((xy>>16)-1)*atlas.width+(xy&65535)-1;
            extract(page,payload.data()+atlas.payloadOffset+pos*4,4*atlas.width);
        }
        t.width=tableWidth;t.height=uint32_t(image.table.size())/tableWidth;
        t.format=SceneTextureFormat::rgba8Unorm;
        t.mipLevels=1;
        t.payloadOffset=payload.size();t.payloadSize=image.table.size()*4;
        auto* raw=reinterpret_cast<const uint8_t*>(image.table.data());
        payload.insert(payload.end(),raw,raw+t.payloadSize);
    }
    asset.texturePayload=std::move(payload);
}

void FrontierVirtualTexture::apply(SceneUploadPlan& plan) const {
    plan.textureRoles=roles;
    plan.placements.clear();
    if(sparse) {
        plan.placements.resize(roles.size());
        for(auto& a:atlases)if(a.tails)
            plan.placements.at(a.texture)={a.width(),a.height(),a.physical};
    }
}

nlohmann::json FrontierVirtualTexture::metrics() const {
    nlohmann::json pools=nlohmann::json::array();
    for(auto& a:atlases)pools.push_back({{"slots",a.capacity},{"emitter_slots",a.emitterSlots},{"fine",a.fine},{"tails",a.tails},
                                         {"extent",{a.width(),a.height()}},{"bytes",a.bytes()},
                                         {"virtual_bytes",uint64_t(a.width())*a.height()*4},
                                         {"initial_bytes",uint64_t(a.initialWidth())*a.initialHeight()*4}});
    uint32_t live=0;
    for(auto& p:pages)live+=p.slot!=UINT32_MAX;
    return {{"path",sparse?"sparse":"atlas"},{"pitch",pitch},{"tile",tile},
            {"mask_bytes",maskBytes},{"masks",masks},{"packed_masks",packedMasks},
            {"images",images.size()},{"pages",pages.size()},{"pinned",pinned},{"resident",live},
            {"logical",logical+direct},{"direct",direct},{"tables",tableBytes},{"budget",budget},
            {"allocated",allocated},{"atlases",pools}};
}
} // namespace demo::host
