#include "ShadowAtlasPass.h"
#include "../../pipelines/RTPipeline.h"
#include "../../raytracing/RTSubstituteCounters.h"

#include "../../resources/ArgumentTables.h"
#include "CSMShadowResources.h"
#include "../../graph/PassBindings.h"
#include "../../renderer/RenderTypes.h"
#include "../../../../shaders/shader_io.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace demo
{
	ShadowAtlasPass::ShadowAtlasPass(Bindings bindings)
		: m_bindings(std::move(bindings))
	{
	}

	PassNode::HandleSlice<PassResourceDependency> ShadowAtlasPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 1> dependencies = {
			PassResourceDependency::texture(kPassShadowAtlasHandle,
			                                ResourceAccess::write,
			                                rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::DepthStencilAttachment).required(),
		};
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	void ShadowAtlasPass::execute(const PassContext& context) const
	{
		const ShadowAtlasPassView& view = m_bindings.view;
		const auto setAllocatedTiles = [&](uint32_t tiles)
		{
			if (m_bindings.setAllocatedTiles)
			{
				m_bindings.setAllocatedTiles(tiles);
			}
		};

		// Schedule-driven substitute suppression (T022).
		if (m_rtSchedule != nullptr && m_rtSchedule->suppresses(RTSubstitute::ShadowMap))
		{
			setAllocatedTiles(0u);
			if (view.substituteCounters != nullptr)
			{
				++view.substituteCounters->suppressed[static_cast<uint32_t>(RTSubstituteWork::shadowAtlas)];
			}
			return;
		}
		if (view.substituteCounters != nullptr)
		{
			++view.substituteCounters->executed[static_cast<uint32_t>(RTSubstituteWork::shadowAtlas)];
		}
		setAllocatedTiles(0u);
		if (context.params == nullptr || context.transientAllocator == nullptr || context.commandBuffer == nullptr
			|| !context.params->debugOptions.enableShadowAtlas
			|| m_casters.meshes.empty() || m_casters.vertices.isNull() || m_casters.indices.isNull()
			|| view.csmResources == nullptr
			|| view.atlasImage.isNull() || view.atlasView.isNull()
			|| context.passBindings == nullptr)
		{
			return;
		}
		// A314: camera/material tables are frame bindings, not renderer getters.
		const PassBindings& bindings = *context.passBindings;

		const CSMShadowResources& csm = *view.csmResources;
		const shaderio::ShadowUniforms* shadowData = csm.getShadowUniformsData();
		if (shadowData == nullptr)
		{
			return;
		}

		const PipelineHandle shadowPipeline = view.shadowPipeline;
		if (shadowPipeline.isNull())
		{
			return;
		}

		const CSMShadowResources::FrameData& csmFrameData = csm.getFrameData();
		const rhi::Extent2D atlasFullExtent = view.atlasExtent;
		const uint32_t tileSize = std::max(1u, view.tileSize);
		const uint32_t tilesX = atlasFullExtent.width / tileSize;
		const uint32_t tilesY = atlasFullExtent.height / tileSize;
		const uint32_t tileCapacity = tilesX * tilesY;
		const uint32_t cascadeCount = std::min({csm.getCascadeCount(), tileCapacity, kMaxCSMCascadeCount});
		if (cascadeCount == 0u)
		{
			return;
		}

		const rhi::ArgumentTableHandle cameraTable = bindings.cameraArgumentTable;
		const rhi::ArgumentTableHandle drawTable = view.drawArgumentTable;
		if (cameraTable.isNull() || drawTable.isNull())
		{
			return;
		}

		const rhi::ArgumentTableHandle materialTable = bindings.materialArgumentTable;
		if (materialTable.isNull())
		{
			return;
		}

		const rhi::BufferHandle vertexBufferRHI = view.shadowPackedVertexBuffer;
		const rhi::BufferHandle indexBufferRHI = view.shadowPackedIndexBuffer;
		if (vertexBufferRHI.isNull() || indexBufferRHI.isNull())
		{
			return;
		}

		context.commandBuffer->beginEvent("ShadowAtlas");
		const rhi::DepthTargetDesc depthTarget{
			.texture = view.atlasImage,
			.view = view.atlasView,
			.state = rhi::ResourceState::DepthStencilAttachment,
			.loadOp = rhi::LoadOp::clear,
			.storeOp = rhi::StoreOp::store,
			.clearValue = {0.0f, 0},
		};
		const rhi::Extent2D atlasExtent{atlasFullExtent.width, atlasFullExtent.height};
		rhi::RenderEncoder* enc = context.commandBuffer->beginRenderPass(rhi::RenderPassDesc{
			.renderArea = {{0, 0}, atlasExtent},
			.colorTargets = {},
			.depthTarget = &depthTarget,
		});

		enc->setPipeline(shadowPipeline);
		enc->setArgumentTable(rhi::ShaderStage::fragment, shaderio::LSetTextures, materialTable);
		enc->setArgumentTable(rhi::ShaderStage::allGraphics, shaderio::LSetDraw, drawTable);

		constexpr uint64_t vertexOffset = 0;
		enc->bindVertexBuffer(0, vertexBufferRHI, vertexOffset);
		enc->bindIndexBuffer(indexBufferRHI, 0, rhi::IndexFormat::uint32);

		for (uint32_t cascadeIndex = 0; cascadeIndex < cascadeCount; ++cascadeIndex)
		{
			const uint32_t tileX = cascadeIndex % tilesX;
			const uint32_t tileY = cascadeIndex / tilesX;
			const int32_t viewportX = static_cast<int32_t>(tileX * tileSize);
			const int32_t viewportY = static_cast<int32_t>(tileY * tileSize);
			const rhi::Extent2D tileExtent{tileSize, tileSize};
			enc->setViewport(rhi::Viewport{
				static_cast<float>(viewportX),
				static_cast<float>(viewportY),
				static_cast<float>(tileSize),
				static_cast<float>(tileSize),
				0.0f,
				1.0f
			});
			enc->setScissor(rhi::Rect2D{{viewportX, viewportY}, tileExtent});

			const TransientAllocator::Allocation cameraAlloc =
				context.transientAllocator->allocate(sizeof(shaderio::CameraUniforms), 256);
			shaderio::CameraUniforms cascadeCamera{};
			cascadeCamera.viewProjection = shadowData->cascadeViewProjection[cascadeIndex];
			cascadeCamera.projection = cascadeCamera.viewProjection;
			cascadeCamera.view = glm::mat4(1.0f);
			cascadeCamera.inverseViewProjection = glm::inverse(cascadeCamera.viewProjection);
			cascadeCamera.prevView = cascadeCamera.view;
			cascadeCamera.prevProjection = cascadeCamera.projection;
			cascadeCamera.prevViewProjection = cascadeCamera.viewProjection;
			cascadeCamera.unjitteredViewProjection = cascadeCamera.viewProjection;
			cascadeCamera.unjitteredInverseViewProjection = cascadeCamera.inverseViewProjection;
			cascadeCamera.prevUnjitteredViewProjection = cascadeCamera.viewProjection;
			cascadeCamera.prevJitteredViewProjection = cascadeCamera.viewProjection;
			cascadeCamera.cameraPosition = glm::vec3(0.0f);
			const float casterNormalBias = std::max(context.params->lightSettings.normalBias, 0.0f);
			const glm::vec3 dirToLight = -csmFrameData.lightDirection;
			cascadeCamera.shadowConstantBias = 0.0f; // Receiver depth bias is applied once in LightPass.
			cascadeCamera.shadowDirectionAndSlopeBias = glm::vec4(dirToLight, casterNormalBias);
			std::memcpy(cameraAlloc.cpuPtr, &cascadeCamera, sizeof(cascadeCamera));
			context.transientAllocator->flushAllocation(cameraAlloc, sizeof(cascadeCamera));

			enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {}, cameraAlloc.offset,
			                      0);
			enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {}, 0, 0);
			enc->setArgumentTable(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, cameraTable);

			for (uint32_t meshIndex = 0; meshIndex < m_casters.meshes.size(); ++meshIndex)
			{
				const ShadowPackedMesh& packedMesh = m_casters.meshes[meshIndex];
				enc->drawIndexed(rhi::DrawIndexedDesc{
					.indexCount = packedMesh.indexCount,
					.instanceCount = 1,
					.firstIndex = packedMesh.firstIndex,
					.vertexOffset = packedMesh.vertexOffset,
					.firstInstance = meshIndex,
				});
			}
		}

		context.commandBuffer->endEncoding();
		setAllocatedTiles(cascadeCount);
		context.produced();
		context.commandBuffer->endEvent();
	}
} // namespace demo
