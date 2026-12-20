#include "OwnershipDiagnostics.h"

namespace demo
{
	void updateResourceOwnership(RendererRuntimeStats& stats, const OwnershipInputs& input)
	{
		const bool hasCurrentVisibility = input.persistent
			&& input.currentCount == input.safeCount
			&& input.safeCount > 0u;
		stats.visibilityDiagnostics.currentGPUCullingObjectCount = input.currentCount;
		stats.visibilityDiagnostics.safeObjectCount = input.safeCount;

		stats.resourceOwnership.sceneAttachments =
			input.hasSceneAttachments ? RenderOwnershipState::bridged : RenderOwnershipState::disabled;
		stats.resourceOwnership.depthPyramid =
			stats.ownsHiZVisibilityChain
				? RenderOwnershipState::gpuOwned
				: (input.depthPyramid ? RenderOwnershipState::bridged : RenderOwnershipState::disabled);
		stats.resourceOwnership.visibility =
			hasCurrentVisibility
				? RenderOwnershipState::gpuOwned
				: (input.persistent
					   ? RenderOwnershipState::bridged
					   : RenderOwnershipState::disabled);
		stats.resourceOwnership.lightingResources =
			input.hasLightingResources && stats.clusteredLightingDiagnostics.resourcesOwned
				? RenderOwnershipState::gpuOwned
				: (input.hasLightingResources ? RenderOwnershipState::bridged : RenderOwnershipState::disabled);
		stats.resourceOwnership.shadowResources =
			input.hasShadowResources ? RenderOwnershipState::bridged : RenderOwnershipState::disabled;
		stats.resourceOwnership.materialDescriptors =
			input.hasMaterialDescriptors ? RenderOwnershipState::bridged : RenderOwnershipState::disabled;
		const bool transparentVisibilityAuthoritative =
			stats.visibilityDiagnostics.transparentCapacity == 0u
			|| stats.visibilityDiagnostics.transparentPatchDispatched;
		const bool gbufferVisibilityAuthoritative =
			stats.visibilityDiagnostics.gbufferUsesRawCullingStream
			|| stats.visibilityDiagnostics.gbufferOpaqueAlphaPatchDispatched;
		if (hasCurrentVisibility && gbufferVisibilityAuthoritative
			&& transparentVisibilityAuthoritative)
		{
			stats.visibilityOwnership = VisibilityOwnership::gpuOwned;
		}
		else if (input.sortPass && stats.visibilityDiagnostics.sortInputCount > 0u)
		{
			stats.visibilityOwnership = VisibilityOwnership::gpuSortCpuFeedback;
		}
		else
		{
			stats.visibilityOwnership = VisibilityOwnership::cpuBootstrap;
		}

		stats.passDiagnostics.clear();
		stats.passDiagnostics.reserve(input.passCount);
		const auto addPassDiagnostic = [&stats](const char* name, RenderOwnershipState ownership, const char* note)
		{
			stats.passDiagnostics.push_back(PassDiagnostic{
				.name = name != nullptr ? name : "",
				.ownership = ownership,
				.note = note != nullptr ? note : "",
			});
		};

		addPassDiagnostic("DepthPrepass",
		                  input.depthPass
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  input.hasSceneAttachments
			                  ? "MDI submission; scene attachments still bridged"
			                  : "Disabled until scene attachments are valid");
		addPassDiagnostic("DepthPyramid",
		                  stats.resourceOwnership.depthPyramid,
		                  stats.ownsHiZVisibilityChain
			                  ? "GPU-driven Hi-Z is bound to GPU culling"
			                  : "Hi-Z resource exists but ownership is not complete");
		addPassDiagnostic("Culling",
		                  hasCurrentVisibility ? RenderOwnershipState::gpuOwned : RenderOwnershipState::bridged,
		                  hasCurrentVisibility
			                  ? "Current GPU culling object stream is authoritative"
			                  : "Bootstrap or suspended scene path is active");
		addPassDiagnostic("VisibilitySortPass",
		                  input.sortPass
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  input.sortPass
			                  ? (stats.visibilityDiagnostics.sortInputCount > 0u
				                  ? "GPU sort executes for transparent distance ordering"
				                  : "No transparent draws; visibility sort is a no-op")
			                  : "Visibility sort pass is not registered");
		addPassDiagnostic("LightCulling",
		                  stats.clusteredLightingDiagnostics.resourcesOwned
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  stats.clusteredLightingDiagnostics.resourcesOwned
			                  ? "feature-owned local light buffers and culling descriptors"
			                  : "Renderer light resources are unavailable");
		addPassDiagnostic("CSMShadow",
		                  input.hasShadowResources ? RenderOwnershipState::gpuOwned : RenderOwnershipState::disabled,
		                  input.hasShadowResources
			                  ? "GPU-driven submission; CSM atlas/resources are still shared"
			                  : "CSM resources are unavailable");
		addPassDiagnostic("GBuffer",
		                  input.hasSceneAttachments && input.hasMaterialDescriptors
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  input.hasSceneAttachments && input.hasMaterialDescriptors
			                  ? "MDI submission; attachments/material descriptors are still bridged"
			                  : "Missing scene attachments or material descriptors");
		addPassDiagnostic("LightPass",
		                  input.hasLightingResources ? RenderOwnershipState::gpuOwned : RenderOwnershipState::disabled,
		                  input.hasLightingResources
			                  ? "Deferred lighting writes FP16 HDR scene color using feature-owned lighting descriptors"
			                  : "Lighting resources are unavailable");
		addPassDiagnostic("Skybox",
		                  input.skybox && stats.iblDiagnostics.enabled
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  stats.iblDiagnostics.enabled
			                  ? "Depth-tested HDRI skybox fills reverse-Z background pixels"
			                  : "Skybox is disabled with IBL");
		addPassDiagnostic("ForwardPass",
		                  input.hasSceneAttachments ? RenderOwnershipState::gpuOwned : RenderOwnershipState::disabled,
		                  input.hasSceneAttachments
			                  ? "Transparent visibility is GPU-patched into HDR scene color; ordering seed is still CPU-generated"
			                  : "Disabled until scene attachments are valid");
		addPassDiagnostic("Velocity",
		                  input.velocity && stats.postProcessDiagnostics.velocityBufferActive
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  stats.postProcessDiagnostics.velocityBufferActive
			                  ? "Fullscreen camera velocity writes R16G16 motion vectors for temporal passes"
			                  : "Velocity buffer or pipeline is unavailable");
		addPassDiagnostic("TAAResolve",
		                  input.taa && stats.postProcessDiagnostics.taaPassActive
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  stats.postProcessDiagnostics.taaPassActive
			                  ? "Mobile temporal resolve writes the current HDR history target"
			                  : "TAA is disabled or pipeline is unavailable");
		addPassDiagnostic("BloomPrefilter",
		                  input.prefilter && stats.postProcessDiagnostics.bloomPassActive
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  stats.postProcessDiagnostics.bloomPassActive
			                  ? "Half-resolution mobile bloom prefilter is active"
			                  : "Bloom is disabled or pipeline is unavailable");
		addPassDiagnostic("BloomDownsample",
		                  input.downsample && stats.postProcessDiagnostics.bloomPassActive
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  stats.postProcessDiagnostics.bloomPassActive
			                  ? "Quarter-resolution mobile bloom downsample is active"
			                  : "Bloom is disabled or pipeline is unavailable");
		addPassDiagnostic("FinalColor",
		                  input.finalColor && stats.postProcessDiagnostics.finalColorPassActive
			                  ? RenderOwnershipState::gpuOwned
			                  : RenderOwnershipState::disabled,
		                  stats.postProcessDiagnostics.finalColorPassActive
			                  ? "Final color pass owns exposure, bloom composite, tone mapping, and SDR output"
			                  : "Final color pipeline is unavailable");
		addPassDiagnostic("Debug",
		                  RenderOwnershipState::disabled,
		                  "Pass is registered but debug execution is currently disabled");
		addPassDiagnostic("Present",
		                  RenderOwnershipState::gpuOwned,
		                  "GPU-driven present path owns the copy/blit step");
		addPassDiagnostic("Imgui",
		                  RenderOwnershipState::bridged,
		                  "ImGui rendering is intentionally shared with the app UI backend");
	}

}
