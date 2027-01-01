#include "../resources/EnvironmentPath.h"
#include "../frame/FrameTuning.h"
#include "../diagnostics/OwnershipDiagnostics.h"
#include "../renderer/IRenderer.h"
#include "../frame/FrameOperations.h"
#include "RendererPipelines.h"
#include "../gpu_scene/SceneUploadMath.h"
#include "../../loader/GltfLoader.h"
#include "../../core/ProfilerMarkers.h"
#include "../resources/ArgumentTables.h"
#include "../resources/BatchUploadContext.h"
#include "../view/ClipSpaceConvention.h"
#include "../resources/EmbeddedShaderLibrary.h"
#include "../gpu_scene/MeshSDFQuality.h"
#include "../resources/UploadUtils.h"
#include "../../loader/Ktx2Loader.h"
#include "../../loader/SDFLoader.h"
#include "../gpu_scene/SceneUploadPlan.h"


#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <unordered_map>
#include <utility>

namespace demo
{
	using namespace frame_detail;
	namespace
	{
		constexpr uint32_t kLightPassTextureCount = kPackedGBufferTargetCount + 30u;
		constexpr uint32_t kLightPassDepthTextureIndex = kPackedGBufferTargetCount;
		constexpr uint32_t kLightPassSceneColorHdrIndex = kPackedGBufferTargetCount + 1u;
		constexpr uint32_t kLightPassBloomHalfIndex = kPackedGBufferTargetCount + 2u;
		constexpr uint32_t kLightPassBloomQuarterIndex = kPackedGBufferTargetCount + 3u;
		constexpr uint32_t kLightPassVelocityIndex = kPackedGBufferTargetCount + 4u;
		constexpr uint32_t kLightPassHistoryReadIndex = kPackedGBufferTargetCount + 5u;
		constexpr uint32_t kLightPassHistoryWriteIndex = kPackedGBufferTargetCount + 6u;
		constexpr uint32_t kLightPassIBLEnvironmentIndex = kPackedGBufferTargetCount + 7u;
		constexpr uint32_t kLightPassAOIndex = kPackedGBufferTargetCount + 8u;
		constexpr uint32_t kLightPassSSRIndex = kPackedGBufferTargetCount + 9u;
		constexpr uint32_t kLightPassBloomEighthIndex = kPackedGBufferTargetCount + 10u;
		constexpr uint32_t kLightPassBloomSixteenthIndex = kPackedGBufferTargetCount + 11u;
		constexpr uint32_t kLightPassBloomThirtySecondIndex = kPackedGBufferTargetCount + 12u;
		constexpr uint32_t kLightPassBloomUpsampleSixteenthIndex = kPackedGBufferTargetCount + 13u;
		constexpr uint32_t kLightPassBloomUpsampleEighthIndex = kPackedGBufferTargetCount + 14u;
		constexpr uint32_t kLightPassBloomUpsampleQuarterIndex = kPackedGBufferTargetCount + 15u;
		constexpr uint32_t kLightPassBloomOutputIndex = kPackedGBufferTargetCount + 16u;
		constexpr uint32_t kLightPassColorGradingLutIndex = kPackedGBufferTargetCount + 17u;
		// DDGI (Wave D3-1): probe atlas SRVs for the lighting SampleProbe path
		// (shader.light.slang kDDGIIrradianceAtlasIndex / kDDGIDepthAtlasIndex).
		constexpr uint32_t kLightPassDDGIIrradianceIndex = kPackedGBufferTargetCount + 18u;
		constexpr uint32_t kLightPassDDGIDepthIndex = kPackedGBufferTargetCount + 19u;
		constexpr uint32_t kLightPassFlaxProbesDataIndex = kPackedGBufferTargetCount + 20u;
		constexpr uint32_t kLightPassFlaxProbesDistanceIndex = kPackedGBufferTargetCount + 21u;
		constexpr uint32_t kLightPassFlaxProbesIrradianceIndex = kPackedGBufferTargetCount + 22u;
		constexpr uint32_t kLightPassRTGIIrradianceIndex = kPackedGBufferTargetCount + 23u;
		constexpr uint32_t kLightPassRTReflectionIndex = kPackedGBufferTargetCount + 24u;
		// T6.3 RTGI debug views: raw diffuse / raw reflection / temporal history.
		constexpr uint32_t kLightPassRTGIDiffuseRawIndex = kPackedGBufferTargetCount + 25u;
		constexpr uint32_t kLightPassRTReflectionRawIndex = kPackedGBufferTargetCount + 26u;
		constexpr uint32_t kLightPassRTGIHistoryIndex = kPackedGBufferTargetCount + 27u;
		// Phase 3C: 2.B Stochastic RT Direct Lighting (demodulated diffuse + GGX specular).
		constexpr uint32_t kLightPassRTDirectDiffuseIndex = kPackedGBufferTargetCount + 28u;
		constexpr uint32_t kLightPassRTDirectSpecularIndex = kPackedGBufferTargetCount + 29u;
		static_assert(kLightPassTextureCount == shaderio::LLightingTextureCapacity,
		              "Metal lighting texture array must match the RHI lighting table");
		constexpr rhi::TextureFormat kAOFormat          = rhi::TextureFormat::r16Sfloat;
		constexpr rhi::TextureFormat kSSRFormat         = rhi::TextureFormat::rgba16Sfloat;
		constexpr rhi::TextureFormat kShadowAtlasFormat = rhi::TextureFormat::d32Sfloat;

	}

	rhi::TextureFormat LightingSetup::getIBLEnvironmentFormat() const
	{
		return m_lightingFeature.iblEnvironmentFormat;
	}

	void LightingSetup::initLightingResources()
	{
		VKDEMO_CPU_SCOPE("Renderer.InitLightingResources");
		m_lightingFeature.lightResources.init(m_submission.getRHIDevice(),
		                      LightingResources::CreateInfo{
			                      .maxPointLights = 256,
			                      .maxSpotLights = 128,
			                      .frameCount = m_submission.getFrameResourceCount(),
		                      });

		const uint32_t frameCount = m_submission.getFrameResourceCount();
		// Shared linear-clamp sampler as an owned RHI handle; createSampler registers it in
		// the resource table for the combinedImageSampler ArgumentWrites of the lighting set.
		m_data.m_linearClampSamplerHandle = m_submission.getRHIDevice().createSampler(rhi::SamplerDesc{
			.magFilter = rhi::Filter::linear,
			.minFilter = rhi::Filter::linear,
			.mipmapMode = rhi::MipmapMode::linear,
			.addressModeU = rhi::AddressMode::clampToEdge,
			.addressModeV = rhi::AddressMode::clampToEdge,
			.addressModeW = rhi::AddressMode::clampToEdge,
			.debugName = "Renderer.linearClampSampler",
		});
		// Tiling repeat sampler for glTF bindless material textures in RT/PT kernels
		// (matches FrameSubmission's raster MaterialSampler so UV > 1 / < 0 wrap instead of streaking).
		m_data.m_linearRepeatSamplerHandle = m_submission.getRHIDevice().createSampler(rhi::SamplerDesc{
			.magFilter = rhi::Filter::linear,
			.minFilter = rhi::Filter::linear,
			.mipmapMode = rhi::MipmapMode::linear,
			.addressModeU = rhi::AddressMode::repeat,
			.addressModeV = rhi::AddressMode::repeat,
			.addressModeW = rhi::AddressMode::repeat,
			.debugName = "Renderer.linearRepeatSampler",
		});
		// Manual PCF must compare individual depth texels. Filtering depth first and then
		// comparing is not PCF and makes the result depend on sub-texel sampling phase.
		rhi::SamplerDesc shadowSampler{
			.magFilter = rhi::Filter::nearest,
			.minFilter = rhi::Filter::nearest,
			.mipmapMode = rhi::MipmapMode::nearest,
			.addressModeU = rhi::AddressMode::clampToEdge,
			.addressModeV = rhi::AddressMode::clampToEdge,
			.addressModeW = rhi::AddressMode::clampToEdge,
			.minLod = 0.0f,
			.maxLod = 0.0f,
			.debugName = "Renderer.shadowPointClampSampler",
		};
		m_shadowFeature.shadowPointClampSamplerHandle = m_submission.getRHIDevice().createSampler(shadowSampler);
#ifdef MGIP_SHADOW_GATHER_COMPARE
		// Depth history, velocity and the shared tables still need ordinary reads.
		shadowSampler.compareEnable = true;
		shadowSampler.compareOp = rhi::CompareOp::greaterOrEqual;
		shadowSampler.debugName = "Renderer.shadowComparisonSampler";
		m_shadowFeature.shadowComparisonSampler = m_submission.getRHIDevice().createSampler(shadowSampler);
#endif
		// IBL samplers are created later in initIBLResources(); their handles are registered
		// lazily on first use in updateLightingArgumentTable.

		// lighting-input set (set LSetTextures): combined image samplers + light buffers + IBL.
		const std::array<ArgumentLayoutEntry, 12> lightingEntries{
			{
				ArgumentLayoutEntry{
					.binding = shaderio::LBindTextures, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::sampledTexture, .count = kLightPassTextureCount
				},
				ArgumentLayoutEntry{
					.binding = shaderio::LBindShadowMap, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::sampledTexture, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 2, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 3, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 4, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::uniformBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 5, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 6, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 7, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::uniformBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 8, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = shaderio::LBindIBLIrradiance, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::sampledTexture, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = shaderio::LBindIBLPrefiltered, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::sampledTexture, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = shaderio::LBindIBLBrdfLut, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::sampledTexture, .count = 1
				},
			}
		};
		std::vector<ArgumentLayoutEntry> backendLightingEntries(
			lightingEntries.begin(), lightingEntries.end());
		if (m_submission.getRHIDevice().getBackendInfo().type == rhi::BackendType::metal)
		{
			backendLightingEntries.front().type = rhi::BindlessResourceType::sampledImage;
			backendLightingEntries.push_back(ArgumentLayoutEntry{
				.binding = shaderio::LBindSharedTextureSampler,
				.visibility = rhi::ShaderStage::fragment,
				.type = rhi::BindlessResourceType::sampler,
				.count = 1,
			});
		}
		m_lightingFeature.lightingArgumentLayout = m_lightingFeature.lightingBindings.layout(m_submission.getRHIDevice(),
			ArgumentLayoutDesc{
				.entries = backendLightingEntries.data(),
				.entryCount = static_cast<uint32_t>(backendLightingEntries.size())
			});

		// lighting-scene set (set LSetScene): camera/postProcess dynamic UBO + lighting UBO.
		// LightCoarseCullingUniforms belongs to set LSetTextures binding 4 above. Keeping
		// an unused set-1 binding here shifts every later Metal buffer index away from
		// Slang's declaration-order ABI.
		const std::array<ArgumentLayoutEntry, 3> sceneEntries{
			{
				ArgumentLayoutEntry{
					.binding = shaderio::LBindCamera, .visibility = rhi::ShaderStage::allGraphics,
					.type = rhi::BindlessResourceType::uniformBufferDynamic, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = shaderio::LBindLighting, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::uniformBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = shaderio::LBindPostProcess, .visibility = rhi::ShaderStage::fragment,
					.type = rhi::BindlessResourceType::uniformBufferDynamic, .count = 1
				},
			}
		};
		m_lightingFeature.lightingSceneArgumentLayout = m_lightingFeature.lightingBindings.layout(m_submission.getRHIDevice(),
			ArgumentLayoutDesc{
				.entries = sceneEntries.data(), .entryCount = static_cast<uint32_t>(sceneEntries.size())
			});

#ifdef DEMO_HAS_DXC_FINAL_SPIRV
		if (m_submission.getRHIDevice().getBackendInfo().type == rhi::BackendType::vulkan)
		{
			constexpr uint32_t kDxcSamplerBinding = 12u;
			const std::array<ArgumentLayoutEntry, 2> finalColorEntries{
				{
					{shaderio::LBindTextures, rhi::ShaderStage::fragment,
					 rhi::BindlessResourceType::sampledImage, kLightPassTextureCount},
					{kDxcSamplerBinding, rhi::ShaderStage::fragment,
					 rhi::BindlessResourceType::sampler, kLightPassTextureCount},
				}
			};
			m_postProcessFeature.finalColorInputArgumentLayout = m_postProcessFeature.bindings.layout(m_submission.getRHIDevice(),
				ArgumentLayoutDesc{
					.entries = finalColorEntries.data(),
					.entryCount = static_cast<uint32_t>(finalColorEntries.size())
				});
			m_postProcessFeature.finalColorInputArgumentTables.assign(frameCount, rhi::ArgumentTableHandle{});
			for (uint32_t i = 0; i < frameCount; ++i)
			{
				m_postProcessFeature.finalColorInputArgumentTables[i] = m_postProcessFeature.bindings.persistent(m_submission.getRHIDevice(),
					m_postProcessFeature.finalColorInputArgumentLayout, "gpu-driven-final-color-dxc-input");
			}
		}
#endif
		const std::array<ArgumentLayoutEntry, 9> cullingEntries{
			{
				ArgumentLayoutEntry{
					.binding = 0, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 1, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 2, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 3, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 4, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::uniformBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 5, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::uniformBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 6, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 7, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
				ArgumentLayoutEntry{
					.binding = 8, .visibility = rhi::ShaderStage::compute,
					.type = rhi::BindlessResourceType::storageBuffer, .count = 1
				},
			}
		};
		m_lightingFeature.lightCoarseCullingArgumentLayout = m_lightingFeature.lightingBindings.layout(m_submission.getRHIDevice(),
			ArgumentLayoutDesc{
				.entries = cullingEntries.data(), .entryCount = static_cast<uint32_t>(cullingEntries.size())
			});

		// Owned RHI ArgumentTables for the lighting-input set. The buffer bindings (2-8) come from
		// stable LightingResources buffers; mirror them as owned=false handles. The image
		// bindings are written per-frame in updateLightingArgumentTable (views change on resize).
		m_lightingFeature.lightingInputArgumentTables.assign(frameCount, rhi::ArgumentTableHandle{});
		m_lightingFeature.lightOpaqueInputArgumentTables.assign(frameCount, rhi::ArgumentTableHandle{});
		m_reconstructionFeature.allocateInputs(m_submission.getRHIDevice(), m_lightingFeature.lightingArgumentLayout, frameCount);
		m_postProcessFeature.allocateInputs(m_submission.getRHIDevice(), m_lightingFeature.lightingArgumentLayout, frameCount);
		for (uint32_t i = 0; i < frameCount; ++i)
		{
			m_lightingFeature.lightingInputArgumentTables[i] =
				m_lightingFeature.lightingBindings.persistent(m_submission.getRHIDevice(), m_lightingFeature.lightingArgumentLayout, "gpu-driven-lighting-input");
			m_lightingFeature.lightOpaqueInputArgumentTables[i] =
				m_lightingFeature.lightingBindings.persistent(m_submission.getRHIDevice(), m_lightingFeature.lightingArgumentLayout,
				                                        "gpu-driven-lighting-opaque-input");
			// Buffer bindings 2-8 come from stable light-resource buffers; register + write once.
			const std::array<rhi::BufferHandle, 7> inputBuffers{
				{
					m_lightingFeature.lightResources.getPointLightBuffer(i),
					m_lightingFeature.lightResources.getPointCoarseBoundsBuffer(i),
					m_lightingFeature.lightResources.getCoarseUniformBuffer(i),
					m_lightingFeature.lightResources.getClusterCountsBuffer(i),
					m_lightingFeature.lightResources.getClusterIndicesBuffer(i),
					m_lightingFeature.lightResources.getClusteredUniformBuffer(i),
					m_lightingFeature.lightResources.getSpotLightBuffer(i),
				}
			};
			const std::array<uint32_t, 7> inputBindings{{2, 3, 4, 5, 6, 7, 8}};
			const std::array<rhi::ArgumentType, 7> inputTypes{
				{
					rhi::ArgumentType::storageBuffer, rhi::ArgumentType::storageBuffer,
					rhi::ArgumentType::uniformBuffer,
					rhi::ArgumentType::storageBuffer, rhi::ArgumentType::storageBuffer,
					rhi::ArgumentType::uniformBuffer,
					rhi::ArgumentType::storageBuffer,
				}
			};
			const std::array<uint64_t, 7> inputSizes{
				{
					0, 0, sizeof(shaderio::LightCoarseCullingUniforms), 0, 0, sizeof(shaderio::ClusteredLightUniforms),
					0,
				}
			};
			std::array<rhi::ArgumentWrite, 7> inputWrites{};
			for (uint32_t b = 0; b < 7u; ++b)
			{
				inputWrites[b] = rhi::ArgumentWrite{
					.binding = inputBindings[b], .type = inputTypes[b], .buffer = inputBuffers[b], .size = inputSizes[b]
				};
			}
			for (uint32_t step = 0; m_postProcessFeature.bloomEnabled && step < 4u; ++step)
			{
				m_deviceState.updateArgumentTable(m_postProcessFeature.bloomStepInputArgumentTables[i][step], inputWrites.data(),
				                               static_cast<uint32_t>(inputWrites.size()));
			}
			m_deviceState.updateArgumentTable(m_reconstructionFeature.taaResolveInputArgumentTables[i], inputWrites.data(),
			                               static_cast<uint32_t>(inputWrites.size()));
			m_deviceState.updateArgumentTable(m_lightingFeature.lightingInputArgumentTables[i], inputWrites.data(),
			                               static_cast<uint32_t>(inputWrites.size()));
			m_deviceState.updateArgumentTable(m_lightingFeature.lightOpaqueInputArgumentTables[i], inputWrites.data(),
			                               static_cast<uint32_t>(inputWrites.size()));
			if (m_postProcessFeature.bloomEnabled)
				m_deviceState.updateArgumentTable(m_postProcessFeature.bloomPrefilterArgumentTables[i], inputWrites.data(),
			                               static_cast<uint32_t>(inputWrites.size()));
		}

		// Owned RHI ArgumentTables for the coarse-culling set (point/spot + clustered). The 9
		// light-resource buffers are stable after m_peerLife.init (LightingResources has no resize),
		// so mirror them as RHI handles and write each table once here instead of per-frame.
		m_lightingFeature.lightCoarseCullingArgumentTables.assign(frameCount, rhi::ArgumentTableHandle{});
		m_lightingFeature.lightCoarseCullingBufferHandles.clear();
		m_lightingFeature.lightCoarseCullingBufferHandles.reserve(frameCount * 9u);
		for (uint32_t i = 0; i < frameCount; ++i)
		{
			m_lightingFeature.lightCoarseCullingArgumentTables[i] =
				m_lightingFeature.lightingBindings.persistent(m_submission.getRHIDevice(), m_lightingFeature.lightCoarseCullingArgumentLayout,
				                                         "gpu-driven-light-coarse-culling");

			const std::array<rhi::BufferHandle, 9> cullBuffers{
				{
					m_lightingFeature.lightResources.getPointLightBuffer(i),
					m_lightingFeature.lightResources.getSpotLightBuffer(i),
					m_lightingFeature.lightResources.getPointCoarseBoundsBuffer(i),
					m_lightingFeature.lightResources.getSpotCoarseBoundsBuffer(i),
					m_lightingFeature.lightResources.getCoarseUniformBuffer(i),
					m_lightingFeature.lightResources.getClusteredUniformBuffer(i),
					m_lightingFeature.lightResources.getClusterCountsBuffer(i),
					m_lightingFeature.lightResources.getClusterIndicesBuffer(i),
					m_lightingFeature.lightResources.getClusterStatsBuffer(i),
				}
			};
			const std::array<uint64_t, 9> cullSizes{
				{
					0, 0, 0, 0,
					sizeof(shaderio::LightCoarseCullingUniforms),
					sizeof(shaderio::ClusteredLightUniforms),
					0, 0,
					sizeof(LightingResources::ClusterStats),
				}
			};
			std::array<rhi::ArgumentWrite, 9> cullWrites{};
			for (uint32_t b = 0; b < 9u; ++b)
			{
				m_lightingFeature.lightCoarseCullingBufferHandles.push_back(cullBuffers[b]);
				const bool writableStorage =
					b == 2u || b == 3u || b == 6u || b == 7u || b == 8u;
				cullWrites[b] = rhi::ArgumentWrite{
					.binding = b,
					.type = (b == 4 || b == 5) ? rhi::ArgumentType::uniformBuffer : rhi::ArgumentType::storageBuffer,
					.buffer = cullBuffers[b],
					.size = cullSizes[b],
					.accessIntent = writableStorage
						                ? rhi::ArgumentAccessIntent::readWrite
						                : rhi::ArgumentAccessIntent::sampledRead,
				};
			}
			m_deviceState.updateArgumentTable(m_lightingFeature.lightCoarseCullingArgumentTables[i], cullWrites.data(),
			                               static_cast<uint32_t>(cullWrites.size()));
		}

		// Owned RHI ArgumentTables for the lighting-scene set (camera/postProcess dynamic UBO +
		// lighting UBO). Written once below from stable buffers; dynamic offsets supplied
		// at bind time via setDynamicBuffer.
		m_lightingFeature.lightingSceneArgumentTables.assign(frameCount, rhi::ArgumentTableHandle{});
		for (uint32_t i = 0; i < frameCount; ++i)
		{
			m_lightingFeature.lightingSceneArgumentTables[i] =
				m_lightingFeature.lightingBindings.persistent(m_submission.getRHIDevice(), m_lightingFeature.lightingSceneArgumentLayout, "gpu-driven-lighting-scene");

			const rhi::BufferHandle transientHandle = m_tables.getTransientBufferHandle(i);
			const rhi::BufferHandle lightingHandle = m_lightingFeature.lightResources.getLightingUniformBuffer(i);

			const std::array<rhi::ArgumentWrite, 3> sceneWrites{
				{
					rhi::ArgumentWrite{
						.binding = shaderio::LBindCamera, .type = rhi::ArgumentType::uniformBuffer,
						.buffer = transientHandle, .size = sizeof(shaderio::CameraUniforms)
					},
					rhi::ArgumentWrite{
						.binding = shaderio::LBindLighting, .type = rhi::ArgumentType::uniformBuffer,
						.buffer = lightingHandle, .size = sizeof(shaderio::LightingUniforms)
					},
					rhi::ArgumentWrite{
						.binding = shaderio::LBindPostProcess, .type = rhi::ArgumentType::uniformBuffer,
						.buffer = transientHandle, .size = sizeof(shaderio::PostProcessUniforms)
					},
				}
			};
			m_deviceState.updateArgumentTable(m_lightingFeature.lightingSceneArgumentTables[i], sceneWrites.data(),
			                               static_cast<uint32_t>(sceneWrites.size()));
		}

		m_lightingFeature.lightPipelineArgumentLayouts = {m_lightingFeature.lightingArgumentLayout, m_lightingFeature.lightingSceneArgumentLayout};
		m_postProcessFeature.finalColorPipelineArgumentLayouts = {
			m_postProcessFeature.finalColorInputArgumentLayout, m_lightingFeature.lightingSceneArgumentLayout};
		m_lightingFeature.bindClusters(m_deviceState.getCurrentFrameIndexHint());
		m_temporal.syncPostProcessPassBindings(m_deviceState.getCurrentFrameIndexHint());
	}

	void LightingSetup::shutdownLightingResources()
	{
		if (m_submission.hasRHIDevice())
		{
			// Consumers borrow the lighting layout. Release their tables before that layout.
			m_postProcessFeature.bindings.shutdown(m_submission.getRHIDevice());
			m_reconstructionFeature.bindings.shutdown(m_submission.getRHIDevice());
			m_lightingFeature.lightingBindings.shutdown(m_submission.getRHIDevice());
		}
		m_lightingFeature.clearClusterInputs();
        m_reconstructionFeature.clearTemporalInputs();
        m_postProcessFeature.clearCompositeInputs();
        if (!m_data.m_linearClampSamplerHandle.isNull())
		{
			m_submission.getRHIDevice().destroySampler(m_data.m_linearClampSamplerHandle);
		}
		if (!m_data.m_linearRepeatSamplerHandle.isNull())
		{
			m_submission.getRHIDevice().destroySampler(m_data.m_linearRepeatSamplerHandle);
		}
		if (!m_shadowFeature.shadowPointClampSamplerHandle.isNull())
		{
			m_submission.getRHIDevice().destroySampler(m_shadowFeature.shadowPointClampSamplerHandle);
		}
#ifdef MGIP_SHADOW_GATHER_COMPARE
		if (!m_shadowFeature.shadowComparisonSampler.isNull())
			m_submission.getRHIDevice().destroySampler(m_shadowFeature.shadowComparisonSampler);
		m_shadowFeature.shadowComparisonSampler = {};
#endif
		m_lightingFeature.lightingInputBufferHandles.clear();
		m_lightingFeature.lightingSceneArgumentTables.clear();
		m_lightingFeature.lightingInputArgumentTables.clear();
		m_lightingFeature.lightOpaqueInputArgumentTables.clear();
		m_postProcessFeature.bloomPrefilterArgumentTables.clear();
		m_postProcessFeature.bloomStepInputArgumentTables.clear();
		m_reconstructionFeature.taaResolveInputArgumentTables.clear();
		m_postProcessFeature.finalColorInputArgumentTables.clear();
		m_lightingFeature.lightingArgumentLayout = {};
		m_postProcessFeature.finalColorInputArgumentLayout = {};
		m_lightingFeature.lightingSceneArgumentLayout = {};
		m_data.m_linearClampSamplerHandle = {};
		m_data.m_linearRepeatSamplerHandle = {};
		m_shadowFeature.shadowPointClampSamplerHandle = {};
		m_lightingFeature.iblCubeSamplerHandle = {};
		m_lightingFeature.iblLutSamplerHandle = {};
		m_lightingFeature.lightCoarseCullingBufferHandles.clear();
		m_lightingFeature.lightCoarseCullingArgumentTables.clear();
		m_lightingFeature.lightCoarseCullingArgumentLayout = {};
		m_lightingFeature.lightPipelineArgumentLayouts = {};
		m_postProcessFeature.finalColorPipelineArgumentLayouts = {};
		m_lightingFeature.lightResources.deinit();
		m_lightingFeature.pointLights.clear();
		m_lightingFeature.spotLights.clear();
	}

	rhi::ArgumentTableHandle LightingSetup::getCurrentLightCullingArgumentTable() const
	{
		const uint32_t frameIndex = m_deviceState.getCurrentFrameIndexHint();
		return frameIndex < m_lightingFeature.lightCoarseCullingArgumentTables.size()
			       ? m_lightingFeature.lightCoarseCullingArgumentTables[frameIndex]
			       : rhi::ArgumentTableHandle{};
	}

	void LightingSetup::updateLightingArgumentTable(IndirectLighting& gi,
		uint32_t frameIndex, const FlaxGIOutputSnapshot& flaxOutput)
	{
		if (frameIndex >= m_lightingFeature.lightingInputArgumentTables.size() || m_lightingFeature.lightingInputArgumentTables[frameIndex].isNull())
		{
			return;
		}

		if (m_data.m_frameTargets.surface.sceneDepthView.isNull() || m_data.m_frameTargets.surface.sceneColorHdrView.isNull())
		{
			return;
		}
#ifndef MGIP_TILE_DEFERRED
		for (uint32_t i = 0; i < kPackedGBufferTargetCount; ++i)
		{
			if (m_data.m_frameTargets.surface.gbufferViews[i].isNull())
			{
				return;
			}
		}

#endif
		const auto viewOr = [](rhi::TextureViewHandle h, rhi::TextureViewHandle fb) { return h.isNull() ? fb : h; };

#ifdef MGIP_TILE_DEFERRED
        // Local attachments are discarded. They cannot back sampled slots in later passes.
        const auto fallbackColor = m_lightingFeature.iblResources.getDFGLUTView();
        if (fallbackColor.isNull()) throw std::runtime_error("Missing resident lighting placeholder");
#else
        const rhi::TextureViewHandle fallbackColor = m_data.m_frameTargets.surface.gbufferViews[0];
#endif
		const rhi::TextureViewHandle fallbackDepth = m_data.m_frameTargets.surface.sceneDepthView;
		std::array<rhi::TextureViewHandle, kLightPassTextureCount> texViews{};
		for (uint32_t i = 0; i < kPackedGBufferTargetCount; ++i)
		{
			texViews[i] = m_data.m_frameTargets.surface.gbufferViews[i];
		}
		texViews[kLightPassDepthTextureIndex] = m_data.m_frameTargets.surface.sceneDepthView;
		texViews[kLightPassSceneColorHdrIndex] = m_data.m_frameTargets.surface.sceneColorHdrView;
		texViews[kLightPassBloomHalfIndex] = viewOr(m_postProcessFeature.postProcessTargets.bloomHalfView, fallbackColor);
		texViews[kLightPassBloomQuarterIndex] = viewOr(m_postProcessFeature.postProcessTargets.bloomQuarterView, fallbackColor);
		texViews[kLightPassBloomEighthIndex] = viewOr(m_postProcessFeature.postProcessTargets.bloomEighthView, fallbackColor);
		texViews[kLightPassBloomSixteenthIndex] = viewOr(m_postProcessFeature.postProcessTargets.bloomSixteenthView, fallbackColor);
		texViews[kLightPassBloomThirtySecondIndex] = viewOr(m_postProcessFeature.postProcessTargets.bloomThirtySecondView, fallbackColor);
		texViews[kLightPassBloomUpsampleSixteenthIndex] = viewOr(
			m_postProcessFeature.postProcessTargets.bloomUpsampleSixteenthView, fallbackColor);
		texViews[kLightPassBloomUpsampleEighthIndex] =
			viewOr(m_postProcessFeature.postProcessTargets.bloomUpsampleEighthView, fallbackColor);
		texViews[kLightPassBloomUpsampleQuarterIndex] = viewOr(m_postProcessFeature.postProcessTargets.bloomUpsampleQuarterView,
		                                                                fallbackColor);
		texViews[kLightPassBloomOutputIndex] = viewOr(m_postProcessFeature.postProcessTargets.bloomOutputView, fallbackColor);
		texViews[kLightPassColorGradingLutIndex] = viewOr(m_postProcessFeature.postProcessTargets.colorGradingLutView, fallbackColor);
		texViews[kLightPassVelocityIndex] = viewOr(m_data.m_frameTargets.temporal.velocityView, fallbackColor);
		texViews[kLightPassHistoryReadIndex] = m_screenSpaceFeature.targets.selected.history
			? viewOr(m_data.m_frameTargets.temporal.sceneColorHistoryReadView, fallbackColor) : fallbackColor;
		texViews[kLightPassHistoryWriteIndex] = m_screenSpaceFeature.targets.selected.history
			? viewOr(m_data.m_frameTargets.temporal.sceneColorHistoryWriteView, fallbackColor) : fallbackColor;
		texViews[kLightPassIBLEnvironmentIndex] = viewOr(m_lightingFeature.iblEnvironmentView, fallbackColor);
		texViews[kLightPassAOIndex] = gi.isRTAOActive()
			? viewOr((m_rays ? m_rays->passes.stochasticDirectLightFeature.getRTAOResolvedView() : rhi::TextureViewHandle{}), fallbackDepth)
			: viewOr(m_screenSpaceFeature.targets.aoDenoisedView, fallbackDepth);
		texViews[kLightPassSSRIndex] = viewOr(m_screenSpaceFeature.targets.ssrDenoisedView, fallbackColor);
		// T5.1: lighting samples the batch-6 denoised resolved targets.
		texViews[kLightPassRTGIIrradianceIndex] = viewOr(m_reconstructionFeature.targets.rtgiDiffuseResolvedView, fallbackColor);
		texViews[kLightPassRTReflectionIndex] = viewOr(m_reconstructionFeature.targets.rtReflectionResolvedView, fallbackColor);
		// T6.3 debug views: raw diffuse / raw reflection / latest temporal history.
		texViews[kLightPassRTGIDiffuseRawIndex] = viewOr(m_policy.targets.rtgiDiffuseRawView, fallbackColor);
		texViews[kLightPassRTReflectionRawIndex] = viewOr(m_policy.targets.rtReflectionRawView, fallbackColor);
		texViews[kLightPassRTGIHistoryIndex] = viewOr(
			m_reconstructionFeature.targets.rtgiDiffuseHistoryView[static_cast<uint32_t>((m_reconstructionFeature.history.frame.temporalFrameCounter & 1u) ^ 1u)],
			fallbackColor);
		// Phase 3C: 2.B Stochastic RT Direct Lighting resolved targets.
		texViews[kLightPassRTDirectDiffuseIndex] = viewOr(
			(m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectDiffuseResolvedView() : rhi::TextureViewHandle{}), fallbackColor);
		texViews[kLightPassRTDirectSpecularIndex] = viewOr(
			(m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectSpecularResolvedView() : rhi::TextureViewHandle{}), fallbackColor);
		// Slots 21-22 remain placeholder-bound until the lighting table is decoupled;
		// FlaxGI binds its published atlases at slots 23-25.
		texViews[kLightPassDDGIIrradianceIndex] = fallbackColor;
		texViews[kLightPassDDGIDepthIndex] = fallbackColor;
		const rhi::TextureViewHandle flaxDataView = m_radianceCacheFeature.hasProbes() && flaxOutput.isValid()
			? m_radianceCacheFeature.probeData() : rhi::TextureViewHandle{};
		const rhi::TextureViewHandle flaxDistanceView = m_radianceCacheFeature.hasProbes() && flaxOutput.isValid()
			? m_radianceCacheFeature.probeDistance(flaxOutput.atlas.parity)
			: rhi::TextureViewHandle{};
		const rhi::TextureViewHandle flaxIrradianceView = m_radianceCacheFeature.hasProbes() && flaxOutput.isValid()
			? m_radianceCacheFeature.probeIrradiance(flaxOutput.atlas.parity)
			: rhi::TextureViewHandle{};
		texViews[kLightPassFlaxProbesDataIndex] = viewOr(flaxDataView, fallbackColor);
		texViews[kLightPassFlaxProbesDistanceIndex] = viewOr(flaxDistanceView, fallbackColor);
		texViews[kLightPassFlaxProbesIrradianceIndex] = viewOr(flaxIrradianceView, fallbackColor);

		const rhi::TextureViewHandle shadowView = viewOr(getShadowMapView(), fallbackDepth);

		// IBLResources now owns RHI sampler handles directly; cache them lazily so the
		// lighting table can fall back before the IBL resources finish initializing.
		if (m_lightingFeature.iblCubeSamplerHandle.isNull())
		{
			m_lightingFeature.iblCubeSamplerHandle = m_lightingFeature.iblResources.getCubeMapSampler();
		}
		if (m_lightingFeature.iblLutSamplerHandle.isNull())
		{
			m_lightingFeature.iblLutSamplerHandle = m_lightingFeature.iblResources.getLUTSampler();
		}
		const rhi::SamplerHandle iblCubeSampler = m_lightingFeature.iblCubeSamplerHandle.isNull()
			                                          ? m_data.m_linearClampSamplerHandle
			                                          : m_lightingFeature.iblCubeSamplerHandle;
		const rhi::SamplerHandle iblLutSampler = m_lightingFeature.iblLutSamplerHandle.isNull()
			                                         ? m_data.m_linearClampSamplerHandle
			                                         : m_lightingFeature.iblLutSamplerHandle;

#ifdef MGIP_TILE_DEFERRED
        for (uint32_t i = 0; i <= kLightPassDepthTextureIndex; ++i)
            texViews[i] = fallbackColor;
        texViews[kLightPassAOIndex] = fallbackColor;
        // Tile lighting and screen-space reflection are mutually exclusive.
        texViews[kLightPassSSRIndex] = viewOr(m_lightingFeature.localProbeView, fallbackColor);
        // Tile has no live DDGI atlas. Its slot carries the baked diffuse field.
        texViews[kLightPassDDGIIrradianceIndex] = viewOr(m_lightingFeature.bistroDuskView, fallbackColor);
#endif
		const bool useSeparateSamplerBinding =
			m_submission.getRHIDevice().getBackendInfo().type == rhi::BackendType::metal;
		std::vector<rhi::ArgumentWrite> writes;
		writes.reserve(kLightPassTextureCount + 5);
		for (uint32_t i = 0; i < kLightPassTextureCount; ++i)
		{
			writes.push_back(rhi::ArgumentWrite{
				.binding = shaderio::LBindTextures,
				.arrayElement = i,
				.type = useSeparateSamplerBinding
					? rhi::ArgumentType::sampledTexture
					: rhi::ArgumentType::combinedImageSampler,
				.textureView = texViews[i],
				.sampler = useSeparateSamplerBinding
					? rhi::SamplerHandle{}
                    : (texViews[i] == fallbackDepth
                        ? m_shadowFeature.shadowPointClampSamplerHandle
                        : m_data.m_linearClampSamplerHandle),
			});
		}
		if (useSeparateSamplerBinding)
		{
			writes.push_back(rhi::ArgumentWrite{
				.binding = shaderio::LBindSharedTextureSampler,
				.type = rhi::ArgumentType::sampler,
				.sampler = m_data.m_linearClampSamplerHandle,
			});
		}
		// FlaxDDGI atlases live in the General resource state (compute storage
		// writes), so their sampled descriptors must use the readWrite intent.
		if (!flaxDataView.isNull())
		{
			writes[kLightPassFlaxProbesDataIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		if (!flaxDistanceView.isNull())
		{
			writes[kLightPassFlaxProbesDistanceIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		if (!flaxIrradianceView.isNull())
		{
			writes[kLightPassFlaxProbesIrradianceIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		if (!m_reconstructionFeature.targets.rtgiDiffuseResolvedView.isNull())
		{
			writes[kLightPassRTGIIrradianceIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		if (!m_reconstructionFeature.targets.rtReflectionResolvedView.isNull())
		{
			writes[kLightPassRTReflectionIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		if (!m_policy.targets.rtgiDiffuseRawView.isNull())
		{
			writes[kLightPassRTGIDiffuseRawIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		if (!m_policy.targets.rtReflectionRawView.isNull())
		{
			writes[kLightPassRTReflectionRawIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		if (!m_reconstructionFeature.targets.rtgiDiffuseHistoryView[static_cast<uint32_t>((m_reconstructionFeature.history.frame.temporalFrameCounter & 1u) ^ 1u)].isNull())
		{
			writes[kLightPassRTGIHistoryIndex].accessIntent = rhi::ArgumentAccessIntent::readWrite;
		}
		writes.push_back(rhi::ArgumentWrite{
			.binding = shaderio::LBindShadowMap, .type = rhi::ArgumentType::combinedImageSampler,
			.textureView = shadowView, .sampler = m_shadowFeature.shadowPointClampSamplerHandle
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = shaderio::LBindIBLIrradiance, .type = rhi::ArgumentType::combinedImageSampler,
			.textureView = m_lightingFeature.iblResources.getIrradianceMapView(), .sampler = iblCubeSampler
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = shaderio::LBindIBLPrefiltered, .type = rhi::ArgumentType::combinedImageSampler,
			.textureView = m_lightingFeature.iblResources.getPrefilteredMapView(), .sampler = iblCubeSampler
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = shaderio::LBindIBLBrdfLut, .type = rhi::ArgumentType::combinedImageSampler,
			.textureView = m_lightingFeature.iblResources.getDFGLUTView(), .sampler = iblLutSampler
		});

		// Composite never samples intermediate bloom attachments.
		auto compositeWrites = writes;
#ifdef MGIP_TILE_DEFERRED
        compositeWrites[kLightPassAOIndex].textureView = viewOr(m_screenSpaceFeature.targets.aoDenoisedView, fallbackColor);
#endif
		for (uint32_t slot = kLightPassBloomEighthIndex; slot <= kLightPassBloomUpsampleQuarterIndex; ++slot)
			compositeWrites[slot].textureView = fallbackColor;
		m_deviceState.updateArgumentTable(m_lightingFeature.lightingInputArgumentTables[frameIndex], compositeWrites.data(),
		                               static_cast<uint32_t>(writes.size()));

		// Lighting-pass copy: swap the live colour target view for a read-only one so the
		// descriptor stays legal while the pass renders into that target. Only this pass
		// uses the copy, so the shared table keeps the real view for downstream passes.
		if (frameIndex < m_lightingFeature.lightOpaqueInputArgumentTables.size()
			&& !m_lightingFeature.lightOpaqueInputArgumentTables[frameIndex].isNull())
		{
			// Slots that are render targets (or storage images) in some other pass of this
			// frame. A descriptor's imageLayout is fixed when the table is written, and must
			// agree with the layout the image actually has. So a pass that renders into such
			// a target must not bind it as a sample source -- even when its shader never reads
			// it, because Vulkan validation records the descriptor's layout as the image's
			// known layout and then reports the owning pass's barrier as a mismatch
			// (VUID-VkImageMemoryBarrier2-oldLayout-01197 / ...-imageLayout-00344).
			const auto isBloomSlot = [](uint32_t slot)
			{
				return slot >= kLightPassBloomHalfIndex
					&& slot <= kLightPassBloomOutputIndex
					&& slot != kLightPassVelocityIndex
					&& slot != kLightPassHistoryReadIndex
					&& slot != kLightPassHistoryWriteIndex
					&& slot != kLightPassIBLEnvironmentIndex
					&& slot != kLightPassAOIndex
					&& slot != kLightPassSSRIndex;
			};
			const auto isRenderTargetSlot = [](uint32_t slot)
			{
				if (slot == kLightPassSceneColorHdrIndex
					|| slot == kLightPassVelocityIndex
					|| slot == kLightPassHistoryReadIndex
					|| slot == kLightPassHistoryWriteIndex)
				{
					return true;
				}
				if (slot < kLightPassBloomHalfIndex
					|| slot > kLightPassBloomOutputIndex)
				{
					return false;
				}
				// The bloom range also contains velocity/history/IBL/AO/SSR slots.
				return slot == kLightPassBloomHalfIndex
					|| slot == kLightPassBloomQuarterIndex
					|| slot == kLightPassBloomEighthIndex
					|| slot == kLightPassBloomSixteenthIndex
					|| slot == kLightPassBloomThirtySecondIndex
					|| slot == kLightPassBloomUpsampleSixteenthIndex
					|| slot == kLightPassBloomUpsampleEighthIndex
					|| slot == kLightPassBloomUpsampleQuarterIndex
					|| slot == kLightPassBloomOutputIndex;
			};

			// Variant A: passes that sample none of those slots (light, sky, skybox, forward,
			// velocity, culling, AO, SSR). The bloom downsample samples the bloom slots and must
			// use the full table.
			std::vector<rhi::ArgumentWrite> lightWrites = writes;
			for (rhi::ArgumentWrite& write : lightWrites)
			{
#ifdef MGIP_SHADOW_GATHER_COMPARE
				if (write.binding == shaderio::LBindShadowMap)
					write.sampler = m_shadowFeature.shadowComparisonSampler;
#endif
				if (write.binding == static_cast<uint32_t>(shaderio::LBindTextures)
					&& isRenderTargetSlot(write.arrayElement))
				{
					write.textureView = fallbackColor;
				}
			}
			m_deviceState.updateArgumentTable(m_lightingFeature.lightOpaqueInputArgumentTables[frameIndex], lightWrites.data(),
			                               static_cast<uint32_t>(lightWrites.size()));

			// Variant B: the bloom prefilter samples scene colour and the history write image
			// but renders into the bloom mip chain, so only the bloom slots substitute.
			if (frameIndex < m_postProcessFeature.bloomPrefilterArgumentTables.size()
				&& !m_postProcessFeature.bloomPrefilterArgumentTables[frameIndex].isNull())
			{
				std::vector<rhi::ArgumentWrite> bloomWrites = writes;
				for (rhi::ArgumentWrite& write : bloomWrites)
				{
					if (write.binding == static_cast<uint32_t>(shaderio::LBindTextures)
						&& (isBloomSlot(write.arrayElement) || write.arrayElement == kLightPassVelocityIndex))
					{
						write.textureView = fallbackColor;
					}
				}
				m_deviceState.updateArgumentTable(m_postProcessFeature.bloomPrefilterArgumentTables[frameIndex], bloomWrites.data(),
				                               static_cast<uint32_t>(bloomWrites.size()));
			}
		}

		if (frameIndex < m_postProcessFeature.bloomStepInputArgumentTables.size())
		{
			constexpr std::array<std::array<uint32_t, 2>, 4> bloomStepInputSources{{
				{{kLightPassBloomHalfIndex, ~0u}},
				{{kLightPassBloomQuarterIndex, ~0u}},
				{{kLightPassBloomQuarterIndex, kLightPassBloomEighthIndex}},
				{{kLightPassBloomHalfIndex, kLightPassBloomUpsampleQuarterIndex}},
			}};
			for (uint32_t step = 0; step < 4u; ++step)
			{
				const rhi::ArgumentTableHandle stepTable = m_postProcessFeature.bloomStepInputArgumentTables[frameIndex][step];
				if (stepTable.isNull())
				{
					continue;
				}
				std::array<rhi::ArgumentWrite, kLightPassTextureCount + 5> stepWrites{};
				for (size_t writeIndex = 0; writeIndex < writes.size(); ++writeIndex)
				{
					stepWrites[writeIndex] = writes[writeIndex];
				}
				const uint32_t sourceIndex = bloomStepInputSources[step][0];
				const uint32_t lowerIndex = bloomStepInputSources[step][1];
				const rhi::ArgumentWrite sourceWrite = writes[sourceIndex];
				for (uint32_t textureIndex = 0; textureIndex < kLightPassTextureCount; ++textureIndex)
				{
					if (textureIndex == sourceIndex || textureIndex == lowerIndex)
					{
						continue;
					}
					stepWrites[textureIndex] = sourceWrite;
					stepWrites[textureIndex].arrayElement = textureIndex;
				}
				m_deviceState.updateArgumentTable(stepTable, stepWrites.data(),
				                               static_cast<uint32_t>(writes.size()));
			}
		}

		// TAA binds only its declared inputs. Reuse the scene colour descriptor for
		// every other texture slot, including the live history attachment. The shared
		// table already has its full set of views for downstream passes.
		if (frameIndex < m_reconstructionFeature.taaResolveInputArgumentTables.size()
			&& !m_reconstructionFeature.taaResolveInputArgumentTables[frameIndex].isNull())
		{
			std::array<rhi::ArgumentWrite, kLightPassTextureCount + 5> taaWrites{};
			for (size_t writeIndex = 0; writeIndex < writes.size(); ++writeIndex)
			{
				taaWrites[writeIndex] = writes[writeIndex];
			}
			for (uint32_t i = 0; i < kLightPassTextureCount; ++i)
			{
				if (i == kLightPassDepthTextureIndex
					|| i == kLightPassSceneColorHdrIndex
					|| i == kLightPassHistoryReadIndex
					|| i == kLightPassVelocityIndex)
				{
					continue;
				}

				taaWrites[i] = writes[kLightPassSceneColorHdrIndex];
				taaWrites[i].arrayElement = i;
			}
			#ifdef MGIP_TILE_DEFERRED
            taaWrites[kLightPassDepthTextureIndex].textureView = fallbackDepth;
            taaWrites[kLightPassDepthTextureIndex].sampler = m_shadowFeature.shadowPointClampSamplerHandle;
            taaWrites[kLightPassVelocityIndex].sampler = m_shadowFeature.shadowPointClampSamplerHandle;
#endif
            m_deviceState.updateArgumentTable(m_reconstructionFeature.taaResolveInputArgumentTables[frameIndex], taaWrites.data(),
			                               static_cast<uint32_t>(writes.size()));
		}

		if (frameIndex < m_postProcessFeature.finalColorInputArgumentTables.size()
			&& !m_postProcessFeature.finalColorInputArgumentTables[frameIndex].isNull())
		{
			constexpr uint32_t kDxcSamplerBinding = 12u;
			std::vector<rhi::ArgumentWrite> finalColorWrites;
			finalColorWrites.reserve(kLightPassTextureCount * 2u);
			for (uint32_t i = 0; i < kLightPassTextureCount; ++i)
			{
				finalColorWrites.push_back(rhi::ArgumentWrite{
					.binding = shaderio::LBindTextures,
					.arrayElement = i,
					.type = rhi::ArgumentType::sampledTexture,
					.textureView = texViews[i],
					.accessIntent = writes[i].accessIntent,
				});
				finalColorWrites.push_back(rhi::ArgumentWrite{
					.binding = kDxcSamplerBinding,
					.arrayElement = i,
					.type = rhi::ArgumentType::sampler,
					.sampler = m_data.m_linearClampSamplerHandle,
				});
			}
			m_deviceState.updateArgumentTable(
				m_postProcessFeature.finalColorInputArgumentTables[frameIndex], finalColorWrites.data(),
				static_cast<uint32_t>(finalColorWrites.size()));
		}
		// Buffer bindings 2-8 are written once in initLightingResources (stable light-resource
		// buffers); the coarse-culling table is likewise written once there.
	}

	void LightingSetup::initLightingPipelines()
	{
		lightingPipelines().build();
		syncLightingPassBindings(m_deviceState.getCurrentFrameIndexHint());
	}

	void LightingSetup::shutdownLightingPipelines()
	{
		lightingPipelines().destroy();
	}

} // namespace demo
