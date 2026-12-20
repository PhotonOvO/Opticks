#pragma once
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace demo {
// OpenEXR v2, single part, increasing scanlines, uncompressed planar HALF.
inline bool writeLinearExr(std::FILE *file, uint32_t w, uint32_t h,
                           const uint16_t *rgba) {
  static_assert(std::endian::native == std::endian::little);
  if (!w || !h || w > 0x7fffffffu / 6u || h > 0x7fffffffu)
    return false;
  std::vector<uint8_t> header;
  const auto append = [&](const void *src, size_t size) {
    auto bytes = static_cast<const uint8_t *>(src);
    header.insert(header.end(), bytes, bytes + size);
  };
  const auto word = [&](uint32_t value) { append(&value, 4); };
  const auto string = [&](const char *value) {
    append(value, std::strlen(value) + 1);
  };
  const auto attr = [&](const char *name, const char *type, uint32_t size) {
    string(name);
    string(type);
    word(size);
  };
  word(20000630);
  word(2);
  attr("channels", "chlist", 55);
  for (auto name : {"B", "G", "R"}) {
    string(name);
    word(1);
    word(0);
    word(1);
    word(1);
  }
  header.push_back(0);
  attr("compression", "compression", 1);
  header.push_back(0);
  for (auto window : {"dataWindow", "displayWindow"}) {
    attr(window, "box2i", 16);
    word(0);
    word(0);
    word(w - 1);
    word(h - 1);
  }
  attr("lineOrder", "lineOrder", 1);
  header.push_back(0);
  attr("pixelAspectRatio", "float", 4);
  word(std::bit_cast<uint32_t>(1.f));
  attr("screenWindowCenter", "v2f", 8);
  word(0);
  word(0);
  attr("screenWindowWidth", "float", 4);
  word(std::bit_cast<uint32_t>(1.f));
  header.push_back(0);
  const uint32_t size = w * 6;
  uint64_t offset = header.size() + 8ull * h;
  for (uint32_t y = 0; y < h; ++y) {
    append(&offset, 8);
    offset += 8ull + size;
  }
  if (std::fwrite(header.data(), 1, header.size(), file) != header.size())
    return false;
  std::vector<uint16_t> row(size / 2);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t c = 0; c < 3; ++c)
      for (uint32_t x = 0; x < w; ++x)
        row[c * w + x] = rgba[(size_t(y) * w + x) * 4 + 2 - c];
    if (!std::fwrite(&y, 4, 1, file) || !std::fwrite(&size, 4, 1, file) ||
        std::fwrite(row.data(), 1, size, file) != size)
      return false;
  }
  return true;
}
} // namespace demo
