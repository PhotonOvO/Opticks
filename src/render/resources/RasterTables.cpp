#include "../frame/FrameSubmission.h"
#include "../frame/FrameBufferWrites.h"
#include "../gpu_scene/SceneAssetResources.h"
#include "../../core/ProfilerMarkers.h"
#include <algorithm>
namespace demo {
using namespace frame_detail;
	RasterPipelineInputs RasterTables::prepareRasterBindings()
	{
		ASSERT(!m_frames.m_perFrame.frameUserData.empty(), "Raster bindings require frame slots");
		// Set 1: Camera uniform buffer layout (dynamic)
		std::vector<rhi::ArgumentBinding> cameraLayoutEntries{
			makeArgumentBinding(shaderio::LBindCamera, rhi::BindlessResourceType::uniformBufferDynamic, 1,
			                    rhi::ResourceVisibility::allGraphics),
			makeArgumentBinding(shaderio::LBindLighting, rhi::BindlessResourceType::uniformBuffer, 1,
			                    rhi::ResourceVisibility::fragment),
			makeArgumentBinding(shaderio::LBindLightCulling, rhi::BindlessResourceType::uniformBuffer, 1,
			                    rhi::ResourceVisibility::compute),
			makeArgumentBinding(shaderio::LBindPostProcess, rhi::BindlessResourceType::uniformBufferDynamic, 1,
			                    rhi::ResourceVisibility::fragment),
		};

		#ifdef MGIP_GPU_SKINNING
        cameraLayoutEntries.push_back(makeArgumentBinding(shaderio::LBindSkinning,
            rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::vertex));
#endif
        // One shared camera ArgumentLayout, a per-frame ArgumentTable. Dynamic-ness of the
		// camera/post-process UBOs comes from the layout (dynamicBindings), so the writes use
		// the plain uniformBuffer type and updateArgumentTable emits the *_DYNAMIC descriptor.
		const rhi::ArgumentLayoutHandle cameraLayout = m_frames.m_rasterBindings.layout(m_runtime.device(),
			cameraLayoutEntries, "gbuffer-camera");
		const std::array<rhi::ArgumentBinding, 1> geometryCameraLayoutEntries{{
			makeArgumentBinding(shaderio::LBindCamera,
			                    rhi::BindlessResourceType::uniformBufferDynamic, 1,
			                    rhi::ResourceVisibility::allGraphics),
		}};
		const rhi::ArgumentLayoutHandle geometryCameraLayout =
			m_state.m_backend == rhi::BackendType::metal
				? m_frames.m_rasterBindings.layout(m_runtime.device(),
					geometryCameraLayoutEntries, "metal-geometry-camera")
				: cameraLayout;
		for (uint32_t i = 0; i < m_frames.m_perFrame.frameUserData.size(); ++i)
		{
			PerFrameResources::FrameUserData& fud = m_frames.m_perFrame.frameUserData[i];
			const auto cameraTable = m_frames.m_rasterBindings.persistent(m_runtime.device(), cameraLayout, "gbuffer-camera");
			fud.cameraArgumentTable = cameraTable;

			const rhi::ArgumentWrite cameraWrites[]{
#ifdef MGIP_GPU_SKINNING
                    rhi::ArgumentWrite{
                        .binding = shaderio::LBindSkinning, .type = rhi::ArgumentType::storageBuffer,
                        .buffer = fud.skinningBuffer, .offset = 0, .size = sizeof(shaderio::SkinningUniforms)
                    },
#endif
                    rhi::ArgumentWrite{
                        .binding = shaderio::LBindCamera, .type = rhi::ArgumentType::uniformBuffer,
						.buffer = fud.transientBufferRHI, .offset = 0, .size = sizeof(shaderio::CameraUniforms)
					},
					rhi::ArgumentWrite{
						.binding = shaderio::LBindLighting, .type = rhi::ArgumentType::uniformBuffer,
						.buffer = fud.lightingBufferRHI, .offset = 0, .size = sizeof(shaderio::LightingUniforms)
					},
					rhi::ArgumentWrite{
						.binding = shaderio::LBindLightCulling, .type = rhi::ArgumentType::uniformBuffer,
						.buffer = fud.lightCullingBufferRHI, .offset = 0,
						.size = sizeof(shaderio::LightCullingUniforms)
					},
					rhi::ArgumentWrite{
						.binding = shaderio::LBindPostProcess, .type = rhi::ArgumentType::uniformBuffer,
						.buffer = fud.transientBufferRHI, .offset = 0, .size = sizeof(shaderio::PostProcessUniforms)
					},
			};
			m_runtime.device().updateArgumentTable(cameraTable, cameraWrites);
		}

		// Set 2: Draw uniform buffer (dynamic). One shared ArgumentLayout, per-frame table.
		std::vector<rhi::ArgumentBinding> drawLayoutEntries{
			makeArgumentBinding(shaderio::LBindDrawModel, rhi::BindlessResourceType::uniformBufferDynamic, 1,
			                    rhi::ResourceVisibility::vertex | rhi::ResourceVisibility::fragment),
		};
		if (m_state.m_backend == rhi::BackendType::metal)
		{
			drawLayoutEntries.push_back(makeArgumentBinding(
				shaderio::LBindDrawModelMdi, rhi::BindlessResourceType::storageBuffer, 1,
				rhi::ResourceVisibility::vertex | rhi::ResourceVisibility::fragment));
		}
		const rhi::ArgumentLayoutHandle drawLayout = m_frames.m_rasterBindings.layout(m_runtime.device(),
			drawLayoutEntries, "gbuffer-draw");
		for (uint32_t i = 0; i < m_frames.m_perFrame.frameUserData.size(); ++i)
		{
			PerFrameResources::FrameUserData& fud = m_frames.m_perFrame.frameUserData[i];
			const auto drawTable = m_frames.m_rasterBindings.persistent(m_runtime.device(), drawLayout, "gbuffer-draw");
			fud.drawArgumentTable = drawTable;
			const std::array<rhi::ArgumentWrite, 2> drawWrites{{
				rhi::ArgumentWrite{
					.binding = shaderio::LBindDrawModel, .type = rhi::ArgumentType::uniformBuffer,
					.buffer = fud.transientBufferRHI, .offset = 0,
					.size = sizeof(shaderio::DrawUniforms)
				},
				rhi::ArgumentWrite{
					.binding = shaderio::LBindDrawModelMdi, .type = rhi::ArgumentType::storageBuffer,
					.buffer = fud.transientBufferRHI, .offset = 0,
					.size = sizeof(shaderio::DrawUniforms)
				},
			}};
			const uint32_t drawWriteCount = m_state.m_backend == rhi::BackendType::metal ? 2u : 1u;
			m_runtime.device().updateArgumentTable(
				drawTable, rhi::ArgumentWriteBatch{drawWrites.data(), drawWriteCount});
		}

		// MDI draw-data: one shared storage-buffer ArgumentLayout for the three per-frame MDI
		// variants and all CSM cascades. Descriptor sets are written lazily by the
		// ensure*MdiDrawDataBuffer / updateShadowCullingDrawDataArgumentTable paths.
		std::vector<rhi::ArgumentBinding> shadowMdiDrawLayoutEntries;
		if (m_state.m_backend == rhi::BackendType::metal)
		{
			// Slang assigns draw and drawData to Metal buffer indices 1 and 2 for this
			// shader module. Keep the unused draw binding in MDI pipelines so drawData
			// retains the module ABI; the table below supplies a harmless dummy address.
			shadowMdiDrawLayoutEntries.push_back(makeArgumentBinding(
				shaderio::LBindDrawModel, rhi::BindlessResourceType::uniformBufferDynamic, 1,
				rhi::ResourceVisibility::vertex | rhi::ResourceVisibility::fragment));
		}
		shadowMdiDrawLayoutEntries.push_back(makeArgumentBinding(
			shaderio::LBindDrawModelMdi, rhi::BindlessResourceType::storageBuffer, 1,
			rhi::ResourceVisibility::vertex | rhi::ResourceVisibility::fragment));
#ifdef MGIP_OPAQUE_INSTANCING
		shadowMdiDrawLayoutEntries.push_back(makeArgumentBinding(
			shaderio::LBindOpaqueInstances, rhi::BindlessResourceType::storageBuffer, 1,
			rhi::ResourceVisibility::vertex));
#endif
		const rhi::ArgumentLayoutHandle mdiDrawLayout = m_frames.m_rasterBindings.layout(m_runtime.device(),
			shadowMdiDrawLayoutEntries, "mdi-draw");
		const auto makeMdiTable = [&](const char* name, rhi::BufferHandle dummyBuffer)
		{
			const rhi::ArgumentTableHandle table = m_frames.m_rasterBindings.persistent(m_runtime.device(), mdiDrawLayout, name);
			if (m_state.m_backend == rhi::BackendType::metal)
			{
				const std::array<rhi::ArgumentWrite, 2> dummyWrites{{
					rhi::ArgumentWrite{
						.binding = shaderio::LBindDrawModel,
						.type = rhi::ArgumentType::uniformBuffer,
						.buffer = dummyBuffer,
						.size = sizeof(shaderio::DrawUniforms),
					},
					rhi::ArgumentWrite{
						.binding = shaderio::LBindDrawModelMdi,
						.type = rhi::ArgumentType::storageBuffer,
						.buffer = dummyBuffer,
						.size = sizeof(shaderio::DrawUniforms),
					},
				}};
				m_runtime.device().updateArgumentTable(table, dummyWrites);
			}
			return table;
		};
		for (uint32_t i = 0; i < m_frames.m_perFrame.frameUserData.size(); ++i)
		{
			PerFrameResources::FrameUserData& fud = m_frames.m_perFrame.frameUserData[i];
			fud.mdiDrawArgumentTable = makeMdiTable("mdi-draw", fud.transientBufferRHI);
			fud.gbufferMdiDrawArgumentTable = makeMdiTable("gbuffer-mdi-draw", fud.transientBufferRHI);
			fud.depthMdiDrawArgumentTable = makeMdiTable("depth-mdi-draw", fud.transientBufferRHI);
			for (uint32_t cascadeIndex = 0; cascadeIndex < shaderio::LCascadeCount; ++cascadeIndex)
			{
				fud.csmShadowMdiDrawArgumentTables[cascadeIndex] =
					makeMdiTable("csm-shadow-mdi-draw", fud.transientBufferRHI);
			}

			m_peerVisibility.updateMdiDrawDataArgumentTable(i);
			m_peerVisibility.updateGBufferMdiDrawDataArgumentTable(i);
			m_peerVisibility.updateDepthMdiDrawDataArgumentTable(i);
			m_peerVisibility.updateShadowCullingDrawDataArgumentTable(i);
		}


		const auto& targets = m_peerTargets.m_swapchainDependent.sceneTargets;
		auto& device = m_runtime.device();
		const auto material = device.getArgumentTableLayout(m_peerAssets.m_sceneAssets->defaultTable());
		ASSERT(material.isValid(), "Raster pipelines require material bindings");
		return {
			.backend = m_state.m_backend,
			.materialSlotCount = kDemoMaterialSlotCount,
			.material = material,
			.scene = m_state.m_backend == rhi::BackendType::d3d12 ? rhi::ArgumentLayoutHandle{}
				: device.getArgumentTableLayout(m_frames.m_perFrame.frameUserData.front().sceneArgumentTable),
			.camera = cameraLayout,
			.geometryCamera = geometryCameraLayout,
			.draw = drawLayout,
			.mdiDraw = mdiDrawLayout,
			.colorFormats = {targets.getColorFormat(0), targets.getColorFormat(1), targets.getColorFormat(2)},
			.depth = targets.depthFormat,
			.shadow = m_peerLighting.m_shadowLightingSnapshot.shadowFormat,
			.output = m_peerTargets.m_swapchainDependent.swapchainImageFormat,
			.hdr = targets.sceneColorHdrFormat,
		};
	}

	// createDescriptorPool() removed (D-05, plan 04-04): backend descriptor pool was only used for
	// create/destroy — no direct vkAllocateDescriptorSets consumer. Descriptor set allocation
	// now goes through VulkanDevice::m_argumentPool (ArgumentTable backend lazy-created pool).

	void RasterTables::createGraphicsArgumentTables()
	{
		m_peerAssets.m_sceneAssets->ensureMaterialTables();

		// Create per-frame scene bind groups - must be called after frame submission resources have been created
		{
			std::vector<rhi::ArgumentBinding> layoutEntries{
				makeArgumentBinding(kSceneBindlessInfoIndex, rhi::BindlessResourceType::uniformBuffer, 1,
				                    rhi::ResourceVisibility::allGraphics)
			};

			const rhi::ArgumentLayoutHandle sceneLayout = m_frames.m_rasterBindings.layout(m_runtime.device(),
				layoutEntries, "scene-dynamic-bind-group");
			for (uint32_t i = 0; i < m_frames.m_perFrame.frameUserData.size(); ++i)
			{
				m_frames.m_perFrame.frameUserData[i].sceneArgumentTable = m_frames.m_rasterBindings.persistent(m_runtime.device(), sceneLayout, "scene-dynamic-bind-group");
			}
		}
	}

	void RasterTables::updateGraphicsArgumentTables()
	{
		m_peerAssets.m_sceneAssets->initializeBindings();

		for (auto& frameUserData : m_frames.m_perFrame.frameUserData)
		{
			const rhi::ArgumentWrite sceneWrite{
				.binding = kSceneBindlessInfoIndex,
				.type = rhi::ArgumentType::uniformBuffer,
				.buffer = frameUserData.transientBufferRHI,
				.offset = 0,
				.size = sizeof(shaderio::SceneInfo),
			};
			m_state.updateArgumentTable(frameUserData.sceneArgumentTable, &sceneWrite, 1);
		}
	}

	void SceneTransfers::syncMaterialArgumentTable(const FrameContext& frame)
	{
		const uint32_t frameIndex = frame.frameIndex;
		auto& assets = *m_sceneAssets;
		if (!assets.needsUpdate(frameIndex))
			return;

		const auto writes = assets.buildWrites();
		if (!writes.empty())
		{
			m_state.updateArgumentTable(assets.table(frameIndex), writes.data(),
			                    static_cast<uint32_t>(writes.size()));
		}

		assets.markUpdated(frameIndex);
	}

	rhi::ArgumentTableHandle RasterTables::createTemporaryArgumentTable(rhi::ArgumentLayoutHandle layoutHandle,
	                                                                    const rhi::ArgumentWrite* writes,
	                                                                    uint32_t writeCount,
	                                                                    ArgumentSlot slot,
	                                                                    const char* debugName)
	{
		ASSERT(!layoutHandle.isNull(), "createTemporaryArgumentTable requires a valid argument layout handle");
		const uint32_t index = m_state.getCurrentFrameIndexHint();
		if (index >= m_frames.m_perFrame.frameUserData.size() || !isStableArgumentSlot(slot))
			throw std::logic_error("Temporary argument table requires an active frame slot and valid binding");
		auto& owner = m_frames.m_perFrame.frameUserData[index].temporaryBindings;
		const auto table = owner.adopt(m_runtime.device().createArgumentTable({
			.layout = layoutHandle, .lifetime = rhi::ArgumentTableLifetime::frameLocal, .debugName = debugName}));
		if (writeCount > 0 && !table.isNull())
			m_runtime.device().updateArgumentTable(table, rhi::ArgumentWriteBatch{writes, writeCount});
		return table;
	}

	void RasterDeviceState::updateArgumentTable(rhi::ArgumentTableHandle handle,
	                                       const rhi::ArgumentWrite* writes,
	                                       uint32_t writeCount) const
	{
		if (writeCount == 0 || writes == nullptr || handle.isNull())
		{
			return;
		}
		m_runtime.device().updateArgumentTable(handle, rhi::ArgumentWriteBatch{writes, writeCount});
	}

	void RasterTables::destroyArgumentTablesAndLayouts()
	{
		for (auto& frame : m_frames.m_perFrame.frameUserData)
			frame.temporaryBindings.shutdown(m_runtime.device());
		m_frames.m_cullingBindings.shutdown(m_runtime.device());
		m_frames.m_rasterBindings.shutdown(m_runtime.device());
		m_peerAssets.m_sceneAssets->resetBindings();
		for (auto& frameUserData : m_frames.m_perFrame.frameUserData)
		{
			frameUserData.sceneArgumentTable = rhi::ArgumentTableHandle{};
			frameUserData.cameraArgumentTable = rhi::ArgumentTableHandle{};
			frameUserData.drawArgumentTable = rhi::ArgumentTableHandle{};
			frameUserData.mdiDrawArgumentTable = rhi::ArgumentTableHandle{};
			frameUserData.gbufferMdiDrawArgumentTable = rhi::ArgumentTableHandle{};
			frameUserData.depthMdiDrawArgumentTable = rhi::ArgumentTableHandle{};
			frameUserData.csmShadowMdiDrawArgumentTables.fill(rhi::ArgumentTableHandle{});
		}
	}

	// Texture-view lifetime now lives on rhi::Device (VulkanDevice). These remain as thin
	// forwards so existing FrameSubmission-based callers (CSM, swapchain) keep working.
	rhi::TextureViewHandle RasterTables::createTextureView(const rhi::TextureViewCreateDesc& desc)
	{
		return m_runtime.device().createTextureView(desc);
	}

	void RasterTables::destroyTextureView(rhi::TextureViewHandle handle)
	{
		m_runtime.device().destroyTextureView(handle);
	}


}
