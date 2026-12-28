#include "FrameHistory.h"
#include "../graph/PassExecutor.h"

namespace demo
{
	void FrameHistory::publish(const PassExecutor& executor, const RecordedHistoryImages& images, rhi::TextureHandle depth)
	{
		if (executor.execution().status != PassExecutor::Status::submitted
		    || images.historyReadIndex >= sceneColorHistoryStates.size()
		    || images.historyWriteIndex >= sceneColorHistoryStates.size()) return;
		// Publish the executor's recorded terminal texture states only after submission.
		constexpr std::array<TextureHandle, 3> gbufferHandles{
			kPassGBuffer0Handle,
			kPassGBuffer1Handle,
			kPassGBuffer2Handle,
		};
		for (size_t gbufferIndex = 0; gbufferIndex < images.gBufferImages.size(); ++gbufferIndex)
		{
			gbufferResourceStates[gbufferIndex].commit(images.gBufferImages[gbufferIndex], executor, gbufferHandles[gbufferIndex]);
		}
		sceneColorHdrResourceState.commit(images.sceneColorHdrImage, executor, kPassSceneColorHdrHandle);
		depthResourceState.commit(depth, executor, kPassSceneDepthHandle);
		velocityResourceState.commit(images.velocityImage, executor, kPassVelocityHandle);
		csmResourceState.commit(images.csmImage, executor, kPassCSMShadowHandle);
		// Track the two physical images independently of content validity and parity.
		sceneColorHistoryStates[images.historyReadIndex].commit(images.historyReadImage,
			executor, kPassSceneColorHistoryReadHandle);
		sceneColorHistoryStates[images.historyWriteIndex].commit(images.historyWriteImage,
			executor, kPassSceneColorHistoryWriteHandle);
		constexpr std::array<TextureHandle, 9> bloomHandles{
			kPassBloomHalfHandle,
			kPassBloomQuarterHandle,
			kPassBloomEighthHandle,
			kPassBloomSixteenthHandle,
			kPassBloomThirtySecondHandle,
			kPassBloomUpsampleSixteenthHandle,
			kPassBloomUpsampleEighthHandle,
			kPassBloomUpsampleQuarterHandle,
			kPassBloomOutputHandle,
		};
		for (size_t bloomIndex = 0; bloomIndex < images.bloomImages.size(); ++bloomIndex)
		{
			bloomResourceStates[bloomIndex].commit(images.bloomImages[bloomIndex],
				executor, bloomHandles[bloomIndex]);
		}
	}

	void PersistentTextureState::track(rhi::TextureHandle image, rhi::ResourceState initial) noexcept
	{
		if (texture == image) return;
		texture = image;
		state = initial;
	}

	void PersistentTextureState::commit(rhi::TextureHandle image, const PassExecutor& executor, TextureHandle logical)
	{
		if (image.isNull() || texture != image) return;
		const auto execution = executor.execution();
		if (execution.status != PassExecutor::Status::submitted || !execution.submission.isValid()) return;
		if (const auto terminal = executor.terminalTextureState(logical)) state = *terminal;
	}

	void FrameHistory::resetTAA() noexcept
	{
		frame.taaHistoryValid = false;
		frame.frontierJitterIndex = 0;
		frame.taaHistoryWrittenThisFrame = false;
		frame.currentTAAJitterUv = {};
		frame.previousTAAJitterUv = {};
	}

	void FrameHistory::resetMetalFx() noexcept
	{
		frame.metalFxHistoryValid = false;
		frame.metalFxWritten = false;
	}

	void FrameHistory::resetDenoise() noexcept
	{
		frame.denoise = {};
		recordedDenoise = {};
	}

	void FrameHistory::invalidateContent() noexcept
	{
		frame.previousCameraValid = false;
		frame.hiZCameraHistoryValid = false;
		resetTAA();
		resetMetalFx();
		resetDenoise();
		frame.reference.restartedThisFrame = true;
		surface.invalidate();
	}

	void FrameHistory::shutdown() noexcept
	{
		// A new device may reuse the same index and generation.
		// Resource identity must never cross a device lifetime.
		frame = {};
		recordedDenoise = {};
		transforms.clear();
		gbufferResourceStates = {};
		depthResourceState = {};
		sceneColorHdrResourceState = {};
		velocityResourceState = {};
		csmResourceState = {};
		sceneColorHistoryStates = {};
		bloomResourceStates = {};
	}

	void FrameHistory::resetImages() noexcept
	{
		invalidateContent();
		frame.taaHistoryWriteIndex = 0;
		// Keep layouts of surviving targets (e.g. a shadow atlas on display resize).
		// Each newly bound handle resets its own state in track().
	}

	FrameHistory::Attempt::Attempt(FrameHistory& history) noexcept
		: m_owner(history), m_before(history.frame)
	{
		history.frame.taaHistoryWrittenThisFrame = false;
		history.frame.metalFxWritten = false;
		history.frame.metalFxTemporalActive = false;
		history.recordedDenoise = {};
		history.surface.abandonCapture();
	}

	FrameHistory::Attempt::~Attempt()
	{
		if (m_submitted) return;
		m_owner.frame = m_before;
		m_owner.recordedDenoise = {};
		m_owner.surface.abandonCapture();
	}

	bool FrameHistory::Attempt::publishSubmission(const PassExecutor::Execution& execution,
	                                             uint32_t frameSlot, bool taaEnabled) noexcept
	{
		if (m_submitted || execution.status != PassExecutor::Status::submitted ||
		    execution.frameIndex != frameSlot || !execution.submission.isValid()) return false;
		submitted(taaEnabled);
		return true;
	}

	void FrameHistory::Attempt::submitted(bool taaEnabled) noexcept
	{
		if (m_submitted) return;
		auto& frame = m_owner.frame;
		m_owner.surface.commitCapture();
		m_owner.frame.denoise = m_owner.surface.isValid() ? m_owner.recordedDenoise : DenoiseHistoryWrites{};
		m_submitted = true;
		frame.metalFxHistoryValid = frame.metalFxWritten;
		frame.taaHistoryValid = taaEnabled && frame.taaHistoryWrittenThisFrame && !frame.metalFxWritten;
		if (frame.taaHistoryWrittenThisFrame) frame.taaHistoryWriteIndex ^= 1u;
	}
}
