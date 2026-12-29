#include "ReferenceResources.h"
#include "../frame/FrameSubmission.h"
#include "../features/Reconstruction/ReconstructionFeature.h"
#include "../resources/ArgumentTables.h"
#include "../resources/EmbeddedShaderLibrary.h"
#include "../gpu_scene/GPUGeometryMaterialDB.h"
#include "../../core/logger.h"
#include "_autogen/pt_debug_quad.slang.h"
#if DEMO_FRONTIER_DXIL_PT
#include "_autogen/shader.frontier_pt.slang.h"
#elif defined(DEMO_HAS_INTRO_REFERENCE_KERNEL) && DEMO_HAS_INTRO_REFERENCE_KERNEL
#include "_autogen/intro_reference_pt.metallib.h"
#endif
namespace demo
{
	void ReferenceResources::shutdownIntroReferenceResources()
	{
		if (!m_renderer.hasRHIDevice()) return;
		auto& device = m_renderer.getRHIDevice();
		if (!m_introReferencePipeline.isNull()) device.destroyPipeline(m_introReferencePipeline);
		m_introReferencePipeline = {};
		for (auto* tables : {m_introRefSrvTables, m_introRefUavTables, m_introRefSamplerTables})
		{
			for (size_t i = 0; i < std::size(m_introRefSrvTables); ++i)
			{
				if (!tables[i].isNull()) device.destroyArgumentTable(tables[i]);
				tables[i] = {};
			}
		}
		for (auto* layout : {&m_introRefSrvLayout, &m_introRefUavLayout, &m_introRefSamplerLayout})
		{
			if (!layout->isNull()) device.destroyArgumentLayout(*layout);
			*layout = {};
		}
		m_introReferenceTarget.release(device);
		m_primaryHitTarget.release(device);
		m_reconstructionFeature.history.frame.initializedPrimaryHitImage = {};
		m_reconstructionFeature.history.frame.initializedReferenceImage = {};
		m_introReferenceReady = false;
		m_reconstructionFeature.history.frame.reference.accumulatedSamples = 0;
		m_reconstructionFeature.history.frame.reference.restartedThisFrame = true;
	}

	bool ReferenceResources::initIntroReferenceResources()
	{
#if !DEMO_FRONTIER_DXIL_PT && !DEMO_HAS_INTRO_REFERENCE_KERNEL
		return false;
#else
		rhi::Device& device = m_renderer.getRHIDevice();

		// Binding order is fixed by the shader (see shaders/intro/intro_reference_pt.slang): the MSC
		// root-signature ABI uses one table per resource kind, each enumerated 0..N-1 in its own space.
		const std::array<rhi::ArgumentBinding, 11> srvBindings{{
			{0,  rhi::ArgumentType::accelerationStructure, rhi::ShaderStage::compute, 1},
			{1,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			{2,  rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute, 1},
			{3,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			{4,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			{5,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			{6,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			// T008/FR-003: the reference tracer samples the same local analytic light list as the
			// real-time kernels, otherwise a multi-light scene cannot be compared like for like.
			{7,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			{8,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			// P0-2: emissive instances for area-light next-event estimation.
			{9,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
			{16, rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute,
			 GPUGeometryMaterialDB::kMaxBindlessMaterialTextures, true},
		}};
		const std::array<rhi::ArgumentBinding, 2> uavBindings{{
            {0, rhi::ArgumentType::storageTexture, rhi::ShaderStage::compute, 1},
            {1, rhi::ArgumentType::storageBuffer, rhi::ShaderStage::compute, 1},
		}};
		const std::array<rhi::ArgumentBinding, 2> smpBindings{{
			{0, rhi::ArgumentType::sampler, rhi::ShaderStage::compute, 1},
			{1, rhi::ArgumentType::sampler, rhi::ShaderStage::compute, 1},
		}};

		m_introRefSrvLayout = device.createArgumentLayout({.bindings = srvBindings, .debugName = "IntroRef.SRV"});
		m_introRefUavLayout = device.createArgumentLayout({.bindings = uavBindings, .debugName = "IntroRef.UAV"});
		m_introRefSamplerLayout =
			device.createArgumentLayout({.bindings = smpBindings, .debugName = "IntroRef.SMP"});
		if (m_introRefSrvLayout.isNull() || m_introRefUavLayout.isNull()
		    || m_introRefSamplerLayout.isNull())
		{
			return false;
		}

		for (uint32_t f = 0; f < 3u; ++f)
		{
			m_introRefSrvTables[f] = createOwnedTable(m_renderer.getRHIDevice(), m_introRefSrvLayout, "intro-ref-srv");
			m_introRefUavTables[f] = createOwnedTable(m_renderer.getRHIDevice(), m_introRefUavLayout, "intro-ref-uav");
			m_introRefSamplerTables[f] =
				createOwnedTable(m_renderer.getRHIDevice(), m_introRefSamplerLayout, "intro-ref-smp");
			if (m_introRefSrvTables[f].isNull() || m_introRefUavTables[f].isNull()
			    || m_introRefSamplerTables[f].isNull())
			{
				return false;
			}
		}

		const std::array<rhi::ArgumentLayoutHandle, 3> layouts{{
			m_introRefSrvLayout, m_introRefUavLayout, m_introRefSamplerLayout,
		}};
#if DEMO_FRONTIER_DXIL_PT
		const rhi::RootBindingDesc constants{kPrimaryRootConstantsSlot, rhi::RootBindingKind::constants,
			rhi::ShaderStage::compute, sizeof(IntroReferenceConstants), 4u};
		const rhi::PipelineBindingSchemaStorage schema{layouts, std::span{&constants, 1}};
#else
		const rhi::PipelineBindingSchemaStorage schema{layouts, std::span<const rhi::RootBindingDesc>{}};
#endif

		const rhi::ShaderLibraryHandle library = device.createShaderLibrary(rhi::ShaderLibraryDesc{
#if DEMO_FRONTIER_DXIL_PT
			.format = rhi::ShaderIRFormat::spirv,
			.data = std::as_bytes(std::span{shader_frontier_pt_slang}),
#else
			.format = rhi::ShaderIRFormat::metalLibrary,
			.data = std::as_bytes(std::span{intro_reference_pt_metallib,
			                                std::size(intro_reference_pt_metallib)}),
#endif
			.debugName = "IntroRef.PathTrace",
		});
		if (library.isNull())
		{
			return false;
		}

		m_introReferencePipeline = device.createComputePipeline(rhi::ComputePipelineDesc{
			.shaderStage = {.stage = rhi::ShaderStage::compute, .library = library,
			                .entryPoint = "CS_ReferencePathTrace"},
			.bindingSchema = schema.view(),
			.threadgroupSize = {8, 8, 1},
			.specializationVariant = 0x7021u,
#if !DEMO_FRONTIER_DXIL_PT
			.bindingABI = rhi::ComputeBindingABI::mscRootSignature,
#endif
		});
		device.destroyShaderLibrary(library);
		if (m_introReferencePipeline.isNull())
		{
			return false;
		}
		LOGI("[IntroRef] reference path trace ready (8x8 threadgroups)");
		return true;
#endif
	}

	bool ReferenceResources::initPTDebugQuadResources()
	{
		if (m_ptDebugQuadReady)
		{
			return true;
		}
#ifdef USE_SLANG
		if (!m_renderer.hasRHIDevice())
		{
			return false;
		}
		rhi::Device& device = m_renderer.getRHIDevice();

		const std::array<rhi::ArgumentBinding, 20> bindings{{
			{0,  rhi::ArgumentType::storageTexture, rhi::ShaderStage::compute, 1},
			{1,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{2,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{3,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{4,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{5,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{6,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{7,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{8,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{9,  rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{10, rhi::ArgumentType::storageBuffer,  rhi::ShaderStage::compute, 1},
			{11, rhi::ArgumentType::storageBuffer,  rhi::ShaderStage::compute, 1},
			{12, rhi::ArgumentType::uniformBuffer,  rhi::ShaderStage::compute, 1},
			{13, rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{14, rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{15, rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			{16, rhi::ArgumentType::sampledTexture, rhi::ShaderStage::compute, 1},
			// 18/19: local analytic light lists for DebugView modes 21..23 (T008/FR-003).
			{18, rhi::ArgumentType::storageBuffer,  rhi::ShaderStage::compute, 1},
			{19, rhi::ArgumentType::storageBuffer,  rhi::ShaderStage::compute, 1},
			{20, rhi::ArgumentType::storageBuffer,  rhi::ShaderStage::compute, 1},
		}};
		m_ptDebugQuadLayout = device.createArgumentLayout({
			.bindings = bindings,
			.debugName = "PTDebugQuad.Layout",
		});
		if (m_ptDebugQuadLayout.isNull())
		{
			shutdownPTDebugQuadResources();
			return false;
		}

		for (uint32_t f = 0u; f < 3u; ++f)
		{
			m_ptDebugQuadTables[f] = createOwnedTable(m_renderer.getRHIDevice(), m_ptDebugQuadLayout, "pt-debug-quad");
			if (m_ptDebugQuadTables[f].isNull())
			{
				shutdownPTDebugQuadResources();
				return false;
			}
		}

		const std::array<rhi::ArgumentLayoutHandle, 1> layouts{{m_ptDebugQuadLayout}};
		const std::array<rhi::RootBindingDesc, 1> roots{{
			rhi::RootBindingDesc{
				.slot = kPrimaryRootConstantsSlot,
				.kind = rhi::RootBindingKind::constants,
				.visibility = rhi::ShaderStage::compute,
				.size = sizeof(glm::vec4) * 6u,
				.alignment = 4u,
			},
		}};
		const rhi::PipelineBindingSchemaStorage schema{layouts, roots};
		m_ptDebugQuadPipeline = device.createComputePipeline(rhi::ComputePipelineDesc{
			.shaderStage = rhi::ShaderEntry{
				.stage = rhi::ShaderStage::compute,
				.library = loadEmbeddedSpirvLibrary(
					device, pt_debug_quad_slang,
					std::size(pt_debug_quad_slang) * sizeof(uint32_t), "CS_PTDebugQuad"),
				.entryPoint = "CS_PTDebugQuad",
			},
			.bindingSchema = schema.view(),
			.threadgroupSize = {8u, 8u, 1u},
			.specializationVariant = 0x7022u,
		});
		if (m_ptDebugQuadPipeline.isNull())
		{
			shutdownPTDebugQuadResources();
			return false;
		}

		m_ptDebugQuadReady = true;
		return true;
#else
		return false;
#endif
	}

	void ReferenceResources::destroyPTDebugQuadTarget()
	{
		m_ptDebugQuadLayoutInitialized = false;
		m_ptDebugQuadExtent = {};
		if (m_ptDebugQuadTextureId != 0u)
		{
			overlay.unregisterDebugTexture(m_ptDebugQuadTextureId);
			m_ptDebugQuadTextureId = 0u;
		}
		if (!m_renderer.hasRHIDevice())
		{
			m_ptDebugQuadView = {};
			m_ptDebugQuadImage = {};
			return;
		}
		rhi::Device& device = m_renderer.getRHIDevice();
		if (!m_ptDebugQuadView.isNull())
		{
			device.destroyTextureView(m_ptDebugQuadView);
			m_ptDebugQuadView = {};
		}
		if (!m_ptDebugQuadImage.isNull())
		{
			device.destroyTexture(m_ptDebugQuadImage);
			m_ptDebugQuadImage = {};
		}
	}

	bool ReferenceResources::ensurePTDebugQuadTarget(rhi::Extent2D targetExtent, const std::function<void()>& drain)
	{
		if (!m_renderer.hasRHIDevice() || targetExtent.width < 2u || targetExtent.height < 2u)
		{
			return false;
		}
		// Match actual display extent (even dimensions so all 4 quadrants are exact half-resolution
		// with the exact same aspect ratio as the rendered viewport).
		const rhi::Extent2D desired{
			std::max(2u, targetExtent.width & ~1u),
			std::max(2u, targetExtent.height & ~1u),
		};
		if (!m_ptDebugQuadImage.isNull() && !m_ptDebugQuadView.isNull()
		    && m_ptDebugQuadTextureId != 0u
		    && m_ptDebugQuadExtent.width == desired.width
		    && m_ptDebugQuadExtent.height == desired.height)
		{
			return true;
		}

		if (!m_ptDebugQuadImage.isNull())
		{
			drain();
			destroyPTDebugQuadTarget();
		}

		rhi::Device& device = m_renderer.getRHIDevice();
		m_ptDebugQuadImage = device.createTexture(rhi::TextureDesc{
			.dimension = rhi::TextureDimension::e2D,
			.format = rhi::TextureFormat::rgba8Unorm,
			.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::storage
				| rhi::TextureUsageFlags::transferDst,
			.extent = {desired.width, desired.height, 1u},
			.mipLevels = 1u,
			.arrayLayers = 1u,
			.debugName = "PTDebugQuadAtlas",
		});
		if (m_ptDebugQuadImage.isNull())
		{
			return false;
		}
		m_ptDebugQuadView = device.createTextureView(rhi::TextureViewCreateDesc{
			.image = m_ptDebugQuadImage,
			.format = rhi::TextureFormat::rgba8Unorm,
			.viewType = rhi::ImageViewType::e2D,
			.aspect = rhi::TextureAspect::color,
			.levelCount = 1u,
			.layerCount = 1u,
			.debugName = "PTDebugQuadAtlasView",
		});
		if (m_ptDebugQuadView.isNull())
		{
			destroyPTDebugQuadTarget();
			return false;
		}

		m_ptDebugQuadTextureId = overlay.registerDebugTexture(m_ptDebugQuadView);
		m_ptDebugQuadExtent = desired;
		m_ptDebugQuadLayoutInitialized = false;
		return m_ptDebugQuadTextureId != 0u;
	}

	void ReferenceResources::shutdownPTDebugQuadResources()
	{
		m_ptDebugQuadReady = false;
		destroyPTDebugQuadTarget();
		if (!m_renderer.hasRHIDevice())
		{
			m_ptDebugQuadPipeline = {};
			m_ptDebugQuadTables.fill({});
			m_ptDebugQuadLayout = {};
			return;
		}
		rhi::Device& device = m_renderer.getRHIDevice();
		if (!m_ptDebugQuadPipeline.isNull())
		{
			device.destroyPipeline(m_ptDebugQuadPipeline);
			m_ptDebugQuadPipeline = {};
		}
		for (auto& t : m_ptDebugQuadTables)
		{
			if (!t.isNull())
			{
				m_renderer.getRHIDevice().destroyArgumentTable(t);
				t = {};
			}
		}
		if (!m_ptDebugQuadLayout.isNull())
		{
			device.destroyArgumentLayout(m_ptDebugQuadLayout);
			m_ptDebugQuadLayout = {};
		}
	}
}
