#include "HybridRTFeature.h"
#include "../../resources/ArgumentTables.h"
#include "../../resources/EmbeddedShaderLibrary.h"
#include "../../gpu_scene/GPUGeometryMaterialDB.h"
#include <stdexcept>
#if DEMO_HAS_RTGI_KERNEL
#include "_autogen/rtgi_trace.metallib.h"
#include "_autogen/rt_reflection_trace.metallib.h"
#if defined(DEMO_HAS_INTRO_INDIRECT_KERNEL) && DEMO_HAS_INTRO_INDIRECT_KERNEL
#include "_autogen/intro_indirect_pt.metallib.h"
#endif
#endif

namespace demo
{
	void HybridRTFeature::requireFrameCapacity(uint32_t count) const
	{
		if (!count || count > std::size(rtgiSrvTables))
			throw std::invalid_argument("Hybrid RT frame count exceeds trace argument table capacity");
	}

	void HybridRTFeature::buildTracePipelines(rhi::Device& device)
	{
		(void)device;
#ifdef USE_SLANG
#if DEMO_HAS_RTGI_KERNEL
		// RTGI & RT Reflection: MSC inline-RayQuery kernels using standard 3-slot
		// ArgumentTables (slot 0=SRV t0..t11, slot 1=UAV u0, slot 2=Sampler s0)
		// plus 256-byte root constants (b0 = RTGIParams).
		{
			const std::array<rhi::ArgumentBinding, 18> srvBindings{{
				{0,  rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute, 1},
				{1,  rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute, 1},
				{2,  rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute, 1},
				{3,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{4,  rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute, 1},
				{5,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{6,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{7,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{8,  rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{9,  rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute, 1},
				{10, rhi::ArgumentType::accelerationStructure, rhi::ShaderStage::compute, 1},
				{11, rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute, 1},
				{12, rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{13, rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{14, rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{15, rhi::ArgumentType::storageBuffer,         rhi::ShaderStage::compute, 1},
				{16, rhi::ArgumentType::sampledTexture,        rhi::ShaderStage::compute,
				 GPUGeometryMaterialDB::kMaxBindlessMaterialTextures, true},
				// P0-2 emissive instances for area-light NEE. 528 = right after the bindless range
				// (t16..t527), which the shader compiler enforces.
				{528, rhi::ArgumentType::storageBuffer,        rhi::ShaderStage::compute, 1},
			}};
			const std::array<rhi::ArgumentBinding, 4> uavBindings{{
				{0, rhi::ArgumentType::storageTexture, rhi::ShaderStage::compute, 1},
				{1, rhi::ArgumentType::storageBuffer,  rhi::ShaderStage::compute, 1},
				// T035 hybrid telemetry block (u2): traced pixels + SHaRC queries/hits.
				{2, rhi::ArgumentType::storageBuffer,  rhi::ShaderStage::compute, 1},
				// T027 unified indirect specular output (u3).
				{3, rhi::ArgumentType::storageTexture, rhi::ShaderStage::compute, 1},
			}};
			const std::array<rhi::ArgumentBinding, 1> smpBindings{{
				{0, rhi::ArgumentType::sampler, rhi::ShaderStage::compute, 1},
			}};
			const std::array<rhi::ArgumentBinding, 1> cbvBindings{{
				{0, rhi::ArgumentType::uniformBuffer, rhi::ShaderStage::compute, 1},
			}};
			rtgiSrvLayout = device.createArgumentLayout({.bindings = srvBindings, .debugName = "RTGI.SRV"});
			rtgiUavLayout = device.createArgumentLayout({.bindings = uavBindings, .debugName = "RTGI.UAV"});
			rtgiSamplerLayout = device.createArgumentLayout({.bindings = smpBindings, .debugName = "RTGI.SMP"});
			rtgiCbvLayout = device.createArgumentLayout({.bindings = cbvBindings, .debugName = "RTGI.CBV"});
			for (uint32_t f = 0; f < 3u; ++f)
			{
				for (uint32_t v = 0; v < 2u; ++v)
				{
					rtgiSrvTables[f][v] = createOwnedTable(device, rtgiSrvLayout, "rtgi-trace-srv");
					rtgiUavTables[f][v] = createOwnedTable(device, rtgiUavLayout, "rtgi-trace-uav");
					rtgiSamplerTables[f][v] = createOwnedTable(device, rtgiSamplerLayout, "rtgi-trace-smp");
					rtgiCbvTables[f][v] = createOwnedTable(device, rtgiCbvLayout, "rtgi-trace-cbv");
				}
			}

			const std::array<rhi::ArgumentLayoutHandle, 4> layouts{{
				rtgiSrvLayout, rtgiUavLayout, rtgiSamplerLayout, rtgiCbvLayout
			}};
			const rhi::PipelineBindingSchemaStorage rtgiSchema{
				layouts, std::span<const rhi::RootBindingDesc>{}};

			const rhi::ShaderLibraryHandle rtgiLibrary = device.createShaderLibrary(
				rhi::ShaderLibraryDesc{
					.format = rhi::ShaderIRFormat::metalLibrary,
					.data = std::as_bytes(std::span{rtgi_trace_metallib, std::size(rtgi_trace_metallib)}),
					.debugName = "RTGI.Trace",
				});
			rtgiPipeline = device.createComputePipeline(rhi::ComputePipelineDesc{
				.shaderStage = {.stage = rhi::ShaderStage::compute, .library = rtgiLibrary,
				                .entryPoint = "CS_TraceRTGI"},
				.bindingSchema = rtgiSchema.view(),
				.threadgroupSize = {8, 8, 1},
				.specializationVariant = 0x7001u,
				.bindingABI = rhi::ComputeBindingABI::mscRootSignature,
			});

			const rhi::ShaderLibraryHandle rtReflLibrary = device.createShaderLibrary(
				rhi::ShaderLibraryDesc{
					.format = rhi::ShaderIRFormat::metalLibrary,
					.data = std::as_bytes(std::span{rt_reflection_trace_metallib,
					                                std::size(rt_reflection_trace_metallib)}),
					.debugName = "RTReflection.Trace",
				});
			rtReflectionPipeline = device.createComputePipeline(rhi::ComputePipelineDesc{
				.shaderStage = {.stage = rhi::ShaderStage::compute, .library = rtReflLibrary,
				                .entryPoint = "CS_TraceRTReflection"},
				.bindingSchema = rtgiSchema.view(),
				.threadgroupSize = {8, 8, 1},
				.specializationVariant = 0x7002u,
				.bindingABI = rhi::ComputeBindingABI::mscRootSignature,
			});
#if defined(DEMO_HAS_INTRO_INDIRECT_KERNEL) && DEMO_HAS_INTRO_INDIRECT_KERNEL
			// Step 6 unified indirect (T027): same four-table ABI and CBV layout as the legacy
			// kernels, so the pass can swap the dispatch without touching the argument tables.
			const rhi::ShaderLibraryHandle introIndirectLibrary = device.createShaderLibrary(
				rhi::ShaderLibraryDesc{
					.format = rhi::ShaderIRFormat::metalLibrary,
					.data = std::as_bytes(std::span{intro_indirect_pt_metallib,
					                                std::size(intro_indirect_pt_metallib)}),
					.debugName = "IntroIndirect.PT",
				});
			introIndirectPipeline = device.createComputePipeline(rhi::ComputePipelineDesc{
				.shaderStage = {.stage = rhi::ShaderStage::compute, .library = introIndirectLibrary,
				                .entryPoint = "CS_IntroIndirectPT"},
				.bindingSchema = rtgiSchema.view(),
				.threadgroupSize = {8, 8, 1},
				.specializationVariant = 0x7003u,
				.bindingABI = rhi::ComputeBindingABI::mscRootSignature,
			});
			device.destroyShaderLibrary(introIndirectLibrary);
#endif
		}
#endif
#endif
	}

	void HybridRTFeature::releaseTracePipelines(rhi::Device& device)
	{
		device.destroyPipeline(rtgiPipeline);
		rtgiPipeline = {};
		device.destroyPipeline(rtReflectionPipeline);
		rtReflectionPipeline = {};
		device.destroyPipeline(introIndirectPipeline);
		introIndirectPipeline = {};
		for (uint32_t f = 0; f < 3u; ++f)
		{
			for (uint32_t v = 0; v < 2u; ++v)
			{
				const auto destroyTbl = [&](rhi::ArgumentTableHandle& t)
				{
					if (!t.isNull()) device.destroyArgumentTable(t);
					t = {};
				};
				destroyTbl(rtgiSrvTables[f][v]);
				destroyTbl(rtgiUavTables[f][v]);
				destroyTbl(rtgiSamplerTables[f][v]);
				destroyTbl(rtgiCbvTables[f][v]);
			}
		}
		if (!rtgiSrvLayout.isNull())
		{
			device.destroyArgumentLayout(rtgiSrvLayout);
			rtgiSrvLayout = {};
		}
		if (!rtgiUavLayout.isNull())
		{
			device.destroyArgumentLayout(rtgiUavLayout);
			rtgiUavLayout = {};
		}
		if (!rtgiSamplerLayout.isNull())
		{
			device.destroyArgumentLayout(rtgiSamplerLayout);
			rtgiSamplerLayout = {};
		}
		if (!rtgiCbvLayout.isNull())
		{
			device.destroyArgumentLayout(rtgiCbvLayout);
			rtgiCbvLayout = {};
		}
	}
}
