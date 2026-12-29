#pragma once

#include "../../scene/MaterialLayers.h"
#include "RasterFrameResources.h"
#include "FrameHistory.h"
#include "../renderer/DeviceSession.h"
#include "../../rhi/RHICapabilities.h"

#include "../../core/Handles.h"
#include "../pipelines/RendererPipelines.h"
#include "../../core/AtomicSharedPtr.h"
#include "../resources/ArgumentTableOwner.h"
#include "../gpu_scene/MeshRecord.h"
#include "../resources/TransientAllocator.h"
#include "../resources/UploadUtils.h"
#include "../renderer/RenderTypes.h"
#include "../draw/VisibilityTypes.h"
#include "../renderer/GPURuntime.h"
#include "../features/Presentation/Presentation.h"
#include "../../rhi/RHIDevice.h"
#include "../../rhi/RHIFactory.h"
#include "../../rhi/RHIBindlessTypes.h"
#include "../../rhi/RHIPipeline.h"
#include "../../rhi/RHISwapchain.h"
#include "../../rhi/RHISurface.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace demo
{
	class SceneAssetResources;
	struct GltfModel;
	struct SceneAsset;
	struct SceneUploadPlan;
	struct PreparedFrameRecording
	{
		TransientAllocator* transientAllocator{nullptr};
		rhi::ArgumentTableHandle materialArgumentTable{};
		TransientAllocator::Allocation cameraAlloc{};
		rhi::BufferHandle gpuCullObjectBuffer{};
		rhi::BufferHandle gpuCullIndirectBuffer{};
		rhi::BufferHandle gpuCullStatsBuffer{};
		rhi::BufferHandle gpuCullUniformBuffer{};
		rhi::BufferHandle gpuCullResultBuffer{};
	};



	struct RasterTypes
	{
		// Bindless slots 0/1 are renderer-owned defaults; glTF textures start at slot 2.
		static constexpr uint32_t kDemoMaterialSlotCount = 2u;
		struct ViewportTextureRef
		{
			enum class Kind : uint8_t
			{
				none = 0,
				viewportAttachment,
				outputTexture,
			};

			Kind kind{Kind::none};
			uint32_t attachmentIndex{0};
		};

		// Read-only borrowed CSM shadow snapshot published by ShadowFeature
		// for LightParams packing, shadow pipeline depth format, and static pass texture binding.
		// Validity: populated during renderer init before prepareRasterBindings() and refreshed
		// on every frame-slot preparation; cleared before CSM teardown and device shutdown.
		struct ShadowLightingSnapshot
		{
			const shaderio::ShadowUniforms* shadowUniforms{nullptr};
			rhi::TextureHandle cascadeImage{};
			uint32_t cascadeCount{shaderio::LCascadeCount};
			uint32_t cascadeResolution{1024u};
			rhi::TextureFormat shadowFormat{rhi::TextureFormat::d32Sfloat};
		};

		struct MaterialTextureIndices
		{
			int32_t baseColor = -1;
			int32_t normal = -1;
			int32_t metallicRoughness = -1;
			int32_t occlusion = -1;
			int32_t emissive = -1;
			float metallicFactor = 1.0f;
			float roughnessFactor = 1.0f;
			float normalScale = 1.0f;
			float occlusionStrength = 1.0f;
			float transmissionFactor{0.0f};
			MaterialLayers layers{};
			glm::vec3 emissiveFactor{0.0f};
			int32_t alphaMode = 0; // 0=OPAQUE, 1=MASK, 2=BLEND
			float alphaCutoff = 0.5f;
		};

		// Created during FrameSubmission::init() after feature negotiation.
		// Destroyed during FrameSubmission::shutdown() after the backend device is idle.
		// Rebuild trigger: none while device is alive; recreated only on full renderer/device re-init.
		struct DeviceLifetimeResources
		{
			// All device-created argument tables, including non-material passes.
			TextureHandle viewportTextureHandle{};
			std::vector<rhi::BufferHandle> rhiStagingBuffers;
			upload::StaticBufferUploadPolicy staticBufferUploadPolicy{};
			// Shared samplers created through the RHI (rhi::Device::createSampler), held as handles.
			// sceneLinear feeds scene offscreen targets; gbufferLinear feeds the GBuffer descriptor set.
			rhi::SamplerHandle sceneLinearSamplerHandle{};
			rhi::SamplerHandle gbufferLinearSamplerHandle{};

			rhi::BufferHandle vertexBuffer;
			rhi::BufferHandle pointsBuffer;
			// descriptorPool removed (D-05): ArgumentTable backend lazy-pool now handles all
			// descriptor set allocation; renderer main path no longer holds backend descriptor pool.
			std::vector<rhi::ArgumentTableHandle> gpuCullingArgumentTables;
			std::vector<rhi::ArgumentTableHandle> shadowCullingArgumentTables;
		};

		// Created during init()/initHeadless(), reinitialized whenever swapchain/viewport indicates rebuild,
		// and destroyed before device teardown.
		struct SwapchainDependentResources
		{
			SceneTargetView sceneTargets{};
			rhi::Extent2D windowSize{1920, 1080};
			rhi::Extent2D viewportSize{1920, 1080};
			rhi::TextureFormat swapchainImageFormat{rhi::TextureFormat::bgra8Unorm};
		};
		// GBuffer uniform buffer bind groups (per-frame)

		// Draw-call-scoped transient CPU/GPU data staging bucket.
		// Lifetime trigger: rebuilt per draw packet emission/consumption; currently no persistent owner fields.
		struct PerDrawData
		{
		};

		struct Aabb
		{
			glm::vec3 min{0.0f};
			glm::vec3 max{0.0f};
			bool valid{false};
		};

		struct FrameLightingState
		{
			shaderio::CameraUniforms shadowCamera{};
			shaderio::LightParams lightParams{};
			Aabb sceneBounds{};
			std::array<glm::vec3, 8> viewFrustumCorners{};
			std::array<glm::vec3, 8> shadowFrustumCorners{};
			glm::vec3 lightAnchor{0.0f};
			float shadowDistance{0.0f};
		};

		struct DebugDrawList
		{
			std::vector<shaderio::DebugLineVertex> vertices;

			void clear() { vertices.clear(); }
			void addLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& color);
			void addAabb(const Aabb& bounds, const glm::vec4& color);
			void addFrustum(const std::array<glm::vec3, 8>& corners, const glm::vec4& color);
			void addSphere(const glm::vec3& center, float radius, const glm::vec4& color, uint32_t segments);
			void addArrow(const glm::vec3& origin, const glm::vec3& direction, float length, const glm::vec4& color);
		};

		struct TestPointLightMotion
		{
			glm::vec3 baseT{0.5f};
			glm::vec3 phase{0.0f};
			glm::vec3 speed{1.0f};
			glm::vec3 amplitude{0.0f};
			float radiusT{1.0f};
			float intensityT{1.0f};
		};

		struct UploadedImageHandles
		{
			rhi::TextureHandle texture{};
			rhi::TextureViewHandle view{};
			uint32_t width{0};
			uint32_t height{0};
		};
	};

	class FrameSubmission;
	class SceneTransfers;
	class LightUniforms;
	class SceneTargetAccess;
	class CullingStreams;
	class RasterTables;


	struct RasterDeviceState : RasterTypes
	{
		explicit RasterDeviceState(GPURuntime& runtime, rhi::BackendType backend)
			: m_runtime(runtime), m_backend(backend) {}

		GPURuntime& m_runtime;
		rhi::IndirectExecution m_indirectExecution{};
		DeviceLifetimeResources m_device;
		rhi::BackendType m_backend{rhi::defaultBackend()};
		void waitForAllFrameSlots();
		[[nodiscard]] uint32_t getCurrentFrameIndexHint() const;
		void updateArgumentTable(rhi::ArgumentTableHandle handle,
		                         const rhi::ArgumentWrite* writes,
		                         uint32_t writeCount) const;
	};

	class FrameSubmission : public RasterTypes
	{
	public:
		RasterFrameResources& m_frames;
		GPURuntime& m_runtime;
		std::optional<Presentation>& m_presentation;
		SceneTransfers& m_peerAssets;
		LightUniforms& m_peerLighting;
		SceneTargetAccess& m_peerTargets;
		CullingStreams& m_peerVisibility;
		RasterTables& m_peerTables;

		RasterDeviceState& m_state;
		FrameSubmission(RasterDeviceState& state, RasterFrameResources& frames,
			GPURuntime& runtime,
			std::optional<Presentation>& presentation,
			SceneTransfers& peerAssets,
			LightUniforms& peerLighting,
			SceneTargetAccess& peerTargets,
			CullingStreams& peerVisibility,
			RasterTables& peerTables) noexcept
			: m_frames(frames),
			  m_runtime(runtime),
			  m_presentation(presentation),
			  m_peerAssets(peerAssets),
			  m_peerLighting(peerLighting),
			  m_peerTargets(peerTargets),
			  m_peerVisibility(peerVisibility),
			  m_peerTables(peerTables), m_state(state) {}

		void init(void* window, rhi::Surface& surface, bool vSync);
		// H04: initialize the full GPU pipeline set without a window, Surface,
		// Swapchain or ImGui. Output is sized by `extent` and the caller reads
		// the renderer-owned offscreen scene targets.
		void initHeadless(rhi::Extent2D extent, rhi::TextureFormat format);
		[[nodiscard]] std::unique_ptr<rhi::Surface> createSurface() const;
		void shutdown(rhi::Surface& surface);
		void shutdownHeadless();
		void setVSync(bool enabled);
		[[nodiscard]] bool getVSync() const { return m_presentation && m_presentation->vSync; }
		void setFullscreen(bool enabled, void* platformHandle = nullptr);
		[[nodiscard]] const char* getSwapchainPresentModeName() const;
		void resize(rhi::Extent2D size);
		void syncViewportSize(rhi::Extent2D viewportSize);
		bool acquireSwapchainImageForPresent();


		[[nodiscard]] const Presentation* getPresentation() const noexcept { return m_presentation ? &*m_presentation : nullptr; }
		[[nodiscard]] rhi::TextureFormat getSwapchainImageFormat() const noexcept;

		// Execute upload commands with internal command buffer management
		void executeUploadCommand(std::function<void(rhi::CommandBuffer&)> uploadFn);
		[[nodiscard]] rhi::BufferHandle getVertexBufferHandle() const noexcept
		{
			return m_state.m_device.vertexBuffer;
		}
		void waitForIdle();
		// Render-resolution extent of the scene targets (drives scene/velocity/AO/HiZ).
		void configureFrameGeneration(bool enabled, const rhi::Swapchain::FrameGenerationDesc& desc);

		[[nodiscard]] rhi::RHIHotPathCounters getRhiHotPathCounters() const noexcept
		{
			return m_runtime.devicePtr() != nullptr
				       ? m_runtime.device().getHotPathCounters()
				       : rhi::RHIHotPathCounters{};
		}
		void resetRhiHotPathCounters() noexcept
		{
			if (m_runtime.devicePtr() != nullptr)
			{
				m_runtime.device().resetHotPathCounters();
			}
		}

		uint32_t getFrameResourceCount() const; // Number of per-frame resource slots
		[[nodiscard]] rhi::Device& getRHIDevice() const { return m_runtime.device(); }
		[[nodiscard]] bool hasRHIDevice() const { return m_runtime.devicePtr() != nullptr; }
		// Monotonic per-render() frame serial. Same value the PassContext exposes as frameNumber.
		[[nodiscard]] uint64_t getFrameNumber() const { return m_frames.m_perFrame.frameCounter; }
		[[nodiscard]] uint32_t getFrameRingDepth() const
		{
			return m_runtime.frameScheduler.frameCount();
		}


		void createFrameSubmission(uint32_t numFrames);
		void rebuildSwapchainDependentResources(std::optional<rhi::Extent2D> requestedViewportSize = std::nullopt);
		bool prepareFrameResources(FrameContext& outFrame);
		// Shared init/shutdown halves used by both the WSI and headless paths.
		void initDeviceBackend();
		void initCommonResources(uint32_t imageCount);
		void shutdownInternal(rhi::Surface* surface);
		rhi::CommandBuffer& beginCommandRecording();
		[[nodiscard]] PreparedFrameRecording prepareFrameRecording(const FrameContext& frame,
		                                                           const RenderParams& params, const RenderSceneView* sceneView);
		void endFrame(FrameContext& frame);
		void presentFrame();
		void resetRecordingStats(uint32_t slot, uint64_t frameNumber) noexcept
		{
			m_frames.m_recordingStats = {.slot = slot, .frameNumber = frameNumber};
			m_frames.m_recordingStatsToken = {};
		}
		void setRecordingStats(uint32_t slot,
		                       uint64_t frameNumber,
		                       uint32_t cullInputs,
		                       uint32_t gbufferDirectDraws,
		                       uint32_t gbufferIndirectLimit) noexcept
		{
			m_frames.m_recordingStats = {
				.slot = slot,
				.frameNumber = frameNumber,
				.cullInputs = cullInputs,
				.gbufferDirectDraws = gbufferDirectDraws,
				.gbufferIndirectLimit = gbufferIndirectLimit,
			};
		}
		void flushPendingUploadCommands(bool waitForCompletion);
		// True when initHeadless() ran: no Surface, Swapchain or ImGui exists.
		bool m_headless{false};
		// Submit token of each frame slot's most recent submission. Used to gate staging readback.
	};

	class SceneTransfers : public RasterTypes
	{
	public:
		GPURuntime& m_runtime;
		RasterDeviceState& m_state;

		SceneTransfers(GPURuntime& runtime,
		               RasterDeviceState& state) noexcept;
		~SceneTransfers();
		void initializeAssets(RasterFrameResources& frames);

		[[nodiscard]] rhi::ResourceIndex getSceneBindlessResourceIndex() const { return kSceneBindlessInfoIndex; }
		TextureHandle getViewportTextureHandle() const;
		[[nodiscard]] ViewportTextureRef resolveViewportTexture(TextureHandle handle) const;
		MaterialHandle getMaterialHandle(uint32_t slot) const;

		// glTF model support

		SceneUploadResult commitSceneUploadPlan(const SceneAsset& asset, const SceneUploadPlan& plan,
		                                        rhi::CommandBuffer& cmd);
		void uploadGltfModelBatch(const GltfModel& model,
		                          std::span<const uint32_t> textureIndices,
		                          std::span<const uint32_t> materialIndices,
		                          std::span<const uint32_t> meshIndices,
		                          GltfUploadResult& ioResult,
		                          rhi::CommandBuffer& cmd);
		void initializeGltfUploadResult(const GltfModel& model, GltfUploadResult& outResult) const;
		void destroyGltfResources(const GltfUploadResult& result);



		// Install renderer-owned scene target, mesh storage, and light buffer bindings
		// before m_state.init() / m_state.initHeadless() so both WSI and headless lifecycles drive
		// creation, resize, and teardown consistently.
		void setResourceBinding(const RendererResourceBinding& binding) noexcept
		{
			m_resourceBinding = binding;
		}
		void clearResourceBinding() noexcept;
        rhi::TextureHandle physicalTexture(TextureHandle) const;
        rhi::BufferHandle textureFeedback() const;
        void bindTextureFeedback(rhi::BufferHandle);
		[[nodiscard]] rhi::ArgumentTableHandle getGraphicsMaterialArgumentTable() const;
		// Get material baseColorFactor and texture info for glTF rendering
		// CPU material pool only. No argument table or in-flight buffer writes.
		[[nodiscard]] bool setRuntimeMaterialFactors(MaterialHandle handle, glm::vec4 baseColor,
		                                            float metallic, float roughness, const glm::vec3* emissive, bool validateOnly);
		glm::vec4 getMaterialBaseColorFactor(MaterialHandle handle) const;
		int32_t getMaterialBaseColorTextureIndex(MaterialHandle materialHandle,
		                                         const SceneUploadResult* gltfModel) const;

		// Material texture indices struct for GBuffer rendering
		MaterialTextureIndices getMaterialTextureIndices(MaterialHandle materialHandle,
		                                                 const SceneUploadResult* gltfModel) const;

		// RHI accessors (replacing native accessors)
		void updateBindlessTexture(uint32_t index, TextureHandle textureHandle);
		void invalidateBindlessTexture(uint32_t index);
		// Get the base index for glTF textures in the bindless array
		static constexpr uint32_t getGltfTextureBaseIndex() { return kDemoMaterialSlotCount; }

		rhi::SamplerHandle materialSampler() const;
		void syncMaterialArgumentTable(const FrameContext& frame);
		UploadedImageHandles uploadRawRgba8Image(rhi::CommandBuffer& cmd,
		                                        std::span<const uint8_t> rgba8Pixels,
		                                        uint32_t width,
		                                        uint32_t height,
		                                        const char* debugName);
		void rebuildShadowPackedBuffers(const SceneAsset& asset, SceneUploadResult& result, rhi::CommandBuffer& cmd);
		PerDrawData m_perDraw;
		std::unique_ptr<SceneAssetResources> m_sceneAssets;
		RendererResourceBinding m_resourceBinding{};
	};

	class LightUniforms : public RasterTypes
	{
	public:
		RasterFrameResources& m_frames;
		GPURuntime& m_runtime;
		RasterDeviceState& m_state;
		SceneTransfers& m_peerAssets;
		SceneTargetAccess& m_peerTargets;

		LightUniforms(RasterFrameResources& frames,
			GPURuntime& runtime,
			RasterDeviceState& state,
			SceneTransfers& peerAssets,
			SceneTargetAccess& peerTargets) noexcept
			: m_frames(frames),
			  m_runtime(runtime),
			  m_state(state),
			  m_peerAssets(peerAssets),
			  m_peerTargets(peerTargets) {}

		void setShadowLightingSnapshot(const ShadowLightingSnapshot& snapshot) noexcept
		{
			m_shadowLightingSnapshot = snapshot;
		}
		void clearShadowLightingSnapshot() noexcept
		{
			m_shadowLightingSnapshot = {};
		}

		[[nodiscard]] bool getIBLEnvironmentLoaded() const;
		[[nodiscard]] bool getIBLUsingFallback() const;
		[[nodiscard]] rhi::TextureFormat getIBLEnvironmentFormat() const;
		[[nodiscard]] rhi::Extent2D getIBLEnvironmentExtent() const;
		[[nodiscard]] uint32_t getIBLEnvironmentMipCount() const;
		[[nodiscard]] uint64_t getIBLEnvironmentEstimatedBytes() const;
		[[nodiscard]] const std::string& getIBLEnvironmentPath() const;
		[[nodiscard]] const std::string& getIBLEnvironmentStatus() const;
		void updateLightCoarseCullingResources(uint32_t frameIndex,
		                                       const shaderio::LightCoarseCullingUniforms& uniforms);
		// The animated demo point lights (formerly only used by LightCoarseCulling). The RT direct
		// path needs real local lights to exercise RIS/ReSTIR; see LightUniforms.
		[[nodiscard]] const std::vector<shaderio::LightData>& getTestPointLights() const noexcept
		{
			return m_testPointLights;
		}
		// Number of in-flight frames the scheduler rings through. Readback code uses it to decide
		// how many frames must pass before a host-visible slot is guaranteed complete.

		// Created after swapchain frame-count is known.
		// Reset/reuse trigger: every frame-ring iteration waits timeline then resets that slot's command pool.
		// Recreated only if frame-count policy changes (future task) or full renderer re-init.
		// Authoritative device-side GPU culling staging readback snapshot and lifecycle counters.
		// Read-only borrowed CSM shadow snapshot owned by the renderer (see ShadowLightingSnapshot).
		ShadowLightingSnapshot m_shadowLightingSnapshot{};

		void updateLightingUniformBuffer(const FrameContext& frame, const shaderio::LightingUniforms& lightingUniforms);
		void updateLightCullingUniformBuffer(const FrameContext& frame,
		                                     const shaderio::LightCullingUniforms& cullingUniforms);
		void createSceneLightBuffers();
		void destroySceneLightBuffers();
		[[nodiscard]] Aabb computeSceneBounds(const SceneUploadResult* gltfModel,
		                                      const RenderSceneView* renderSceneView) const;
		[[nodiscard]] FrameLightingState buildFrameLightingState(const RenderParams& params, const RenderSceneView* sceneView) const;
		void ensureTestPointLights(const RenderParams& params);
		bool applyScriptedLightEvent(const RenderParams& params);
		char m_scriptedLightState{'\0'};
		[[nodiscard]] shaderio::LightCullingUniforms buildLightCullingUniforms(const RenderParams& params) const;
		[[nodiscard]] std::array<glm::vec3, 8> computePerspectiveFrustumCorners(
			const shaderio::CameraUniforms& cameraUniforms,
			float nearDistance,
			float farDistance) const;
		[[nodiscard]] std::array<glm::vec3, 8> computeOrthoFrustumCorners(const glm::mat4& inverseViewProjection) const;
		void buildDebugDrawList(const RenderParams& params);

		std::vector<shaderio::LightData> m_testPointLights;
		std::vector<TestPointLightMotion> m_testPointLightMotions;
		Aabb m_testPointLightSceneBounds{};
		std::vector<shaderio::LightData> m_testSpotLights;
		FrameLightingState m_frameLightingState;
		DebugDrawList m_debugDrawList;
	};

	class SceneTargetAccess : public RasterTypes
	{
	public:
		GPURuntime& m_runtime;
		std::optional<Presentation>& m_presentation;
		RasterDeviceState& m_state;
		SceneTransfers& m_peerAssets;

		SceneTargetAccess(GPURuntime& runtime,
			std::optional<Presentation>& presentation,
			RasterDeviceState& state,
			SceneTransfers& peerAssets) noexcept
			: m_runtime(runtime),
			  m_presentation(presentation),
			  m_state(state),
			  m_peerAssets(peerAssets) {}

		[[nodiscard]] rhi::Extent2D getSceneExtent() const { return m_swapchainDependent.sceneTargets.renderExtent; }
		// Display-resolution extent (post/output/present).
		[[nodiscard]] rhi::Extent2D getDisplayExtent() const { return m_swapchainDependent.sceneTargets.displayExtent; }
		void setSceneRenderScale(float scale, bool displayHdr);
        rhi::Extent2D hdrExtent() const {
            return m_swapchainDependent.sceneTargets.displayHdr ? getDisplayExtent() : getSceneExtent();
        }
		PersistentTextureState outputState;
		// --dump-frame. requestOutputTextureDump records the path; flushPendingOutputTextureDump
		// copies the final-color output through the upload manager's own submission, waits for
		// the copy token, and writes an 8-bit PNG or RGBA memory. Used to give rendering changes a pixel
		// baseline: the contract tests only see code shape, not what the frame looks like.
		void requestOutputTextureDump(const char* path);
		bool flushPendingOutputTextureDump(std::span<uint8_t> pixels = {});

		// Linear-HDR frame dump (feature 001-hybrid-rt-gi). Writes the linear scene colour, i.e. the
		// image *before* the display transform, as PFM or uncompressed HALF EXR. Comparing two renders in linear light is
		// the only way to evaluate lighting without a tone curve in the way: doing it in display
		// space produced three separate retracted verdicts on this feature.
		void requestOutputTextureHdrDump(const char* path);
		bool flushPendingOutputTextureHdrDump();

		rhi::TextureViewHandle getCurrentSwapchainView() const;
		rhi::TextureViewHandle getGBufferView(uint32_t index) const;
		rhi::TextureViewHandle getDepthView() const;
		rhi::Extent2D getSwapchainExtent() const
		{
			return {m_swapchainDependent.windowSize.width, m_swapchainDependent.windowSize.height};
		}

		// 0 in headless mode: there is no swapchain, and the frame ring is what bounds
		// in-flight images. Callers that print or size by swapchain images must not
		// dereference a presentation object this device never created.
		uint32_t getSwapchainImageCount() const
		{
			return m_presentation && m_presentation->swapchain != nullptr
				? m_presentation->swapchain->getRequestedImageCount()
				: 0u;
		}
		rhi::TextureHandle getCurrentSwapchainTextureHandle() const;
		rhi::TextureViewHandle getOrRegisterSwapchainViewHandle(uint32_t idx) const;
		auto getGBufferFormats() const { return m_swapchainDependent.sceneTargets.colorFormats; }
		rhi::TextureFormat getEmissiveFormat() const { return m_swapchainDependent.sceneTargets.colorFormats[2]; }
		rhi::TextureFormat getSceneDepthFormat() const { return m_swapchainDependent.sceneTargets.depthFormat; }
		rhi::TextureHandle getSceneDepthImage() const { return m_swapchainDependent.sceneTargets.depthImage; }

		rhi::TextureViewHandle getSceneDepthImageView() const
		{
			return m_swapchainDependent.sceneTargets.depthView;
		}

		rhi::TextureHandle getSceneGBufferImage(uint32_t index) const
		{
			return m_swapchainDependent.sceneTargets.getColorImage(index);
		}

		rhi::TextureViewHandle getSceneGBufferImageView(uint32_t index) const
		{
			return m_swapchainDependent.sceneTargets.getColorImageView(index);
		}

		rhi::TextureHandle getOutputTextureImage() const
		{
			return m_swapchainDependent.sceneTargets.outputImage;
		}

		rhi::TextureViewHandle getOutputTextureView() const;

		rhi::TextureFormat getOutputTextureFormat() const
		{
			return m_swapchainDependent.sceneTargets.outputFormat;
		}

		uint64_t getOutputTextureEstimatedBytes() const
		{
			return m_swapchainDependent.sceneTargets.outputEstimatedBytes;
		}

		rhi::TextureHandle getSceneColorHdrImage() const
		{
			return m_swapchainDependent.sceneTargets.sceneColorHdrImage;
		}

		rhi::TextureViewHandle getSceneColorHdrView() const
		{
			return m_swapchainDependent.sceneTargets.sceneColorHdrView;
		}

		rhi::TextureFormat getSceneColorHdrFormat() const
		{
			return m_swapchainDependent.sceneTargets.sceneColorHdrFormat;
		}

		uint64_t getSceneColorHdrEstimatedBytes() const
		{
			return m_swapchainDependent.sceneTargets.sceneColorHdrEstimatedBytes;
		}

		rhi::TextureHandle getBloomHalfImage() const { return m_swapchainDependent.sceneTargets.bloomHalfImage; }

		rhi::TextureViewHandle getBloomHalfView() const
		{
			return m_swapchainDependent.sceneTargets.bloomHalfView;
		}

		rhi::Extent2D getBloomHalfExtent() const { return m_swapchainDependent.sceneTargets.bloomHalfExtent; }

		rhi::TextureHandle getBloomQuarterImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomQuarterImage;
		}

		rhi::TextureViewHandle getBloomQuarterView() const
		{
			return m_swapchainDependent.sceneTargets.bloomQuarterView;
		}

		rhi::Extent2D getBloomQuarterExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomQuarterExtent;
		}

		rhi::TextureHandle getBloomEighthImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomEighthImage;
		}

		rhi::TextureViewHandle getBloomEighthView() const
		{
			return m_swapchainDependent.sceneTargets.bloomEighthView;
		}

		rhi::Extent2D getBloomEighthExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomEighthExtent;
		}

		rhi::TextureHandle getBloomSixteenthImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomSixteenthImage;
		}

		rhi::TextureViewHandle getBloomSixteenthView() const
		{
			return m_swapchainDependent.sceneTargets.bloomSixteenthView;
		}

		rhi::Extent2D getBloomSixteenthExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomSixteenthExtent;
		}

		rhi::TextureHandle getBloomThirtySecondImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomThirtySecondImage;
		}

		rhi::TextureViewHandle getBloomThirtySecondView() const
		{
			return m_swapchainDependent.sceneTargets.bloomThirtySecondView;
		}

		rhi::Extent2D getBloomThirtySecondExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomThirtySecondExtent;
		}

		rhi::TextureHandle getBloomUpsampleSixteenthImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleSixteenthImage;
		}

		rhi::TextureViewHandle getBloomUpsampleSixteenthView() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleSixteenthView;
		}

		rhi::Extent2D getBloomUpsampleSixteenthExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleSixteenthExtent;
		}

		rhi::TextureHandle getBloomUpsampleEighthImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleEighthImage;
		}

		rhi::TextureViewHandle getBloomUpsampleEighthView() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleEighthView;
		}

		rhi::Extent2D getBloomUpsampleEighthExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleEighthExtent;
		}

		rhi::TextureHandle getBloomUpsampleQuarterImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleQuarterImage;
		}

		rhi::TextureViewHandle getBloomUpsampleQuarterView() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleQuarterView;
		}

		rhi::Extent2D getBloomUpsampleQuarterExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomUpsampleQuarterExtent;
		}

		rhi::TextureHandle getBloomOutputImage() const
		{
			return m_swapchainDependent.sceneTargets.bloomOutputImage;
		}

		rhi::TextureViewHandle getBloomOutputView() const
		{
			return m_swapchainDependent.sceneTargets.bloomOutputView;
		}

		rhi::Extent2D getBloomOutputExtent() const
		{
			return m_swapchainDependent.sceneTargets.bloomOutputExtent;
		}

		rhi::TextureHandle getColorGradingLutImage() const
		{
			return m_swapchainDependent.sceneTargets.colorGradingLutImage;
		}

		rhi::TextureViewHandle getColorGradingLutView() const
		{
			return m_swapchainDependent.sceneTargets.colorGradingLutView;
		}

		rhi::Extent2D getColorGradingLutExtent() const
		{
			return m_swapchainDependent.sceneTargets.colorGradingLutExtent;
		}

		uint64_t getBloomEstimatedBytes() const { return m_swapchainDependent.sceneTargets.bloomEstimatedBytes; }
		rhi::TextureHandle getVelocityImage() const { return m_swapchainDependent.sceneTargets.velocityImage; }
		rhi::TextureViewHandle getVelocityView() const { return m_swapchainDependent.sceneTargets.velocityView; }
		rhi::TextureFormat getVelocityFormat() const { return m_swapchainDependent.sceneTargets.velocityFormat; }

		uint64_t getVelocityEstimatedBytes() const
		{
			return m_swapchainDependent.sceneTargets.velocityEstimatedBytes;
		}

		rhi::TextureHandle getSceneColorHistoryImage(uint32_t index) const
		{
			return m_swapchainDependent.sceneTargets.getSceneColorHistoryImage(index);
		}

		rhi::TextureViewHandle getSceneColorHistoryView(uint32_t index) const
		{
			return m_swapchainDependent.sceneTargets.getSceneColorHistoryView(index);
		}

		uint64_t getSceneColorHistoryEstimatedBytes() const
		{
			return m_swapchainDependent.sceneTargets.sceneColorHistoryEstimatedBytes;
		}

		void createSceneTargets(rhi::CommandBuffer& cmd);
		void updateSceneTargets(rhi::CommandBuffer& cmd, rhi::Extent2D size, float renderScale);
		void publishSceneTargets();
		void destroySceneTargets();
		SwapchainDependentResources m_swapchainDependent;
		// Surface/swapchain/acquire/present state lives independently of the
		float m_sceneRenderScale{1.0f};
        bool m_displayHdr{};
		bool m_requireMaterialAlpha{};
		// --dump-frame state: a pending path means the next flush copies and writes it.
		std::string m_pendingFrameDumpPath;
		std::string m_pendingFrameHdrDumpPath;
	};

	class CullingStreams : public RasterTypes
	{
	public:
		RasterFrameResources& m_frames;
		GPURuntime& m_runtime;
		RasterDeviceState& m_state;
		SceneTransfers& m_peerAssets;
		SceneTargetAccess& m_peerTargets;

		[[nodiscard]] shaderio::GPUCullingUniforms buildGPUCullingUniforms(
			const RenderParams& params, uint32_t objectCount) const;
		CullingStreams(RasterFrameResources& frames,
			GPURuntime& runtime,
			RasterDeviceState& state,
			SceneTransfers& peerAssets,
			SceneTargetAccess& peerTargets) noexcept
			: m_frames(frames),
			  m_runtime(runtime),
			  m_state(state),
			  m_peerAssets(peerAssets),
			  m_peerTargets(peerTargets) {}

		void updateGPUCullingDepthPyramidArgumentTable(uint32_t frameIndex,
		                                               const rhi::TextureViewHandle* mipViews,
		                                               uint32_t mipCount);

		[[nodiscard]] rhi::ArgumentTableHandle getGPUCullingArgumentTable(uint32_t frameIndex) const;

		[[nodiscard]] rhi::ArgumentTableHandle getShadowCullingArgumentTable(uint32_t frameIndex) const;
		[[nodiscard]] uint32_t getShadowCullingMeshCapacity(uint32_t frameIndex) const;
		[[nodiscard]] uint32_t getGPUCullingObjectCount(uint32_t frameIndex) const;
		// RHI handle variants of the per-frame culling buffers (Option B). Consumed by
		// RenderEncoder-based geometry passes; previous-frame variants index the same
		// stable handle ring at (frameIndex + frameCount - 1) % frameCount.
		[[nodiscard]] rhi::BufferHandle getGPUCullingIndirectBufferRHIHandle(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getGPUCullingDrawCountBufferRHIHandle(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getGPUCullingStatsBufferRHIHandle(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getGPUCullingResultBufferRHIHandle(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getGPUCullingStatsStagingHandle(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getGPUCullingDrawCountStagingHandle(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getGPUCullingResultStagingHandle(uint32_t frameIndex) const;
		[[nodiscard]] uint32_t getGPUCullingResultCount(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getPreviousGPUCullingIndirectBufferRHIHandle(uint32_t currentFrameIndex) const;
		[[nodiscard]] rhi::BufferHandle getPreviousGPUCullingDrawCountBufferRHIHandle(uint32_t currentFrameIndex) const;
		[[nodiscard]] rhi::BufferHandle getPersistentIndirectStreamBufferRHIHandle(uint32_t frameIndex) const;
		[[nodiscard]] rhi::BufferHandle getPreviousPersistentIndirectStreamBufferRHIHandle(
			uint32_t currentFrameIndex) const;
		[[nodiscard]] rhi::BufferHandle getShadowCullingIndirectBufferRHIHandle(uint32_t frameIndex) const;
        std::array<rhi::BufferHandle,2> shadowInputs(uint32_t frameIndex) const;
		[[nodiscard]] uint32_t getPreviousGPUCullingObjectCount(uint32_t currentFrameIndex,
		                                                        const SceneUploadResult* gltfModel) const;

		[[nodiscard]] uint32_t getGPUCullingIndirectCommandStride() const;

		[[nodiscard]] const shaderio::GPUCullStats& getLastGPUCullingStats() const
		{
			return m_frames.m_visibilityResources.stats;
		}

		[[nodiscard]] const shaderio::GPUCullDrawCounts& getLastGPUCullingDrawCounts() const
		{
			return m_frames.m_visibilityResources.drawCounts;
		}

		[[nodiscard]] bool isGPUCullingStatsValid() const { return m_frames.m_visibilityResources.valid; }
		// A301/M02-107: lifecycle counters for the visibility resources.
		[[nodiscard]] VisibilityDiagnostics& getVisibilityDiagnostics() { return m_frames.m_visibilityResources.diagnostics; }
		[[nodiscard]] const VisibilityDiagnostics& getVisibilityDiagnostics() const
		{
			return m_frames.m_visibilityResources.diagnostics;
		}
		[[nodiscard]] uint32_t getGPUCullingStatsReadFailureCount() const
		{
			return m_frames.m_visibilityResources.readFailures;
		}

		[[nodiscard]] const std::vector<GPUCullOverlayObject>& getLastGPUCullingOverlayObjects() const
		{
			return m_frames.m_visibilityResources.overlayObjects;
		}

		[[nodiscard]] rhi::GpuPtr getGPUCullingResultBufferAddress(uint32_t frameIndex) const;

		rhi::ArgumentTableHandle getMDIDrawArgumentTable(uint32_t frameIndex) const;
		rhi::ArgumentTableHandle getGBufferMDIDrawArgumentTable(uint32_t frameIndex) const;
        rhi::BufferHandle getGBufferMDIDrawData(uint32_t frameIndex) const;
		// Per-draw uniform buffer (indexed by draw/instance id) used by RTGI hit shading.
		rhi::ArgumentTableHandle getDepthMDIDrawArgumentTable(uint32_t frameIndex) const;
		rhi::ArgumentTableHandle getCSMShadowMDIDrawArgumentTable(uint32_t frameIndex, uint32_t cascadeIndex) const;
		void ensurePersistentIndirectStream(uint32_t frameIndex, uint32_t requiredDrawCount);
		void uploadMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData);
		void uploadMDIDrawDataRange(uint32_t frameIndex, uint32_t firstDrawIndex,
		                            std::span<const shaderio::DrawUniforms> drawData);
		void uploadGBufferMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData);
		void uploadGBufferMDIDrawDataRange(uint32_t frameIndex, uint32_t firstDrawIndex,
		                                   std::span<const shaderio::DrawUniforms> drawData);
		void uploadDepthMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData);
		void uploadDepthMDIDrawDataRange(uint32_t frameIndex, uint32_t firstDrawIndex,
		                                 std::span<const shaderio::DrawUniforms> drawData);

		void createGPUCullingResources();
		void updateGPUCullingArgumentTable(uint32_t frameIndex);
		void ensureGPUCullingBuffers(PerFrameResources::FrameUserData& frameUserData, uint32_t requiredMeshCount);
		void updateGPUCullingBuffers(const FrameContext& frame, const RenderParams& params);
		void createShadowCullingResources();
		void updateShadowCullingArgumentTable(uint32_t frameIndex);
		void updateShadowCullingDrawDataArgumentTable(uint32_t frameIndex);
		void updateMdiDrawDataArgumentTable(uint32_t frameIndex);
		void updateGBufferMdiDrawDataArgumentTable(uint32_t frameIndex);
		void updateDepthMdiDrawDataArgumentTable(uint32_t frameIndex);
		void ensureShadowCullingBuffers(PerFrameResources::FrameUserData& frameUserData, uint32_t requiredMeshCount);
		void ensureMdiDrawDataBuffer(PerFrameResources::FrameUserData& frameUserData, uint32_t requiredDrawCount);
		void ensureGBufferMdiDrawDataBuffer(PerFrameResources::FrameUserData& frameUserData,
		                                    uint32_t requiredDrawCount);
		void ensureDepthMdiDrawDataBuffer(PerFrameResources::FrameUserData& frameUserData, uint32_t requiredDrawCount);
		void ensurePersistentIndirectStreamBuffer(PerFrameResources::FrameUserData& frameUserData,
		                                                   uint32_t requiredDrawCount);
		void updateShadowCullingBuffers(const FrameContext& frame, const RenderParams& params, const RenderSceneView* sceneView);
		bool readCullingStats(rhi::SubmissionToken token, shaderio::GPUCullStats& output) const;
		void cacheGPUCullingStats(const FrameContext& frame, bool readOverlayObjects);
	};

	class RasterTables : public RasterTypes
	{
	public:
		RasterFrameResources& m_frames;
		GPURuntime& m_runtime;
		RasterDeviceState& m_state;
		SceneTransfers& m_peerAssets;
		LightUniforms& m_peerLighting;
		SceneTargetAccess& m_peerTargets;
		CullingStreams& m_peerVisibility;

		RasterTables(RasterFrameResources& frames,
			GPURuntime& runtime,
			RasterDeviceState& state,
			SceneTransfers& peerAssets,
			LightUniforms& peerLighting,
			SceneTargetAccess& peerTargets,
			CullingStreams& peerVisibility) noexcept
			: m_frames(frames),
			  m_runtime(runtime),
			  m_state(state),
			  m_peerAssets(peerAssets),
			  m_peerLighting(peerLighting),
			  m_peerTargets(peerTargets),
			  m_peerVisibility(peerVisibility) {}

		[[nodiscard]] RasterPipelineInputs prepareRasterBindings();

		// Per-frame argument table accessors for dynamic uniform buffers.
		rhi::ArgumentTableHandle getCameraArgumentTable(uint32_t frameIndex) const;
		rhi::ArgumentTableHandle getDrawArgumentTable(uint32_t frameIndex) const;


		// --- Texture views as RHI handles (the only thing business/pass code should hold) ---
		// Texture views are exposed to renderer/pass code only as RHI handles.
		rhi::TextureViewHandle createTextureView(const rhi::TextureViewCreateDesc& desc);
		void destroyTextureView(rhi::TextureViewHandle handle);

		// Frame-lifetime argument table. Allocates a fresh
		// descriptor set from the given layout, writes it, and returns a handle valid only
		// for the current frame Ã¢â‚¬â€ it is destroyed automatically when this frame index is
		// recorded again (after its fence). Callers must NOT cache the handle across frames.
		rhi::ArgumentTableHandle createTemporaryArgumentTable(rhi::ArgumentLayoutHandle layout,
		                                                      const rhi::ArgumentWrite* writes,
		                                                      uint32_t writeCount,
		                                                      ArgumentSlot slot,
		                                                      const char* debugName);

		// Wave 8: current frame's transient allocator buffer as an RHI handle (for ArgumentWrites).
		[[nodiscard]] rhi::BufferHandle getTransientBufferHandle(uint32_t frameIndex) const;

		void createGraphicsArgumentTables();
		void updateGraphicsArgumentTables();
		void destroyArgumentTablesAndLayouts();
	};

	inline rhi::TextureFormat FrameSubmission::getSwapchainImageFormat() const noexcept
	{
		return m_peerTargets.m_swapchainDependent.swapchainImageFormat;
	}
	inline void SceneTransfers::clearResourceBinding() noexcept
	{
		m_resourceBinding = {};
	}
	inline rhi::ArgumentTableHandle CullingStreams::getGPUCullingArgumentTable(uint32_t frameIndex) const
	{
		return frameIndex < m_state.m_device.gpuCullingArgumentTables.size()
			       ? m_state.m_device.gpuCullingArgumentTables[frameIndex]
			       : rhi::ArgumentTableHandle{};
	}
	inline rhi::ArgumentTableHandle CullingStreams::getShadowCullingArgumentTable(uint32_t frameIndex) const
	{
		return frameIndex < m_state.m_device.shadowCullingArgumentTables.size()
			       ? m_state.m_device.shadowCullingArgumentTables[frameIndex]
			       : rhi::ArgumentTableHandle{};
	}

} // namespace demo
