#include "../../src/render/renderer/RendererManager.h"
#include "../../src/render/renderer/MobileRenderer.h"
#include "../../src/render/renderer/FrontierRenderer.h"
#include "../../src/render/renderer/HMobileRenderer.h"
#include "../../src/render/gpu_scene/GPUGeometryMaterialDB.h"
#include <type_traits>
#include "../../shaders/frontier_wave_layout.h"

#include <array>
#include <limits>

int main()
{
	using namespace demo;
	{
		// The specialized Metal RT path skips candidate filtering, layered
		// material fetches and medium serialization for the entire scene.
		using Material = GPUGeometryMaterialDB::MaterialResolve;
		Material m;
		if (!m.simpleOpaque()) return 142;
		m.materialWorkflow = 1;
		m.normalTextureIndex = 0;
		if (!m.simpleOpaque() || !m.residentMaps()) return 143;
		for (auto index : {&Material::baseColorTextureIndex, &Material::normalTextureIndex,
		                   &Material::metallicRoughnessTextureIndex, &Material::occlusionTextureIndex,
		                   &Material::emissiveTextureIndex}) {
			Material tex;
			tex.*index = GPUGeometryMaterialDB::kMaxBindlessMaterialTextures - 1;
			if (!tex.residentMaps()) return 150;
			tex.*index = 0x40000000;
			if (!tex.simpleOpaque() || tex.residentMaps()) return 151;
		}
		Material paged;
		paged.materialWorkflow = 0x400000;
		paged.baseColorTextureIndex = 0;
		if (!paged.simpleOpaque() || paged.residentMaps()) return 152;
		m.materialWorkflow |= 0x1000000;
		if (m.simpleOpaque()) return 144;
		for (int alpha : {1, 2}) {
			m = {};
			m.alphaMode = alpha;
			if (m.simpleOpaque()) return 145;
		}
		for (int i = 0; i < 4; ++i) {
			m = {};
			m.layers.maps[i] = 0;
			if (m.simpleOpaque()) return 146;
		}
		m = {};
		m.layers.coatNormal = 0;
		if (m.simpleOpaque()) return 147;
		m = {};
		m.emissiveFactor.w = 0.001f;
		if (m.simpleOpaque()) return 148;
		for (int i : {0, 2, 3}) {
			m = {};
			m.layers.optical[i] = 0.001f;
			if (m.simpleOpaque()) return 149;
		}
	}
	{
		auto mobile = std::make_unique<MobilePipeline>(ScreenFeatures{false, false, false});
		auto high = std::make_unique<HMobilePipeline>(ScreenFeatures{});
		auto frontier = std::make_unique<FrontierPipeline>(ScreenFeatures{});
		const auto a = mobile->recipe();
		const auto b = high->recipe();
		const auto c = frontier->recipe();
		if (a.referenceRecorder || b.referenceRecorder || c.referenceRecorder != &frontier->reference.referencePass.recordReference) return 124;
		if (a.select(true) || b.select(false) || c.select(false)) return 125;
		const auto& gi = high->m_radianceCacheFeature.ddgiConfig;
		if (gi.enabled || gi.usesHardwareProbes()) return 129;
		auto* highRays = b.select(true);
		if (!gi.enabled || !gi.usesHardwareProbes() || gi.enableGlobalSurfaceAtlas || gi.rtgiEnabled
		    || gi.maxCascades != 4 || gi.maxUpdatedProbesPerFrame != 168 || gi.raysPerProbe != 64) return 130;
		std::vector<glm::uvec3> grids;
		uint32_t budget = 0;
		for (uint32_t i = 0; i < gi.maxCascades; ++i)
		{
			const auto dims = FlaxDDGIResources::computeProbesPerCascade(gi, i, gi.maxCascades);
			if (dims != glm::uvec3(9, 5, 9)) return 131;
			grids.push_back(dims);
			const auto count = dims.x * dims.y * dims.z;
			const auto share = computeFlaxGICascadeUpdateBudget(gi.maxUpdatedProbesPerFrame, count, i, gi.maxCascades);
			if (share * 10u < count) return 132;
			budget += share;
		}
		std::vector<DDGICascadeDesc> levels;
		FlaxDDGIResources::computeCascades(gi, glm::vec3(0), glm::vec3(0), grids, levels);
		if (budget != 168u || levels.size() != 4u || levels.back().probeSpacing != 12.f) return 133;
		auto* desktopRays = c.select(true);
		if (!highRays || !desktopRays || highRays == desktopRays || highRays != b.select(true)) return 126;
		if (b.select(false) || gi.enabled || gi.usesHardwareProbes() || desktopRays != c.select(true)) return 127;
		if (mobile->m_screenSpaceFeature.targets.selected.any() || !high->m_screenSpaceFeature.targets.selected.any()) return 128;
	}
	{
		RendererManager manager;
		try { (void)manager.select(0); return 121; }
		catch (const std::out_of_range&) {}
		try
		{
			manager.addHeadless(RendererType::mobile, rhi::BackendType::d3d12, {},
			                    {64, 48}, rhi::TextureFormat::rgba8Unorm);
			return 122;
		}
		catch (const std::runtime_error&) {}
		if (manager.size() != 0) return 123;
	}
	static_assert(std::is_base_of_v<IRenderer, MobileRenderer>);
	static_assert(std::is_base_of_v<IRenderer, FrontierRenderer>);
	static_assert(std::is_base_of_v<IRenderer, HMobileRenderer>);
	{
		auto direct = std::make_unique<MobileRenderer>(std::unique_ptr<rhi::Device>{});
		const auto initial = direct->services();
		if (!initial.sceneUpload || !initial.rendererUi || direct->initializeHeadless({}, rhi::TextureFormat::undefined)) return 111;
		direct->shutdown();
		direct->shutdown();
		if (direct->services().sceneUpload != initial.sceneUpload || direct->services().rendererUi != initial.rendererUi) return 112;
	}
	{
		auto raster = std::make_unique<MobileRenderer>(ScreenFeatures{false, false, false});
		const auto& support = raster->support();
		if (support.initialized || support.rtgi || support.reference || support.type != RendererType::mobile) return 113;
		if (rendererFor(rhi::BackendType::metal) != RendererType::hmobile) return 114;
	}
	for (bool ao : {false, true})
	for (bool ssr : {false, true})
	{
		FeatureLinks links;
		links.publish(Signal::normal, "GBuffer");
		links.publish(Signal::depth, "Depth");
		if (ssr)
		{
			links.publish(Signal::camera, "Camera");
			links.publish(Signal::history, "History");
		}
		links.connectScreen({ao, ssr});
		if (links.available(Signal::occlusion) != ao || links.available(Signal::reflection) != ssr) return 90;
	}
	FeatureLinks incomplete;
	try { incomplete.connectScreen({true, false}); return 91; }
	catch (const std::logic_error&) {}
	incomplete.publish(Signal::depth, "Depth");
	try { incomplete.publish(Signal::depth, "Duplicate"); return 92; }
	catch (const std::logic_error&) {}
	RenderParams frame{};
	shaderio::CameraUniforms camera{};
	SceneUploadResult scene{};
	frame.cameraUniforms = &camera;
	frame.gltfModel = &scene;
	frame.viewportSize = {320, 180};
	const RenderInput input{&frame};
	if (input.camera() != &camera || input.scene() != &scene || input.requestedOutputExtent().width != 320)
		return 25;
	using Backend = rhi::BackendType;
	using Layout = rhi::IndexedIndirectLayout;
	static_assert(supportsBackend(RendererType::frontier, Backend::metal));
	static_assert(backendFor(RendererType::frontier, Backend::metal) == Backend::metal);
	static_assert(backendFor(RendererType::frontier, Backend::d3d12) == Backend::d3d12);
	static_assert(supportsBackend(RendererType::mobile, Backend::metal));
	static_assert(backendFor(RendererType::mobile, Backend::metal) == Backend::metal);
	static_assert(!supportsBackend(RendererType::mobile, Backend::d3d12));
	static_assert(!supportsPath(RendererType::mobile, RenderPath::hybridRT));
	static_assert(!supportsPath(RendererType::mobile, RenderPath::pathTracing));
	static_assert(supportsPath(RendererType::hmobile, RenderPath::hybridRT));
	static_assert(!supportsPath(RendererType::hmobile, RenderPath::pathTracing));
	static_assert(supportsPath(RendererType::frontier, RenderPath::hybridRT));
	static_assert(supportsPath(RendererType::frontier, RenderPath::pathTracing));
	static_assert(rendererFor(Backend::vulkan) == RendererType::mobile);
	static_assert(rendererFor(Backend::d3d12) == RendererType::frontier);
	static_assert(rendererFor(Backend::metal) == RendererType::hmobile);

	constexpr std::array backends{Backend::vulkan, Backend::d3d12, Backend::metal};
	for (auto backend : backends)
	{
		const auto type = rendererFor(backend);
		if (backendFor(type, Backend::vulkan) != backend) return 20;
		for (auto other : backends)
		{
			if (other == backend) continue;
			if ((type == RendererType::mobile || type == RendererType::frontier) && other == Backend::metal)
			{
				auto selected = RendererFactory::create(type, other);
				if (bool(selected) != rhi::isBackendAvailable(other)) return 115;
				if (selected && (selected.renderer->support().backend != other || selected.renderer->support().type != type)) return 116;
				continue;
			}
			auto rejected = RendererFactory::create(type, other);
			if (rejected || rejected.surfaceFactory || rejected.sceneUpload || rejected.diagnostic.empty()) return 1;
		}
		rhi::CapabilityReport caps{};
		if (!validateRenderer(type, backend, caps)) return 2;
		caps.coreGraphics = caps.coreCompute = caps.coreBindless = true;
		caps.indirect = {backend == Backend::d3d12 ? Layout::drawIndexThenIndexed : Layout::indexed,
		                 true, backend == Backend::metal, 1024};
		if (validateRenderer(type, backend, caps)) return 3;
		if (backend == Backend::metal && validateRenderer(RendererType::mobile, backend, caps)) return 120;
		caps.indirect.counted = false;
		if (!validateRenderer(type, backend, caps)) return 4;
		caps.indirect.counted = true;
		caps.indirect.layout = backend == Backend::d3d12 ? Layout::indexed : Layout::drawIndexThenIndexed;
		if (!validateRenderer(type, backend, caps)) return 5;

		auto selected = RendererFactory::create(RendererType::automatic, backend);
		if (bool(selected) != rhi::isBackendAvailable(backend)) return 6;
		if (!selected)
		{
			if (selected.diagnostic.empty()) return 7;
			continue;
		}
		if (!selected.surfaceFactory || !selected.sceneUpload || !selected.rendererUi) return 8;
		const auto& info = selected.renderer->support();
		if (info.type != type || info.initialized || info.backend != backend) return 9;
		RenderOutput output{.recorded = true};
		selected.renderer->record({}, output);
		if (output.recorded || output.submission.isValid() || output.contentValid || !output.color.isNull()
		    || output.terminalState || output.colorSpace != OutputColorSpace::unknown) return 10;
		if (RendererFactory::create(static_cast<RendererType>(0), backend)) return 11;
	}

	RendererSupport support{.type = RendererType::hmobile, .backend = Backend::metal,
	                        .initialized = true, .apiRayQuery = true};
	IntroFrameSchedule reference{.mode = IntroMode::Reference};
	if (!unsupportedIntroPass(reference, support)) return 21;
	support.reference = true;
	if (!unsupportedIntroPass(reference, support)) return 22;
	auto frontier = support;
	frontier.type = RendererType::frontier;
	frontier.backend = Backend::d3d12;
	if (unsupportedIntroPass(reference, frontier)) return 117;
	RendererSettings raySettings{};
	raySettings.pipeline = FrontierSettings{.rtgi = true};
	if (!validateSettings(raySettings, frontier)) return 118;
	frontier.rtgi = true;
	if (validateSettings(raySettings, frontier)) return 119;
	IntroFrameSchedule realtime{};
	realtime.activePassMask = 1u << static_cast<unsigned>(IntroPass::RTGI);
	if (!unsupportedIntroPass(realtime, support)) return 23;
	RendererSettings settings{};
	settings.pipeline = HMobileSettings{.rtgi = true};
	// API support alone does not establish runnable shader pipelines.
	if (!validateSettings(settings, support)) return 12;
	support.rtgi = true;
	if (unsupportedIntroPass(realtime, support)) return 24;
	if (validateSettings(settings, support)) return 13;
	settings.pipeline = HMobileSettings{.rtgi = false, .reflections = true};
	support.reflections = true;
	if (!validateSettings(settings, support)) return 14;
	static_assert(MobileSettings{}.quality == MobileQuality::quality);
    settings.pipeline = MobileSettings{.ambientOcclusion = false};
	if (!validateSettings(settings, support)) return 15;
	support.type = RendererType::mobile;
	support.backend = Backend::vulkan;
	if (validateSettings(settings, support)) return 16;
	settings.common.renderScale = std::numeric_limits<float>::quiet_NaN();
	if (!validateSettings(settings, support)) return 17;
	settings.common.renderScale = 0.5f;
	settings.pipeline = FrontierSettings{.clusteredLighting = false};
	if (!validateSettings(settings, support)) return 18;
	support.type = RendererType::frontier;
	support.backend = Backend::d3d12;
	if (validateSettings(settings, support)) return 19;
    support.frontierHybrid = true;
    auto& hybrid = std::get<FrontierSettings>(settings.pipeline).hybrid;
    if (hybrid.objectMotion || hybrid.worldCache || hybrid.adaptive || hybrid.budgetMs!=0) return 125;
    hybrid.enabled = hybrid.objectMotion = hybrid.worldCache = hybrid.adaptive = true;
    using namespace demo::frontier_wave;
    static_assert(slots(1,waveLimit)==64 && slots(65,waveLimit)==128 && slots(1024,100)==64);
    static_assert(slots(0,waveLimit)==0 && slots(268435457,waveLimit)==0);
    static_assert(slots(4096,63)==0 && slots(4096,waveLimit+1)==0);
    static_assert(waveBytes(64)==64+64*480 && waveBytes(waveLimit)==64+waveLimit*480);
    static_assert(waveSlot(64,63)+waveSlotStride==waveBytes(64));
    static_assert(waveSlot(waveLimit,waveLimit-1)+waveSlotStride==waveBytes(waveLimit));
    static_assert(waveSlot(64,0)==waveHeaderBytes+64*waveIndexBytes);
    static_assert(waveVisitOffset+sizeof(uint32_t)<=offsetof(Path,mediaIds));
    static_assert(waveHitOffset==waveLightOffset && waveLightOffset+sizeof(Lights)==waveSumOffset);
    hybrid.queueCapacity=63;
    if(!validateSettings(settings,support))return 137;
    hybrid.queueCapacity=262144;
    hybrid.seed=0xffffffu;
    hybrid.view=24;
    if(validateSettings(settings,support))return 134;
    hybrid.view=29;
    if(validateSettings(settings,support))return 138;
    hybrid.cacheSlots=100;
    if(!validateSettings(settings,support))return 139;
    hybrid.cacheSlots=64;
    // ReservoirTest and the four guiding diagnostics now occupy 30..34.
    // Exercise every added channel and invalid values above the upper bound.
    for(unsigned view=30;view<=34;++view){
        hybrid.view=view;
        if(validateSettings(settings,support))return 140;
    }
    hybrid.view=35;
    if(!validateSettings(settings,support))return 135;
    hybrid.view=UINT32_MAX;
    if(!validateSettings(settings,support))return 141;
    hybrid.view=0;
    hybrid.seed=0x1000000u;
    if(!validateSettings(settings,support))return 136;
    hybrid.seed=0;
    hybrid.samples=3;
    hybrid.bounces=3;
    hybrid.budgetMs=12.f;
    if (validateSettings(settings,support)) return 126;
    if(hybrid.upscale || hybrid.pathReuse || hybrid.lightTree || hybrid.resolutionBudgetMs) return 128;
    hybrid.resolutionBudgetMs=22.f;
    hybrid.upscale=hybrid.lightTree=true;
    hybrid.pathReuse=2;
    if(validateSettings(settings,support))return 129;
    hybrid.pathReuse=3;
    if(!validateSettings(settings,support))return 130;
    hybrid.pathReuse=0;
    hybrid.resolutionBudgetMs=std::numeric_limits<float>::infinity();
    if(!validateSettings(settings,support))return 131;
    hybrid.resolutionBudgetMs=0;
    hybrid.frameBudgetMs=std::numeric_limits<float>::quiet_NaN();
    if(!validateSettings(settings,support))return 132;
    hybrid.frameBudgetMs=16.67f;
    hybrid.guiding=hybrid.wavefront=true;
    if(validateSettings(settings,support))return 133;
    hybrid.budgetMs=std::numeric_limits<float>::quiet_NaN();
    if (!validateSettings(settings,support)) return 127;
	return 0;
}
