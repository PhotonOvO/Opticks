#pragma once
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
namespace demo
{
	struct ScreenFeatures
	{
		bool gtao{true};
		bool ssr{true};
		bool bloom{true};
		bool history{true};
		bool operator==(const ScreenFeatures&) const = default;
		[[nodiscard]] constexpr bool any() const noexcept { return gtao || ssr; }
	};

	// Only used during product assembly. Physical views are resolved for each frame.
	enum class Signal : uint8_t { depth, normal, camera, history, occlusion, reflection, count };
	class FeatureLinks
	{
		std::array<const char*, static_cast<size_t>(Signal::count)> producers{};
		static constexpr const char* names[] = {"depth", "normal", "camera", "history", "occlusion", "reflection"};
	public:
		void publish(Signal slot, const char* producer)
		{
			auto& previous = producers.at(static_cast<size_t>(slot));
			if (!producer) throw std::invalid_argument("Missing feature producer");
			if (previous) throw std::logic_error(std::string(producer) + " conflicts with " + previous +
			                                   " for " + names[static_cast<size_t>(slot)]);
			previous = producer;
		}
		[[nodiscard]] bool available(Signal slot) const { return producers.at(static_cast<size_t>(slot)) != nullptr; }
		void require(Signal slot, const char* consumer) const
		{
			if (!available(slot)) throw std::logic_error(std::string(consumer) + " missing producer for " +
			                                           names[static_cast<size_t>(slot)]);
		}
		void connectScreen(ScreenFeatures selected)
		{
			if (selected.gtao)
			{
				require(Signal::depth, "GTAO");
				require(Signal::normal, "GTAO");
				publish(Signal::occlusion, "GTAO");
			}
			if (selected.ssr)
			{
				require(Signal::depth, "SSR");
				require(Signal::normal, "SSR");
				require(Signal::camera, "SSR");
				require(Signal::history, "SSR");
				publish(Signal::reflection, "SSR");
			}
		}
	};
}
