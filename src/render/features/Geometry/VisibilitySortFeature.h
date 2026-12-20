#pragma once

#include "../../resources/ArgumentTableOwner.h"
#include "VisibilitySortPass.h"
#include "../../graph/PassExecutor.h"
#include <array>
#include <memory>
#include <vector>

namespace demo
{
	class FrameSubmission;
	class RasterDeviceState;
	struct VisibilitySortInputs
	{
		FrameSubmission& submission;
		RasterDeviceState& state;
	};
	struct VisibilitySortFeature
	{
		void schedule(PassExecutor& graph) const
		{
			if (m_visibilitySortPass) graph.addPass(*m_visibilitySortPass);
		}

		void createPasses()
		{
			m_visibilitySortPass = std::make_unique<VisibilitySortPass>();
		}

		void bind(uint32_t frameIndex)
		{
			if (m_visibilitySortPass) m_visibilitySortPass->setBindings(getVisibilitySortDispatch(frameIndex));
		}

		void ensureVisibilitySortCapacity(VisibilitySortInputs, uint32_t, uint32_t);
		void updateVisibilitySortArgumentTable(VisibilitySortInputs, uint32_t);
		void updateVisibilitySortKeygenArgumentTable(VisibilitySortInputs, uint32_t, rhi::BufferHandle);
		void prepareVisibilitySortInputs(VisibilitySortInputs, uint32_t, uint32_t, rhi::BufferHandle);

		struct VisibilitySortFrameResources
		{
			rhi::BufferHandle uploadKeyBuffer{}; // owned, cpuToGpu (persistently mapped)
			rhi::BufferHandle uploadValueBuffer{};
			rhi::BufferHandle keyBuffer{}; // owned, gpuOnly
			rhi::BufferHandle valueBuffer{};
			void* uploadKeyMapped{nullptr};
			void* uploadValueMapped{nullptr};
			rhi::ArgumentTableHandle argumentTable{}; // owned RHI ArgumentTable
			// GPU transparent key generation: keys/values (read-write) + GPUSceneObject buffer.
			rhi::ArgumentTableHandle keygenArgumentTable{}; // owned RHI ArgumentTable
			rhi::BufferHandle boundKeygenKeyBuffer{};
			rhi::BufferHandle boundKeygenValueBuffer{};
			rhi::BufferHandle boundKeygenSceneObjectBuffer{};
			glm::vec3 keygenCameraPosition{0.0f};
			uint32_t keygenSceneObjectCount{0};
			uint32_t capacity{0};
			uint32_t activeElementCount{0};
			uint32_t paddedElementCount{0};
		};

		struct TransparentVisibilityFrameResources
		{
			std::array<rhi::BufferHandle, 2> prefixBuffers{}; // owned, gpuOnly
			std::array<rhi::ArgumentTableHandle, 2> argumentTables{};
			std::array<rhi::BufferHandle, 2> sourceIndirectBufferHandles{};
			std::array<rhi::BufferHandle, 2> targetIndirectBufferHandles{};
			std::array<rhi::BufferHandle, 2> boundSortKeyHandles{};
			std::array<rhi::BufferHandle, 2> boundSortValueHandles{};
			std::array<rhi::BufferHandle, 2> boundSourceIndirectHandles{};
			std::array<rhi::BufferHandle, 2> boundTargetIndirectHandles{};
			std::array<rhi::BufferHandle, 2> boundPrefixAHandles{};
			std::array<rhi::BufferHandle, 2> boundPrefixBHandles{};
			uint32_t prefixCapacity{0};
			// Set after a final patch dispatch has read the ping-pong prefix data.
			// The next patch category in the same command buffer must consume the
			// explicit compute-read -> compute-write reuse barrier before mode 0
			// overwrites prefix buffer A.
			bool prefixReuseBarrierPending{false};
		};

		ArgumentTableOwner m_sortBindings;
		ArgumentTableOwner m_patchBindings;
		std::vector<uint32_t> m_visibilitySortInputObjects;
		// GPUSceneObject index per transparent sort input; the GPU keygen derives the key.
		std::vector<uint32_t> m_visibilitySortInputSceneObjects;
		glm::vec3 m_visibilitySortCameraPosition{0.0f};
		// Static portion of the visibility sort input, rebuilt only when the scene
		// topology version changes. Owned here because the GPU-driven visibility
		// diagnostic and the sort both consume it.
		std::vector<uint32_t> m_cachedStaticVisibilitySortObjects;
		std::vector<uint32_t> m_cachedStaticVisibilitySortKeys;
		uint64_t m_cachedStaticVisibilitySortTopologyVersion{0};
		rhi::ArgumentLayoutHandle m_visibilitySortArgumentLayout{};
		PipelineHandle m_visibilitySortPipelineHandle{};
		rhi::ArgumentLayoutHandle m_visibilitySortKeygenArgumentLayout{};
		PipelineHandle m_visibilitySortKeygenPipelineHandle{};
		std::vector<VisibilitySortFrameResources> m_visibilitySortFrames;
		PipelineHandle m_transparentVisibilityPatchPipelineHandle{};
		rhi::ArgumentLayoutHandle m_transparentVisibilityPatchArgumentLayout{};
		std::vector<TransparentVisibilityFrameResources> m_transparentVisibilityPatchFrames;
		std::unique_ptr<VisibilitySortPass> m_visibilitySortPass;

		void initVisibilitySortResources(rhi::Device& device, uint32_t frameCount);
		void initTransparentVisibilityPatchResources(rhi::Device& device, uint32_t frameCount);
		void shutdownVisibilitySortResources(rhi::Device& device);
		void shutdownTransparentVisibilityPatchResources(rhi::Device& device);

		[[nodiscard]] VisibilitySortDispatch getVisibilitySortDispatch(uint32_t frameIndex) const
		{
			VisibilitySortDispatch info{};
			if (frameIndex >= m_visibilitySortFrames.size())
			{
				return info;
			}
			const VisibilitySortFrameResources& f = m_visibilitySortFrames[frameIndex];
			info.pipelineHandle = m_visibilitySortPipelineHandle;
			info.argumentTable = f.argumentTable;
			info.uploadKeyBufferHandle = f.uploadKeyBuffer;
			info.uploadValueBufferHandle = f.uploadValueBuffer;
			info.keyBufferHandle = f.keyBuffer;
			info.valueBufferHandle = f.valueBuffer;
			info.paddedElementCount = f.paddedElementCount;
			info.keygenPipelineHandle = m_visibilitySortKeygenPipelineHandle;
			info.keygenArgumentTable = f.keygenArgumentTable;
			info.keygenPushConstants = VisibilitySortKeygenPushConstants{
				.cameraPosition = glm::vec4(f.keygenCameraPosition, 0.0f),
				.activeCount = f.activeElementCount,
				.paddedCount = f.paddedElementCount,
				.sceneObjectCount = f.keygenSceneObjectCount,
			};
			const bool copyBuffersValid =
				!f.uploadKeyBuffer.isNull() && !f.uploadValueBuffer.isNull()
				&& !f.keyBuffer.isNull() && !f.valueBuffer.isNull();
			const bool bitonicDispatchReady =
				f.paddedElementCount <= 1u
				|| (!m_visibilitySortPipelineHandle.isNull() && !f.argumentTable.isNull());
			// Transparent sort keys are always produced on the GPU, so the keygen
			// dispatch is required even for a single element.
			const bool keygenDispatchReady =
				!m_visibilitySortKeygenPipelineHandle.isNull() && !f.keygenArgumentTable.isNull()
				&& !f.boundKeygenSceneObjectBuffer.isNull();
			info.valid =
				f.paddedElementCount > 0u && copyBuffersValid && bitonicDispatchReady && keygenDispatchReady;
			return info;
		}
	};
}
