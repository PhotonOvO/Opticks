#include "PassProfiler.h"
#ifdef MGIP_FRAME_TRACE
#include "../../core/FrameTrace.h"
#include "../../core/IsaRun.h"
#endif
#ifdef MGIP_FRAME_TRACE
#include <android/log.h>
#endif
#include "../../core/ProfilerMarkers.h"
#include "../../rhi/RHIDevice.h"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace demo
{
	RuntimeProfileSnapshot PassProfiler::snapshot() const
	{
		RuntimeProfileSnapshot snapshot{};
		static constexpr size_t kMaxReasonableProfilePassCount = 256;
		const size_t safePassCount = std::min({
			m_state.passNames.size(),
			m_state.latestCpuPassDurationsMs.size(),
			m_state.latestPassDurationsMs.size(),
			kMaxReasonableProfilePassCount,
		});

		snapshot.passNames.assign(m_state.passNames.begin(),
		                          m_state.passNames.begin() + static_cast<ptrdiff_t>(safePassCount));
		snapshot.cpuPassDurationsMs.assign(m_state.latestCpuPassDurationsMs.begin(),
		                                   m_state.latestCpuPassDurationsMs.begin() + static_cast<ptrdiff_t>(
			                                   safePassCount));
		snapshot.gpuPassDurationsMs.assign(m_state.latestPassDurationsMs.begin(),
		                                   m_state.latestPassDurationsMs.begin() + static_cast<ptrdiff_t>(
			                                   safePassCount));
		snapshot.gpuValid = m_state.latestValid;
		snapshot.identity = m_state.latestIdentity;
		snapshot.gpuPassAvailable = m_state.latestAvailable;
		snapshot.gpuPassAvailable.resize(safePassCount, 0);
		return snapshot;
	}

	void PassProfiler::initialize(rhi::Device& device, const PassExecutor& graph, uint32_t frameSlotCount)
	{
		if (!m_state.frames.empty()) throw std::logic_error("Pass profiler still owns query pools");
		m_graph = &graph;
		m_generation = graph.generation();
		m_state.timestampPeriodNs = device.getTimestampPeriodNs();
		m_state.queryCount = static_cast<uint32_t>(graph.getPassCount() * 2);
#if defined(MGIP_FRAME_TRACE) && defined(MGIP_TILE_DEFERRED)
        m_state.queryCount += static_cast<uint32_t>(graph.getPassCount());
        m_state.statisticsPeriod = frame_trace::statisticsPeriod;
        const auto passCount = static_cast<uint32_t>(graph.getPassCount());
        m_state.counterCount = m_state.statisticsPeriod ? passCount + tileQueryCount : 2u * passCount;
#endif
		m_state.passNames.clear();
		m_state.latestCpuPassDurationsMs.clear();
		m_state.latestPassDurationsMs.clear();
		m_state.latestValid = false;
		m_state.latestIdentity = {};
		m_state.latestAvailable.clear();
		m_state.frames.clear();
		m_state.currentCpuPassStartNs.clear();

		if (m_state.queryCount == 0 || frameSlotCount == 0)
		{
			return;
		}

		m_state.passNames.reserve(graph.getPassCount());
		for (size_t passIndex = 0; passIndex < graph.getPassCount(); ++passIndex)
		{
			const PassNode* pass = graph.getPass(passIndex);
			m_state.passNames.push_back(pass != nullptr ? pass->getName() : "Unknown");
		}
		m_state.latestCpuPassDurationsMs.assign(graph.getPassCount(), 0.0);
		m_state.latestPassDurationsMs.assign(graph.getPassCount(), 0.0);
		m_state.currentCpuPassStartNs.assign(graph.getPassCount(), 0ull);

		m_state.frames.resize(frameSlotCount);
		for (PassGpuProfileFrame& frame : m_state.frames)
		{
			frame.queryPool = device.createQueryPool(m_state.queryCount);
#if defined(MGIP_FRAME_TRACE) && defined(MGIP_TILE_DEFERRED)
            frame.counterPool = m_state.statisticsPeriod
                ? device.createPipelineStatisticsPool(m_state.counterCount)
                : device.createFragmentInvocationPool(m_state.counterCount);
            if (frame_trace::trace && &frame == &m_state.frames.front())
                std::fprintf(frame_trace::trace, "[FrameTrace] pipeline_statistics=%u period=%u\n",
                    unsigned(!frame.counterPool.isNull()), m_state.statisticsPeriod);
#endif
			frame.cpuPassDurationsMs.assign(graph.getPassCount(), 0.0);
			frame.available.resize(graph.getPassCount());
			frame.queryData.resize(static_cast<size_t>(m_state.queryCount) * 2u);
			frame.passDurationsMs.assign(graph.getPassCount(), 0.0);
			frame.valid = false;
			frame.hasRecordedQueries = false;
		}
	}

	void PassProfiler::shutdown(rhi::Device* device)
	{
		m_graph = nullptr;
		if (device)
			for (auto& frame : m_state.frames) {
				if (!frame.queryPool.isNull()) device->destroyQueryPool(frame.queryPool);
                if (!frame.counterPool.isNull()) device->destroyQueryPool(frame.counterPool);
            }
		m_state = {};
	}

	void PassProfiler::submitted(const PassExecutor::Execution& execution) noexcept
	{
		if (execution.status != PassExecutor::Status::submitted || !execution.submission.isValid()
		    || execution.frameIndex >= m_state.frames.size()) return;
		auto& slot = m_state.frames[execution.frameIndex];
		slot.identity = {execution.frameNumber, execution.serial, execution.frameIndex, execution.submission};
		slot.hasRecordedQueries = !slot.queryPool.isNull();
	}

	void PassProfiler::resolveCompletedSlot(const FrameContext& frameContext)
	{
		const uint32_t frameIndex = frameContext.frameIndex;
		if (frameIndex >= m_state.frames.size() || m_state.queryCount == 0
			|| frameContext.device == nullptr)
		{
			return;
		}

		PassGpuProfileFrame& frame = m_state.frames[frameIndex];
		if (frame.queryPool.isNull() || !frame.hasRecordedQueries)
		{
			return;
		}

		frame.hasRecordedQueries = false;
		if (!frame.identity.submission.isValid() ||
		    frame.identity.executionSerial <= m_state.latestIdentity.executionSerial) return;
		auto& queryData = frame.queryData;
		std::fill(queryData.begin(), queryData.end(), 0ull);
		std::fill(frame.available.begin(), frame.available.end(), 0);
		if (!frameContext.device->getQueryPoolResultsWithAvailability(frame.queryPool, 0, queryData))
		{
			frame.valid = false;
			return;
		}

#ifdef MGIP_FRAME_TRACE
        const auto resolvedNs = frame_trace::clockBounds ? frame_trace::bootNs() : 0;
#endif
#if defined(MGIP_FRAME_TRACE) && defined(MGIP_TILE_DEFERRED)
        if (frame_trace::trace && !frame.counterPool.isNull() && m_state.statisticsPeriod &&
            sampleWorkload(frame.identity.frameNumber)) {
            static constexpr const char* regions[tileQueryCount] = {
                "GrassCompute", "OpaqueMDI", "AlphaMDI", "GrassSurface", "Lighting"
            };
            std::vector<rhi::PipelineStatistics> rows(m_state.counterCount);
            if (!frameContext.device->readPipelineStatistics(frame.counterPool, rows)) {
                std::fprintf(frame_trace::trace, "[FrameTrace] workload_unavailable=%llu\n",
                    static_cast<unsigned long long>(frame.identity.frameNumber));
            } else {
                const auto n = m_state.passNames.size();
                for (size_t i = 0; i < rows.size(); ++i) {
                    const auto& r = rows[i];
                    if (!r.available) continue;
                    const char* name = i < n ? m_state.passNames[i].c_str() : regions[i - n];
                    std::fprintf(frame_trace::trace,
                        "[FrameTrace] workload=%llu scope=%s ia_vertices=%llu ia_primitives=%llu "
                        "vs=%llu clip_in=%llu clip_out=%llu fs=%llu cs=%llu\n",
                        static_cast<unsigned long long>(frame.identity.frameNumber), name,
                        static_cast<unsigned long long>(r.vertices), static_cast<unsigned long long>(r.primitives),
                        static_cast<unsigned long long>(r.vertexInvocations), static_cast<unsigned long long>(r.clipInvocations),
                        static_cast<unsigned long long>(r.clipPrimitives), static_cast<unsigned long long>(r.fragmentInvocations),
                        static_cast<unsigned long long>(r.computeInvocations));
                }
            }
        }
#endif
		bool anyValidPass = false;
		for (size_t passIndex = 0; passIndex < frame.passDurationsMs.size(); ++passIndex)
		{
			const size_t beginIndex = passIndex * 4u;
			const size_t endIndex = beginIndex + 2u;
			const bool beginAvailable = queryData[beginIndex + 1u] != 0ull;
			const bool endAvailable = queryData[endIndex + 1u] != 0ull;
			if (!beginAvailable || !endAvailable || queryData[endIndex] < queryData[beginIndex])
			{
				frame.passDurationsMs[passIndex] = 0.0;
				continue;
			}

			const uint64_t delta = queryData[endIndex] - queryData[beginIndex];
			frame.passDurationsMs[passIndex] = static_cast<double>(delta) * static_cast<double>(m_state.
				timestampPeriodNs) * 1e-6;
			frame.available[passIndex] = 1;
#if defined(__ANDROID__) && defined(MGIP_FRAME_TRACE)
            if ((opticks_isa::enabled || m_state.statisticsPeriod) && frame_trace::trace) {
                std::fprintf(frame_trace::trace, "pass_gpu\t%llu\t%s\t%.7f\n",
                    static_cast<unsigned long long>(frame.identity.frameNumber),
                    m_state.passNames[passIndex].c_str(), frame.passDurationsMs[passIndex]);
            }
#endif
#if defined(MGIP_FRAME_TRACE) && defined(MGIP_TILE_DEFERRED)
            const size_t pivot = 4 * frame.passDurationsMs.size() + 2 * passIndex;
            if (frame_trace::trace && queryData[pivot+1] && queryData[beginIndex] <= queryData[pivot]
                && queryData[pivot] <= queryData[endIndex]) {
                uint64_t counts[4]{};
                if (!m_state.statisticsPeriod && !frame.counterPool.isNull() &&
                    frameContext.device->getQueryPoolResultsWithAvailability(frame.counterPool,
                        2u * static_cast<uint32_t>(passIndex), counts) && counts[1] && counts[3])
                    std::fprintf(frame_trace::trace,
                        "[FrameTrace] fragment_frame=%llu surface=%llu lighting=%llu\n",
                        static_cast<unsigned long long>(frame.identity.frameNumber),
                        static_cast<unsigned long long>(counts[0]), static_cast<unsigned long long>(counts[2]));
                const double ms = m_state.timestampPeriodNs * 1e-6;
                std::fprintf(frame_trace::trace,
                    "[FrameTrace] phase_frame=%llu pass=%s surface_ms=%.5f lighting_ms=%.5f repeats=%u\n",
                    static_cast<unsigned long long>(frame.identity.frameNumber),
                    m_state.passNames[passIndex].c_str(), (queryData[pivot]-queryData[beginIndex])*ms,
                    (queryData[endIndex]-queryData[pivot])*ms,
                    frame_trace::measureLightingReplay && frame.identity.frameNumber % 60 == 18 ? 2u : 1u);
            }
#endif
			anyValidPass = true;
		}

#ifdef MGIP_FRAME_TRACE
        if (anyValidPass)
        {
            uint64_t start = UINT64_MAX;
            uint64_t end = 0;
            for (size_t i = 0; i < frame.available.size(); ++i)
            {
                if (!frame.available[i]) continue;
                start = std::min(start, queryData[4 * i]);
                end = std::max(end, queryData[4 * i + 2]);
            }
            frame_trace::lastGpuMs = double(end - start) * m_state.timestampPeriodNs * 1e-6;
            if (resolvedNs)
                std::fprintf(frame_trace::trace, "clock_complete %llu %llu %llu\n",
                    static_cast<unsigned long long>(frame.identity.frameNumber),
                    static_cast<unsigned long long>(frame.identity.submission.value), resolvedNs);
            std::fprintf(frame_trace::trace, "[FrameTrace] frame_id=%llu gpu_span_ms=%.4f\n",
                static_cast<unsigned long long>(frame.identity.frameNumber),
                frame_trace::lastGpuMs);
        }
#endif
		frame.valid = anyValidPass;
		m_state.latestIdentity = frame.identity;
		m_state.latestAvailable = frame.available;
		m_state.latestCpuPassDurationsMs = frame.cpuPassDurationsMs;
		m_state.latestPassDurationsMs = frame.passDurationsMs;
		m_state.latestValid = anyValidPass;
	}

	void PassProfiler::resetSlot(const FrameContext& frame)
	{
		if (frame.commandBuffer == nullptr || frame.frameIndex >= m_state.frames.size()
			|| m_state.queryCount == 0)
		{
			return;
		}

		const rhi::QueryPoolHandle queryPool = m_state.frames[frame.frameIndex].queryPool;
		if (queryPool.isNull())
		{
			return;
		}

		auto& slot = m_state.frames[frame.frameIndex];
		slot.identity = {};
		std::fill(slot.cpuPassDurationsMs.begin(), slot.cpuPassDurationsMs.end(), 0.0);
		frame.commandBuffer->resetQueryPool(queryPool, 0, m_state.queryCount);
        if (!slot.counterPool.isNull())
            frame.commandBuffer->resetQueryPool(slot.counterPool, 0, m_state.counterCount);
		m_state.frames[frame.frameIndex].valid = false;
		m_state.frames[frame.frameIndex].hasRecordedQueries = false;
	}

    bool PassProfiler::sampleWorkload(uint64_t frame) const
    {
        const auto stride = m_state.statisticsPeriod;
        return stride && frame % stride == 17u % stride;
    }

	void PassProfiler::configurePhaseTiming(PassContext& context) const
    {
        context.phaseTimingPool = {};
        context.fragmentCounterPool = {};
        context.workloadPool = {};
#if defined(MGIP_FRAME_TRACE) && defined(MGIP_TILE_DEFERRED)
        if (context.frameIndex >= m_state.frames.size()) return;
        const auto counter = m_state.frames[context.frameIndex].counterPool;
        if (sampleWorkload(context.frameNumber)) {
            context.workloadPool = counter;
            context.tileQueryBase = static_cast<uint32_t>(m_state.passNames.size());
        }
        const auto phase = context.frameNumber % 60;
        const bool replay = frame_trace::measureLightingReplay;
        if (phase == 17 || (replay && (phase == 18 || phase == 19))) {
            context.repeatLocalLighting = replay && phase == 18;
            context.phaseTimingPool = m_state.frames[context.frameIndex].queryPool;
            if (!m_state.statisticsPeriod) context.fragmentCounterPool = counter;
            context.phaseTimingBase = static_cast<uint32_t>(2 * m_state.passNames.size());
        }
#endif
    }

    void PassProfiler::timestamp(const PassContext& context, uint32_t passIndex,
	                                                     bool isBegin) const
	{
		if (context.commandBuffer == nullptr || context.frameIndex >= m_state.frames.size()
			|| m_state.queryCount == 0)
		{
			return;
		}

		const rhi::QueryPoolHandle queryPool = m_state.frames[context.frameIndex].queryPool;
		if (queryPool.isNull())
		{
			return;
		}

		const uint32_t queryIndex = passIndex * 2u + (isBegin ? 0u : 1u);
		if (queryIndex >= m_state.queryCount)
		{
			return;
		}

		context.commandBuffer->writeTimestamp(queryPool, queryIndex, /*afterAllCommands=*/!isBegin);
	}

	void PassProfiler::begin(const PassContext& context, uint32_t passIndex)
	{
		if (passIndex < m_state.currentCpuPassStartNs.size())
		{
			const auto now = std::chrono::steady_clock::now().time_since_epoch();
			m_state.currentCpuPassStartNs[passIndex] =
				static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
		}
#if defined(__ANDROID__) && defined(MGIP_FRAME_TRACE)
        if (opticks_isa::enabled && opticks_isa::capture && passIndex < m_state.passNames.size())
            opticks_isa::pass = m_state.passNames[passIndex];
#endif
        timestamp(context, passIndex, true);
        // TileDeferred records non-overlapping queries for each constituent region.
        if (!context.workloadPool.isNull() && !m_graph->getPass(passIndex)->recordsTileStatistics())
            context.commandBuffer->beginPipelineStatistics(context.workloadPool, passIndex);
	}

	void PassProfiler::end(const PassContext& context, uint32_t passIndex)
	{
		if (context.frameIndex < m_state.frames.size()
			&& passIndex < m_state.currentCpuPassStartNs.size()
			&& passIndex < m_state.frames[context.frameIndex].cpuPassDurationsMs.size())
		{
			const uint64_t startNs = m_state.currentCpuPassStartNs[passIndex];
			if (startNs != 0)
			{
				const auto now = std::chrono::steady_clock::now().time_since_epoch();
				const uint64_t endNs =
					static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
				const double elapsedMs = static_cast<double>(endNs - startNs) * 1e-6;
				m_state.frames[context.frameIndex].cpuPassDurationsMs[passIndex] =
					elapsedMs;
				// Per-pass CPU cost as a plot, so a hotspot list comes from the profiler rather
				// than from a temporary log. One plot per pass name, microseconds.
				if (passIndex < m_state.passNames.size())
				{
					VKDEMO_PLOT(m_state.passNames[passIndex].c_str(),
					            elapsedMs * 1000.0);
				}
			}
		}
        if (!context.workloadPool.isNull() && !m_graph->getPass(passIndex)->recordsTileStatistics())
            context.commandBuffer->endPipelineStatistics();
		timestamp(context, passIndex, false);
#if defined(__ANDROID__) && defined(MGIP_FRAME_TRACE)
        if (opticks_isa::enabled && opticks_isa::capture) opticks_isa::pass.clear();
#endif
	}
}
