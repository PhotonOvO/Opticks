#pragma once

#include "../../rhi/RHITypes.h"
#include "../../rhi/RHIQueue.h"
#include "RenderTypes.h"
#include "RendererSettings.h"
#include "../features/Presentation/ScreenOverlay.h"

namespace demo
{
	namespace rhi { class Surface; }
	struct RenderParams;

	struct RenderInput
	{
		// Borrowed for the duration of record(). Null skips the frame.
		const RenderParams* params{nullptr};
		// Optional full settings update on the recording thread, before frame preparation.
		const RendererSettings* settings{nullptr};

		// A null scene selects the resident scene. Zero extent keeps the current target.
		[[nodiscard]] const SceneUploadResult* scene() const noexcept { return params ? params->gltfModel : nullptr; }
		[[nodiscard]] const shaderio::CameraUniforms* camera() const noexcept { return params ? params->cameraUniforms : nullptr; }
		[[nodiscard]] rhi::Extent2D requestedOutputExtent() const noexcept
		{
			return params ? params->viewportSize : rhi::Extent2D{};
		}
	};

	enum class OutputColorSpace : uint8_t { unknown, displayReferredSdr };

	struct RenderOutput
	{
		// Submission does not imply GPU completion or successful presentation.
		bool recorded{false};
		const char* diagnostic{""};
		bool usedRasterFallback{};
        // CPU submission count, before clip and coverage rejection. Zero on hardware raster.
        uint32_t tvb2Triangles{};
		// Borrowed final color before presentation/UI. Query metadata only until
		// the next record, resize or shutdown. No transfer of resource ownership.
		rhi::TextureHandle color{};
		rhi::TextureFormat format{rhi::TextureFormat::undefined};
		OutputColorSpace colorSpace{OutputColorSpace::unknown};
		rhi::Extent2D renderExtent{};
		rhi::Extent2D outputExtent{};
		std::optional<rhi::ResourceState> terminalState;
		bool contentValid{};
		uint64_t frameNumber{};
		rhi::SubmissionToken submission{};
		uint64_t rtRevision{};
		uint32_t tlasBuilds{}, tlasRefits{};
		uint64_t rtInstanceBytes{};
		bool metalFXWritten{};
		bool probeTraceEncoded{};
        float meteredExposure{};
        bool reflectionsEncoded{};
	};

	class IRenderer
	{
	public:
		virtual ~IRenderer() = default;
		IRenderer(const IRenderer&) = delete;
		IRenderer& operator=(const IRenderer&) = delete;

		// The caller keeps the window and surface alive through shutdown().
		[[nodiscard]] virtual bool initialize(void* window, rhi::Surface& surface, bool vSync, std::unique_ptr<ScreenOverlay> overlay = {}) = 0;
		[[nodiscard]] virtual bool initializeHeadless(rhi::Extent2D size, rhi::TextureFormat format) = 0;
		virtual void shutdown() = 0;
		[[nodiscard]] virtual const RendererSupport& support() const noexcept = 0;
		virtual void resize(rhi::Extent2D size) = 0;

		// Overwrite output on every call. Set recorded only for a submitted frame.
		virtual void record(const RenderInput& input, RenderOutput& output) = 0;

	protected:
		IRenderer() = default;
	};
} // namespace demo
