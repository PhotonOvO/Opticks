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
        bool objectMotion{}, worldCache{}, adaptive{};
        float budgetMs{};
        bool upscale{};
        float resolutionBudgetMs{};
        bool lightTree{};
        uint32_t pathReuse{};
        bool guiding{}, wavefront{};
        float frameBudgetMs{};
        uint32_t seed{};
        uint32_t queueCapacity{262144};
        bool denoise{true};
        uint32_t cacheSlots{131072};
        bool reuseTemporal{true},reuseSpatial{true},reuseValidate{true};
        uint32_t shiftMapping{2};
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
        bool materialBins{};

        static constexpr RendererType product = RendererType::frontier;
        const char* validate(const RendererSupport& support) const noexcept
        {
            const auto& h=hybrid;
            if(h.enabled && !support.frontierHybrid)
                return "Frontier HybridRT requires DXR 1.1 and an official NRD 4.18.0 build";
            if(h.enabled && (!std::isfinite(h.frameBudgetMs) || h.frameBudgetMs<0 || h.frameBudgetMs>200 || !std::isfinite(h.resolutionBudgetMs) || h.resolutionBudgetMs<0 || h.resolutionBudgetMs>200 || !std::isfinite(h.budgetMs) || h.budgetMs<0 || h.budgetMs>100 || h.pathReuse>2 || h.shiftMapping>2 || h.view>37 || h.cacheSlots<64 || h.cacheSlots>262144 || (h.cacheSlots&(h.cacheSlots-1)) || h.seed>16777215u || h.queueCapacity<64 || h.queueCapacity>262144 || h.samples<1 || h.samples>8 || h.bounces<1 || h.bounces>4 ||
                !std::isfinite(h.maxDistance) || !std::isfinite(h.bias) || h.bias<=0 || h.maxDistance<=h.bias))
                return "Invalid Frontier HybridRT trace settings";
            return nullptr;
        }
    };
}
