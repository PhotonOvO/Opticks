#include "FrameSubmission.h"
#ifdef MGIP_OPAQUE_PROBE
#include "../diagnostics/OpaqueProbe.h"
#endif
#if defined(MGIP_OPAQUE_PROBE) || defined(MGIP_FRAME_TRACE)
#include "../../core/FrameTrace.h"
#endif
#include "../gpu_scene/SceneAssetResources.h"
#include <utility>

#include <cstdlib>
#include "../../rhi/RHIFactory.h"
#include "../view/ClipSpaceConvention.h"
#include "../resources/BatchUploadContext.h"
#include "../../core/ProfilerMarkers.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numeric>
#include <random>
#include <type_traits>
#include <unordered_map>

#include "FrameBufferWrites.h"
namespace demo
{
using namespace frame_detail;
	namespace
	{
		const auto s_vertices = std::to_array<shaderio::Vertex>({
			{{0.0F, -0.5F, 0.5F}, {1.0F, 0.0F, 0.0F}, {0.5F, 0.5F}},
			{{-0.5F, 0.5F, 0.5F}, {0.0F, 0.0F, 1.0F}, {0.5F, 0.5F}},
			{{0.5F, 0.5F, 0.5F}, {0.0F, 1.0F, 0.0F}, {0.5F, 0.5F}},
			{{0.1F, -0.4F, 0.75F}, {0.3F, 0.3F, 0.3F}, {0.5F, 1.0F}},
			{{-0.4F, 0.6F, 0.25F}, {1.0F, 1.0F, 1.0F}, {1.0F, 0.0F}},
			{{0.6F, 0.6F, 0.75F}, {0.7F, 0.7F, 0.7F}, {0.0F, 0.0F}},
		});

		const auto s_points = std::to_array<glm::vec2>(
			{{0.05F, 0.0F}, {-0.05F, 0.0F}, {0.0F, -0.05F}, {0.0F, 0.05F}});

		constexpr uint32_t kPerFrameTransientAllocatorSize = 4u << 20;
		constexpr uint32_t kLightCoarseCullingThreadCount = 64;

		[[nodiscard]] bool hasStencilComponent(rhi::TextureFormat format)
		{
			switch (format)
			{
			case rhi::TextureFormat::d24UnormS8:
			case rhi::TextureFormat::d32SfloatS8:
				return true;
			default:
				return false;
			}
		}

		[[nodiscard]] rhi::TextureFormat findPortableDepthFormat(rhi::Device& device)
		{
			// Reversed-Z [0,1] (near=0.1, far=100) requires floating-point depth: D16_UNORM
			// quantizes world-space depth to 1.5–10 cm beyond 10 m, causing depth-prepass/GBuffer
			// Z-fighting, CSM shadow acne, RT ray self-intersection flickering, and pixel-format
			// mismatches with MetalFX (Depth32Float).
			for (rhi::TextureFormat fmt : {
					 rhi::TextureFormat::d32Sfloat,
					 rhi::TextureFormat::d32SfloatS8,
					 rhi::TextureFormat::d24UnormS8,
					 rhi::TextureFormat::d16Unorm,
				 })
			{
				if (device.isFormatSupported(fmt, rhi::FormatFeatureFlag::depthStencilAttachment)
					&& device.isFormatSupported(fmt, rhi::FormatFeatureFlag::sampledImage))
					return fmt;
			}
			ASSERT(false, "No supported sampled depth format found");
			return rhi::TextureFormat::d32Sfloat;
		}

		[[nodiscard]] rhi::TextureFormat findPortableGBufferEmissiveFormat(rhi::Device& device)
		{
			for (rhi::TextureFormat fmt : {
					 rhi::TextureFormat::r11g11b10Ufloat,
					 rhi::TextureFormat::rgba16Sfloat,
				 })
			{
				if (device.isFormatSupported(fmt, rhi::FormatFeatureFlag::colorAttachment)
					&& device.isFormatSupported(fmt, rhi::FormatFeatureFlag::sampledImage))
					return fmt;
			}
			ASSERT(false, "No supported emissive GBuffer format found");
			return rhi::TextureFormat::rgba16Sfloat;
		}

	} // namespace

	static bool isValidExtent(rhi::Extent2D extent)
	{
		return extent.width > 0 && extent.height > 0;
	}


	[[nodiscard]] rhi::ResourceVisibility toResourceVisibility(rhi::ShaderStage stages)
	{
		return static_cast<rhi::ResourceVisibility>(static_cast<uint32_t>(stages));
	}

	static bool extentChanged(rhi::Extent2D a, rhi::Extent2D b)
	{
		return a.width != b.width || a.height != b.height;
	}

	static rhi::BufferHandle createBufferAndUploadData(rhi::Device& rhiDevice,
	                                                   std::vector<rhi::BufferHandle>& stagingBuffers,
	                                                   rhi::CommandBuffer& cmd,
	                                                   std::span<const std::byte> data,
	                                                   const char* debugName)
	{
		const rhi::BufferHandle buffer = rhiDevice.createBuffer(rhi::BufferDesc{
			.size        = static_cast<uint64_t>(data.size_bytes()),
			.usage       = rhi::BufferUsageFlags::storage
			             | rhi::BufferUsageFlags::transferDst,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = false,
			.debugName   = debugName,
		});
		BatchUploadContext upload;
		upload.init(rhiDevice, static_cast<uint64_t>(data.size_bytes()));
		const BatchUploadContext::Slice slice = upload.allocate(static_cast<uint64_t>(data.size_bytes()), 16);
		std::memcpy(slice.cpuPtr, data.data(), data.size_bytes());
		upload.recordBufferUpload(slice, buffer, 0, static_cast<uint64_t>(data.size_bytes()));
		upload.executeUploads(cmd);
		rhi::BufferHandle staging = upload.releaseStagingBuffer();
		if (!staging.isNull())
		{
			stagingBuffers.push_back(staging);
		}
		return buffer;
	}

	static void freeRhiStagingBuffers(rhi::Device* device, std::vector<rhi::BufferHandle>& stagingBuffers)
	{
		if (device != nullptr)
		{
			for (rhi::BufferHandle buffer : stagingBuffers)
			{
				if (!buffer.isNull())
				{
					device->destroyBuffer(buffer);
				}
			}
		}
		stagingBuffers.clear();
	}


	SceneTransfers::SceneTransfers(GPURuntime& runtime, RasterDeviceState& state) noexcept
		: m_runtime(runtime), m_state(state) {}

	SceneTransfers::~SceneTransfers() = default;

	void SceneTransfers::initializeAssets(RasterFrameResources& frames)
	{
		m_sceneAssets = std::make_unique<SceneAssetResources>(*this, m_state, frames);
	}

	// Only the GPU-written counters need a per-frame reset. The indirect command range
	// does not: every command a counted draw can reach is rewritten by this frame's
	// culling dispatch (a tombstone when culled, the compacted command when visible) or by
	// the transparent visibility patch, and draws are gated by the reset counters. Metal's
	// ICB builder additionally zeroes every command beyond the GPU count while it copies
	// the arguments into the prepared command buffer, so the count-buffer indirection that
	// Metal lacks never exposes a stale command. Filling the whole bounded indirect range
	// each frame was a carry-over from before that path existed.
	static void recordGPUCullingCounterReset(rhi::CommandBuffer& cmdBuffer,
	                                         rhi::BufferHandle statsBuffer,
	                                         rhi::BufferHandle drawCountBuffer)
	{
		if (drawCountBuffer.isNull())
		{
			return;
		}

		// A recycled frame slot can still be read by a later submission's previous-frame
		// depth bootstrap even after this slot's own completion signal has fired. Keep
		// the reset on the GPU queue and order it after every old compute/indirect read.
		cmdBuffer.barrier(rhi::StageFlags::compute | rhi::StageFlags::commandInput,
		                  rhi::StageFlags::transfer,
		                  rhi::HazardFlags::readBeforeWrite);

		rhi::ComputeEncoder* clear = cmdBuffer.beginComputePass();
		clear->fillBuffer(drawCountBuffer, 0, sizeof(shaderio::GPUCullDrawCounts), 0u);
		if (!statsBuffer.isNull())
		{
			clear->fillBuffer(statsBuffer, 0, sizeof(shaderio::GPUCullStats), 0u);
		}
		cmdBuffer.endEncoding();

		// Culling atomically accumulates into the reset counters. commandInput is also
		// covered so zero-object frames can consume the cleared indirect counts without
		// relying on a culling dispatch to provide an incidental barrier.
		cmdBuffer.barrier(rhi::StageFlags::transfer,
		                  rhi::StageFlags::compute | rhi::StageFlags::commandInput,
		                  rhi::HazardFlags::bufferWrites
			                  | rhi::HazardFlags::storageBufferReadWrite
			                  | rhi::HazardFlags::drawArguments);
	}

	void FrameSubmission::initDeviceBackend()
	{
		m_peerAssets.m_sceneAssets->resetMaterials();

		// Backend-neutral device creation (RDEV-06): the Vulkan loader bootstrap, WSI /
		// debug extension lists, feature chains and the VMA allocator all live inside
		// the Vulkan backend now.
		rhi::DeviceCreateInfo deviceCreateInfo{};
#if defined(_DEBUG) && !defined(__ANDROID__)
		deviceCreateInfo.enableValidationLayers = true;
#else
		deviceCreateInfo.enableValidationLayers = false;
#endif
		deviceCreateInfo.enablePresentation = !m_headless;
		m_runtime.initDevice(rhi::createDevice(m_state.m_backend), deviceCreateInfo);
		const rhi::CapabilityReport capabilityReport = m_runtime.device().queryCapabilities();
		m_state.m_indirectExecution = capabilityReport.indirect;
		ASSERT(m_runtime.device().supports(rhi::CapabilityTier::Core),
		       "FrameSubmission::init requires RHI Core capability tier");
		ASSERT(capabilityReport.coreGraphics && capabilityReport.coreCompute && capabilityReport.coreBindless,
		       "FrameSubmission::init requires graphics+compute+bindless capability floor");

		m_state.m_device.staticBufferUploadPolicy =
			upload::buildStaticBufferUploadPolicy(m_runtime.device().getPhysicalMemoryProperties());
		if (m_state.m_device.staticBufferUploadPolicy.allowDirectHostVisibleDeviceLocalUpload)
		{
			LOGI("Static buffer upload: staging fallback with ReBAR direct-write for buffers up to %.1f MiB",
			     static_cast<double>(m_state.m_device.staticBufferUploadPolicy.directUploadThreshold) / (1024.0 * 1024.0));
		}
		else
		{
			LOGI("Static buffer upload: host staging to device-local buffers");
		}

		m_peerAssets.m_sceneAssets->initMeshBinding();
	}

	void FrameSubmission::init(void* window, rhi::Surface& surface, bool vSync)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.Init");
		m_headless = false;
		initDeviceBackend();
		m_presentation.emplace().init(m_runtime.device(), surface, rhi::WindowHandle{window}, vSync);
		// WR-08: swapchain format comes from the backend after rebuild (authoritative negotiation result).
		m_peerTargets.m_swapchainDependent.swapchainImageFormat = m_presentation->swapchain->getFormat();
		const rhi::Extent2D swapchainExtent = m_presentation->swapchain->getExtent();
		m_peerTargets.m_swapchainDependent.windowSize = swapchainExtent;

		initCommonResources(m_presentation->swapchain->getRequestedImageCount());
	}

	void FrameSubmission::initHeadless(rhi::Extent2D extent, rhi::TextureFormat format)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.InitHeadless");
		m_headless = true;
		initDeviceBackend();
		m_peerTargets.m_swapchainDependent.windowSize = extent;
		m_peerTargets.m_swapchainDependent.viewportSize = extent;
		m_peerTargets.m_swapchainDependent.swapchainImageFormat = format;
		initCommonResources(2);
	}

	void FrameSubmission::initCommonResources(uint32_t imageCount)
	{
		// Create material bind group BEFORE createFrameSubmission() because it's needed for pipeline layout
		m_peerAssets.m_sceneAssets->createMaterialArgumentTable();
		createFrameSubmission(imageCount);

		// Scene sampler: linear mag/min, nearest mip, repeat, maxLod 0 (matches the prior
		// zero-initialized create info). Created through the RHI; held as a handle, and
		// debug-named by the backend via SamplerDesc::debugName.
		m_state.m_device.sceneLinearSamplerHandle = m_runtime.device().createSampler(rhi::SamplerDesc{
			.magFilter = rhi::Filter::linear,
			.minFilter = rhi::Filter::linear,
			.mipmapMode = rhi::MipmapMode::nearest,
			.addressModeU = rhi::AddressMode::repeat,
			.addressModeV = rhi::AddressMode::repeat,
			.addressModeW = rhi::AddressMode::repeat,
			.maxLod = 0.0f,
			.debugName = "SceneLinearSampler",
		});

		m_peerAssets.m_sceneAssets->refreshEnvironment();
		m_runtime.uploadManager.execute([&](rhi::CommandBuffer& rhiCmd)
		{
			LOGI("FrameSubmission::init: scene resources begin");
			m_peerTargets.createSceneTargets(rhiCmd);
			LOGI("FrameSubmission::init: scene resources completed");
			LOGI("FrameSubmission::init: GPU culling resources begin");
			m_peerVisibility.createGPUCullingResources();
			LOGI("FrameSubmission::init: GPU culling resources completed");
			LOGI("FrameSubmission::init: shadow culling resources begin");
			m_peerVisibility.createShadowCullingResources();
			LOGI("FrameSubmission::init: shadow culling resources completed");
			LOGI("FrameSubmission::init: light resources begin");
			m_peerLighting.createSceneLightBuffers();
			LOGI("FrameSubmission::init: light resources completed");
		});

		m_peerTables.createGraphicsArgumentTables();

		m_runtime.uploadManager.execute([&](rhi::CommandBuffer& rhiCmd)
		{
			m_state.m_device.vertexBuffer = createBufferAndUploadData(m_runtime.device(),
			                                                  m_state.m_device.rhiStagingBuffers, rhiCmd,
			                                                  std::as_bytes(std::span{s_vertices}),
			                                                  "vertexBuffer");

			m_state.m_device.pointsBuffer = createBufferAndUploadData(m_runtime.device(),
			                                                  m_state.m_device.rhiStagingBuffers, rhiCmd,
			                                                  std::as_bytes(std::span{s_points}),
			                                                  "pointsBuffer");

			m_peerAssets.m_sceneAssets->createDefaults(rhiCmd);
		});
		freeRhiStagingBuffers(m_runtime.devicePtr(), m_state.m_device.rhiStagingBuffers);

		m_peerTables.updateGraphicsArgumentTables();
	}

	std::unique_ptr<rhi::Surface> FrameSubmission::createSurface() const
	{
		return rhi::createSurface(m_state.m_backend);
	}

	void FrameSubmission::shutdown(rhi::Surface& surface)
	{
		shutdownInternal(&surface);
	}

	void FrameSubmission::shutdownHeadless()
	{
		shutdownInternal(nullptr);
	}

	void FrameSubmission::shutdownInternal(rhi::Surface* surface)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.Shutdown");
		m_runtime.device().waitIdle();

		m_peerTables.destroyArgumentTablesAndLayouts();
		if (m_presentation) m_presentation->shutdown();
		m_presentation.reset();
		if (m_runtime.devicePtr())
		{
			m_runtime.device().destroySampler(m_state.m_device.sceneLinearSamplerHandle);
			m_runtime.device().destroySampler(m_state.m_device.gbufferLinearSamplerHandle);
			m_peerAssets.m_sceneAssets->destroySampler();
			m_state.m_device.sceneLinearSamplerHandle = {};
			m_state.m_device.gbufferLinearSamplerHandle = {};
		}

		// Destroy Vulkan objects that are not managed by smart pointers
		m_state.m_device.gpuCullingArgumentTables.clear();
		m_state.m_device.shadowCullingArgumentTables.clear();
		m_peerLighting.destroySceneLightBuffers();
		m_peerAssets.m_sceneAssets->resetEnvironment();
		// Per-frame argument tables already destroyed by m_peerTables.destroyArgumentTablesAndLayouts() above
		// Just cleanup the transient allocators
		for (auto& frameUserData : m_frames.m_perFrame.frameUserData)
		{
			if (!frameUserData.skinningBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.skinningBuffer);
			if (!frameUserData.lightingBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.lightingBuffer);
			if (!frameUserData.lightCullingBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.lightCullingBuffer);
			if (!frameUserData.gpuCullingObjectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.gpuCullingObjectBuffer);
			if (!frameUserData.visibility.indirectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.indirectBuffer);
			if (!frameUserData.visibility.drawCountBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.drawCountBuffer);
			if (!frameUserData.visibility.statsBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.statsBuffer);
			if (!frameUserData.gpuCullingUniformBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.gpuCullingUniformBuffer);
			if (!frameUserData.visibility.resultBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.resultBuffer);
			if (!frameUserData.visibility.statsStaging.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.statsStaging);
			if (!frameUserData.visibility.drawCountStaging.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.drawCountStaging);
			if (!frameUserData.visibility.resultStaging.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.resultStaging);
			if (!frameUserData.shadowCullingObjectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.shadowCullingObjectBuffer);
			if (!frameUserData.shadowCullingIndirectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.shadowCullingIndirectBuffer);
			if (!frameUserData.shadowCullingDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.shadowCullingDrawDataBuffer);
			if (!frameUserData.mdiDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.mdiDrawDataBuffer);
			if (!frameUserData.gbufferMdiDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.gbufferMdiDrawDataBuffer);
			if (!frameUserData.depthMdiDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.depthMdiDrawDataBuffer);
			if (!frameUserData.persistentIndirectStreamBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.persistentIndirectStreamBuffer);
		}
		m_frames.m_perFrame.frameUserData.clear();

		if (!m_state.m_device.vertexBuffer.isNull())
			m_runtime.device().destroyBuffer(m_state.m_device.vertexBuffer);
		if (!m_state.m_device.pointsBuffer.isNull())
			m_runtime.device().destroyBuffer(m_state.m_device.pointsBuffer);
		m_peerAssets.m_sceneAssets->destroyMaterials();

		m_peerLighting.m_shadowLightingSnapshot = {};
		m_peerTargets.destroySceneTargets();

		m_peerAssets.m_sceneAssets->destroyMeshBinding();
		freeRhiStagingBuffers(m_runtime.devicePtr(), m_state.m_device.rhiStagingBuffers);
		if (m_runtime.devicePtr())
		{
			// RHI destroy calls above enqueue owned native resources for delayed physical
			// destruction; VulkanDevice::deinit drains them before destroying its allocator.
			m_runtime.device().waitIdle();
		}
		m_runtime.shutdownFrames();
		m_frames.m_perFrame.activeCommandBuffer = nullptr;
		if (surface != nullptr)
			surface->deinit();
		if (m_runtime.devicePtr())
		{
			m_runtime.device().deinit();
			m_runtime.shutdown();
		}
	}

	void FrameSubmission::resize(rhi::Extent2D size)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.Resize");
		rebuildSwapchainDependentResources(size);
	}

	void FrameSubmission::setVSync(bool enabled)
	{
		if (m_presentation) m_presentation->setVSync(enabled);
	}

	void FrameSubmission::setFullscreen(bool enabled, void* platformHandle)
	{
		if (m_presentation) m_presentation->setFullscreen(enabled, platformHandle);
	}

	const char* FrameSubmission::getSwapchainPresentModeName() const
	{
		return m_presentation ? m_presentation->presentModeName() : "headless";
	}

	TextureHandle SceneTransfers::getViewportTextureHandle() const
	{
		return m_state.m_device.viewportTextureHandle;
	}

	rhi::TextureHandle SceneTargetAccess::getCurrentSwapchainTextureHandle() const
	{
		if (!m_presentation || m_presentation->swapchain == nullptr || !m_presentation->hasAcquiredImage)
		{
			return {};
		}
		return m_presentation->swapchain->currentTexture();
	}

	rhi::TextureViewHandle SceneTargetAccess::getOrRegisterSwapchainViewHandle(uint32_t idx) const
	{
		return m_presentation && m_presentation->swapchain != nullptr
			? m_presentation->swapchain->textureView(idx)
			: rhi::TextureViewHandle{};
	}
	rhi::TextureViewHandle SceneTargetAccess::getOutputTextureView() const
	{
		return m_swapchainDependent.sceneTargets.outputView;
	}

	void FrameSubmission::syncViewportSize(rhi::Extent2D viewportSize)
	{
		if (viewportSize.width > 0 && viewportSize.height > 0
			&& (viewportSize.width != m_peerTargets.m_swapchainDependent.viewportSize.width
				|| viewportSize.height != m_peerTargets.m_swapchainDependent.viewportSize.height))
		{
			resize(viewportSize);
		}
	}

	void FrameSubmission::createFrameSubmission(uint32_t numFrames)
	{
		m_runtime.initFrames(numFrames, kPerFrameTransientAllocatorSize);

		m_frames.m_perFrame.frameUserData.resize(numFrames);
		m_frames.m_frameSlotSubmissions.assign(numFrames, rhi::SubmissionToken{});
		for (auto& frameUserData : m_frames.m_perFrame.frameUserData)
		{
			#ifdef MGIP_GPU_SKINNING
            frameUserData.skinningBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
                .size = sizeof(shaderio::SkinningUniforms),
                .usage = rhi::BufferUsageFlags::storage,
                .memoryUsage = rhi::MemoryUsage::cpuToGpu,
                .debugName = "skinningPalette",
            });
#endif
            frameUserData.lightingBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
				.size = sizeof(shaderio::LightingUniforms),
				.usage = rhi::BufferUsageFlags::uniform,
				.memoryUsage = rhi::MemoryUsage::cpuToGpu,
				.debugName = "lightingBuffer",
			});
			frameUserData.lightCullingBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
				.size = sizeof(shaderio::LightCullingUniforms),
				.usage = rhi::BufferUsageFlags::uniform,
				.memoryUsage = rhi::MemoryUsage::cpuToGpu,
				.debugName = "lightCullingBuffer",
			});
			frameUserData.gpuCullingUniformBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
				.size = sizeof(shaderio::GPUCullingUniforms),
				.usage = rhi::BufferUsageFlags::uniform,
				.memoryUsage = rhi::MemoryUsage::cpuToGpu,
				.debugName = "gpuCullingUniformBuffer",
			});

			// Wave 8: mirror the per-frame UBO buffers (and the stable transient allocator
			// buffer) as RHI BufferHandles for ArgumentWrite-based bind-group updates.
			// Now that the buffer members are rhi::BufferHandle directly, RHI handles are the
			// same object — assign directly.
			frameUserData.lightingBufferRHI = frameUserData.lightingBuffer;
			frameUserData.lightCullingBufferRHI = frameUserData.lightCullingBuffer;
			frameUserData.gpuCullingUniformBufferRHI = frameUserData.gpuCullingUniformBuffer;
			frameUserData.transientBufferRHI = m_runtime.frameScheduler.transientAllocator(
				static_cast<uint32_t>(&frameUserData - m_frames.m_perFrame.frameUserData.data())).getBufferHandle();
		}

		m_frames.m_perFrame.frameCounter = 1;
	}

	bool FrameSubmission::prepareFrameResources(FrameContext& outFrame)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.PrepareFrameResources");
		demo::profiling::ScopedCpuRange prepareFrameRange("RendererPreRecord.PrepareFrameResources");

		outFrame = {};

		{
			demo::profiling::ScopedCpuRange rebuildSwapchainRange(
				"PrepareFrameResources.RebuildSwapchainDependentResources");
			rebuildSwapchainDependentResources();
		}

		ASSERT(m_runtime.frameScheduler.frameCount() != 0,
		       "Per-frame FrameScheduler must be initialized");

		{
			demo::profiling::ScopedCpuRange beginFrameRange(
				"PrepareFrameResources.BeginFrame");
			m_frames.m_perFrame.activeCommandBuffer =
				&m_runtime.frameScheduler.beginFrame();
		}

		outFrame = m_runtime.frameContext(*m_frames.m_perFrame.activeCommandBuffer);
		ASSERT(outFrame.frameIndex < m_frames.m_perFrame.frameUserData.size(), "Current frame index must map to frame user data");
		{
			demo::profiling::ScopedCpuRange syncMaterialRange("PrepareFrameResources.SyncMaterialArgumentTable");
			m_peerAssets.syncMaterialArgumentTable(outFrame);
		}

		{
			demo::profiling::ScopedCpuRange flushUploadsRange("PrepareFrameResources.FlushPendingUploads");
			flushPendingUploadCommands(false);
		}
		auto& frameUserData = m_frames.m_perFrame.frameUserData[outFrame.frameIndex];
		{
			demo::profiling::ScopedCpuRange resetTransientRange("PrepareFrameResources.ResetTransientAllocator");
			// The frame slot's transient allocator was reset in FrameScheduler::beginFrame
			// after waiting this slot's submission token. Only recycle this slot's
			// temporary bind groups here.
			frameUserData.temporaryBindings.shutdown(m_runtime.device());
		}
		if (m_presentation) m_presentation->hasAcquiredImage = false;

		return true;
	}

	bool FrameSubmission::acquireSwapchainImageForPresent(bool colorAttachment)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.AcquireSwapchainImage");
		if (m_headless)
			return false;
		ASSERT(m_presentation->swapchain != nullptr,
		       "Swapchain must exist before late acquire");

		// Presentation owns acquire/present state; it never blocks the GPU.
		if (!m_presentation->acquire()) return false;
		// The normal transfer wait does not cover the direct layout transition and render pass.
		if (colorAttachment) m_presentation->acquireWaitPoint.stage = rhi::SubmitStage::allCommands;
		return true;
	}
	void RasterDeviceState::waitForAllFrameSlots()
	{
		if (m_runtime.frameScheduler.frameCount() == 0)
		{
			return;
		}

		const uint32_t frameCount = m_runtime.frameScheduler.frameCount();
		for (uint32_t i = 0; i < frameCount; ++i)
		{
			m_runtime.frameScheduler.waitForFrame(i);
		}
	}

	void SceneTargetAccess::createSceneTargets(rhi::CommandBuffer& cmd)
	{
		if (m_peerAssets.m_resourceBinding.scene == nullptr)
		{
			m_swapchainDependent.sceneTargets = {};
			return;
		}
		const rhi::TextureFormat depthFormat = findPortableDepthFormat(m_runtime.device());
		const rhi::TextureFormat emissiveFormat = findPortableGBufferEmissiveFormat(m_runtime.device());
		const rhi::TextureFormat gbufferNormalFormat =
#if defined(__ANDROID__)
			rhi::TextureFormat::rgba8Unorm;
#else
			rhi::TextureFormat::rgba16Sfloat;
#endif
		const SceneCreateParams createParams{
			.size = m_swapchainDependent.windowSize,
			.color = {
				rhi::TextureFormat::rgba8Unorm, // GBuffer0: BaseColor.rgb + roughness
				gbufferNormalFormat, // GBuffer1: oct normal.xy (16-bit on desktop) + metallic + AO
				emissiveFormat, // GBuffer2: emissive.rgb (alpha is unused)
			},
			.depth = depthFormat,
			.linearSampler = m_state.m_device.sceneLinearSamplerHandle,
			.renderScale = m_sceneRenderScale,
		};
		m_peerAssets.m_resourceBinding.scene->create(m_runtime.device(), cmd, createParams);
		publishSceneTargets();
	}

	void SceneTargetAccess::updateSceneTargets(rhi::CommandBuffer& cmd, rhi::Extent2D size, float renderScale)
	{
		if (m_peerAssets.m_resourceBinding.scene == nullptr)
		{
			return;
		}
		m_peerAssets.m_resourceBinding.scene->update(cmd, size, renderScale);
		publishSceneTargets();
	}

	void SceneTargetAccess::publishSceneTargets()
	{
		m_swapchainDependent.sceneTargets = m_peerAssets.m_resourceBinding.scene != nullptr
			                                    ? m_peerAssets.m_resourceBinding.scene->getTargetView()
			                                    : SceneTargetView{};
	}

	void SceneTargetAccess::destroySceneTargets()
	{
		if (m_peerAssets.m_resourceBinding.scene != nullptr)
		{
			m_peerAssets.m_resourceBinding.scene->destroy();
		}
		m_swapchainDependent.sceneTargets = {};
	}

	void SceneTargetAccess::setSceneRenderScale(float scale)
	{
		// Only record the requested scale; the rebuild is consumed at the safe point in
		// m_state.prepareFrameResources (before beginFrame), never mid-recording, so no active
		// command buffer can retain a destroyed pre-resize texture.
		m_sceneRenderScale = std::clamp(scale, 0.1f, 1.0f);
	}

	void FrameSubmission::configureFrameGeneration(bool enabled,
		const rhi::Swapchain::FrameGenerationDesc& desc)
	{
		if (!m_presentation || m_presentation->swapchain == nullptr)
		{
			return;
		}
		m_presentation->swapchain->setFrameGenerationEnabled(enabled);
		if (enabled)
		{
			m_presentation->swapchain->setFrameGenerationInputs(desc);
		}
	}

	void FrameSubmission::rebuildSwapchainDependentResources(std::optional<rhi::Extent2D> requestedViewportSize)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.RebuildSwapchainResources");
		if (requestedViewportSize.has_value() && isValidExtent(requestedViewportSize.value()))
		{
			if (extentChanged(m_peerTargets.m_swapchainDependent.viewportSize, requestedViewportSize.value()))
			{
				if (m_presentation) m_presentation->requestRebuild();
			}
			m_peerTargets.m_swapchainDependent.viewportSize = requestedViewportSize.value();
		}

		bool swapchainRebuilt = false;
		if (!m_headless && m_presentation->needsRebuild())
		{
			m_presentation->rebuild();
			// WR-08: update authoritative format after rebuild.
			m_peerTargets.m_swapchainDependent.swapchainImageFormat = m_presentation->swapchain->getFormat();
			const rhi::Extent2D extent = m_presentation->swapchain->getExtent();
			m_peerTargets.m_swapchainDependent.windowSize = extent;
			swapchainRebuilt = true;
			LOGI("Swapchain rebuilt after rebuild request: %ux%u", extent.width, extent.height);
		}

		const rhi::Extent2D gBufferSize = m_peerTargets.m_swapchainDependent.sceneTargets.displayExtent;
		const bool renderScaleChanged =
			m_peerTargets.m_swapchainDependent.sceneTargets.renderScale != m_peerTargets.m_sceneRenderScale;
		if (!extentChanged(gBufferSize, m_peerTargets.m_swapchainDependent.viewportSize) && !renderScaleChanged)
		{
			return;
		}

		// Scene offscreen targets are referenced by every graphics pass. Before destroying
		// and recreating them, wait for every frame slot to retire so no in-flight command
		// buffer can still reference the old attachments.
		const uint32_t frameCount = m_runtime.frameScheduler.frameCount();
		for (uint32_t i = 0; i < frameCount; ++i)
		{
			m_runtime.frameScheduler.waitForFrame(i);
		}

		m_runtime.uploadManager.execute([&](rhi::CommandBuffer& rhiCmd)
		{
			m_peerTargets.updateSceneTargets(rhiCmd, m_peerTargets.m_swapchainDependent.viewportSize, m_peerTargets.m_sceneRenderScale);
		});

		for (uint32_t frameIndex = 0; frameIndex < m_frames.m_perFrame.frameUserData.size(); ++frameIndex)
		{
			m_peerVisibility.updateGPUCullingArgumentTable(frameIndex);
		}
	}

	rhi::CommandBuffer& FrameSubmission::beginCommandRecording()
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.BeginCommandRecording");
		ASSERT(m_frames.m_perFrame.activeCommandBuffer != nullptr,
		       "FrameScheduler must begin a command buffer before recording");
		return *m_frames.m_perFrame.activeCommandBuffer;
	}

	PreparedFrameRecording FrameSubmission::prepareFrameRecording(
		const FrameContext& frame, const RenderParams& params, const RenderSceneView* sceneView)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.PrepareFrameRecording");
		ASSERT(frame.isValid(), "FrameSubmission::prepareFrameRecording requires a valid FrameContext");
		const uint32_t currentFrameIndex = frame.frameIndex;
		auto& frameUserData = m_frames.m_perFrame.frameUserData[currentFrameIndex];
		// The frame slot owns its transient allocator; FrameScheduler::beginFrame
		// reset it after waiting this slot's submission token.
		TransientAllocator& transientAllocator =
			m_runtime.frameScheduler.transientAllocator(currentFrameIndex);

		{
			demo::profiling::ScopedCpuRange buildRenderItemsRange("BuildRenderItems");

			m_peerLighting.m_frameLightingState = m_peerLighting.buildFrameLightingState(params, sceneView);
			if (params.debugOptions.enablePointLights && params.debugOptions.enableTestPointLights)
			{
				m_peerLighting.ensureTestPointLights(params);
			}
			else
			{
				m_peerLighting.m_testPointLights.clear();
				m_peerLighting.m_testPointLightMotions.clear();
				m_peerLighting.m_testPointLightSceneBounds = {};
				m_peerLighting.m_testSpotLights.clear();
			}
			m_peerLighting.buildDebugDrawList(params);
			m_peerLighting.updateLightingUniformBuffer(frame,
			                            shaderio::LightingUniforms{m_peerLighting.m_frameLightingState.lightParams});
			m_peerLighting.updateLightCullingUniformBuffer(frame, m_peerLighting.buildLightCullingUniforms(params));
			m_peerVisibility.updateGPUCullingBuffers(frame, params);
			recordGPUCullingCounterReset(
				*frame.commandBuffer,
				frameUserData.visibility.statsBufferRHI,
				frameUserData.visibility.drawCountBufferRHI);
			m_peerVisibility.updateShadowCullingBuffers(frame, params, sceneView);
		}

		#ifdef MGIP_GPU_SKINNING
        static_assert(sizeof(shaderio::SkinningUniforms) == 2 * 65 * 64);
        static_assert(offsetof(shaderio::SkinningUniforms, previousPalette) == 65 * 64);
        static_assert(offsetof(shaderio::GPUCullingUniforms, dynamicBounds) == 368);
        if (params.skinning)
            writeHostVisibleBuffer(m_runtime.device(), frameUserData.skinningBuffer,
                                   params.skinning, sizeof(*params.skinning));
#else
        if (params.skinning)
            throw std::invalid_argument("Skinning requires the skinned raster variant");
#endif
        // Allocate CameraUniforms once for all passes
		const rhi::Extent2D viewportExtent = m_peerTargets.m_swapchainDependent.sceneTargets.displayExtent;
		const float viewportWidth = static_cast<float>(viewportExtent.width);
		const float viewportHeight = static_cast<float>(viewportExtent.height);
		TransientAllocator::Allocation cameraAlloc =
			transientAllocator.allocate(sizeof(shaderio::CameraUniforms), 256);
		shaderio::CameraUniforms cameraData{};
		if (params.cameraUniforms != nullptr)
		{
			cameraData = *params.cameraUniforms;
		}
		else
		{
			// Fallback: default camera (consistent with passes)
			cameraData.view = glm::lookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f, 0.0f, 0.0f),
			                              glm::vec3(0.0f, 1.0f, 0.0f));
			cameraData.projection = clipspace::makePerspectiveProjection(
				glm::radians(45.0f), viewportWidth / viewportHeight, 0.1f, 100.0f,
				clipspace::getProjectionConvention(toClipSpaceBackend(m_state.m_backend)));
			cameraData.viewProjection = cameraData.projection * cameraData.view;
			cameraData.inverseViewProjection = glm::inverse(cameraData.viewProjection);
			cameraData.cameraPosition = glm::vec3(0.0f, 0.0f, 3.0f);
		}
		if (params.cameraUniforms == nullptr)
		{
			cameraData.unjitteredViewProjection = cameraData.viewProjection;
			cameraData.unjitteredInverseViewProjection = cameraData.inverseViewProjection;
			cameraData.prevUnjitteredViewProjection = cameraData.viewProjection;
			cameraData.prevJitteredViewProjection = cameraData.viewProjection;
#ifdef MGIP_FRAMEBUFFER_UV
			const auto extent = m_peerTargets.getSceneExtent();
			cameraData.framebufferToUnjitteredUv = glm::vec4(
				1.0f / std::max(1u, extent.width), 1.0f / std::max(1u, extent.height), 0.0f, 0.0f);
#endif
		}
		// Derived here so every pass sees the inverse of the previous frame's *rendered* (jittered)
		// projection: `temporalPrevDepth` was rendered with `prevJitteredViewProjection`, so using
		// `prevUnjitteredViewProjection` under TAA / MetalFX introduced sub-pixel parallax error on
		// every grazing/beveled edge and collapsed temporal history length.
		cameraData.prevUnjitteredInverseViewProjection =
			glm::inverse(cameraData.prevJitteredViewProjection);
		if (std::getenv("MGIP_CAM_TRACE") != nullptr)
		{
			static int logged = 0;
			if (logged < 2)
			{
				++logged;
				LOGI("[CamTrace] frame uniforms fromParams=%d allocOffset=%llu pos=(%.2f,%.2f,%.2f) "
				     "vpRow3=(%.3f,%.3f,%.3f,%.3f) viewport=%ux%u",
				     params.cameraUniforms != nullptr ? 1 : 0,
				     static_cast<unsigned long long>(cameraAlloc.offset),
				     cameraData.cameraPosition.x, cameraData.cameraPosition.y, cameraData.cameraPosition.z,
				     cameraData.viewProjection[3][0], cameraData.viewProjection[3][1],
				     cameraData.viewProjection[3][2], cameraData.viewProjection[3][3],
				     viewportExtent.width, viewportExtent.height);
			}
		}
#ifdef MGIP_OPAQUE_PROBE
		if (opaque_probe::selection() == 35)
		{
			// The tile camera uses xy for grass. Shadow passes upload separate cameras.
			const auto number = getFrameNumber();
			const auto slot = opaque_probe::slot(number, opaque_probe::uniformOrder.size());
			cameraData.shadowDirectionAndSlopeBias.z = static_cast<float>(opaque_probe::uniformOrder[slot]);
			if (frame_trace::trace)
				std::fprintf(frame_trace::trace, "geometry_probe %llu %zu\n",
				             static_cast<unsigned long long>(number), slot);
		}
#endif
		std::memcpy(cameraAlloc.cpuPtr, &cameraData, sizeof(cameraData));
		transientAllocator.flushAllocation(cameraAlloc, sizeof(cameraData));

		return PreparedFrameRecording{
			.transientAllocator = &transientAllocator,
			.materialArgumentTable = m_peerAssets.m_sceneAssets->getCurrentMaterialArgumentTable(),
			.cameraAlloc = cameraAlloc,
			.gpuCullObjectBuffer = frameUserData.useExternalGPUCullingObjectBuffer
				                       ? frameUserData.externalGPUCullingObjectBufferRHI
				                       : frameUserData.gpuCullingObjectBuffer,
			.gpuCullIndirectBuffer = frameUserData.visibility.indirectBuffer,
			.gpuCullStatsBuffer = frameUserData.visibility.statsBuffer,
			.gpuCullUniformBuffer = frameUserData.gpuCullingUniformBuffer,
			.gpuCullResultBuffer = frameUserData.visibility.resultBuffer,
		};
	}

	void FrameSubmission::endFrame(FrameContext& frame)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.EndFrame");
		ASSERT(m_runtime.frameScheduler.frameCount() != 0,
		       "Per-frame FrameScheduler must be initialized");
		ASSERT(frame.isValid(), "FrameSubmission::endFrame requires a valid FrameContext");
		ASSERT(m_runtime.frameScheduler.ownsRecording(*frame.commandBuffer),
		       "FrameSubmission::endFrame requires the active recording FrameContext");

		{
			demo::profiling::ScopedCpuRange encodePresentRange("EncodePresent");
			if (m_presentation) m_presentation->encodePresent(*frame.commandBuffer);
		}

#ifdef MGIP_FRAME_TRACE
		if (m_presentation && frame_trace::measureCpuTimeline)
			frame_trace::cpuTimeline.mark(frame_trace::CpuTimeline::Ready);
		if (m_presentation && frame_trace::submitPhaseUs)
			frame_trace::paceSubmission(getFrameNumber());
#endif
		{
			demo::profiling::ScopedCpuRange queueSubmitRange("QueueSubmit");
			const uint32_t submittedSlot = frame.frameIndex;
#ifdef MGIP_FRAME_TRACE
			const auto submitNs = frame_trace::clockBounds ? frame_trace::bootNs() : 0;
			if (m_presentation && frame_trace::measureCpuTimeline)
				frame_trace::cpuTimeline.mark(frame_trace::CpuTimeline::Submit);
#endif
			frame.submission = m_presentation ? m_runtime.frameScheduler.submitFrame(
				*frame.commandBuffer,
				m_presentation->acquireWaitPoint,
				m_presentation->renderCompleteSignal) : m_runtime.frameScheduler.submitFrame(*frame.commandBuffer);
			const rhi::SubmissionToken submitted = frame.submission;
#ifdef MGIP_FRAME_TRACE
			if (m_presentation && frame_trace::measureCpuTimeline)
				frame_trace::cpuTimeline.mark(frame_trace::CpuTimeline::Submitted);
			if (submitNs && frame_trace::trace && submitted.isValid())
				std::fprintf(frame_trace::trace, "clock_submit %llu %llu %llu\n",
					static_cast<unsigned long long>(getFrameNumber()),
					static_cast<unsigned long long>(submitted.value), submitNs);
#endif
			if (submittedSlot < m_frames.m_frameSlotSubmissions.size())
			{
				m_frames.m_frameSlotSubmissions[submittedSlot] = submitted;
				if (m_frames.m_recordingStats.slot == submittedSlot)
					m_frames.m_recordingStatsToken = submitted;
			}
			m_frames.m_perFrame.activeCommandBuffer = nullptr;
		}
		// Update swapchain image state after rendering if this frame actually wrote a
		// presentable image. Late-acquire frames that skipped presentation leave the
		// swapchain ring untouched.
		if (m_presentation && m_presentation->hasAcquiredImage
			&& m_presentation->currentImageIndex < m_presentation->imageStates.size())
		{
			m_presentation->imageStates[m_presentation->currentImageIndex] = rhi::ResourceState::Present;
		}

		m_frames.m_perFrame.frameCounter++;
	}

	void FrameSubmission::presentFrame()
	{
		{
			demo::profiling::ScopedCpuRange presentRange("Present");
			// The submit above is already queued. A failed present (suboptimal or
			// out-of-date) must not invalidate it: the command buffer and its
			// resources retire through the submission token. present() only reports
			// that the swapchain needs a rebuild.
			if (m_presentation) (void)m_presentation->present();
		}
	}
	void FrameSubmission::waitForIdle()
	{
		flushPendingUploadCommands(true);
		m_runtime.device().waitIdle();
	}

	void FrameSubmission::executeUploadCommand(std::function<void(rhi::CommandBuffer&)> uploadFn)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.ExecuteUploadCommand");
		// Upload cmd pool + fence lifecycle sunk into VulkanDevice (UPL-02).
		const uint64_t firstId =
			m_peerAssets.m_resourceBinding.mesh != nullptr ? m_peerAssets.m_resourceBinding.mesh->nextRetirementId() : 0u;
		const auto token = m_runtime.uploadManager.execute(uploadFn);
		if (m_peerAssets.m_resourceBinding.mesh != nullptr)
		{
			m_peerAssets.m_resourceBinding.mesh->markUploadSubmitted(firstId, token);
		}
	}

	void FrameSubmission::flushPendingUploadCommands(bool waitForCompletion)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.FlushUploadCommands");
		if (m_runtime.devicePtr() == nullptr)
		{
			return;
		}
		// Step 1: backend fence/cmd retirement — VulkanDevice polls or blocks on upload fences
		// and recycles their cmd buffers (UPL-02/03 lifecycle preserved).
		m_runtime.uploadManager.flush(waitForCompletion);

		// Step 2: render-layer staging buffer retirement.
		// rhiStagingBuffers (rhi::BufferHandle retirement queue) stays here — VulkanDevice
		// cannot hold render-layer handle vectors (D-05 UPL-03 fence-gated free).
		freeRhiStagingBuffers(m_runtime.devicePtr(), m_state.m_device.rhiStagingBuffers);
		if (m_peerAssets.m_resourceBinding.mesh != nullptr)
		{
			m_peerAssets.m_resourceBinding.mesh->collectCompletedUploads();
		}
	}

	uint32_t FrameSubmission::getFrameResourceCount() const
	{
		return static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size());
	}

	rhi::ArgumentTableHandle SceneTransfers::getGraphicsMaterialArgumentTable() const
	{
		return m_sceneAssets->getCurrentMaterialArgumentTable();
	}

	uint32_t RasterDeviceState::getCurrentFrameIndexHint() const
	{
		if (m_runtime.frameScheduler.frameCount() == 0)
		{
			return 0;
		}
		return m_runtime.frameScheduler.currentFrameIndex();
	}
	rhi::ArgumentTableHandle RasterTables::getCameraArgumentTable(uint32_t frameIndex) const
	{
		if (frameIndex < m_frames.m_perFrame.frameUserData.size())
		{
			return m_frames.m_perFrame.frameUserData[frameIndex].cameraArgumentTable;
		}
		return {};
	}

	rhi::ArgumentTableHandle RasterTables::getDrawArgumentTable(uint32_t frameIndex) const
	{
		if (frameIndex < m_frames.m_perFrame.frameUserData.size())
		{
			return m_frames.m_perFrame.frameUserData[frameIndex].drawArgumentTable;
		}
		return {};
	}



	rhi::BufferHandle RasterTables::getTransientBufferHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return {};
		}
		return m_frames.m_perFrame.frameUserData[frameIndex].transientBufferRHI;
	}

} // namespace demo
