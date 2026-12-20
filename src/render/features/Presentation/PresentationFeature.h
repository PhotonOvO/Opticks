#pragma once
#include "ImguiPass.h"
#include "PresentPass.h"
#include "../../graph/PassExecutor.h"
#include <memory>

namespace demo
{
	struct PresentationFeature
	{
		std::unique_ptr<PresentPass> present;
		std::unique_ptr<ImguiPass> overlay;

		void create(PresentPass::Bindings bindings, ImGuiOverlayHost& host, OverlayCallbacks callbacks)
		{
			overlay = std::make_unique<ImguiPass>(&host, bindings.presentation,
			                                     bindings.getSwapchainExtent, std::move(callbacks));
			present = std::make_unique<PresentPass>(std::move(bindings));
		}

		void schedule(PassExecutor& graph, bool hasPresentation, bool hasOverlay) const
		{
			graph.addPass(*present);
			graph.addPass(*overlay);
			if (!hasPresentation) (void)graph.setPassEnabled(*present, false);
			if (!hasOverlay) (void)graph.setPassEnabled(*overlay, false);
		}
	};
}
