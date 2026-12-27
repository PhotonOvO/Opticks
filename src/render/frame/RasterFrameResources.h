#pragma once
#include "../resources/ArgumentTableOwner.h"
#include "../renderer/RenderTypes.h"
#include "../draw/VisibilityTypes.h"
#include "FrameContext.h"
#include <array>
#include <vector>

namespace demo
{
	struct PerFrameResources
	{
		rhi::CommandBuffer* activeCommandBuffer{nullptr};

		struct FrameUserData
		{
			// Scene dynamic bind group (ArgumentSlot::drawDynamic). Shared with the
			// culling dispatch; owned by the scene binding layer, not by visibility.
			rhi::ArgumentTableHandle sceneArgumentTable{};
			// A301: culling outputs, their staging copies and RHI mirrors. One owned
			// bundle so the follow-up ownership tasks move a single member.
			VisibilityFrameResources visibility{};
			rhi::ArgumentTableHandle cameraArgumentTable{};
			rhi::ArgumentTableHandle drawArgumentTable{};
			rhi::ArgumentTableHandle mdiDrawArgumentTable{};
			rhi::ArgumentTableHandle gbufferMdiDrawArgumentTable{};
			rhi::ArgumentTableHandle depthMdiDrawArgumentTable{};
			std::array<rhi::ArgumentTableHandle, shaderio::LCascadeCount> csmShadowMdiDrawArgumentTables{};
			rhi::BufferHandle lightingBuffer{};
			rhi::BufferHandle skinningBuffer{};
			rhi::BufferHandle lightCullingBuffer{};
			rhi::BufferHandle gpuCullingObjectBuffer{};
			rhi::BufferHandle gpuCullingUniformBuffer{};
			rhi::GpuPtr externalGPUCullingObjectBufferAddress{};
			bool useExternalGPUCullingObjectBuffer{false};
			bool useExternalGPUCullingMeshletData{false};
			const SceneUploadResult* gpuCullingSourceModel{nullptr};
			uint32_t gpuCullingObjectCount{0};
			uint32_t gpuCullingMeshCapacity{0};
			std::vector<shaderio::GPUCullObject> gpuCullingScratchObjects;
			rhi::BufferHandle shadowCullingObjectBuffer{};
			rhi::BufferHandle shadowCullingIndirectBuffer{};
			rhi::BufferHandle shadowCullingDrawDataBuffer{};
			rhi::BufferHandle mdiDrawDataBuffer{};
			rhi::BufferHandle gbufferMdiDrawDataBuffer{};
			rhi::BufferHandle depthMdiDrawDataBuffer{};
			rhi::BufferHandle persistentIndirectStreamBuffer{};
			// Stable RHI handles mirroring the per-frame native buffers above (Option B:
			// allocated once, rebound to the native buffer on each realloc). Consumed by
			// RenderEncoder-based passes via getXxxBufferRHIHandle().
			// Wave 9 (gpuCulling step 2): stable RHI handles mirroring the remaining native
			// culling buffers (binding 0/2/3/6 owned here, 7/8 the external variants). Rebound
			// on realloc / per-frame external swap; consumed by step 3's updateArgumentTable.
			rhi::BufferHandle gpuCullingObjectBufferRHI{};
			rhi::BufferHandle gpuCullingUniformBufferRHI{};
			rhi::BufferHandle externalGPUCullingObjectBufferRHI{};
			rhi::BufferHandle externalGPUCullingMeshletBufferRHI{};
			rhi::BufferHandle externalGPUCullingSceneObjectBufferRHI{};
			rhi::BufferHandle shadowCullingObjectBufferRHI{};
			rhi::BufferHandle shadowCullingIndirectBufferRHI{};
			rhi::BufferHandle persistentIndirectStreamBufferRHI{};
			// Wave 8: stable RHI handles mirroring the per-frame UBO/SSBO buffers consumed by
			// camera/draw/scene/mdi bind groups (Option B rebind on realloc). The transient
			// allocator buffer is registered once and remains stable after init.
			rhi::BufferHandle transientBufferRHI{};
			rhi::BufferHandle lightingBufferRHI{};
			rhi::BufferHandle lightCullingBufferRHI{};
			rhi::BufferHandle mdiDrawDataBufferRHI{};
			rhi::BufferHandle gbufferMdiDrawDataBufferRHI{};
			rhi::BufferHandle depthMdiDrawDataBufferRHI{};
			rhi::BufferHandle shadowCullingDrawDataBufferRHI{};
			uint32_t shadowCullingMeshCapacity{0};
			// Per-slot copies survive until either the source or the allocation changes.
			struct ShadowUpload
			{
				uint64_t version{};
				const ShadowPackedMesh* meshes{};
				const MeshHandle* handles{};
				uint32_t count{};
				uint32_t handleCount{};
				rhi::BufferHandle vertices{}, indices{};
				bool operator==(const ShadowUpload&) const = default;
			} shadowUpload{};
			uint32_t mdiDrawCapacity{0};
			uint32_t gbufferMdiDrawCapacity{0};
			uint32_t depthMdiDrawCapacity{0};
			uint32_t persistentIndirectStreamCapacity{0};
			std::vector<shaderio::ShadowCullObject> shadowCullingScratchObjects;
			std::vector<shaderio::DrawUniforms> shadowCullingScratchDrawData;
			// Argument tables created via createTemporaryArgumentTable during this frame index's
			// recording. Recycled (destroyed) the next time this frame index comes around,
			// after its fence has been waited on, so the descriptor sets are safely idle.
			ArgumentTableOwner temporaryBindings;
		};

		std::vector<FrameUserData> frameUserData;
		uint64_t frameCounter{1};
	};

	struct FrameRecordingStats
	{
		uint32_t slot{};
		uint64_t frameNumber{};
		uint32_t cullInputs{};
		uint32_t gbufferDirectDraws{};
		uint32_t gbufferIndirectLimit{};
	};

	// Frame slots, GPU-driven outputs and their submission evidence have one owner.
	struct RasterFrameResources final
	{
		GPUCullingReadbackState m_visibilityResources{};
		ArgumentTableOwner m_cullingBindings;
		ArgumentTableOwner m_rasterBindings;
		PerFrameResources m_perFrame;
		std::vector<rhi::SubmissionToken> m_frameSlotSubmissions;
		FrameRecordingStats m_recordingStats{};
		rhi::SubmissionToken m_recordingStatsToken{};
		const shaderio::GPUCullObject* m_externalGPUCullingOverlayObjects{nullptr};
		uint32_t m_externalGPUCullingOverlayObjectCount{0};
	};
}
