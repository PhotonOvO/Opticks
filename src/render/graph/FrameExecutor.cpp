#include "../diagnostics/FrontierTimeline.h"
#include "FrameExecutor.h"
#include <stdexcept>
#include "PassExecutor.h"
#include "../diagnostics/PassProfiler.h"
#include "../../core/ProfilerMarkers.h"

namespace demo
{
	void FrameExecutor::prepare(const FrameContext& frame, const FrameSlotReadyCallback& ready) const
	{
		if (!frame.isValid()) throw std::logic_error("Invalid prepared frame");
		m_profiler.resolveCompletedSlot(frame);
		if (ready) ready(frame);
	}

	// Acquire is a presentation operation. Exclude it from the Present Pass timing.
	class FramePassHooks final : public PassExecutor::ExecutionHooks
	{
	public:
		FramePassHooks(const std::function<void()>& acquire, const PassNode* present, PassProfiler& profiler)
			: m_acquire(acquire), m_present(present), m_profiler(profiler) {}
		void beforePass(const PassContext& context, const PassNode& pass, uint32_t index) const override
		{
			if (&pass == m_present && m_acquire) {
                frontier_trace::Span acquire("cpu.acquire");
                m_acquire();
            }
            m_span.begin(pass.getName(),context.commandBuffer);
			m_profiler.begin(context, index);
		}
		void afterPass(const PassContext& context, const PassNode&, uint32_t index) const override
		{
			m_profiler.end(context, index);
            m_span.end();
		}
	private:
		const std::function<void()>& m_acquire;
		const PassNode* m_present;
        mutable frontier_trace::Span m_span;
		PassProfiler& m_profiler;
	};

	void FrameExecutor::bindFrameBuffers(std::span<const PassExecutor::BufferBinding> buffers) const
	{
		for (const auto& binding : buffers) m_passExecutor.bindBuffer(binding);
	}

	void FrameExecutor::record(const PassContext& context, rhi::Queue& queue, const PassNode* present,
	                            const std::function<void()>& acquire) const
	{
		if (!m_profiler.matches(m_passExecutor)) throw std::logic_error("Pass plan and profiler generation mismatch");
		FramePassHooks hooks(acquire, present, m_profiler);
		auto recording = context;
        m_profiler.configurePhaseTiming(recording);
        m_passExecutor.execute(recording, &hooks, queue.identity());
	}

	void FrameExecutor::submit(const FrameContext& frame) const
	{
		const auto recorded = m_passExecutor.execution();
		m_passExecutor.commitSubmission(recorded.serial, frame.submission);
		m_profiler.submitted(m_passExecutor.execution());
	}
}
