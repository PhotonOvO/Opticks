#pragma once
#include "../frame/FrameOperations.h"
#include "../renderer/RendererCapabilities.h"

namespace demo
{
#if !defined(__ANDROID__)
	class SessionGiDebug final : public IGiDebug
	{
		FramePreparation& m_frameService;
		IndirectLighting& m_giService;

	public:
		explicit SessionGiDebug(FramePreparation& frame, IndirectLighting& gi) : m_frameService(frame), m_giService(gi) {}

		DDGIConfig getDDGIConfig() const override
		{ return m_giService.getDDGIConfig(); }

		void setDDGIConfig(const DDGIConfig& config) override
		{ m_giService.setEditableDDGIConfig(config); }

		void setDDGIEnabled(bool enabled) override
		{ m_giService.setDDGIEnabled(enabled); }

		bool loadDDGIMeshSDF(const std::filesystem::path& path, std::string& outError) override
		{ return m_giService.loadDDGIMeshSDF(path, outError); }

		FlaxGIDebugSnapshot getFlaxGIDebugSnapshot() const override
		{ return m_giService.getFlaxGIDebugSnapshot(); }

		FlaxGIDebugViewSet getFlaxGIDebugViewSet() const override
		{ return m_giService.getFlaxGIDebugViewSet(); }

		bool supportsRayQueryInCompute() override
		{ return m_giService.rendererSupport().apiRayQuery && m_frameService.usesHybridGraph(); }
	};

	class SessionReferenceControl final : public IReferenceControl
	{
		IndirectLighting& m_giService;

	public:
		explicit SessionReferenceControl(IndirectLighting& gi) : m_giService(gi) {}

		void setIntroSchedule(const IntroFrameSchedule& schedule) override
		{ m_giService.setIntroSchedule(schedule); }

		IntroFrameSchedule getIntroSchedule() const override
		{ return m_giService.getIntroSchedule(); }

		bool isIntroReferenceAvailable() const override
		{ return m_giService.isIntroReferenceAvailable(); }

		ReferenceAccumulatorState getIntroReferenceState() const override
		{ return m_giService.getIntroReferenceState(); }

		void setIntroReferenceTargetSamples(uint32_t samples) override
		{ m_giService.setIntroReferenceTargetSamples(samples); }

		void setReferenceSampling(uint32_t seed, uint32_t blockSize, uint32_t output, bool restart) override
		{ m_giService.setReferenceSampling(seed, blockSize, output, restart); }
		void setIntroReferenceMaxBounces(uint32_t bounces) override
		{ m_giService.setIntroReferenceMaxBounces(bounces); }

		void resetIntroReferenceAccumulation() override
		{ m_giService.resetIntroReferenceAccumulation(); }

		void setPTDebugQuadConfig(const PTDebugQuadConfig& config) override
		{ m_giService.setPTDebugQuadConfig(config); }

		ScreenOverlay::TextureID getPTDebugQuadTextureId() const override
		{ return m_giService.getPTDebugQuadTextureId(); }

		uint32_t getActivePTDebugSignalMask() const override
		{ return m_giService.getActivePTDebugSignalMask(); }
	};

#endif
}
