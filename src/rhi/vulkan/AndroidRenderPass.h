#pragma once
#if defined(__ANDROID__)
#include "internal/VulkanCommon.h"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>
#include <mutex>

namespace demo::rhi::vulkan {
// Android Vulkan 1.1 uses compatible render passes instead of dynamic rendering.
struct AttachmentKey {
    VkFormat format{};
    VkImageLayout layout{};
    VkAttachmentLoadOp load{};
    VkAttachmentStoreOp store{};
    bool operator==(const AttachmentKey&) const = default;
};
struct PassKey {
    std::array<AttachmentKey,9> attachments{};
    uint32_t colors{};
    bool depth{},local{};
    bool operator==(const PassKey&) const = default;
    uint32_t count() const { return colors + uint32_t(depth); }
    VkRenderPass create(VkDevice device) const {
        std::array<VkAttachmentDescription,9> descriptions{};
        std::array<VkAttachmentReference,9> refs{};
        for (uint32_t i=0;i<count();++i) {
            const auto& a=attachments[i];
            descriptions[i]={0,a.format,VK_SAMPLE_COUNT_1_BIT,a.load,a.store,
                VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,a.layout,a.layout};
            refs[i]={i,a.layout};
        }
        const VkSubpassDescription sub{.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount=colors,.pColorAttachments=refs.data(),
            .pDepthStencilAttachment=depth?&refs[colors]:nullptr};
        std::array<VkSubpassDescription,2> stages{sub,{}};
        const VkAttachmentReference inputs[]={{0,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {1,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},{2,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {colors,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}};
        const uint32_t velocity = 3;
        const VkSubpassDependency dependency{0,1,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,VK_DEPENDENCY_BY_REGION_BIT};
        if(local) {
            if((colors!=4 && colors!=5) || !depth) throw std::invalid_argument("Invalid local attachments");
            stages[0].colorAttachmentCount=colors-1;
            if(colors==5) {
                stages[1].preserveAttachmentCount=1;
                stages[1].pPreserveAttachments=&velocity;
            }
            stages[1].pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
            stages[1].inputAttachmentCount=4;
            stages[1].pInputAttachments=inputs;
            stages[1].colorAttachmentCount=1;
            stages[1].pColorAttachments=&refs[colors-1];
        }
        const VkRenderPassCreateInfo info{.sType=VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .attachmentCount=count(),.pAttachments=descriptions.data(),.subpassCount=local?2u:1u,.pSubpasses=stages.data(),
            .dependencyCount=local?1u:0u,.pDependencies=local?&dependency:nullptr};
        VkRenderPass pass{};
        if(vkCreateRenderPass(device,&info,nullptr,&pass)!=VK_SUCCESS)
            throw std::runtime_error("Android render pass creation failed");
        return pass;
    }
};

class AndroidPassCache {
    struct Frame {
        VkRenderPass pass{};
        std::array<VkImageView,9> views{};
        uint32_t w{},h{};
        VkFramebuffer fb{};
        VkDescriptorPool pool{};
        VkDescriptorSet set{};
    };
    std::vector<std::pair<PassKey,VkRenderPass>> passes;
    std::vector<Frame> frames;
    std::mutex cacheMutex;
public:
    VkDevice device{};
    VkDescriptorSetLayout localLayout{};
    void initLocal() {
        VkDescriptorSetLayoutBinding slots[4]{};
        for(uint32_t i=0;i<4;++i)slots[i]={i,VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        VkDescriptorSetLayoutCreateInfo info{.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount=4,.pBindings=slots};
        if(vkCreateDescriptorSetLayout(device,&info,nullptr,&localLayout)!=VK_SUCCESS)
            throw std::runtime_error("Local input layout failed");
    }
    void bindInputs(Frame& frame, uint32_t depthIndex) {
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,4};
        const VkDescriptorPoolCreateInfo pool{.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets=1,.poolSizeCount=1,.pPoolSizes=&size};
        if(vkCreateDescriptorPool(device,&pool,nullptr,&frame.pool)!=VK_SUCCESS)
            throw std::runtime_error("Local input pool failed");
        VkDescriptorSetAllocateInfo alloc{.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool=frame.pool,.descriptorSetCount=1,.pSetLayouts=&localLayout};
        if(vkAllocateDescriptorSets(device,&alloc,&frame.set)!=VK_SUCCESS)
            throw std::runtime_error("Local input table failed");
        for(uint32_t i=0;i<4;++i){
            const VkDescriptorImageInfo image{VK_NULL_HANDLE,frame.views[i==3?depthIndex:i],
                i==3?VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            const VkWriteDescriptorSet write{.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=frame.set,
                .dstBinding=i,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,.pImageInfo=&image};
            vkUpdateDescriptorSets(device,1,&write,0,nullptr);
        }
    }
    VkDescriptorSet begin(VkCommandBuffer cmd,const PassKey& key,const VkRenderingInfo& render) {
        std::scoped_lock lock(cacheMutex);
        VkRenderPass pass{};
        for(const auto& pair:passes) if(pair.first==key){ pass=pair.second;break; }
        if(!pass) {
            pass=key.create(device);
            passes.emplace_back(key,pass);
        }
        Frame current{pass};
        current.w=render.renderArea.offset.x+render.renderArea.extent.width;
        current.h=render.renderArea.offset.y+render.renderArea.extent.height;
        std::array<VkClearValue,9> values{};
        for(uint32_t i=0;i<key.count();++i) {
            const auto& a=i<key.colors?render.pColorAttachments[i]:*render.pDepthAttachment;
            current.views[i]=a.imageView;
            values[i]=a.clearValue;
        }
        for(const auto& f:frames)
            if(f.pass==pass && f.w==current.w && f.h==current.h && f.views==current.views){current=f;break;}
        if(!current.fb) {
            const VkFramebufferCreateInfo info{.sType=VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                .renderPass=pass,.attachmentCount=key.count(),.pAttachments=current.views.data(),
                .width=current.w,.height=current.h,.layers=1};
            if(vkCreateFramebuffer(device,&info,nullptr,&current.fb)!=VK_SUCCESS)
                throw std::runtime_error("Android framebuffer creation failed");
            try {
                if(key.local)bindInputs(current, key.colors);
                frames.push_back(current);
            } catch(...) {
                if(current.pool)vkDestroyDescriptorPool(device,current.pool,nullptr);
                vkDestroyFramebuffer(device,current.fb,nullptr);
                throw;
            }
        }
        const VkRenderPassBeginInfo beginInfo{.sType=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass=pass,.framebuffer=current.fb,.renderArea=render.renderArea,
            .clearValueCount=key.count(),.pClearValues=values.data()};
        vkCmdBeginRenderPass(cmd,&beginInfo,VK_SUBPASS_CONTENTS_INLINE);
        return current.set;
    }
    // Called only when the last GPU use of the view has completed.
    void retire(VkImageView view) {
        std::scoped_lock lock(cacheMutex);
        std::erase_if(frames,[&](const Frame& f){
            if(std::find(f.views.begin(), f.views.end(),view)==f.views.end()) return false;
            if(f.pool)vkDestroyDescriptorPool(device,f.pool,nullptr);
            vkDestroyFramebuffer(device,f.fb,nullptr);
            return true;
        });
    }
    void shutdown() {
        for(auto& f:frames) {
            if(f.pool)vkDestroyDescriptorPool(device,f.pool,nullptr);
            vkDestroyFramebuffer(device,f.fb,nullptr);
        }
        if(localLayout)vkDestroyDescriptorSetLayout(device,localLayout,nullptr);
        localLayout={};
        frames.clear();
        for(auto& p:passes) vkDestroyRenderPass(device,p.second,nullptr);
        passes.clear();
    }
};
}
#endif
