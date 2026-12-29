#pragma once

#include "../../gpu_scene/GPUMeshletBuffer.h"
#include "../../gpu_scene/MeshPool.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "../../pipelines/RendererPipelines.h"
#include "CullingPass.h"
#include <memory>
#include <vector>

namespace demo
{
	struct GeometryFeature
	{
        void setVisibilityInputs(const VisibilityFrameData& frame) { gpuCullingPass->setFrameInputs(&frame); }

		void createPasses()
		{
			gpuCullingPass = std::make_unique<CullingPass>();
		}

		PipelineResources pipelines;
		MeshPool sceneMeshPool{};
		GPUMeshletBuffer meshletBuffer;
        FrontierPageDraws streamed;
		void markMeshletMetadataForFullRewrite() noexcept
		{
			meshletUploadDirty = true;
			meshletMetadataFullRewriteDirty = true;
		}

		std::vector<shaderio::Meshlet> meshletDataCpu;
		std::vector<uint32_t> meshletIndicesCpu;
		std::vector<shaderio::GPUCullObject> meshletCullObjectsCpu;
		uint64_t meshletSourceGeneration{0};
		bool enableExperimentalMeshletPath{false};
		bool meshletUploadDirty{false};
		bool meshletMetadataFullRewriteDirty{false};
		std::unique_ptr<CullingPass> gpuCullingPass;

		void scheduleCulling(PassExecutor& graph) const
		{
			graph.addPass(*gpuCullingPass);
		}

		bool uploadPendingMeshlets()
		{
			if (!enableExperimentalMeshletPath || !meshletUploadDirty)
			{
				return false;
			}

			const GPUMeshletBuffer::MetadataUploadMode metadataUploadMode =
				meshletMetadataFullRewriteDirty
					? GPUMeshletBuffer::MetadataUploadMode::forceFullRewrite
					: GPUMeshletBuffer::MetadataUploadMode::incremental;
			meshletBuffer.uploadMeshlets(
				meshletDataCpu, meshletIndicesCpu, meshletCullObjectsCpu, metadataUploadMode);
			meshletUploadDirty = false;
			meshletMetadataFullRewriteDirty = false;
			return true;
		}

		void buildCulling(rhi::Device& device, rhi::ArgumentLayoutHandle layout)
		{
			buildVisibilityPipeline(device, layout, pipelines);
		}

		void releasePasses()
		{
			gpuCullingPass.reset();
		}
	};
}
