#include "FinalColorPass.h"
#include "PresentationLayout.h"

#include "../../resources/ArgumentTables.h"
#include "../../graph/PassBindings.h"
#include "../../renderer/RenderTypes.h"
#include "../../pipelines/IntroHybridPipeline.h"
#include "../../../../shaders/shader_io.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <span>

namespace demo
{
	FinalColorPass::FinalColorPass(Bindings bindings)
		: m_bindings(bindings)
	{
	}

#ifdef MGIP_DIRECT_PRESENT
	bool FinalColorPass::selectPresentation(rhi::Extent2D dst, PipelineHandle pipeline)
	{
		m_directTarget = {};
		m_directPipeline = {};
		if (pipeline.isNull() || m_bindings.inputArgumentTable.isNull() ||
		    m_bindings.target.image.isNull() || m_bindings.target.view.isNull())
			return false;
		const auto src = m_bindings.target.extent;
		if (!src.width || !src.height || dst.width != src.width || dst.height < src.height)
			return false;
		// Match the existing aspect-fit blit exactly, including its integer truncation.
		const float aspect = static_cast<float>(src.width) / static_cast<float>(src.height);
		if (dst.height != src.height && static_cast<uint32_t>(dst.width / aspect) != src.height)
			return false;
		m_directTarget.extent = dst;
		m_directPipeline = pipeline;
		return true;
	}
#endif

	PassNode::HandleSlice<PassResourceDependency> FinalColorPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 8> dependencies = {
            PassResourceDependency::texture(kPassAODenoisedHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader,
                                            rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassSceneColorHdrHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).required(),
			PassResourceDependency::texture(kPassSceneColorHistoryWriteHandle, ResourceAccess::read,
			                                rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassBloomOutputHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassBloomHalfHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassBloomQuarterHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassVelocityHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassOutputHandle, ResourceAccess::write, rhi::StageFlags::rasterColorOut, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ColorAttachment).required(),
		};
#ifdef MGIP_DIRECT_PRESENT
		if (presentsDirectly())
		{
			// The image is acquired late and transitioned explicitly, just as in PresentPass.
			static const auto direct = [] {
				auto entries = dependencies;
				entries.back() = PassResourceDependency::texture(kPassSwapchainHandle, ResourceAccess::write,
					rhi::StageFlags::rasterColorOut, rhi::HazardFlags::textureWrites, rhi::ResourceState::ColorAttachment).optional();
				return entries;
			}();
			return {direct.data(), static_cast<uint32_t>(direct.size())};
		}
#endif
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	void FinalColorPass::execute(const PassContext& context) const
	{
		if (context.commandBuffer == nullptr || context.params == nullptr
			|| context.transientAllocator == nullptr || context.passBindings == nullptr)
		{
			return;
		}
		// A314: binding environment comes from the frame, not from renderer getters.
		const PassBindings& bindings = *context.passBindings;

		const rhi::TextureHandle outputImage = m_bindings.target.image;
		auto outputView = m_bindings.target.view;
		const rhi::Extent2D outputExtent = m_bindings.target.extent;
		if (outputImage.isNull() || outputView.isNull() || outputExtent.width == 0u || outputExtent.height == 0u)
		{
			return;
		}

		auto pipelineHandle = m_bindings.pipeline;
		auto renderExtent = outputExtent;
		rhi::Rect2D content{{0, 0}, outputExtent};
		uint32_t turns = 0;
#ifdef MGIP_DIRECT_PRESENT
		rhi::TextureHandle swapImage{};
		const rhi::TextureSubresourceRange colorRange{rhi::TextureAspect::color, 0, 1, 0, 1};
		if (presentsDirectly())
		{
			if (m_directTarget.image.isNull()) return; // Late acquire requested a rebuild.
			swapImage = m_directTarget.image;
			outputView = m_directTarget.view;
			pipelineHandle = m_directPipeline;
			const auto layout = presentationLayout(outputExtent, m_directTarget.extent, m_directRotation);
			renderExtent = layout.image;
			content = layout.content;
			turns = static_cast<uint32_t>(m_directRotation);
			const std::array toColor{rhi::TextureBarrier{
				.texture = swapImage, .before = rhi::ResourceState::Undefined,
				.after = rhi::ResourceState::ColorAttachment, .range = colorRange}};
			context.commandBuffer->resourceBarrier(toColor, {});
		}
#endif
		context.commandBuffer->beginEvent("FinalColor");
		rhi::RenderTargetDesc colorTarget{
			.texture = {},
			.view = outputView,
			.state = rhi::ResourceState::ColorAttachment,
			.loadOp = rhi::LoadOp::clear,
			.storeOp = rhi::StoreOp::store,
			.clearColor = {0.0f, 0.0f, 0.0f, 1.0f},
		};

		rhi::RenderEncoder* enc = context.commandBuffer->beginRenderPass(rhi::RenderPassDesc{
			.renderArea = {{0, 0}, renderExtent},
			.colorTargets = std::span{&colorTarget, 1},
			.depthTarget = nullptr,
		});
		enc->setViewport(rhi::Viewport{
			static_cast<float>(content.offset.x), static_cast<float>(content.offset.y),
			static_cast<float>(content.extent.width), static_cast<float>(content.extent.height), 0.0f, 1.0f
		});
		enc->setScissor(content);

		if (pipelineHandle.isNull())
		{
			context.commandBuffer->endEncoding();
			context.commandBuffer->endEvent();
			return;
		}
		const rhi::ArgumentTableHandle inputTable = m_bindings.inputArgumentTable;
		if (!pipelineHandle.isNull() && !inputTable.isNull())
		{
			enc->setPipeline(pipelineHandle);
			enc->setArgumentTable(rhi::ShaderStage::fragment, shaderio::LSetTextures, inputTable);

			// In Reference mode, UnifiedPathTracePass composites directly into sceneColorHdr after
			// TAAResolve and Bloom have already run on the raster frame; sample sceneColorHdr directly
			// and bypass raster bloom so both the window and --dump-frame display the reference image.
			const bool introReferenceActive =
				m_introSchedule != nullptr && m_introSchedule->mode == IntroMode::Reference;
			const bool useResolvedHistory =
				m_bindings.temporal.hasResolvedHistory(context.params->debugOptions.enableTAA);
			const float exposure = context.params->debugOptions.enablePostProcessing
				                       ? std::max(context.params->debugOptions.postExposure, 0.01f)
				                       : 1.0f;
			const shaderio::PostProcessUniforms postProcessUniforms{
				.params0 = glm::vec4(exposure,
				                     context.params->debugOptions.bloomIntensity,
				                     context.params->debugOptions.bloomThreshold,
				                     (!introReferenceActive
					                     && context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableBloom)
					                     ? 1.0f
					                     : 0.0f),
				.params1 = glm::vec4(1.0f / static_cast<float>(std::max(1u, outputExtent.width)),
				                     1.0f / static_cast<float>(std::max(1u, outputExtent.height)),
				                     1.0f / static_cast<float>(std::max(1u, outputExtent.width)),
				                     1.0f / static_cast<float>(std::max(1u, outputExtent.height))),
				.params2 = glm::vec4((context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableAdaptiveExposure)
					                     ? 1.0f
					                     : 0.0f,
				                     context.params->debugOptions.exposureTargetLuminance,
				                     context.params->debugOptions.minAutoExposure,
				                     context.params->debugOptions.maxAutoExposure),
				.params3 = glm::vec4((context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableColorGrading)
					                     ? context.params->debugOptions.colorSaturation
					                     : 1.0f,
				                     (context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableColorGrading)
					                     ? context.params->debugOptions.colorContrast
					                     : 1.0f,
				                     (context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableColorGrading)
					                     ? context.params->debugOptions.colorGamma
					                     : 1.0f,
				                     (context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableColorGrading)
					                     ? context.params->debugOptions.vignetteIntensity
					                     : 0.0f),
				.params4 = glm::vec4((context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableLensEffects)
					                     ? 1.0f
					                     : 0.0f,
				                     context.params->debugOptions.lensDirtIntensity,
				                     (context.params->debugOptions.enablePostProcessing
					                     && context.params->debugOptions.enableColorGrading)
					                     ? std::clamp(context.params->debugOptions.colorLutStrength, 0.0f, 1.0f)
					                     : 0.0f,
					                     static_cast<float>(std::clamp(context.params->debugOptions.tonemapMode,
					                                0, 2))),
				.params5 = glm::vec4((!introReferenceActive
					                     && context.params->debugOptions.enablePostProcessing
					                     && useResolvedHistory)
					                     ? 1.0f
					                     : 0.0f,
					                     std::clamp(context.params->debugOptions.agxShadowCompression,
					                                0.0f, 0.8f),
				                     context.params->debugOptions.taaBlendWeight,
				                     context.params->debugOptions.showVelocity ? 1.0f : 0.0f),
			};
			const TransientAllocator::Allocation postProcessAlloc =
				context.transientAllocator->allocate(sizeof(postProcessUniforms), 256);
			std::memcpy(postProcessAlloc.cpuPtr, &postProcessUniforms, sizeof(postProcessUniforms));
			context.transientAllocator->flushAllocation(postProcessAlloc, sizeof(postProcessUniforms));
			const rhi::ArgumentTableHandle sceneTable = bindings.lightingSceneArgumentTable;
			if (!sceneTable.isNull())
			{
				enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {},
				                      context.cameraAlloc.offset, 0);
				enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {},
				                      postProcessAlloc.offset, 0);
				enc->setArgumentTable(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, sceneTable);
				enc->draw(rhi::DrawDesc{.vertexCount = 3, .instanceCount = 1, .firstVertex = 0, .firstInstance = turns});
			}
		}

		context.commandBuffer->endEncoding();
#ifdef MGIP_DIRECT_PRESENT
		if (!swapImage.isNull())
		{
			const std::array toPresent{rhi::TextureBarrier{
				.texture = swapImage, .before = rhi::ResourceState::ColorAttachment,
				.after = rhi::ResourceState::Present, .range = colorRange}};
			context.commandBuffer->resourceBarrier(toPresent, {});
		}
#endif
		context.produced();
		context.commandBuffer->endEvent();
	}
} // namespace demo
