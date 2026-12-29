#pragma once
#include "../render/gpu_scene/SceneUploadPlan.h"
#include <json.hpp>

namespace demo::host {

// A logical texture keeps its original bindless slot, now an unfiltered
// RGBA8 table. Color and data share physical tiles only within a format.
// All dimensions, including the non-square mip tail, are in source texels.
class FrontierVirtualTexture {
    friend class FrontierTextureStream;
public:
    static constexpr uint32_t header=20,tableWidth=64,maxPitch=66,tailSize=32;
    static bool canPlace(const SceneAsset&);
    struct Level {
        uint32_t width,height,first;
        size_t offset;
    };
    struct Image {
        uint32_t texture{},format{},first{},end{};
        std::vector<Level> levels;
        std::vector<uint8_t> pixels;
        std::vector<uint32_t> table;
    };
    struct Page {
        uint32_t image,mip,x,y;
        bool pinned;
        uint32_t slot{UINT32_MAX},tailX{},tailY{},address{};
    };
    struct Atlas {
        uint32_t texture{},columns{},rows{},fine{},tails{},capacity{};
        uint32_t pitch{},physical{},emitterSlots{};
        bool placed{},full{};
        uint64_t bytes() const {return uint64_t(physical)*pitch*pitch*4;}
        uint32_t width() const {return columns*pitch;}
        uint32_t height() const {return rows*pitch;}
        uint32_t initialWidth() const {return placed && !full?tails*pitch:width();}
        uint32_t initialHeight() const {return placed && !full?pitch:height();}
        uint32_t address(const Page& p) const {return placed?p.address:p.slot;}
    };
    void prepare(SceneAsset&,uint64_t bytes,bool placed=false);
    void apply(SceneUploadPlan&) const;
    nlohmann::json metrics() const;
    bool enabled() const {return !images.empty();}

private:
    using Role=SceneUploadPlan::Role;
    std::vector<Role> roles;
    std::vector<Image> images;
    std::vector<Page> pages;
    std::array<Atlas,2> atlases{};
    bool sparse{};
    uint32_t tile{},pitch{};
    uint64_t slotBytes{},maskBytes{};
    uint32_t masks{},packedMasks{};
    uint64_t budget{},logical{},tableBytes{},pinned{},direct{},allocated{};
    void add(const SceneTexture&,const uint8_t*,uint32_t);
    void addCoverage(Image&);
    void layout();
    uint32_t origin(const Page&,uint32_t slot) const;
    void extract(const Page&,uint8_t* dest,uint32_t stride) const;
};
} // namespace demo::host
