#pragma once

namespace demo {
inline constexpr bool useMobileTextureSidecars =
#if defined(__ANDROID__) || defined(DEMO_PLATFORM_IOS)
    true;
#else
    false;
#endif

inline constexpr const char* textureSidecarSuffix(bool mobile = useMobileTextureSidecars)
{
    return mobile ? ".mobile.ktx2" : ".ktx2";
}
} // namespace demo
