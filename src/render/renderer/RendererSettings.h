#pragma once

#include "RendererSupport.h"
#include "../pipelines/FrontierSettings.h"
#include <type_traits>
#include "../../rhi/RHICapabilities.h"

#include <cmath>
#include <optional>
#include <variant>

namespace demo
{
	[[nodiscard]] constexpr RendererType rendererFor(rhi::BackendType backend) noexcept
	{
		switch (backend)
		{
		case rhi::BackendType::d3d12: return RendererType::frontier;
		case rhi::BackendType::vulkan: return RendererType::mobile;
		case rhi::BackendType::metal: return RendererType::hmobile;
		}
		return RendererType::automatic;
	}

	[[nodiscard]] constexpr rhi::BackendType backendFor(RendererType type, rhi::BackendType fallback) noexcept
	{
		switch (type)
		{
		case RendererType::frontier: return fallback == rhi::BackendType::metal ? fallback : rhi::BackendType::d3d12;
		case RendererType::mobile: return fallback == rhi::BackendType::metal ? fallback : rhi::BackendType::vulkan;
		case RendererType::hmobile: return rhi::BackendType::metal;
		default: return fallback;
		}
	}

	[[nodiscard]] constexpr bool supportsBackend(RendererType type, rhi::BackendType backend) noexcept
	{
		return type != RendererType::automatic && (type == rendererFor(backend) ||
		       ((type == RendererType::mobile || type == RendererType::frontier) && backend == rhi::BackendType::metal));
	}

	enum class RenderPath { raster, hybridRT, pathTracing };

	[[nodiscard]] constexpr bool supportsPath(RendererType type, RenderPath path) noexcept
	{
		switch (path)
		{
		case RenderPath::raster: return type == RendererType::mobile || type == RendererType::frontier || type == RendererType::hmobile;
		case RenderPath::hybridRT: return type == RendererType::frontier || type == RendererType::hmobile;
		case RenderPath::pathTracing: return type == RendererType::frontier;
		}
		return false;
	}

	[[nodiscard]] constexpr const char* rendererName(RendererType type) noexcept
	{
		switch (type)
		{
		case RendererType::frontier: return "Frontier";
		case RendererType::mobile: return "Mobile";
		case RendererType::hmobile: return "HMobile";
		default: return "Unknown";
		}
	}

	struct CommonRendererSettings
	{
		std::optional<float> renderScale;
		std::optional<bool> taa;
		std::optional<bool> bloom;
	};

	enum class MobileQuality { performance, balanced, quality };
	inline constexpr MobileQuality kDefaultMobileQuality = MobileQuality::quality;
	struct MobileSettings
	{
		static constexpr RendererType product = RendererType::mobile;
		std::optional<bool> occlusionCulling;
		std::optional<bool> ambientOcclusion;
		std::optional<bool> screenSpaceReflections;
		std::optional<MobileQuality> quality{kDefaultMobileQuality};
	};
	struct HMobileSettings
	{
		static constexpr RendererType product = RendererType::hmobile;
		std::optional<bool> rtgi;
		std::optional<bool> reflections;
		std::optional<bool> rayTracedAO;
		std::optional<bool> directLighting;
		std::optional<bool> probeGI;
		std::optional<bool> probeMultiBounce;
		std::optional<bool> tvb2;
	};

	// Common and raster overrides replace the preceding snapshot. Hybrid feature edits
	// persist in the scene GI configuration until explicitly changed.
	struct RendererSettings
	{
		CommonRendererSettings common;
		std::variant<std::monostate, FrontierSettings, MobileSettings, HMobileSettings> pipeline;
	};

	[[nodiscard]] constexpr const char* validateRenderer(RendererType type, rhi::BackendType backend,
	                                                   const rhi::CapabilityReport& caps) noexcept
	{
		if (!supportsBackend(type, backend))
			return "Renderer and backend do not match";
		if (!caps.coreGraphics || !caps.coreCompute || !caps.coreBindless)
			return "Graphics, compute and bindless resources are required";
		if (!caps.indirect.supports(1, true))
			return "Counted indexed indirect draws are required";
		const auto expected = backend == rhi::BackendType::d3d12 ?
			rhi::IndexedIndirectLayout::drawIndexThenIndexed : rhi::IndexedIndirectLayout::indexed;
		if (caps.indirect.layout != expected)
			return "Indirect command layout does not match the shader ABI";
		return nullptr;
	}

	[[nodiscard]] inline const char* validateSettings(const RendererSettings& settings,
	                                                const RendererSupport& support) noexcept
	{
		if (!support.initialized) return "Renderer is not initialized";
		const auto scale = settings.common.renderScale;
		if (scale && (!std::isfinite(*scale) || *scale < 0.1f || *scale > 1.f))
			return "Render scale must be finite and in [0.1, 1]";
		const auto validateRayOptions = [&](const auto* rt) -> const char*
		{
			if (rt->reflections.value_or(false) && rt->rtgi == false)
				return "Reflections require the RTGI path";
			if (rt->rtgi.value_or(false) && !support.rtgi) return "RTGI pipeline unavailable";
			if (rt->reflections.value_or(false) && !support.reflections) return "Reflection pipeline unavailable";
			if (rt->rayTracedAO.value_or(false) && !support.rayTracedAO) return "RTAO pipeline unavailable";
			if (rt->directLighting.value_or(false) && !support.directLighting) return "Direct lighting pipeline unavailable";
			return nullptr;
		};
		return std::visit([&](const auto& config) -> const char* {
			using Product = std::decay_t<decltype(config)>;
			if constexpr (!std::is_same_v<Product, std::monostate>)
			{
				if (support.type != Product::product) return "Settings belong to another renderer";
				if constexpr (requires { config.validate(support); })
					if (auto error = config.validate(support)) return error;
				if constexpr (requires { config.rtgi; }) return validateRayOptions(&config);
			}
			return nullptr;
		}, settings.pipeline);
	}
}
