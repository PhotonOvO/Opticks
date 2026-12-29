#pragma once

#include "json.hpp"
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace demo::rhi::d3d12 {

inline nlohmann::json readBlenderPackage(const std::filesystem::path& archive)
{
  // Use the binary stream adapter. C++20 libraries need not provide
  // std::char_traits<uint8_t> for a vector<uint8_t> input iterator.
  std::ifstream input(archive, std::ios::binary);
  if(!input)
    throw std::runtime_error("Cannot open DX12 shader archive: " + archive.string());
  return nlohmann::json::from_cbor(input);
}

inline void writeBlenderPackage(const std::filesystem::path& output, const nlohmann::json& package)
{
  const auto data = nlohmann::json::to_cbor(package);
  std::ofstream out(output, std::ios::binary);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out.write(reinterpret_cast<const char*>(data.data()), data.size());
  out.close();
  if(readBlenderPackage(output) != package)
    throw std::runtime_error("Packed DX12 shaders and reflection metadata did not round trip");
}

} // namespace demo::rhi::d3d12
