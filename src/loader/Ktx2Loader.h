#pragma once
#include "TextureSidecar.h"

#include "../core/Common.h"
#include "../rhi/RHITypes.h"   // rhi::TextureFormat — portable, no Vulkan dependency

#include <filesystem>
#include <string>
#include <vector>

namespace demo {

class Ktx2Loader
{
public:
  enum class SidecarKind : uint8_t
  {
    bc7,
    astc,
  };

  struct Ktx2Texture
  {
    rhi::TextureFormat      format{rhi::TextureFormat::undefined};
    uint32_t                width{0};
    uint32_t                height{0};
    uint32_t                mipLevels{0};
    std::vector<uint64_t>   mipOffsets;   // uint64_t (was platform size type, zero semantic change)
    std::vector<uint64_t>   mipSizes;     // same
    std::vector<uint8_t>    data;
  };

  // Desktop looks for "<stem>.ktx2" (BC7) beside the source image. Android and
  // iOS look for "<stem>.mobile.ktx2" (ASTC) beside the same source image. The
  // explicit kind overload keeps selection testable and lets callers override
  // the platform default when packaging a different target.
  [[nodiscard]] static constexpr SidecarKind defaultSidecarKind() noexcept
  {
    return useMobileTextureSidecars ? SidecarKind::astc : SidecarKind::bc7;
  }

  [[nodiscard]] static std::filesystem::path buildSidecarPath(
      const std::filesystem::path& sourceDirectory,
      const std::string& imageUri,
      SidecarKind kind = defaultSidecarKind());

  bool load(const std::filesystem::path& filepath, Ktx2Texture& outTexture);
  bool loadFromMemory(const uint8_t* data, size_t size, Ktx2Texture& outTexture);
  [[nodiscard]] const std::string& getLastError() const { return m_lastError; }

private:
  std::string m_lastError;
};

}  // namespace demo
