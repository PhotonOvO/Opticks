#pragma once
#include "../scene/SceneAsset.h"

#include <array>
#include <filesystem>
#include <span>

namespace demo::host {

// The directory is immutable after open(). Indices into pages/groups belong to
// this archive, never to a transient buffer allocation or a visible-draw list.
class FrontierGeometry {
public:
    using Vertex = std::array<float,12>;
    static_assert(sizeof(Vertex)==48);
    static constexpr uint32_t formatVersion=2;
    static constexpr uint32_t maxIndices=124*3;
    struct Mesh {
        uint64_t id{};
        uint32_t vertices{},indices{},begin{},end{},root{};
        uint32_t firstInstance{},instanceCount{},flags{};
    };
    struct Instance {
        uint32_t primitive{},node{};
        int32_t material{};
    };
    struct Page {
        uint64_t id{},offset{},checksum{};
        uint32_t mesh{},level{},group{},groupEnd{},child{},childEnd{};
        uint32_t vertices{},indices{},bytes{};
        float error{};
        glm::vec3 low{},high{};
        bool leaf() const {return level==0;}
        uint64_t payloadSize() const {
            return 48ull*vertices+4ull*(vertices+indices+(leaf()?indices/3:0));
        }
    };
    struct Payload {
        std::vector<Vertex> vertices;
        // Source vertex IDs back deformation patches and exact full-detail
        // restoration. Indices remain local so a page can be uploaded alone.
        std::vector<uint32_t> source,indices,triangles;
    };
    struct Stats {
        uint64_t encoded{},decoded{},rootBytes{},triangles{},rootTriangles{};
        uint32_t roots{},levels{};
    };

    static FrontierGeometry build(const SceneAsset&,const std::filesystem::path&);
    static FrontierGeometry open(const std::filesystem::path&);
    void checkSource(const SceneAsset&) const;
    void verify() const;
    Payload read(uint32_t page) const;
    Stats stats() const;
    std::span<const Mesh> meshes() const {return m_meshes;}
    std::span<const Instance> instances() const {return m_instances;}
    std::span<const Page> pages() const {return m_pages;}
    bool residentRoot(uint32_t page) const {return page>=m_meshes.at(m_pages.at(page).mesh).root;}
    uint64_t sourceId() const {return m_source;}
private:
    std::filesystem::path m_path;
    uint64_t m_source{},m_bytes{};
    uint32_t m_materials{},m_nodes{};
    std::vector<Mesh> m_meshes;
    std::vector<Instance> m_instances;
    std::vector<Page> m_pages;
    void validateDirectory() const;
    std::vector<uint8_t> directory() const;
    Payload read(std::istream&,uint32_t) const;
};
} // namespace demo::host
