#pragma once

#include "../gpu_scene/GPUSceneRegistry.h"
#include "../renderer/RenderTypes.h"

namespace demo
{
	enum class VisibilityOwnership : uint32_t
	{
		cpuBootstrap = 0,
		gpuSortCpuFeedback = 1,
		gpuOwned = 2,
	};

	enum class RenderOwnershipState : uint32_t
	{
		gpuOwned = 0,
		bridged = 1,
		disabled = 3,
	};

	struct PassDiagnostic
	{
		std::string name;
		RenderOwnershipState ownership{RenderOwnershipState::disabled};
		std::string note;
	};

	struct ResourceOwnershipSummary
	{
		RenderOwnershipState sceneAttachments{RenderOwnershipState::disabled};
		RenderOwnershipState depthPyramid{RenderOwnershipState::disabled};
		RenderOwnershipState visibility{RenderOwnershipState::disabled};
		RenderOwnershipState lightingResources{RenderOwnershipState::disabled};
		RenderOwnershipState shadowResources{RenderOwnershipState::disabled};
		RenderOwnershipState materialDescriptors{RenderOwnershipState::disabled};
	};

	struct FrameVisibilityDiagnostics
	{
		uint32_t safeObjectCount{0};
		uint32_t currentGPUCullingObjectCount{0};
		uint32_t previousGPUCullingObjectCount{0};
		uint32_t sortInputCount{0};
		uint32_t sortPaddedCount{0};
		uint32_t opaqueCapacity{0};
		uint32_t alphaCapacity{0};
		uint32_t transparentCapacity{0};
		uint32_t sameFrameOpaqueCapacity{0};
		uint32_t sameFrameAlphaCapacity{0};
		uint32_t sameFrameTransparentCapacity{0};
		uint32_t maxMobileTransparentDraws{0};
		bool depthUsesPreviousFrameIndirect{false};
		bool depthUsesSortedBootstrap{false};
		bool gbufferUsesRawCullingStream{false};
		bool gbufferOpaqueAlphaPatchDispatched{false};
		bool transparentPatchDispatched{false};
		bool transparentOrderingCpuSeeded{false};
		bool materialSortKeysCpuSeeded{false};
		bool transparentCapacityOverflow{false};
	};

	struct HiZDiagnostics
	{
		uint32_t sourceWidth{0};
		uint32_t sourceHeight{0};
		uint32_t pyramidWidth{0};
		uint32_t pyramidHeight{0};
		uint32_t mipCount{0};
		uint32_t fullMipCount{0};
		uint32_t policyDownsampleDivisor{0};
		uint32_t policyMaxMipCount{0};
		uint32_t policyMinMipSize{0};
		uint64_t estimatedMemoryBytes{0};
		uint64_t generation{0};
		bool valid{false};
		bool boundForGpuCulling{false};
		bool frustumCullingEnabled{false};
		bool occlusionCullingEnabled{false};
		bool meshletOcclusionEnabled{false};
		bool meshletConeCullingEnabled{false};
		float depthEpsilon{0.0f};
		float conservativeRadiusScale{0.0f};
		float conservativeRadiusBias{0.0f};
		float nearRejectEpsilon{0.0f};
		float largeObjectFootprintThreshold{0.0f};
		float fastCameraFallbackDistance{0.0f};
		float cameraDeltaDistance{0.0f};
		bool fastCameraFallbackTriggered{false};
	};

	struct PostProcessDiagnostics
	{
		uint32_t displayWidth{0};
		uint32_t displayHeight{0};
		uint32_t internalWidth{0};
		uint32_t internalHeight{0};
		uint32_t outputWidth{0};
		uint32_t outputHeight{0};
		rhi::TextureFormat outputFormat{rhi::TextureFormat::undefined};
		rhi::TextureFormat sceneColorFormat{rhi::TextureFormat::undefined};
		rhi::TextureFormat recommendedHdrFormat{rhi::TextureFormat::rgba16Sfloat};
		std::string outputFormatName;
		std::string sceneColorFormatName;
		std::string recommendedHdrFormatName;
		uint64_t outputMemoryBytes{0};
		uint64_t sceneColorMemoryBytes{0};
		uint64_t recommendedHdrMemoryBytes{0};
		uint64_t bloomHalfQuarterMemoryBytes{0};
		float fixedExposure{1.0f};
		float adaptiveExposureTarget{0.18f};
		float minAutoExposure{0.25f};
		float maxAutoExposure{4.0f};
		float bloomIntensity{0.35f};
		float bloomThreshold{0.0f};
		float colorSaturation{1.0f};
		float colorContrast{1.0f};
		float colorGamma{1.0f};
		float colorLutStrength{0.0f};
		float vignetteIntensity{0.0f};
		float lensDirtIntensity{0.0f};
		float taaBlendWeight{0.90f};
		float taaJitterScale{1.0f};
		float renderScale{1.0f};
		uint32_t upscaleMode{0};
		bool hdrSceneColorActive{false};
		bool mobileHdrRecommended{true};
		bool toneMapInLightPass{true};
		bool finalColorPassActive{false};
		bool velocityBufferActive{false};
		bool taaPassActive{false};
		bool taaHistoryValid{false};
		bool temporalUpscalingActive{false};
		bool internalRenderScaleBlocked{false};
		bool exposurePassActive{false};
		bool adaptiveExposureActive{false};
		bool bloomPassActive{false};
		bool colorGradingLutActive{false};
		bool lensEffectsActive{false};
	};

	struct IBLDiagnostics
	{
		uint32_t width{0};
		uint32_t height{0};
		uint32_t mipCount{0};
		rhi::TextureFormat format{rhi::TextureFormat::undefined};
		std::string formatName;
		uint64_t estimatedMemoryBytes{0};
		float intensity{0.0f};
		bool enabled{false};
		bool loaded{false};
		bool fallback{true};
		bool irradianceReady{false};
		bool prefilteredReady{false};
		bool brdfLutReady{false};
		bool splitSumReady{false};
		int debugMode{0};
		std::string path;
		std::string sourceMode;
		std::string status;
	};

	struct ClusteredLightingDiagnostics
	{
		uint32_t gridX{0};
		uint32_t gridY{0};
		uint32_t gridZ{0};
		uint32_t clusterCount{0};
		uint32_t maxLightsPerCluster{0};
		uint32_t activePointLights{0};
		uint32_t activeSpotLights{0};
		uint32_t maxPointLights{0};
		uint32_t maxSpotLights{0};
		uint32_t maxOccupancy{0};
		uint32_t overflowClusterCount{0};
		uint32_t appendedLightReferences{0};
		uint64_t clusterMemoryBytes{0};
		uint64_t lightMemoryBytes{0};
		bool enabled{false};
		bool resourcesOwned{false};
		bool descriptorsReady{false};
		bool fallbackActive{true};
	};

	struct AOReflectionDiagnostics
	{
		uint32_t aoWidth{0};
		uint32_t aoHeight{0};
		uint32_t ssrWidth{0};
		uint32_t ssrHeight{0};
		uint64_t estimatedMemoryBytes{0};
		bool aoEnabled{false};
		bool aoReady{false};
		bool ssrEnabled{false};
		bool ssrReady{false};
	};

	struct ShadowAtlasDiagnostics
	{
		uint32_t atlasWidth{0};
		uint32_t atlasHeight{0};
		uint32_t tileSize{0};
		uint32_t tileCapacity{0};
		uint32_t allocatedTiles{0};
		uint64_t estimatedMemoryBytes{0};
		bool enabled{false};
		bool ready{false};
		bool fallbackToCSM{true};
		std::string status;
	};

	struct RendererRuntimeStats
	{
		uint32_t objectCount{0};
		uint32_t indirectDrawCount{0};
		uint32_t indirectCommandStride{0};
		uint32_t meshletCount{0};
		uint32_t meshletTriangleCount{0};
		uint32_t sceneUploadCount{0};
		GPUSceneTotals logicalScene{};
		uint64_t sceneTopologyVersion{};
		GPUSceneRegistry::UploadStats lastSceneUpload{};
		uint32_t pendingSceneUpdates{0};
		RenderSceneAuthority authority{RenderSceneAuthority::none};
		IndirectSourceKind indirectSource{IndirectSourceKind::none};
		bool usesPersistentCullObjects{false};
		bool ownsFullRenderChain{false};
		bool ownsHiZVisibilityChain{false};
		uint64_t hiZGeneration{0};
		VisibilityOwnership visibilityOwnership{VisibilityOwnership::cpuBootstrap};
		shaderio::GPUBatchBuildStats batchStats{};
		ResourceOwnershipSummary resourceOwnership{};
		FrameVisibilityDiagnostics visibilityDiagnostics{};
		HiZDiagnostics hiZDiagnostics{};
		PostProcessDiagnostics postProcessDiagnostics{};
		IBLDiagnostics iblDiagnostics{};
		ClusteredLightingDiagnostics clusteredLightingDiagnostics{};
		AOReflectionDiagnostics aoReflectionDiagnostics{};
		ShadowAtlasDiagnostics shadowAtlasDiagnostics{};
		std::vector<PassDiagnostic> passDiagnostics;
	};
}
