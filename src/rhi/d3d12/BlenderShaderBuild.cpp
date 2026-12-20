#include <cstdio>
#include <filesystem>
#include <string_view>

namespace demo::rhi::d3d12 {
void buildBlenderShaders(const std::filesystem::path&, const std::filesystem::path&, bool);
}

int main(int argc, char** argv)
{
  if(argc != 4) return 2;
  try
  {
    demo::rhi::d3d12::buildBlenderShaders(argv[1], argv[2], std::string_view(argv[3]) == "1");
    return 0;
  }
  catch(const std::exception& error)
  {
    std::fprintf(stderr, "Blender DXIL build failed: %s\n", error.what());
    return 1;
  }
}
