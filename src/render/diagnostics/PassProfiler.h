#pragma once
#include "../frame/FrameContext.h"
#include "../graph/PassExecutor.h"
#include "../renderer/RenderTypes.h"

namespace demo
{
	// A graph owns one profiler. Query pools live until all graph submissions drain.
	class PassProfiler final
	{
	public:
		PassProfiler() = default;
		[[nodiscard]] bool matches(const PassExecutor& graph) const noexcept
		{
			return m_graph == &graph && m_generation == graph.generation();
		}
		PassProfiler(const PassProfiler&) = delete;
		PassProfiler& operator=(const PassProfiler&) = delete;
		void initialize(rhi::Device&, const PassExecutor&, uint32_t frameSlotCount);
		void shutdown(rhi::Device*);
		void resolveCompletedSlot(const FrameContext&);
		void resetSlot(const FrameContext&);
		void configurePhaseTiming(PassContext&) const;
        void begin(const PassContext&, uint32_t passIndex);
		void end(const PassContext&, uint32_t passIndex);
		void submitted(const PassExecutor::Execution&) noexcept;
		[[nodiscard]] RuntimeProfileSnapshot snapshot() const;

	private:
		const PassExecutor* m_graph{};
		uint64_t m_generation{};
		struct PassGpuProfileFrame
		{
			rhi::QueryPoolHandle queryPool{};
            rhi::QueryPoolHandle counterPool{};
			std::vector<double> cpuPassDurationsMs;
			std::vector<double> passDurationsMs;
			bool valid{false};
			bool hasRecordedQueries{false};
			PassProfileIdentity identity{};
			std::vector<uint8_t> available;
			std::vector<uint64_t> queryData;
		};

		struct PassGpuProfileState
		{
			float timestampPeriodNs{0.0f};
			uint32_t queryCount{0};
            uint32_t statisticsPeriod{};
            uint32_t counterCount{};
			std::vector<std::string> passNames;
			std::vector<double> latestCpuPassDurationsMs;
			std::vector<double> latestPassDurationsMs;
			bool latestValid{false};
			PassProfileIdentity latestIdentity{};
			std::vector<uint8_t> latestAvailable;
			std::vector<PassGpuProfileFrame> frames;
			std::vector<uint64_t> currentCpuPassStartNs;
		};

		PassGpuProfileState m_state;
        bool sampleWorkload(uint64_t frame) const;
		void timestamp(const PassContext&, uint32_t passIndex, bool isBegin) const;
	};
}
