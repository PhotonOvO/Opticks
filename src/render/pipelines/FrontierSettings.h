#pragma once
#include "../renderer/RendererSupport.h"
#include <cmath>
#include <optional>

namespace demo
{
    struct FrontierHybridSettings
    {
        bool enabled{};
        bool restir{true};
        bool compact{true};
        uint32_t samples{1};
        uint32_t bounces{1};
        float maxDistance{1000.f};
        float bias{0.001f};
        uint32_t view{};
        bool operator==(const FrontierHybridSettings&) const = default;
    };
	struct FrontierSettings
	{
		std::optional<bool> clusteredLighting;
		std::optional<bool> shadowAtlas;
		std::optional<bool> rtgi;
		std::optional<bool> reflections;
		std::optional<bool> rayTracedAO;
		std::optional<bool> directLighting;
        FrontierHybridSettings hybrid{};
        bool tvb2{};

        static constexpr RendererType product = RendererType::frontier;
        const char* validate(const RendererSupport& support) const noexcept
        {
            const auto& h=hybrid;
            if(h.enabled && !support.frontierHybrid)
                return "Frontier HybridRT requires DXR 1.1 and an official NRD 4.18.0 build";
            if(h.enabled && (h.view>15 || h.samples<1 || h.samples>8 || h.bounces<1 || h.bounces>4 ||
                !std::isfinite(h.maxDistance) || !std::isfinite(h.bias) || h.bias<=0 || h.maxDistance<=h.bias))
                return "Invalid Frontier HybridRT trace settings";
            return nullptr;
        }
    };
}
