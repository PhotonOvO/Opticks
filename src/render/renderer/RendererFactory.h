#pragma once
#include "FeatureSelection.h"

#include "IRenderer.h"
#include "RendererCapabilities.h"
#include "../../rhi/RHIFactory.h"

#include <cstdint>
#include <exception>
#include <memory>
#include <string>

namespace demo
{
	struct RendererCreateResult
	{
	private:
		friend class RendererFactory;

		RendererCreateResult(std::unique_ptr<IRenderer> instance, std::string message, RendererServices services = {});

	public:
		std::string diagnostic;
		ISurfaceFactory* const surfaceFactory;
		IRendererUi* const rendererUi;
		ISceneUpload* const sceneUpload;
#if !defined(__ANDROID__)
		IDisplayControl* const displayControl;
		IGiDebug* const giDebug;
		IReferenceControl* const referenceControl;
		IShadowDebug* const shadowDebug;
		DebugResourceRegistry* const debugResources;
		ITelemetry* const telemetry;
		ISceneValidation* const sceneValidation;
#endif
		const std::unique_ptr<IRenderer> renderer;

		[[nodiscard]] explicit operator bool() const noexcept { return renderer != nullptr; }
	};

	class RendererFactory final
	{
	public:
		[[nodiscard]] static RendererCreateResult create(
			RendererType type = RendererType::automatic)
		{
			return create(type, backendFor(type, rhi::defaultBackend()));
		}

		[[nodiscard]] static RendererCreateResult create(RendererType type, rhi::BackendType backend);
		[[nodiscard]] static RendererCreateResult create(RendererType, rhi::BackendType, ScreenFeatures);
	};
} // namespace demo
