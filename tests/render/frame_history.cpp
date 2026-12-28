#include "../../src/render/frame/FrameHistory.h"

int main()
{
	demo::FrameHistory history;
	auto& state = history.frame;
	state.taaHistoryValid = true;
	state.reference.accumulatedSamples = 16;
	{
		demo::FrameHistory::Attempt abandoned(history);
		state.taaHistoryWrittenThisFrame = true;
		state.previousCameraValid = true;
		++state.frontierJitterIndex;
		state.reference.accumulatedSamples += 16;
		history.recordedDenoise.diffuse = true;
	}
	if (state.frontierJitterIndex != 0) return 20;
	if (!state.taaHistoryValid || state.previousCameraValid || state.taaHistoryWrittenThisFrame
		|| state.reference.accumulatedSamples != 16 || history.recordedDenoise.diffuse) return 1;

	{
		demo::FrameHistory::Attempt written(history);
		state.taaHistoryWrittenThisFrame = true;
		written.submitted(true);
	}
	if (state.taaHistoryWriteIndex != 1 || !state.taaHistoryValid) return 2;
	{
		demo::FrameHistory::Attempt skipped(history);
		skipped.submitted(true);
	}
	if (state.taaHistoryWriteIndex != 1 || state.taaHistoryValid) return 3;

	auto& image = history.sceneColorHistoryStates[0];
	image.track({7u, 1u});
	image.state = demo::rhi::ResourceState::ShaderRead;
	history.invalidateContent();
	if (image.state != demo::rhi::ResourceState::ShaderRead || state.taaHistoryWriteIndex != 1) return 4;
	image.track({7u, 2u});
	if (image.state != demo::rhi::ResourceState::General) return 5;

	{
		demo::FrameHistory::Attempt upscale(history);
		state.metalFxWritten = true;
		state.taaHistoryWrittenThisFrame = true;
		upscale.submitted(false);
	}
	if (!state.metalFxHistoryValid || state.taaHistoryValid) return 6;
	state.denoise.diffuse = true;
	state.frontierJitterIndex = 32;
	const auto parity = state.taaHistoryWriteIndex;
	history.resetTAA();
	if (state.frontierJitterIndex != 0 || state.taaHistoryWriteIndex != parity) return 21;
	if (!state.metalFxHistoryValid || !state.denoise.diffuse) return 9;
	history.resetMetalFx();
	if (state.metalFxHistoryValid || !state.denoise.diffuse) return 10;
	state.taaHistoryValid = true;
	history.resetDenoise();
	if (!state.taaHistoryValid || state.denoise.diffuse) return 11;
	history.resetImages();
	if (state.metalFxHistoryValid || state.previousCameraValid || state.taaHistoryWriteIndex) return 7;
	{
		demo::FrameHistory::Attempt attempt(history);
		state.taaHistoryWrittenThisFrame = true;
		demo::PassExecutor::Execution run{};
		run.frameIndex = 1;
		run.status = demo::PassExecutor::Status::recorded;
		if (attempt.publishSubmission(run, 1, true)) return 12;
		run.status = demo::PassExecutor::Status::submitted;
		if (attempt.publishSubmission(run, 1, true)) return 13;
		run.submission = {{1, 1}, 9};
		if (attempt.publishSubmission(run, 0, true) || state.taaHistoryWriteIndex) return 14;
		if (!attempt.publishSubmission(run, 1, true) || state.taaHistoryWriteIndex != 1) return 15;
		if (attempt.publishSubmission(run, 1, true)) return 16;
	}
	history.shutdown();
	if (!image.texture.isNull() || image.state != demo::rhi::ResourceState::General) return 8;
	return 0;
}
