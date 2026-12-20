#pragma once
#include "../renderer/RenderTypes.h"
#include <functional>
#include "../features/Presentation/ImGuiOverlayHost.h"
#include "../raytracing/ReferenceConstants.h"
#include "../features/PathTracing/ReferenceTarget.h"

namespace demo
{
	class FrameSubmission;
	struct ReconstructionFeature;

	struct ReferenceResources final
	{
		FrameSubmission& m_renderer;
		ReconstructionFeature& m_reconstructionFeature;
		ImGuiOverlayHost& overlay;

		bool initIntroReferenceResources();
		void shutdownIntroReferenceResources();
		bool initPTDebugQuadResources();
		bool ensurePTDebugQuadTarget(rhi::Extent2D targetExtent, const std::function<void()>& drain);
		void destroyPTDebugQuadTarget();
		void shutdownPTDebugQuadResources();

		bool m_introReferenceReady{false};
		bool m_introReferenceLogged{false};
		rhi::PipelineHandle m_introReferencePipeline{};
		rhi::ArgumentLayoutHandle m_introRefSrvLayout{};
		rhi::ArgumentLayoutHandle m_introRefUavLayout{};
		rhi::ArgumentLayoutHandle m_introRefSamplerLayout{};
		rhi::ArgumentTableHandle m_introRefSrvTables[3]{};
		rhi::ArgumentTableHandle m_introRefUavTables[3]{};
		rhi::ArgumentTableHandle m_introRefSamplerTables[3]{};
		PTDebugQuadConfig m_ptDebugQuadConfig{};
		rhi::Extent2D m_ptDebugQuadExtent{};
		rhi::TextureHandle m_ptDebugQuadImage{};
		rhi::TextureViewHandle m_ptDebugQuadView{};
		ScreenOverlay::TextureID m_ptDebugQuadTextureId{0u};
		rhi::ArgumentLayoutHandle m_ptDebugQuadLayout{};
		std::array<rhi::ArgumentTableHandle, 3> m_ptDebugQuadTables{};
		rhi::PipelineHandle m_ptDebugQuadPipeline{};
		bool m_ptDebugQuadReady{false};
		bool m_ptDebugQuadLayoutInitialized{false};
		ReferenceTarget m_introReferenceTarget{};
		ReferenceTarget m_primaryHitTarget{};
		IntroReferenceConstants m_introReferenceConstants{};
	};
}
