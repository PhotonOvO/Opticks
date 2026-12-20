#include "ScreenSpaceFeature.h"
#include "../../frame/FrameSubmission.h"
#include "../../resources/HiZDepthPyramid.h"
#include "../../resources/ArgumentTables.h"
#include "../../resources/EmbeddedShaderLibrary.h"
#include "_autogen/ao_denoise.slang.h"
#include "_autogen/gtao.slang.h"
#include "_autogen/ssr_denoise.slang.h"
#include "_autogen/ssr_trace.slang.h"

namespace demo
{
	void ScreenSpaceFeature::initialize(rhi::Device& device, uint32_t frameCount)
	{
		if (!targets.selected.any()) return;
		// AO set: 2 sampled images + 1 storage image (compute). RHI ArgumentLayout + per-frame
		// owned ArgumentTables (AO trace + denoise). SSR set is already an RHI ArgumentLayout
		// (per-frame temporary argument table via acquireSSRTempArgumentTable).
		const std::array<ArgumentLayoutEntry, 3> aoLayoutEntries{
			{
				{0, rhi::ShaderStage::compute, rhi::BindlessResourceType::sampledImage, 1},
				{1, rhi::ShaderStage::compute, rhi::BindlessResourceType::sampledImage, 1},
				{2, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageTexture, 1},
			}
		};
		aoArgumentLayout = screenBindings.layout(device,
			ArgumentLayoutDesc{
				.entries = aoLayoutEntries.data(), .entryCount = static_cast<uint32_t>(aoLayoutEntries.size())
			});

		if (targets.selected.gtao)
		{
			aoArgumentTables.resize(frameCount);
			aoDenoiseArgumentTables.resize(frameCount);
			for (uint32_t i = 0; i < frameCount; ++i)
			{
				aoArgumentTables[i] = screenBindings.persistent(device, aoArgumentLayout, "gpu-driven-ao");
				aoDenoiseArgumentTables[i] = screenBindings.persistent(device, aoArgumentLayout, "gpu-driven-ao-denoise");
			}
		}
		if (targets.selected.ssr)
		{
			const std::array<ArgumentLayoutEntry, 7> ssrLayoutEntries{
				{
					{0, rhi::ShaderStage::compute, rhi::BindlessResourceType::sampledImage, 1},
					{1, rhi::ShaderStage::compute, rhi::BindlessResourceType::sampledImage, 1},
					{2, rhi::ShaderStage::compute, rhi::BindlessResourceType::sampledImage, 1},
					{3, rhi::ShaderStage::compute, rhi::BindlessResourceType::sampledImage, 1},
					{4, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageTexture, 1},
					{5, rhi::ShaderStage::compute, rhi::BindlessResourceType::uniformBuffer, 1},
					// Hi-Z depth pyramid mip array for the experimental Hi-Z SSR march
					// (ssr_trace.slang kUseHiZMarch); mirrors the GPU-culling pyramid binding.
					{6, rhi::ShaderStage::compute, rhi::BindlessResourceType::sampledImage, shaderio::LDepthPyramidMaxMips},
				}
			};
			ssrLayoutHandle = screenBindings.layout(device,
				ArgumentLayoutDesc{
					.entries = ssrLayoutEntries.data(), .entryCount = static_cast<uint32_t>(ssrLayoutEntries.size())
				});

			ssrTempArgumentTables.resize(frameCount);
			ssrDenoiseArgumentTables.resize(frameCount);
			for (uint32_t i = 0; i < frameCount; ++i)
			{
				ssrTempArgumentTables[i].table = screenBindings.persistent(device, ssrLayoutHandle, "gpu-driven-ssr-temp");
				ssrDenoiseArgumentTables[i] = screenBindings.persistent(device, aoArgumentLayout, "gpu-driven-ssr-denoise");
			}
		}
	}

	void ScreenSpaceFeature::buildPipelines(rhi::Device& device)
	{
#ifdef USE_SLANG
		const auto createComputePipeline = [&](const void* shaderData,
		                                       size_t shaderSize,
		                                       const char* entryPoint,
		                                       rhi::ArgumentLayoutHandle layout,
		                                       uint32_t pushSize,
		                                       uint32_t variant)
		{
			const std::array<rhi::ArgumentLayoutHandle, 1> argumentLayouts{{layout}};
			const std::array<rhi::RootBindingDesc, 1> rootBindings{{
				rhi::RootBindingDesc{
					.slot = kPrimaryRootConstantsSlot,
					.kind = rhi::RootBindingKind::constants,
					.visibility = rhi::ShaderStage::compute,
					.size = pushSize,
					.alignment = 4,
				},
			}};
			const rhi::PipelineBindingSchemaStorage bindingSchema{argumentLayouts, rootBindings};
			const rhi::ComputePipelineDesc desc{
				.shaderStage =
				rhi::ShaderEntry{
					.stage = rhi::ShaderStage::compute,
					.library = loadEmbeddedSpirvLibrary(
						device, static_cast<const uint32_t*>(shaderData),
						shaderSize * sizeof(uint32_t), entryPoint),
					.entryPoint = entryPoint,
					},
					.bindingSchema = bindingSchema.view(),
					.threadgroupSize = {8, 8, 1},
					.specializationVariant = variant,
				};
			return device.createComputePipeline(desc);
		};

		if (targets.selected.gtao)
		{
			gtaoPipelineHandle = createComputePipeline(gtao_slang, std::size(gtao_slang), "kernelGTAO",
			                                             aoArgumentLayout, sizeof(shaderio::AOPushConstants),
			                                             0x6301u);
			aoDenoisePipelineHandle = createComputePipeline(ao_denoise_slang, std::size(ao_denoise_slang),
			                                                  "kernelAODenoise",
			                                                  aoArgumentLayout,
			                                                  sizeof(shaderio::AOPushConstants), 0x6302u);
		}
		if (targets.selected.ssr)
		{
			ssrTracePipelineHandle = createComputePipeline(ssr_trace_slang, std::size(ssr_trace_slang), "kernelSSRTrace",
			                                                 ssrLayoutHandle, sizeof(shaderio::SSRPushConstants),
			                                                 0x6303u);
			ssrDenoisePipelineHandle = createComputePipeline(ssr_denoise_slang, std::size(ssr_denoise_slang),
			                                                   "kernelSSRDenoise",
			                                                   aoArgumentLayout,
			                                                   sizeof(shaderio::SSRPushConstants), 0x6304u);

		}
#else
		(void)device;
#endif
	}

	void ScreenSpaceFeature::shutdown(rhi::Device* device)
	{
		if (device) screenBindings.shutdown(*device);
		ssrTempArgumentTables.clear();
		ssrLayoutHandle = {};
		aoArgumentTables.clear();
		aoDenoiseArgumentTables.clear();
		ssrDenoiseArgumentTables.clear();
		aoArgumentLayout = {};
	}

	void ScreenSpaceFeature::releasePipelines(rhi::Device& device)
	{
		device.destroyPipeline(gtaoPipelineHandle);
		device.destroyPipeline(aoDenoisePipelineHandle);
		device.destroyPipeline(ssrTracePipelineHandle);
		device.destroyPipeline(ssrDenoisePipelineHandle);
		gtaoPipelineHandle = {};
		aoDenoisePipelineHandle = {};
		ssrTracePipelineHandle = {};
		ssrDenoisePipelineHandle = {};
	}

	void ScreenSpaceFeature::createPasses(ScreenSpaceInputs renderer, const RenderFrameTargets& frame,
	                                     const HiZDepthPyramid& pyramid)
	{
		createGtao();
		if (targets.selected.ssr)
			ssrPass = std::make_unique<SSRPass>(SSRPass::Bindings{
				// The pass outlives this input view. Copy its session-backed references.
				.acquireTraceArgumentTable = [this, renderer, &frame, &pyramid](rhi::BufferHandle camera, uint32_t offset)
				{
					return traceTable(renderer, frame, pyramid, camera, offset);
				},
			});
	}

	void ScreenSpaceFeature::createGtao()
	{
		if (targets.selected.gtao) aoPass = std::make_unique<AOPass>();
	}

	void ScreenSpaceFeature::updateGtao(rhi::Device& device, uint32_t frameIndex,
	                                   rhi::TextureViewHandle depth, rhi::TextureViewHandle normals)
	{
		if (frameIndex < aoArgumentTables.size() && frameIndex < aoDenoiseArgumentTables.size()
		    && !targets.aoRawView.isNull() && !targets.aoDenoisedView.isNull())
		{
			const rhi::TextureViewHandle aoRawView = targets.aoRawView;
			const rhi::TextureViewHandle aoDenoisedView = targets.aoDenoisedView;

			// AO trace set: depth + normals sampled, aoRaw storage out.
			const std::array<rhi::ArgumentWrite, 3> aoWrites{
				{
					rhi::ArgumentWrite{
						.binding = 0, .type = rhi::ArgumentType::sampledTexture, .textureView = depth
					},
					rhi::ArgumentWrite{
						// The GBuffer producer transitions this input to ShaderRead.
						.binding = 1, .type = rhi::ArgumentType::sampledTexture, .textureView = normals
					},
					rhi::ArgumentWrite{.binding = 2, .type = rhi::ArgumentType::storageTexture, .textureView = aoRawView},
				}
			};
			device.updateArgumentTable(aoArgumentTables[frameIndex], aoWrites);

			// Denoise set: aoRaw + depth sampled, aoDenoised storage out.
			const std::array<rhi::ArgumentWrite, 3> denoiseWrites{
				{
					rhi::ArgumentWrite{
						.binding = 0, .type = rhi::ArgumentType::sampledTexture, .textureView = aoRawView,
						.accessIntent = rhi::ArgumentAccessIntent::readWrite
					},
					rhi::ArgumentWrite{
						.binding = 1, .type = rhi::ArgumentType::sampledTexture, .textureView = depth
					},
					rhi::ArgumentWrite{
						.binding = 2, .type = rhi::ArgumentType::storageTexture, .textureView = aoDenoisedView
					},
				}
			};
			device.updateArgumentTable(aoDenoiseArgumentTables[frameIndex], denoiseWrites);

		}
	}

	void ScreenSpaceFeature::update(ScreenSpaceInputs renderer, const RenderFrameTargets& frame, uint32_t frameIndex)
	{
		if (!targets.selected.any()) return;
		const auto& source = frame.surface;
		const auto extent = renderer.targets.getSceneExtent();
		if (source.sceneDepthImage.isNull() || source.sceneDepthView.isNull() ||
		    source.gbufferImages[1].isNull() || source.gbufferViews[1].isNull() ||
		    !extent.width || !extent.height || extent.width != source.sceneDepthExtent.width ||
		    extent.height != source.sceneDepthExtent.height || source.sceneDepthFormat == rhi::TextureFormat::undefined ||
		    source.sceneDepthFormat != renderer.targets.getSceneDepthFormat() ||
		    source.sceneDepthImage != renderer.targets.getSceneDepthImage() ||
		    source.sceneDepthView != renderer.targets.getSceneDepthImageView() ||
		    source.gbufferImages[1] != renderer.targets.getSceneGBufferImage(1) ||
		    source.gbufferViews[1] != renderer.targets.getSceneGBufferImageView(1) ||
		    (targets.selected.ssr && (source.gbufferViews[0].isNull() ||
		     source.gbufferViews[0] != renderer.targets.getSceneGBufferImageView(0))) ||
		    frameIndex >= renderer.submission.getFrameResourceCount() ||
		    (targets.selected.gtao && (frameIndex >= aoArgumentTables.size() || frameIndex >= aoDenoiseArgumentTables.size())) ||
		    (targets.selected.ssr && (frameIndex >= ssrTempArgumentTables.size() || frameIndex >= ssrDenoiseArgumentTables.size())))
			throw std::logic_error("Screen inputs do not match the current surface generation or slot");
		#ifdef MGIP_TILE_DEFERRED
        updateGtao(renderer.submission.getRHIDevice(), frameIndex, frame.surface.sceneDepthView, frame.surface.sceneDepthView);
#else
        updateGtao(renderer.submission.getRHIDevice(), frameIndex, frame.surface.sceneDepthView, frame.surface.gbufferViews[1]);
#endif
		// SSR denoise set: ssrRaw + depth sampled, ssrDenoised storage out.  ssrRaw was just
		// written by the trace dispatch via a storage binding and has no graph dependency, so
		// it stays in GENERAL layout -- declare readWrite intent like the AO denoiser's aoRaw.
		if (frameIndex < ssrDenoiseArgumentTables.size()
			&& !targets.ssrRawView.isNull() && !targets.ssrDenoisedView.isNull())
		{
			const std::array<rhi::ArgumentWrite, 3> ssrDenoiseWrites{
				{
					rhi::ArgumentWrite{
						.binding = 0, .type = rhi::ArgumentType::sampledTexture, .textureView = targets.ssrRawView,
						.accessIntent = rhi::ArgumentAccessIntent::readWrite
					},
					rhi::ArgumentWrite{
						.binding = 1, .type = rhi::ArgumentType::sampledTexture, .textureView = frame.surface.sceneDepthView
					},
					rhi::ArgumentWrite{
						.binding = 2, .type = rhi::ArgumentType::storageTexture, .textureView = targets.ssrDenoisedView
					},
				}
			};
			renderer.state.updateArgumentTable(ssrDenoiseArgumentTables[frameIndex], ssrDenoiseWrites.data(),
			                               static_cast<uint32_t>(ssrDenoiseWrites.size()));
		}

	}

	rhi::ArgumentTableHandle ScreenSpaceFeature::traceTable(
		ScreenSpaceInputs renderer, const RenderFrameTargets& frame, const HiZDepthPyramid& pyramid,
		rhi::BufferHandle cameraBuffer, uint32_t cameraOffset)
	{
		if (ssrLayoutHandle.isNull() || cameraBuffer.isNull())
		{
			return rhi::ArgumentTableHandle{};
		}
		// SSR arguments are owned per frame slot: a slot's table is only rewritten after that
		// slot's previous submission retired, so cached handles never alias in-flight GPU reads.
		const uint32_t frameIndex = renderer.state.getCurrentFrameIndexHint();
		if (frameIndex >= ssrTempArgumentTables.size())
		{
			return rhi::ArgumentTableHandle{};
		}
		const rhi::TextureViewHandle historyView = !frame.temporal.sceneColorHistoryReadView.isNull()
			                                           ? frame.temporal.sceneColorHistoryReadView
			                                           : frame.surface.sceneColorHdrView;
		if (historyView.isNull() || frame.surface.sceneDepthView.isNull()
			|| frame.surface.gbufferViews[0].isNull() || frame.surface.gbufferViews[1].isNull()
			|| targets.ssrRawView.isNull())
		{
			return rhi::ArgumentTableHandle{};
		}

		std::array<rhi::ArgumentWrite, 6u + static_cast<size_t>(shaderio::LDepthPyramidMaxMips)> writes{
			{
				rhi::ArgumentWrite{.binding = 0, .type = rhi::ArgumentType::sampledTexture, .textureView = historyView},
				rhi::ArgumentWrite{
					.binding = 1, .type = rhi::ArgumentType::sampledTexture, .textureView = frame.surface.sceneDepthView
				},
				rhi::ArgumentWrite{
					.binding = 2, .type = rhi::ArgumentType::sampledTexture, .textureView = frame.surface.gbufferViews[1]
				},
				rhi::ArgumentWrite{
					.binding = 3, .type = rhi::ArgumentType::sampledTexture, .textureView = frame.surface.gbufferViews[0]
				},
				rhi::ArgumentWrite{
					.binding = 4, .type = rhi::ArgumentType::storageTexture, .textureView = targets.ssrRawView
				},
				rhi::ArgumentWrite{
					.binding = 5, .type = rhi::ArgumentType::uniformBuffer, .buffer = cameraBuffer,
					.offset = cameraOffset, .size = sizeof(shaderio::CameraUniforms)
				},
			}
		};
		// Hi-Z pyramid mip array (binding 6) for the experimental Hi-Z SSR march.  The
		// pyramid image is storage-written by the depth-pyramid pass and stays in GENERAL
		// layout, so declare readWrite intent exactly like the GPU-culling binding.  When
		// the pyramid is not (yet) valid, pad every slot with the scene depth view so the
		// temporary table is still complete -- the shader's Hi-Z path is compile-time
		// disabled by default and never reads the dummy.
		const rhi::TextureViewHandle* pyramidMipViews = pyramid.getMipViewsData();
		const uint32_t pyramidMipCount = pyramid.getMipCount();
		const bool pyramidUsable = pyramid.isValid() && pyramidMipViews != nullptr && pyramidMipCount > 0;
		for (uint32_t i = 0; i < static_cast<uint32_t>(shaderio::LDepthPyramidMaxMips); ++i)
		{
			writes[6u + i] = rhi::ArgumentWrite{
				.binding = 6,
				.arrayElement = i,
				.type = rhi::ArgumentType::sampledTexture,
				.textureView = pyramidUsable
					               ? pyramidMipViews[std::min(i, pyramidMipCount - 1u)]
					               : frame.surface.sceneDepthView,
				.accessIntent = rhi::ArgumentAccessIntent::readWrite,
			};
		}
		// Reuse this frame slot's SSR table when every binding source is unchanged. The handle is
		// persistent-per-slot and therefore must NOT be registered in transientArgumentTables:
		// FrameSubmission destroys every transient table at the start of each frame, which would
		// invalidate a cached handle. A slot's table is only rewritten after that slot's previous
		// submission retired, so the GPU can no longer be reading the arguments being replaced.
		SsrTempArgumentTable& cache = ssrTempArgumentTables[frameIndex];
		bool samePyramid = true;
		for (size_t i = 0; i < cache.pyramid.size(); ++i)
			samePyramid &= cache.pyramid[i] == writes[6 + i].textureView;
		const bool sameSignature = samePyramid &&
			!cache.table.isNull()
			&& cache.historyView == historyView
			&& cache.depthView == frame.surface.sceneDepthView
			&& cache.gbufferView0 == frame.surface.gbufferViews[0]
			&& cache.gbufferView1 == frame.surface.gbufferViews[1]
			&& cache.rawView == targets.ssrRawView
			&& cache.cameraBuffer == cameraBuffer
			&& cache.cameraOffset == cameraOffset;
		if (sameSignature)
		{
			return cache.table;
		}

		if (cache.table.isNull()) throw std::logic_error("SSR trace table was not initialized");
		renderer.state.updateArgumentTable(cache.table, writes.data(), static_cast<uint32_t>(writes.size()));
		for (size_t i = 0; i < cache.pyramid.size(); ++i) cache.pyramid[i] = writes[6 + i].textureView;
		cache.historyView = historyView;
		cache.depthView = frame.surface.sceneDepthView;
		cache.gbufferView0 = frame.surface.gbufferViews[0];
		cache.gbufferView1 = frame.surface.gbufferViews[1];
		cache.rawView = targets.ssrRawView;
		cache.cameraBuffer = cameraBuffer;
		cache.cameraOffset = cameraOffset;
		return cache.table;
	}

	void ScreenSpaceFeature::bindOutputs(PassExecutor& graph) const
	{
		// The AO/SSR denoised images are written by their compute passes (leaving them in General)
		// and then sampled through the lighting texture array. Registering them here is what lets
		// PassExecutor emit the General -> ShaderRead transition the array binding requires.
		if (!targets.aoDenoisedImage.isNull())
		{
			graph.bindTexture({
				.handle = kPassAODenoisedHandle,
				.rhiTexture = targets.aoDenoisedImage,
				.aspect = rhi::TextureAspect::color,
				.initialState = rhi::ResourceState::Undefined,
				.isSwapchain = false,
			});
		}
		if (!targets.ssrRawImage.isNull())
		{
			graph.bindTexture({
				.handle = kPassSSRRawHandle,
				.rhiTexture = targets.ssrRawImage,
				.aspect = rhi::TextureAspect::color,
				.initialState = rhi::ResourceState::Undefined,
				.isSwapchain = false,
			});
		}
		if (!targets.ssrDenoisedImage.isNull())
		{
			graph.bindTexture({
				.handle = kPassSSRDenoisedHandle,
				.rhiTexture = targets.ssrDenoisedImage,
				.aspect = rhi::TextureAspect::color,
				.initialState = rhi::ResourceState::Undefined,
				.isSwapchain = false,
			});
		}
	}
}
