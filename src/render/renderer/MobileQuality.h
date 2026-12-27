#pragma once
#include "FeatureSelection.h"
#include "RenderTypes.h"
#include "RendererSettings.h"
#include <string_view>

namespace demo {


inline MobileQuality parseMobileQuality(std::string_view name)
{
    if(name == "Performance") return MobileQuality::performance;
    if(name == "Balanced") return MobileQuality::balanced;
    if(name == "Quality") return MobileQuality::quality;
    throw std::invalid_argument("Expected Performance, Balanced or Quality");
}

inline ScreenFeatures mobileScreenFeatures(MobileQuality tier)
{
    return {.gtao = tier != MobileQuality::performance, .ssr = false, .bloom = true, .history = true};
}

inline void applyMobileQuality(MobileQuality tier, DebugPassOptions& options)
{
    const bool fast = tier == MobileQuality::performance;
    const bool high = tier == MobileQuality::quality;
    options.enableIBL = true;
    options.enablePostProcessing = true;
    options.enableColorGrading = true;
    options.enableTAA = true;
#ifdef MGIP_TILE_DEFERRED
    options.mobileSgsr2 = true;
#endif
    options.enableBloom = true;
    options.enableSSR = false;
    options.enableAO = !fast;
    options.enableAdaptiveExposure = high;
    options.iblIntensity = 0.55f;
    options.aoRadius = high ? 14.f : 9.f;
    options.aoIntensity = high ? 1.1f : 0.85f;
    options.bloomThreshold = 1.15f;
    options.bloomIntensity = fast ? 0.07f : 0.12f;
    options.postExposure = 1.05f;
    options.colorContrast = 1.04f;
    options.colorSaturation = 1.06f;
    options.taaCatmullRom = high;
    options.taaFilterInput = !fast;
    options.taaVarianceClip = !fast;
    options.taaBlendWeight = high ? 0.88f : 0.8f;
    options.renderScale = high ? 1.f : (fast ? 0.65f : 0.8f);
}
} // namespace demo
