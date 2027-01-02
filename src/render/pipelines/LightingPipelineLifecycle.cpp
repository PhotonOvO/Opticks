#include "LightingPipelineLifecycle.h"
#include "../features/Lighting/LightingFeature.h"
#include "../features/Surface/SurfaceFeature.h"
#include "../features/Reconstruction/ReconstructionFeature.h"
#include "../features/PostProcess/PostProcessFeature.h"
#include "../frame/FrameSubmission.h"
#include "../gpu_scene/SceneResources.h"
#include "../resources/EmbeddedShaderLibrary.h"
#include "../../core/ProfilerMarkers.h"
#include <cstring>
#include "_autogen/clustered_light_cull.slang.h"
#include "_autogen/shader.light_gpu_driven.slang.h"
#ifdef MGIP_TILE_DEFERRED
#include "_autogen/shader.light.slang.h"
#include "_autogen/shader.light.slang.fp16.h"
#include "_autogen/shader.light_gpu_driven.slang.fp16.h"
#endif
#ifdef DEMO_HAS_DXC_FINAL_SPIRV
#include "_autogen/shader.light.final.dxc.spv.h"
#endif

namespace demo
{
	void LightingPipelineLifecycle::build() const
	{
		VKDEMO_CPU_SCOPE("Renderer.InitLightingPipelines");
		if (!m_submission.hasRHIDevice() || m_lightingFeature.lightPipelineArgumentLayouts[0].isNull()
			|| m_lightingFeature.lightPipelineArgumentLayouts[1].isNull())
		{
			return;
		}

#ifdef USE_SLANG
		std::span<const uint32_t> lightingCode = shader_light_gpu_driven_slang;
#ifdef MGIP_TILE_DEFERRED
		if (m_submission.getRHIDevice().queryCapabilities().shaderFloat16)
			lightingCode = shader_light_gpu_driven_slang_fp16;
#endif
		const rhi::ShaderLibraryHandle lightingLibrary = loadEmbeddedSpirvLibrary(
			m_submission.getRHIDevice(), lightingCode, "gpu-driven-lighting");
		rhi::ShaderLibraryHandle finalColorFragmentLibrary{};
		bool useDxcFinalColorShader = false;
		bool useDxcFinalColorLayout = false;
#ifdef DEMO_HAS_DXC_FINAL_SPIRV
		const rhi::BackendType backend = m_submission.getRHIDevice().getBackendInfo().type;
		useDxcFinalColorLayout = backend == rhi::BackendType::vulkan
			&& !m_postProcessFeature.finalColorPipelineArgumentLayouts[0].isNull();
		useDxcFinalColorShader = useDxcFinalColorLayout || backend == rhi::BackendType::d3d12;
		if (useDxcFinalColorShader)
		{
			finalColorFragmentLibrary = loadEmbeddedSpirvLibrary(
				m_submission.getRHIDevice(), shader_light_final_dxc_spv, "gpu-driven-final-color-dxc");
		}
#endif
		const auto createFullscreenPipeline = [&](const char* fragmentEntry,
		                                          rhi::TextureFormat colorFormat,
		                                          bool depthTest,
		                                          uint32_t variant) -> PipelineHandle
		{
			const bool useDxcFragment = useDxcFinalColorShader
				&& std::strcmp(fragmentEntry, "fragmentFinalColorMain") == 0;
			const auto& pipelineArgumentLayouts = useDxcFragment && useDxcFinalColorLayout
				? m_postProcessFeature.finalColorPipelineArgumentLayouts
				: m_lightingFeature.lightPipelineArgumentLayouts;
            auto fragmentLibrary = useDxcFragment ? finalColorFragmentLibrary : lightingLibrary;
#ifdef MGIP_TILE_DEFERRED
            const bool tileLighting = std::strcmp(fragmentEntry, "fragmentHdrMain") == 0;
            if (tileLighting)
            {
                auto& device = m_submission.getRHIDevice();
                fragmentLibrary = device.queryCapabilities().shaderFloat16
                    ? loadEmbeddedSpirvLibrary(device, shader_light_slang_fp16, "mobile-tile-lighting")
                    : loadEmbeddedSpirvLibrary(device, shader_light_slang, "mobile-tile-lighting");
            }
#endif
			const std::array<rhi::ShaderEntry, 2> stages{
				{
					rhi::ShaderEntry{
						.stage = rhi::ShaderStage::vertex,
						.library = lightingLibrary,
#ifdef MGIP_PANEL_COLOR
						.entryPoint = std::strcmp(fragmentEntry, "fragmentFinalColorMain") == 0
							? "vertexPanelMain" : "vertexMain"
#else
						.entryPoint = "vertexMain"
#endif
					},
					rhi::ShaderEntry{
						.stage = rhi::ShaderStage::fragment,
						.library = fragmentLibrary,
						.entryPoint = fragmentEntry
					},
				}
			};
			const std::array<rhi::DynamicState, 2> dynamicStates{
				{
					rhi::DynamicState::viewport,
					rhi::DynamicState::scissor,
				}
			};
			const std::array<rhi::BlendAttachmentState, 1> blendStates{
				{
					rhi::BlendAttachmentState{.blendEnable = false, .colorWriteMask = rhi::ColorComponentFlags::all},
				}
			};
			const std::array<rhi::TextureFormat, 1> colorFormats{{colorFormat}};
			const rhi::PipelineBindingSchemaStorage bindingSchema{pipelineArgumentLayouts};
			rhi::GraphicsPipelineDesc desc{
				.shaderStages = stages,
				.vertexInput = rhi::VertexInputLayoutDesc{},
				.rasterState = rhi::RasterState{},
				.depthState = rhi::DepthState{depthTest, false, rhi::CompareOp::equal},
				.blendStates = blendStates,
				.dynamicStates = dynamicStates,
				.renderingInfo =
				{
					.colorFormats = colorFormats,
					.depthFormat = depthTest
						               ? (m_targets.getSceneDepthFormat())
						               : rhi::TextureFormat::undefined,
				},
				.bindingSchema = bindingSchema.view(),
				.specializationVariant = variant,
			};
			#ifdef MGIP_TILE_DEFERRED
            if (tileLighting)
                desc.local={rhi::LocalPhase::lighting,m_targets.getSceneDepthFormat(),colorFormat,m_targets.getEmissiveFormat()};
#endif
            desc.rasterState.topology = rhi::PrimitiveTopology::triangleList;
			desc.rasterState.cullMode = rhi::CullMode::none;
			desc.rasterState.frontFace = rhi::FrontFace::counterClockwise;
			desc.rasterState.sampleCount = rhi::SampleCount::count1;
			return m_submission.getRHIDevice().createGraphicsPipeline(desc);
		};

		m_lightingFeature.buildLighting(createFullscreenPipeline, m_targets.getSceneColorHdrFormat());
		m_reconstructionFeature.buildResolve(createFullscreenPipeline, m_targets.getSceneColorHdrFormat());
		m_postProcessFeature.buildComposite(createFullscreenPipeline, SceneResources::kBloomFormat, m_targets.getOutputTextureFormat());
#ifdef MGIP_DIRECT_PRESENT
		// The intermediate is BGRA8. Android commonly negotiates RGBA8 instead.
		const auto format = m_submission.getSwapchainImageFormat();
		m_postProcessFeature.directColorFormat = format;
		m_postProcessFeature.directColorPipeline = {};
		if (format == rhi::TextureFormat::rgba8Unorm || format == rhi::TextureFormat::bgra8Unorm)
		{
			m_postProcessFeature.directColorPipeline = format == m_targets.getOutputTextureFormat()
				? m_postProcessFeature.finalColorPipeline
				: createFullscreenPipeline("fragmentFinalColorMain", format, false, 0x61f1u);
		}
#endif
		m_surfaceFeature.buildVelocity(createFullscreenPipeline, m_targets.getVelocityFormat());

		if (!m_lightingFeature.lightCoarseCullingArgumentLayout.isNull())
		{
			const std::array<rhi::ArgumentLayoutHandle, 1> cullingArgumentLayouts{{m_lightingFeature.lightCoarseCullingArgumentLayout}};
			const rhi::PipelineBindingSchemaStorage cullingBindingSchema{cullingArgumentLayouts};
			const rhi::ComputePipelineDesc clusteredDesc{
				.shaderStage =
				rhi::ShaderEntry{
					.stage = rhi::ShaderStage::compute,
					.library = loadEmbeddedSpirvLibrary(
						m_submission.getRHIDevice(), clustered_light_cull_slang, "clustered-light-culling"),
					.entryPoint = "kernelClusteredLightCulling",
					},
					.bindingSchema = cullingBindingSchema.view(),
					.threadgroupSize = {64, 1, 1},
					.specializationVariant = 0x6203u,
				};
			m_lightingFeature.clusteredLightCullingPipeline = m_submission.getRHIDevice().createComputePipeline(clusteredDesc);
		}
#endif
	}

	void LightingPipelineLifecycle::destroy() const
	{
		// The device registry owns graphics PSOs. Only the clustered compute PSO is owned directly.
		m_surfaceFeature.releaseVelocity();
		m_postProcessFeature.releaseComposite();
		m_reconstructionFeature.releaseResolve();
		m_lightingFeature.releaseLighting(m_submission.hasRHIDevice() ? &m_submission.getRHIDevice() : nullptr);
	}

}
