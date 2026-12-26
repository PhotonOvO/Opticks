#pragma once
#include <cstdint>
namespace demo::frame_detail
{
	inline constexpr bool kEnableShippingVisibilitySort = true;
	inline constexpr uint32_t kVisibilitySortCategoryMask = 0xc0000000u;
	inline constexpr uint32_t kVisibilitySortKeyMask = 0x3fffffffu;
	inline constexpr uint32_t kVisibilitySortCategoryOpaque = 0x00000000u;
	inline constexpr uint32_t kVisibilitySortCategoryAlpha = 0x40000000u;
	inline constexpr uint32_t kVisibilitySortCategoryTransparent = 0x80000000u;
	inline constexpr uint32_t kMobileMaxTransparentDraws = 2048u;
#ifdef HMOBILE_APPLE_TILE
	// Reverse-Z with a near plane of 0.0001 times the scene radius.
	inline constexpr float kHiZDepthEpsilon = 1.0e-5f;
#else
	inline constexpr float kHiZDepthEpsilon = 2.0e-3f;
#endif
	inline constexpr float kHiZConservativeRadiusScale = 1.1f;
	inline constexpr float kHiZConservativeRadiusBias = 0.1f;
	inline constexpr float kHiZNearRejectEpsilon = 1.0e-4f;
	inline constexpr float kHiZLargeObjectFootprintThreshold = 192.0f;
	inline constexpr float kHiZFastCameraFallbackDistance = 8.0f;
	inline uint32_t nextPowerOfTwo(uint32_t value)
		{
			if (value <= 1u)
			{
				return 1u;
			}

			--value;
			value |= value >> 1u;
			value |= value >> 2u;
			value |= value >> 4u;
			value |= value >> 8u;
			value |= value >> 16u;
			return value + 1u;
		}

}
