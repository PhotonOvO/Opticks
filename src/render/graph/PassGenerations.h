#pragma once
#include "../diagnostics/PassProfiler.h"
#include "PassExecutor.h"
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace demo
{
	// Product modules outlive the store. Generation-local pass owners travel with their graph.
	class PassGenerations
	{
		struct Generation
		{
			std::shared_ptr<void> owners;
			PassExecutor graph;
			PassProfiler profiler;
			rhi::Device* device{};
			~Generation() { if (device) profiler.shutdown(device); }
		};
		std::unique_ptr<Generation> live = std::make_unique<Generation>();
		std::vector<std::unique_ptr<Generation>> retired;
		uint64_t version{};

	public:
		PassExecutor& graph() noexcept { return live->graph; }
		PassProfiler& profiler() noexcept { return live->profiler; }
		uint64_t generation() const noexcept { return version; }

		template<class Build>
		void replace(rhi::Device* device, uint32_t slots, Build build, std::shared_ptr<void> owners = {})
		{
			using Status = PassExecutor::Status;
			const auto status = graph().execution().status;
			if (status == Status::recording || status == Status::recorded)
				throw std::logic_error("Cannot replace a graph during recording or before submission");
			auto next = std::make_unique<Generation>();
			next->owners = std::move(owners);
			build(next->graph);
			next->graph.compile();
			if (device)
			{
				next->device = device;
				next->profiler.initialize(*device, next->graph, slots);
			}
			if (live->graph.m_uses.count) retired.push_back(std::move(live));
			live = std::move(next);
			++version;
		}

		template<class Complete>
		void collect(Complete complete)
		{
			std::erase_if(retired, [&](const auto& old) {
				const auto& uses = old->graph.m_uses;
				for (uint32_t i = 0; i < uses.count; ++i)
					if (!complete(uses.tokens[i])) return false;
				return true;
			});
		}

		void shutdownAfterDrain()
		{
			retired.clear();
			live->profiler.shutdown(live->device);
			live->device = nullptr;
			live->graph.m_uses = {};
			live->graph.clear();
			live->owners.reset();
			++version;
		}
	};
}
