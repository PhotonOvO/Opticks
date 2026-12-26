# Only use the CPU scheduler and shader sources. Upstream builds shader
# packages for other APIs and is not needed for native Metal dispatch.
include(FetchContent)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
function(frontier_dependency name repo revision)
  FetchContent_Declare(${name}
    GIT_REPOSITORY https://github.com/${repo}.git
    GIT_TAG ${revision}
    GIT_SUBMODULES ""
    SOURCE_SUBDIR _sources_only)
  FetchContent_MakeAvailable(${name})
  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
frontier_dependency(frontier_nrd NVIDIA-RTX/NRD 8f12a22fc90e6a3c7f5da4c9c3103633c842963a)
frontier_dependency(frontier_mathlib NVIDIA-RTX/MathLib f8a21ea27028f34864f725f65b260a9384d75acb)
frontier_dependency(frontier_sm NVIDIA-RTX/ShaderMake 3f01623a76b092ac127d2debd79a672f55d77665)
frontier_dependency(frontier_neon DLTcollab/sse2neon 2272251cc3ad9cba8b8c47c4065811cfb396b802)

set(nrd_config "${CMAKE_CURRENT_BINARY_DIR}/frontier-sdk")
file(MAKE_DIRECTORY "${nrd_config}/Resources")
configure_file(tools/metal/NRDConfig.hlsli "${nrd_config}/Shaders/NRDConfig.hlsli" COPYONLY)
file(GLOB nrd_sources CONFIGURE_DEPENDS "${frontier_nrd_SOURCE_DIR}/Source/*.cpp")
add_library(frontier_scheduler STATIC ${nrd_sources})
target_compile_features(frontier_scheduler PRIVATE cxx_std_20)
target_compile_definitions(frontier_scheduler PUBLIC NRD_STATIC_LIBRARY=1 PRIVATE
  SPIRV_SREG_OFFSET=0 SPIRV_BREG_OFFSET=2 SPIRV_UREG_OFFSET=3 SPIRV_TREG_OFFSET=20)
target_include_directories(frontier_scheduler SYSTEM PUBLIC "${frontier_nrd_SOURCE_DIR}/Include"
  PRIVATE "${frontier_mathlib_SOURCE_DIR}" "${frontier_sm_SOURCE_DIR}" "${frontier_neon_SOURCE_DIR}"
  "${nrd_config}/Resources" "${nrd_config}/Shaders")
add_executable(frontier_variants tools/metal/nrd_variants.cpp)
target_link_libraries(frontier_variants PRIVATE frontier_scheduler)
set(nrd_header "${SHADER_OUTPUT_DIR}/FrontierNrd.metallib.h")
file(GLOB_RECURSE nrd_shaders CONFIGURE_DEPENDS "${frontier_nrd_SOURCE_DIR}/Shaders/*.hlsl*"
  "${frontier_mathlib_SOURCE_DIR}/*.hlsli")
add_custom_command(OUTPUT "${nrd_header}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${SHADER_OUTPUT_DIR}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/metal/nrd_metallib.py"
    "$<TARGET_FILE:frontier_variants>" "${MGIP_DXC_EXECUTABLE}" "$<TARGET_FILE:mgip_rt_kernel_compile>"
    "${frontier_nrd_SOURCE_DIR}/Shaders" "${frontier_mathlib_SOURCE_DIR}" "${nrd_config}/Shaders" "${nrd_header}"
  DEPENDS frontier_variants mgip_rt_kernel_compile tools/metal/nrd_metallib.py tools/metal/NRDConfig.hlsli ${nrd_shaders}
  VERBATIM)
list(APPEND GENERATED_SHADER_METAL_HEADERS "${nrd_header}")
set(frontier_flags "-I${nrd_config}/Shaders" "-I${frontier_nrd_SOURCE_DIR}/Shaders")
