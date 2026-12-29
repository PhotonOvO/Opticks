#pragma once

#include "../../rhi/RHIAccelerationStructure.h"
#include "../../rhi/RHICommandBuffer.h"
#include "../../rhi/RHIDevice.h"
#include "../../rhi/RHIHandles.h"
#include "../../rhi/RHIResidency.h"
#include "MeshRecord.h"
#include "../renderer/RenderTypes.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <vector>
#include <utility>

namespace demo
{
	// Backend-agnostic hardware ray tracing Acceleration Structure manager.
	// Uses only portable rhi::Device + rhi::ComputeEncoder AS primitives:
	//   - Per-mesh BLAS build + compaction (saving ~40-55% UMA memory & traversal BW)
	//   - Per-scene TLAS build (preferFastTrace | allowUpdate) + in-place TLAS Refit
	//   - Explicit rhi::ResidencySet owning TLAS + all active BLASes + instance buffer
	class AccelerationStructureManager
	{
	public:
		AccelerationStructureManager() = default;
		~AccelerationStructureManager() = default;

		AccelerationStructureManager(const AccelerationStructureManager&) = delete;
		AccelerationStructureManager& operator=(const AccelerationStructureManager&) = delete;

		// Exchange an entire version, including native handles. No live
		// handle can be overwritten by ordinary copy/move assignment.
		void swap(AccelerationStructureManager& other) noexcept
		{
			AccelerationStructureManager tmp(std::move(*this));
			*this=std::move(other);
			other=std::move(tmp);
		}

		void shutdown(rhi::Device& device);

		// Caller retires previous readers. Each upload must complete before
		// returning because build scratch and compaction readback are reused.
		[[nodiscard]] uint64_t scratchBytes() const noexcept { return m_scratchBufferCapacity; }
		bool rebuildScene(
			rhi::Device& device,
			const std::function<void(std::function<void(rhi::CommandBuffer&)>)>& executeUpload,
			std::span<const SceneUploadResult::SceneDrawRecord> drawRecords,
			const std::function<const MeshRecord*(MeshHandle)>& meshLookup,
			rhi::BufferHandle sharedVertexArray,
			rhi::BufferHandle sharedIndexArray);

		// The caller holds leases on the referenced page BLASes, and
		// publishes this manager only after the producer completes.
		using Record = std::function<void(std::function<void(rhi::CommandBuffer&)>)>;
		uint64_t buildPageTLAS(rhi::Device&, const Record&,
		                       std::vector<rhi::AccelerationStructureHandle>,
		                       std::vector<rhi::RTInstanceDesc>, std::vector<rhi::RTTriangleGeometryDesc>);

		// Updates instance transforms in-place on the frame's command buffer without
		// rebuilding BLASes or stalling the CPU/GPU. Returns true if a refit was encoded.
		bool refitTLAS(
			rhi::Device& device,
			rhi::CommandBuffer& cmd,
			std::span<const glm::mat4> worldTransforms);

		struct TransformPatch { uint32_t instance; glm::mat4 world; bool verticesChanged{}; };
		// The caller must establish completion of previous readers before mapping.
		bool refitChanged(rhi::Device& device, rhi::CommandBuffer& cmd,
		                  std::span<const TransformPatch> changes);
		[[nodiscard]] uint32_t instanceForDraw(uint32_t draw) const noexcept
		{ return draw < m_instanceByDraw.size() ? m_instanceByDraw[draw] : UINT32_MAX; }

        [[nodiscard]] std::span<const rhi::RTInstanceDesc> instances() const noexcept { return m_instances; }
		void bindResidency(rhi::CommandBuffer& cmd) const;

		[[nodiscard]] bool isValid() const noexcept { return !m_tlas.isNull(); }
		[[nodiscard]] rhi::AccelerationStructureHandle getTLAS() const noexcept { return m_tlas; }
		[[nodiscard]] rhi::ResidencySetHandle getResidencySet() const noexcept { return m_residencySet; }
		[[nodiscard]] uint32_t getBlasCount() const noexcept { return static_cast<uint32_t>(m_blases.size()); }
		[[nodiscard]] uint32_t getInstanceCount() const noexcept { return static_cast<uint32_t>(m_instances.size()); }
		[[nodiscard]] std::span<const rhi::AccelerationStructureHandle> getBlases() const noexcept { return m_blases; }
		[[nodiscard]] uint64_t getTlasGpuId(const rhi::Device& device) const noexcept
		{
			return m_tlas.isNull() ? 0u : device.getAccelerationStructureGpuId(m_tlas);
		}

	private:
		AccelerationStructureManager(AccelerationStructureManager&&) noexcept = default;
		AccelerationStructureManager& operator=(AccelerationStructureManager&&) noexcept = default;
		bool m_borrowedBlases{};
		uint64_t buildTop(rhi::Device&, const Record&);
		void destroyAll(rhi::Device& device);
		void ensureScratchCapacity(rhi::Device& device, uint64_t requiredBytes);
		void rebuildResidencySet(rhi::Device& device);

		std::vector<rhi::AccelerationStructureHandle> m_blases;
		rhi::AccelerationStructureHandle m_tlas{};
		rhi::BufferHandle m_instanceBuffer{};
		uint64_t m_instanceBufferCapacity{0};
		rhi::BufferHandle m_scratchBuffer{};
		uint64_t m_scratchBufferCapacity{0};
		rhi::ResidencySetHandle m_residencySet{};
		void encodeRefit(rhi::CommandBuffer& cmd);
		std::vector<uint32_t> m_instanceByDraw;
		std::vector<rhi::RTInstanceDesc> m_instances;
        std::vector<rhi::RTTriangleGeometryDesc> m_dynamicGeometry;
		uint64_t m_tlasUpdateScratchBytes{0};
	};
} // namespace demo
