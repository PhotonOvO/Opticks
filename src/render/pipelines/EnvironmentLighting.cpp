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
#include <cstdlib>
#include <span>
#include <unordered_map>
#include <utility>

namespace demo
{
	using namespace frame_detail;
	void LightingSetup::initIBLResources()
	{
		VKDEMO_CPU_SCOPE("Renderer.InitIBLResources");
		shutdownIBLResources();
		m_lightingFeature.iblEnvironmentPath = defaultEnvironmentPath().string();
		m_lightingFeature.iblEnvironmentStatus = "Using flat ambient fallback";
		m_lightingFeature.iblUsingFallback = true;

		const auto initFallbackSplitSumResources = [&]()
		{
			IBLResources::CreateInfo fallbackInfo{
				.cubeMapSize = 128,
				.dfgLUTSize = 256,
			};
			m_peerScene.executeUploadCommand([&](rhi::CommandBuffer& cmdBuffer)
			{
				m_lightingFeature.iblResources.init(m_submission.getRHIDevice(),
				                    cmdBuffer,
				                    fallbackInfo);
			});
		};

		Ktx2Loader loader;
		Ktx2Loader::Ktx2Texture texture{};
		const std::filesystem::path path(m_lightingFeature.iblEnvironmentPath);
		if (!std::filesystem::exists(path))
		{
			m_lightingFeature.iblEnvironmentStatus = "KTX2 environment not found: " + path.string();
			LOGW("%s", m_lightingFeature.iblEnvironmentStatus.c_str());
			initFallbackSplitSumResources();
			return;
		}
		if (!loader.load(path, texture) || texture.data.empty() || texture.width == 0 || texture.height == 0)
		{
			m_lightingFeature.iblEnvironmentStatus = "Failed to load Renderer IBL KTX2: " + loader.getLastError();
			LOGW("%s", m_lightingFeature.iblEnvironmentStatus.c_str());
			initFallbackSplitSumResources();
			return;
		}

        auto uploadPanorama = [&](const Ktx2Loader::Ktx2Texture& texture, const char* name,
                                  rhi::TextureHandle& image, rhi::TextureViewHandle& view) {
			const rhi::TextureDesc environmentDesc{
				.dimension = rhi::TextureDimension::e2D,
				.format = texture.format,
				.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::transferDst,
				.extent = {texture.width, texture.height, 1},
				.mipLevels = std::max(1u, texture.mipLevels),
				.arrayLayers = 1,
				.debugName = name,
			};
			const uint32_t environmentMipLevels = environmentDesc.mipLevels;
			bool footprintValid = texture.mipOffsets.size() >= environmentMipLevels &&
				texture.mipSizes.size() >= environmentMipLevels;
			for (uint32_t level = 0u; footprintValid && level < environmentMipLevels; ++level)
			{
				const uint64_t offset = texture.mipOffsets[level];
				const uint64_t declaredBytes = texture.mipSizes[level];
				const rhi::BufferTextureCopyDesc region{
					.bufferOffset = offset,
					.aspect = rhi::TextureAspect::color,
					.mipLevel = level,
					.layerCount = 1u,
					.width = textureUploadMipExtent(texture.width, level),
					.height = textureUploadMipExtent(texture.height, level),
					.depth = 1u,
				};
				const TextureUploadValidationResult validation = validateTextureUploadRegion(
					environmentDesc,
					region,
					0u,
					static_cast<uint64_t>(texture.data.size()),
					static_cast<uint64_t>(texture.data.size()));
				footprintValid = declaredBytes != 0u && offset <= texture.data.size() &&
					declaredBytes <= texture.data.size() - offset && validation.valid() &&
					validation.requiredBytes <= declaredBytes;
			}
			if (!footprintValid)
			{
				m_lightingFeature.iblEnvironmentStatus = "Rejected Renderer IBL KTX2 texture footprint";
				LOGW("%s", m_lightingFeature.iblEnvironmentStatus.c_str());
				return false;
			}

			image = m_submission.getRHIDevice().createTexture(environmentDesc);
			const rhi::TextureHandle environmentImageHandle = image;
			m_peerScene.executeUploadCommand([&](rhi::CommandBuffer& cmdBuffer)
			{
				BatchUploadContext upload;
				upload.init(m_submission.getRHIDevice(), static_cast<uint64_t>(texture.data.size()));
				const BatchUploadContext::Slice slice = upload.allocate(texture.data.size(), 1u);
				const std::span<const std::byte> payload{
					reinterpret_cast<const std::byte*>(texture.data.data()), texture.data.size()};
				upload.copyToSlices(std::span<const BatchUploadContext::Slice>(&slice, 1),
				                    std::span<const std::span<const std::byte>>(&payload, 1));
				const rhi::TextureBarrier initBarrier{
					.texture = environmentImageHandle,
					.before = rhi::ResourceState::Undefined,
					.after = rhi::ResourceState::TransferDst,
					.range = {
						.aspect = rhi::TextureAspect::color,
						.baseMipLevel = 0,
						.levelCount = std::max(1u, texture.mipLevels),
						.baseArrayLayer = 0,
						.layerCount = 1
					},
				};
				cmdBuffer.resourceBarrier(std::span{&initBarrier, 1}, {});
				for (uint32_t level = 0; level < environmentMipLevels; ++level)
				{
					const uint64_t offset = texture.mipOffsets[level];
					rhi::BufferTextureCopyDesc region{
						.bufferOffset = offset,
						.texture = environmentImageHandle,
						.aspect = rhi::TextureAspect::color,
						.mipLevel = level,
						.baseArrayLayer = 0,
						.layerCount = 1,
						.width = textureUploadMipExtent(texture.width, level),
						.height = textureUploadMipExtent(texture.height, level),
						.depth = 1,
					};
					const TextureUploadValidationResult recorded = upload.recordTextureUpload(
						slice, environmentImageHandle, environmentDesc, region);
					ASSERT(recorded.valid(), "Preflighted IBL KTX mip changed before command recording");
				}
				upload.executeUploads(cmdBuffer);
				rhi::TextureBarrier sampleBarrier = initBarrier;
				sampleBarrier.before = rhi::ResourceState::TransferDst;
				sampleBarrier.after = rhi::ResourceState::ShaderRead;
				cmdBuffer.resourceBarrier(std::span{&sampleBarrier, 1}, {});
				rhi::BufferHandle staging = upload.releaseStagingBuffer();
				if (!staging.isNull())
				{
					m_peerScene.m_rhiStagingBuffers.push_back(staging);
				}
			});

			view = m_submission.getRHIDevice().createTextureView(rhi::TextureViewCreateDesc{
				.image = image,
				.format = texture.format,
				.viewType = rhi::ImageViewType::e2D,
				.aspect = rhi::TextureAspect::color,
				.levelCount = std::max(1u, texture.mipLevels),
				.layerCount = 1,
			});
            return true;
        };
        if(!uploadPanorama(texture,"IBL_Environment",m_lightingFeature.iblEnvironmentImage,
                           m_lightingFeature.iblEnvironmentView)) {
            initFallbackSplitSumResources();
            return;
        }
#ifdef MGIP_TILE_DEFERRED
        const auto probePath = path.parent_path() / "probe.ktx2";
        if(std::filesystem::is_regular_file(probePath)) {
            Ktx2Loader::Ktx2Texture probe{};
            if(!loader.load(probePath,probe) || probe.format != rhi::TextureFormat::rgba16Sfloat ||
               !uploadPanorama(probe,"ReflectionProbe",m_lightingFeature.localProbeImage,m_lightingFeature.localProbeView))
                throw std::runtime_error("Invalid reflection probe: " + probePath.string());
            m_lightingFeature.localProbeMips = probe.mipLevels;
            LOGI("Local reflection probe %ux%u mips=%u",probe.width,probe.height,probe.mipLevels);
        }
        const auto duskPath = path.parent_path() / "bistro_dusk.ktx2";
        if (std::getenv("MGIP_BISTRO_DUSK"))
        {
            Ktx2Loader::Ktx2Texture field{};
            if (!loader.load(duskPath,field) || field.format != rhi::TextureFormat::rgba16Sfloat ||
                field.width != 128 || field.height != 2048 ||
                !uploadPanorama(field,"BistroDiffuse",m_lightingFeature.bistroDuskImage,m_lightingFeature.bistroDuskView))
                throw std::runtime_error("Invalid Bistro lighting field: " + duskPath.string());
            LOGI("Bistro diffuse field %ux%u", field.width, field.height);
        }
#endif
		m_lightingFeature.iblEnvironmentFormat = texture.format;
		m_lightingFeature.iblEnvironmentExtent = {texture.width, texture.height};
		m_lightingFeature.iblEnvironmentMipCount = std::max(1u, texture.mipLevels);
		m_lightingFeature.iblEnvironmentEstimatedBytes = static_cast<uint64_t>(texture.data.size());
		m_lightingFeature.iblEnvironmentLoaded = true;
		m_lightingFeature.iblUsingFallback = false;
		IBLResources::CreateInfo iblCreateInfo{
			.cubeMapSize = 128,
			.dfgLUTSize = 256,
			.sourceEnvironmentView = m_lightingFeature.iblEnvironmentView,
			.sourceWidth = texture.width,
			.sourceHeight = texture.height,
			.sourceMipCount = std::max(1u, texture.mipLevels),
#ifdef MGIP_COMPACT_RASTER
            .irradianceSampleCount=64, .prefilterSampleCount=64, .brdfSampleCount=128,
#endif
		};
		m_peerScene.executeUploadCommand([&](rhi::CommandBuffer& cmdBuffer)
		{
			m_lightingFeature.iblResources.init(m_submission.getRHIDevice(),
			                    cmdBuffer,
			                    iblCreateInfo);
		});

		m_lightingFeature.iblEnvironmentStatus = m_lightingFeature.iblResources.isSplitSumReady()
			                         ? "Loaded Renderer equirect HDR KTX2 with split-sum IBL"
			                         : "Loaded Renderer equirect HDR KTX2; split-sum IBL unavailable";
		LOGI("Loaded Renderer equirect IBL %s (%ux%u, %u mips, %.2f MiB); split-sum %s",
		     m_lightingFeature.iblEnvironmentPath.c_str(),
		     m_lightingFeature.iblEnvironmentExtent.width,
		     m_lightingFeature.iblEnvironmentExtent.height,
		     m_lightingFeature.iblEnvironmentMipCount,
		     static_cast<double>(m_lightingFeature.iblEnvironmentEstimatedBytes) / (1024.0 * 1024.0),
		     m_lightingFeature.iblResources.isSplitSumReady() ? "ready" : "unavailable");
	}

	void LightingSetup::shutdownIBLResources()
	{
		m_lightingFeature.iblResources.deinit();
        if(!m_lightingFeature.localProbeView.isNull())
            m_submission.getRHIDevice().destroyTextureView(m_lightingFeature.localProbeView);
        if(!m_lightingFeature.localProbeImage.isNull())
            m_submission.getRHIDevice().destroyTexture(m_lightingFeature.localProbeImage);
        m_lightingFeature.localProbeView = {};
        m_lightingFeature.localProbeImage = {};
        m_lightingFeature.localProbeMips = 0;
#ifdef MGIP_TILE_DEFERRED
        if (!m_lightingFeature.bistroDuskView.isNull())
            m_submission.getRHIDevice().destroyTextureView(m_lightingFeature.bistroDuskView);
        if (!m_lightingFeature.bistroDuskImage.isNull())
            m_submission.getRHIDevice().destroyTexture(m_lightingFeature.bistroDuskImage);
        m_lightingFeature.bistroDuskView = {};
        m_lightingFeature.bistroDuskImage = {};
#endif
		if (!m_lightingFeature.iblEnvironmentView.isNull())
		{
			m_submission.getRHIDevice().destroyTextureView(m_lightingFeature.iblEnvironmentView);
			m_lightingFeature.iblEnvironmentView = {};
		}
		if (!m_lightingFeature.iblEnvironmentImage.isNull())
		{
			m_submission.getRHIDevice().destroyTexture(m_lightingFeature.iblEnvironmentImage);
			m_lightingFeature.iblEnvironmentImage = {};
		}
		m_lightingFeature.iblEnvironmentFormat = rhi::TextureFormat::undefined;
		m_lightingFeature.iblEnvironmentExtent = {};
		m_lightingFeature.iblEnvironmentMipCount = 0;
		m_lightingFeature.iblEnvironmentEstimatedBytes = 0;
		m_lightingFeature.iblEnvironmentLoaded = false;
		m_lightingFeature.cachedIBLEnvironmentEnabled = false;
		m_lightingFeature.iblUsingFallback = true;
		for (rhi::BufferHandle staging : m_peerScene.m_rhiStagingBuffers)
		{
			if (!staging.isNull())
			{
				m_submission.getRHIDevice().destroyBuffer(staging);
			}
		}
		m_peerScene.m_rhiStagingBuffers.clear();
	}

}
