#include "RendererFactory.h"
#include "FrontierRenderer.h"
#include "MobileRenderer.h"
#include "HMobileRenderer.h"
#include <exception>

namespace demo
{
	RendererCreateResult::RendererCreateResult(std::unique_ptr<IRenderer> instance, std::string message, RendererServices services)
			: diagnostic(std::move(message))
			, surfaceFactory(services.surfaceFactory)
			, rendererUi(services.rendererUi)
			, sceneUpload(services.sceneUpload)
#if !defined(__ANDROID__)
			, displayControl(services.displayControl)
			, giDebug(services.giDebug)
			, referenceControl(services.referenceControl)
			, shadowDebug(services.shadowDebug)
			, debugResources(services.debugResources)
			, telemetry(services.telemetry)
			, sceneValidation(services.sceneValidation)
#endif
			, renderer(std::move(instance))
		{}

	RendererCreateResult RendererFactory::create(RendererType type, rhi::BackendType backend)
	{
		return create(type, backend, {});
	}

	RendererCreateResult RendererFactory::create(RendererType type, rhi::BackendType backend, ScreenFeatures features)
	{
		const auto expected = rendererFor(backend);
#ifdef HMOBILE_APPLE_TILE
		if (type == RendererType::automatic) type = RendererType::hmobile;
		if (type != RendererType::hmobile)
			return {nullptr, "This tile-specialized iOS build requires HMobile"};
#endif
		if (type == RendererType::automatic) type = expected;
		if (!supportsBackend(type, backend))
			return {nullptr, std::string(rendererName(type)) + " cannot use backend " + rhi::toString(backend)};
		if (!rhi::isBackendAvailable(backend))
			return {nullptr, std::string(rendererName(type)) + " backend unavailable in this build: " + rhi::toString(backend)};
		try
		{
			const auto publish = [](auto instance) {
				const auto services = instance->services();
				return RendererCreateResult(std::move(instance), {}, services);
			};
			switch (type)
			{
			case RendererType::frontier: return publish(std::make_unique<FrontierRenderer>(features));
			case RendererType::mobile: return publish(std::make_unique<MobileRenderer>(backend, features));
			case RendererType::hmobile: return publish(std::make_unique<HMobileRenderer>(features));
			default: return {nullptr, "Invalid renderer type"};
			}
		}
		catch (const std::exception& error)
		{
			return {nullptr, std::string(rendererName(type)) + " construction failed: " + error.what()};
		}
		catch (...)
		{
			return {nullptr, std::string(rendererName(type)) + " construction failed"};
		}
	}
}
