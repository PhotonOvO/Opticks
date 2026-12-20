#pragma once
#include "../../frame/FrameOperations.h"
#include "../../renderer/RendererCapabilities.h"

namespace demo
{
	class SessionRendererUi final : public IRendererUi
	{
		OverlayInteraction& m_uiService;

	public:
		explicit SessionRendererUi(OverlayInteraction& ui) : m_uiService(ui) {}

		void prepareUi(const RenderParams& params) override { m_uiService.prepareUi(params); }
		void beginUiFrame() override
		{ m_uiService.beginUiFrame(); }

		TextureHandle getViewportTextureHandle() const override
		{ return m_uiService.getViewportTextureHandle(); }

		uint64_t getViewportTextureID(TextureHandle handle) const override
		{ return m_uiService.getViewportTextureID(handle); }
	};


}
