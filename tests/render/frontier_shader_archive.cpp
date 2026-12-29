// Exercise the exact reader and writer used by MGIPShaderBuild and the
// D3D12 Blender library, including on hosts without a D3D12 device.
#include "../../src/rhi/d3d12/BlenderShaderArchive.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <set>
#include <string_view>
#include <iostream>
#include <iterator>
#include <vector>

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace demo::rhi::d3d12;

static Json reflection(const fs::path& path)
{
  std::ifstream file(path);
  if(!file) throw std::runtime_error("No reflection " + path.string());
  return Json::parse(file);
}

static void expectFailure(const fs::path& file)
{
  try { (void)readBlenderPackage(file); }
  catch(const std::exception&) { return; }
  throw std::runtime_error("Accepted missing or malformed shader archive");
}

static std::string bytesOf(const fs::path& path)
{
  std::ifstream stream(path, std::ios::binary);
  if(!stream) throw std::runtime_error("Missing file " + path.string());
  return std::string(std::istreambuf_iterator<char>{stream}, {});
}

// Check the container directory, not just the shared DXBC magic. The byte
// range advertised by every chunk must fit in the packaged binary.
static bool validDxil(const Json::binary_t& bytes)
{
  if(bytes.size() < 36 || std::memcmp(bytes.data(), "DXBC", 4) != 0) return false;
  const auto word = [&](size_t i) -> uint32_t {
    return uint32_t(bytes[i]) | (uint32_t(bytes[i+1]) << 8) | (uint32_t(bytes[i+2]) << 16) |
           (uint32_t(bytes[i+3]) << 24);
  };
  const auto count = word(28);
  if(word(24) != bytes.size() || count > (bytes.size()-32)/4) return false;
  bool dxil = false;
  for(size_t i = 0; i < count; ++i)
  {
    const size_t offset = word(32+4*i);
    if(offset < 32+size_t(count)*4 || offset > bytes.size()-8 || word(offset+4) > bytes.size()-offset-8)
      return false;
    if(std::memcmp(bytes.data()+offset, "DXIL", 4) == 0 && word(offset+4) >= 24) dxil = true;
  }
  return dxil;
}

// Independently reproduce the runtime lookup for the packaged Blender
// shaders. Specialization IDs do not survive compilation in the Slang JSON.
static void verifyArchive(const fs::path& file, const fs::path& list, const fs::path& autogen,
                          const fs::path& sources, const fs::path& inventory)
{
  const auto package = readBlenderPackage(file);
  std::ifstream manifest(list);
  std::set<std::string> expected;
  Json interfaces = Json::object();
  std::string name, stage, entry;
  size_t entries = 0;
  while(manifest >> name >> stage >> entry)
  {
    const auto spv = bytesOf(autogen/(name+".spv"));
    if(spv.size() < 20 || std::memcmp(spv.data(), "\x03\x02\x23\x07", 4))
      throw std::runtime_error("Invalid SPIR-V " + name);
    std::vector<std::string> variants{""};
    if(stage == "fragment" && bytesOf(sources/name).find("DEMO_SPECIALIZATION_0") != std::string::npos)
    {
      variants.emplace_back(" -DDEMO_SPECIALIZATION_0=0");
      variants.emplace_back(" -DDEMO_SPECIALIZATION_0=1");
    }
    for(const auto& variant : variants)
    {
      uint64_t hash = 1469598103934665603ull;
      for(unsigned char b : spv+variant) hash = (hash ^ b) * 1099511628211ull;
      const auto key = std::to_string(hash)+"/"+stage+"/"+entry;
      const auto& record = package.at(key);
      if(!expected.insert(key).second || record.at("name") != name || !validDxil(record.at("dxil").get_binary()))
        throw std::runtime_error("Duplicate or invalid shader " + key);
      for(const auto* format : {"dx","spv"})
      {
        const auto& points = record.at(format).at("entryPoints");
        if(points.size() != 1 || points.at(0).at("name") != entry || points.at(0).at("stage") != stage)
          throw std::runtime_error("Mismatched entry point " + key + " in " + format);
        // Keep the specialization string. Its SPIR-V hash can change across
        // revisions even when the stage and all bindings are unchanged.
        if(!inventory.empty())
          interfaces[name + "/" + stage + "/" + entry + variant][format] = record.at(format);
      }
    }
    ++entries;
  }
  if(!manifest.eof() || !entries || expected.size() != package.size())
    throw std::runtime_error("Incomplete manifest or extra shader");
  if(!inventory.empty())
  {
    if(interfaces.size() != expected.size()) throw std::runtime_error("Duplicate shader variant");
    std::ofstream out(inventory, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << interfaces.dump() << '\n';
    out.close();
  }
  std::cout << entries << " entry points, " << expected.size() << " DXIL variants with reflection verified\n";
}

int main(int argc, char** argv)
{
  try
  {
    if((argc == 6 || argc == 7) && std::string_view(argv[1]) == "--verify")
    {
      verifyArchive(argv[2], argv[3], argv[4], argv[5], argc==7 ? argv[6] : "");
      return 0;
    }
    if(argc > 2) throw std::runtime_error("Invalid archive check arguments");
    auto package = Json::object();
    std::vector<uint8_t> bytes(256);
    for(size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(i);
    package["main"] = {{"dxil", Json::binary(bytes)}, {"name","test.slang"},
                       {"dx",{{"bindings",{0,1,32}}}}, {"spv",Json::array()}};
    if(argc == 2)
    {
      for(const auto& entry : fs::directory_iterator(argv[1]))
      {
        auto path = entry.path();
        if(path.extension() != ".dxil") continue;
        std::ifstream stream(path, std::ios::binary);
        if(!stream) throw std::runtime_error("Missing shader");
        const std::vector<uint8_t> shader(std::istreambuf_iterator<char>{stream}, {});
        if(shader.size() < 4 || std::string(shader.begin(),shader.begin()+4) != "DXBC")
          throw std::runtime_error("Invalid DXIL container");
        const auto key = path.stem().string();
        auto base = path.parent_path()/path.stem();
        package[key] = {{"dxil",Json::binary(shader)}, {"name",key},
                        {"dx",reflection(base.string()+".dx.json")},
                        {"spv",reflection(base.string()+".spv.json")}};
      }
      if(package.size() == 1) throw std::runtime_error("Empty DXIL fixture");
    }
    const auto dir = fs::temp_directory_path() /
      ("frontier-cbor-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if(!fs::create_directory(dir)) throw std::runtime_error("Cannot isolate archive test");
    const auto file = dir / "MGIPShaders.cbor";
    expectFailure(file);
    writeBlenderPackage(file, package);
    auto loaded = readBlenderPackage(file);
    const auto& binary = loaded.at("main").at("dxil").get_binary();
    if(loaded != package || !std::equal(bytes.begin(),bytes.end(),binary.begin(),binary.end()))
      throw std::runtime_error("Changed binary data or reflection");
    const auto length = fs::file_size(file);
    std::ofstream(file, std::ios::app|std::ios::binary).put('\0');
    expectFailure(file);
    fs::resize_file(file, length - 1);
    expectFailure(file);
    fs::remove(file);
    fs::remove(dir);
    std::cout << "DXIL " << package.size()-1 << " plus all 256 bytes, " << length
              << " bytes round trip, missing, trailing and truncated rejected\n";
  }
  catch(const std::exception& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
