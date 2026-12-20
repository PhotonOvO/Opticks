#pragma once

#include "../../graph/Pass.h"
#include "../../renderer/RenderTypes.h"

#include <functional>

namespace demo
{
	class ImGuiOverlayHost;
	struct Presentation;

	struct OverlayCallbacks
	{
		std::function<shaderio::GPUCullStats()> getGPUCullingStats;
		std::function<RuntimeProfileSnapshot()> getRuntimeProfileSnapshot;
	};

	class ImguiPass : public RenderPassNode
	{
	public:
		using OverlayCallbacks = demo::OverlayCallbacks;
		ImguiPass(ImGuiOverlayHost* imguiHost,
		                   const Presentation* presentation,
		                   std::function<rhi::Extent2D()> displayExtentProvider,
		                   OverlayCallbacks overlayCallbacks = {});

		[[nodiscard]] const char* getName() const override { return "Imgui"; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void bindOverlay(const RenderParams* overlay) noexcept { m_overlay = overlay; }
		void prepareUi(const RenderParams& params) const;
		void execute(const PassContext& context) const override;

	private:
		const RenderParams* m_overlay{};
		ImGuiOverlayHost* m_imguiHost{nullptr};
		const Presentation* m_presentation{nullptr};
		std::function<rhi::Extent2D()> m_displayExtentProvider{};
		OverlayCallbacks m_overlayCallbacks{};
	};
} // namespace demo
