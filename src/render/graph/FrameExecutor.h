#pragma once
#include "../frame/FrameContext.h"
#include <functional>
#include "PassExecutor.h"
#include <span>
#include <stdexcept>
#include "../../core/ProfilerMarkers.h"

namespace demo
{
	using FrameSlotReadyCallback = std::function<void(const FrameContext&)>;
	struct PassContext;
	class PassNode;
	class PassExecutor;
	class PassProfiler;

	// Borrows the frame services. Publication and present remain with the caller.
	struct FrameExecutor final
	{
		PassExecutor& m_passExecutor;
		PassProfiler& m_profiler;

		// Dispatch is synchronous. No callback or borrowed frame survives this call.
		template<class Submission, class Prepare, class Record>
		bool execute(Submission& submission, const FrameSlotReadyCallback& ready, Prepare prepareSlot, Record recordGraph) const
		{
			FrameContext frame{};
			if (!submission.prepareFrameResources(frame)) return false;
			prepare(frame, ready);
			prepareSlot(frame);
			{
				profiling::ScopedCpuRange range("RecordCommandBuffer");
				if (&submission.beginCommandRecording() != frame.commandBuffer)
					throw std::logic_error("Frame command buffer mismatch");
				recordGraph(frame);
			}
			submission.endFrame(frame);
			submit(frame);
			return true;
		}

		void prepare(const FrameContext&, const FrameSlotReadyCallback&) const;
		void bindFrameBuffers(std::span<const PassExecutor::BufferBinding>) const;
		void record(const PassContext&, rhi::Queue&, const PassNode* present,
		            const std::function<void()>& acquire) const;
		void submit(const FrameContext&) const;
	};
}
