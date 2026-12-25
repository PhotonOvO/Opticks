#include "src/render/features/Surface/TVB2Pass.h"
#include "src/rhi/metal/MetalDevice.h"
#include "src/rhi/RHICommandBuffer.h"
#include <bit>
#include <cstring>
#include <iostream>
#include <vector>

namespace
{
    using namespace demo;
    using namespace demo::rhi;
    using Tri = TVB2Triangle;
    constexpr uint32_t width = 65, height = 45, pixels = width*height;
    constexpr uint32_t limit = 128;
    constexpr uint32_t id = Tri::encode(1,0);
    static_assert(Tri::encode(0x3fffff,1023) == UINT32_MAX);

    Tri full(float z, uint32_t key)
    {
        return {{-1,1,z,1},{3,1,z,1},{-1,-3,z,1},key};
    }

    uint64_t pack(float z, uint32_t key)
    {
        return uint64_t(std::bit_cast<uint32_t>(z)) << 32 | key;
    }

    void run()
    {
        for (auto [cluster,local] : {std::pair{0u,1u},{1u,1024u},{0x400000u,0u}})
        {
            try { (void)Tri::encode(cluster,local); }
            catch (const std::out_of_range&) { continue; }
            throw std::runtime_error("Invalid ID accepted");
        }
        metal::MetalDevice device;
        device.init({.enableValidationLayers = true, .enablePresentation = false});
        std::cout << device.getDeviceName() << std::endl;
        auto* queue = device.getQueue(QueueClass::graphics);
        auto allocator = device.createCommandAllocator(QueueClass::graphics);
        auto cmd = allocator->createCommandBuffer();
        TVB2Pass pass(device, {width,height}, limit, 1);
        auto input = device.createBuffer({sizeof(Tri)*limit,
            BufferUsageFlags::storage | BufferUsageFlags::shaderDeviceAddress, MemoryUsage::cpuToGpu,true});
        auto output = device.createBuffer({pixels*8+24,BufferUsageFlags::transferDst,MemoryUsage::gpuToCpu});
        auto check = [&](const char* label, const std::vector<Tri>& tris, uint32_t binCount, auto expected, uint32_t activeColumns = 3,
                         std::span<const TVB2Draw> draws = {})
        {
            if (!tris.empty())
            {
                std::memcpy(device.mapBuffer(input),tris.data(),tris.size()*sizeof(Tri));
                device.unmapBuffer(input);
            }
            cmd->begin(*allocator);
            if (draws.empty()) pass.record(*cmd,input,uint32_t(tris.size()));
            else pass.recordIndexed(*cmd,draws);
            cmd->barrier(StageFlags::compute,StageFlags::transfer,HazardFlags::bufferWrites);
            auto* copy = cmd->beginComputePass();
            copy->copyBuffer(pass.visibility(),0,output,0,pixels*8);
            copy->copyBuffer(pass.binCounts(),0,output,pixels*8,24);
            cmd->endEncoding();
            cmd->end();
            CommandBuffer* batch[] = {cmd.get()};
            auto token = queue->submit({.commandBuffers=batch});
            queue->wait(token);
            auto* data = static_cast<const uint64_t*>(device.mapBuffer(output));
            if (!data) throw std::runtime_error("Readback failed");
            for (uint32_t i=0;i<pixels;++i)
            {
                auto value = expected(i%width,i/width);
                if (data[i] != value)
                {
                    std::cerr << label << " pixel " << i << " expected " << std::hex << value
                              << " got " << data[i] << std::endl;
                    throw std::runtime_error("Visibility mismatch");
                }
            }
            auto* counts = reinterpret_cast<const uint32_t*>(data+pixels);
            for (int i=0;i<6;++i)
                if (counts[i] != (uint32_t(i%3) < activeColumns ? binCount : 0)) throw std::runtime_error(std::string(label)+" bin count mismatch");
            device.unmapBuffer(output);
            allocator->reset(token);
            std::cout << label << " passed\n";
        };
        check("far plane",{full(0,id)},1,[](auto,auto){ return pack(0,id); });
        check("overflow",{full(.25f,id+3),full(.5f,id+2),full(.5f,id+1)},3,
              [](auto,auto){ return pack(.5f,id+2); });
        check("clear",{},0,[](auto,auto){ return 0ull; });
        std::vector<Tri> tris{full(.25f,id)};
        for (uint32_t i=1;i<=64;++i)
            tris.push_back({{-1,1,.75f,1},{-.5f,1,.75f,1},{-1,.5f,.75f,1},id+i});
        check("small atomic contention",tris,1,[](unsigned x,unsigned y){
            return (x+.5)/width+(y+.5)/height < .25 ? pack(.75f,id+64) : pack(.25f,id);
        });
        check("shared diagonal",{
            {{-1,1,.5f,1},{1,1,.5f,1},{1,-1,.5f,1},id},
            {{-1,1,.5f,1},{-1,-1,.5f,1},{1,-1,.5f,1},id+1}},2,
            [](unsigned x,unsigned y){
                return pack(.5f,id+((2*y+1)*width > (2*x+1)*height));
            });
        auto clipped = full(.5f,id);
        clipped.b[2] = 2.5f;
        check("near plane",{clipped,full(-1,id),full(2,id)},1,[](unsigned x,unsigned){
            return x < width/2 ? pack(.5f+(x+.5f)/width,id) : 0ull;
        },2);
        // Exercise nonzero byte offsets, the 48-byte MeshPool stride and two
        // instances sharing the same geometry with different transforms.
        MeshRecord mesh{};
        mesh.vertexBuffer = mesh.indexBuffer = input;
        mesh.vertexCount = mesh.indexCount = 3;
        mesh.vertexBufferOffset = 48;
        mesh.indexBufferOffset = 204;
        auto* bytes = static_cast<std::byte*>(device.mapBuffer(input));
        const float vertices[][3] = {{-1,1,.25f},{3,1,.25f},{-1,-3,.25f}};
        const uint32_t indices[] = {2,1,0};
        for (size_t i=0;i<3;++i)
            std::memcpy(bytes+48+i*48,vertices[i],12);
        std::memcpy(bytes+204,indices,sizeof(indices));
        device.unmapBuffer(input);
        TVB2Draw draws[] = {{&mesh,glm::mat4(1.f)},{&mesh,glm::mat4(1.f)}};
        draws[1].clipFromLocal[3][2] = .5f;
        check("indexed instances",{},2,[](auto,auto){return pack(.75f,id+1);},3,draws);
        device.destroyBuffer(input);
        device.destroyBuffer(output);
    }
}

int main()
{
    try { run(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
