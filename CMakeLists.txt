cmake_minimum_required(VERSION 3.27)

# These hooks execute arbitrary caller-controlled CMake before or around
# project(). A build-time check cannot defend its own ordering edge if such a
# hook cancels deferred finalization, so reject them during configure.
foreach(DEMO_INJECTION_CHANNEL IN ITEMS
    CMAKE_PROJECT_INCLUDE
    CMAKE_PROJECT_INCLUDE_BEFORE
    CMAKE_PROJECT_TOP_LEVEL_INCLUDES)
  if(DEFINED ${DEMO_INJECTION_CHANNEL}
     AND NOT "${${DEMO_INJECTION_CHANNEL}}" STREQUAL "")
    message(FATAL_ERROR
      "The production build dependency gate forbids ${DEMO_INJECTION_CHANNEL}")
  endif()
endforeach()

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(DEMO_PLATFORM_IOS ON)
  if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "26.0" CACHE STRING
      "Minimum iOS version required by the Metal 4 backend")
  endif()
else()
  set(DEMO_PLATFORM_IOS OFF)
endif()

if(POLICY CMP0184 AND CMAKE_HOST_WIN32)
  cmake_policy(SET CMP0184 NEW)
endif()

project(Opticks VERSION 1.0 LANGUAGES C CXX)
if(DEMO_PLATFORM_IOS)
  if(HMOBILE_SCENE_DIR)
    enable_language(OBJCXX)
    # Xcode can inherit an empty Release flag set from a failed compiler probe.
    if(CMAKE_GENERATOR STREQUAL "Xcode")
      foreach(lang C CXX OBJC OBJCXX)
        if(NOT CMAKE_${lang}_FLAGS_RELEASE)
          set(CMAKE_${lang}_FLAGS_RELEASE "-O3 -DNDEBUG")
        endif()
      endforeach()
    endif()
  endif()
  option(HMOBILE_CINEMATIC "Bistro quality-first iOS lighting and post processing" OFF)
  option(HMOBILE_APPLE_TILE "Specialize this iOS build for HMobile probe-only tile lighting" OFF)
endif()

option(BUILD_TESTING "Build test targets" OFF)
include(CTest)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "Required by the build dependency gate" FORCE)

include(FetchContent)

if(APPLE)
  option(DEMO_ENABLE_METAL4 "Build the Metal 4 RHI backend" ON)
else()
  option(DEMO_ENABLE_METAL4 "Build the Metal 4 RHI backend" OFF)
endif()
if(DEMO_ENABLE_METAL4 AND NOT APPLE)
  message(FATAL_ERROR "DEMO_ENABLE_METAL4 is supported only on Apple platforms")
endif()

if(DEMO_PLATFORM_IOS)
  option(DEMO_ENABLE_VULKAN "Build the Vulkan RHI backend" OFF)
else()
  option(DEMO_ENABLE_VULKAN "Build the Vulkan RHI backend" ON)
endif()
if(ANDROID AND NOT DEMO_ENABLE_VULKAN)
  message(FATAL_ERROR "The Android target currently requires the Vulkan RHI backend")
endif()

set(DEMO_METAL_CPP_COMMIT "9a8bc57c0318b84863bec2faf6605594877c5f5d")
set(DEMO_METAL_CPP_SHA256 "46736574f7afd977d7d35a13aa781edb595a43650d437b50f5779ec750879530")

if(APPLE AND DEMO_ENABLE_METAL4)
  if(DEMO_PLATFORM_IOS)
    string(TOLOWER "${CMAKE_OSX_SYSROOT}" DEMO_OSX_SYSROOT_LOWER)
    if(DEMO_OSX_SYSROOT_LOWER MATCHES "iphonesimulator")
      set(DEMO_METAL_SDK "iphonesimulator")
    else()
      set(DEMO_METAL_SDK "iphoneos")
      set(DEMO_METAL_TARGET_FLAGS -target "air64-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
    set(DEMO_METAL_PLATFORM_NAME "iOS")
  else()
    set(DEMO_METAL_SDK "macosx")
    set(DEMO_METAL_PLATFORM_NAME "macOS")
  endif()

  execute_process(
    COMMAND xcrun --sdk "${DEMO_METAL_SDK}" --show-sdk-version
    OUTPUT_VARIABLE DEMO_APPLE_SDK_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE DEMO_APPLE_SDK_QUERY_RESULT
  )
  if(NOT DEMO_APPLE_SDK_QUERY_RESULT EQUAL 0 OR DEMO_APPLE_SDK_VERSION VERSION_LESS 26.0)
    message(FATAL_ERROR
      "The Metal 4 backend requires the ${DEMO_METAL_PLATFORM_NAME} 26 SDK. "
      "Configure with DEVELOPER_DIR pointing at Xcode 26 or newer.")
  endif()
  if(DEMO_PLATFORM_IOS AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 26.0)
    message(FATAL_ERROR
      "The current Metal 4 backend requires CMAKE_OSX_DEPLOYMENT_TARGET=26.0 or newer")
  endif()

  FetchContent_Declare(
    metal_cpp
    URL "https://github.com/bkaradzic/metal-cpp/archive/${DEMO_METAL_CPP_COMMIT}.tar.gz"
    URL_HASH "SHA256=${DEMO_METAL_CPP_SHA256}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_GetProperties(metal_cpp)
  if(NOT metal_cpp_POPULATED)
    FetchContent_Populate(metal_cpp)
  endif()
  add_library(metal_cpp_headers INTERFACE)
  target_include_directories(metal_cpp_headers INTERFACE "${metal_cpp_SOURCE_DIR}")

  find_library(DEMO_METAL_FRAMEWORK Metal REQUIRED)
  find_library(DEMO_QUARTZCORE_FRAMEWORK QuartzCore REQUIRED)
  find_library(DEMO_FOUNDATION_FRAMEWORK Foundation REQUIRED)
  find_library(DEMO_COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
  find_library(DEMO_METALFX_FRAMEWORK MetalFX REQUIRED)

  set(DEMO_METAL4_GENERATED_INCLUDE_DIR
    "${CMAKE_CURRENT_BINARY_DIR}/_metal4")
  file(MAKE_DIRECTORY "${DEMO_METAL4_GENERATED_INCLUDE_DIR}")

  set(DEMO_METAL4_SOURCES
    src/rhi/metal/Metal4Availability.h
    src/rhi/metal/Metal4Availability.cpp
    src/rhi/metal/Metal4Contract.h
    src/rhi/metal/Metal4Contract.cpp
    src/rhi/metal/MetalCpp.cpp
    src/rhi/metal/MetalCommon.h
    src/rhi/metal/MetalResourceTable.h
    src/rhi/metal/MetalResourceTable.cpp
    src/rhi/metal/MetalQueue.h
    src/rhi/metal/MetalQueue.cpp
    src/rhi/metal/MetalCommandAllocator.h
    src/rhi/metal/MetalCommandAllocator.cpp
    src/rhi/metal/MetalCommandBuffer.h
    src/rhi/metal/MetalCommandBuffer.cpp
    src/rhi/metal/MetalSurface.h
    src/rhi/metal/MetalSurface.cpp
    src/rhi/metal/MetalDevice.h
    src/rhi/metal/MetalDevice.cpp
    src/rhi/metal/MetalPipelines.h
    src/rhi/metal/MetalPipelines.cpp
    src/rhi/metal/MetalSwapchain.h
    src/rhi/metal/MetalSwapchain.cpp
    src/rhi/metal/MetalFXTemporalUpscaler.h
    src/rhi/metal/MetalFXTemporalUpscaler.cpp
    src/rhi/metal/MetalFXFrameGeneration.h
    src/rhi/metal/MetalFXFrameGeneration.cpp
    src/rhi/metal/MetalAccelerationStructureUtils.h
    src/rhi/metal/MetalMscDescriptorBridge.h
    src/rhi/metal/MetalMscDescriptorBridge.cpp
  )

  function(demo_configure_metal4_target target_name)
    target_include_directories(${target_name} PRIVATE
      "${CMAKE_CURRENT_LIST_DIR}"
      "${metal_cpp_SOURCE_DIR}"
      "${DEMO_METAL4_GENERATED_INCLUDE_DIR}"
      "/usr/local/include"
    )
    target_compile_definitions(${target_name} PUBLIC DEMO_HAS_METAL4=1)
    target_compile_options(${target_name} PRIVATE
      $<$<COMPILE_LANGUAGE:CXX>:-fblocks>
    )
    target_link_libraries(${target_name} PUBLIC
      metal_cpp_headers
      "${DEMO_METAL_FRAMEWORK}"
      "${DEMO_QUARTZCORE_FRAMEWORK}"
      "${DEMO_FOUNDATION_FRAMEWORK}"
      "${DEMO_COREFOUNDATION_FRAMEWORK}"
      "${DEMO_METALFX_FRAMEWORK}"
    )
  endfunction()
endif()

# FetchContent creates an empty cache entry itself; only a non-empty value
# redirects dependency resolution and therefore constitutes an override.
if((DEFINED FETCHCONTENT_SOURCE_DIR_IMGUI AND NOT "${FETCHCONTENT_SOURCE_DIR_IMGUI}" STREQUAL "")
   OR (DEFINED ENV{FETCHCONTENT_SOURCE_DIR_IMGUI} AND NOT "$ENV{FETCHCONTENT_SOURCE_DIR_IMGUI}" STREQUAL ""))
  message(FATAL_ERROR "FETCHCONTENT_SOURCE_DIR_IMGUI overrides are forbidden by the dependency identity contract")
endif()


FetchContent_Declare(
  tinygltf
  GIT_REPOSITORY https://github.com/syoyo/tinygltf.git
  GIT_TAG v2.9.3
)
set(TINYGLTF_BUILD_LOADER_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_VALIDATION_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_GL_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_VALIDATION_TESTS OFF CACHE BOOL "" FORCE)
set(TINYGLTF_INSTALL OFF CACHE BOOL "" FORCE)
set(TINYGLTF_HEADER_ONLY ON CACHE BOOL "Use explicitly owned TinyGLTF implementation translation units" FORCE)
FetchContent_MakeAvailable(tinygltf)

FetchContent_Declare(
  glm
  GIT_REPOSITORY https://github.com/g-truc/glm.git
  GIT_TAG master
)
FetchContent_MakeAvailable(glm)

add_library(opticks_gltf_source STATIC
  src/loader/AnimationPlayback.cpp
  src/loader/AnimationPlayback.h
  src/loader/TinyGltfImplementation.cpp
  src/loader/GltfIoPaths.h
  src/loader/GltfSourceReader.cpp
  src/loader/GltfSource.h
  src/loader/GltfValidator.cpp)
target_include_directories(opticks_gltf_source PUBLIC
  "${CMAKE_CURRENT_LIST_DIR}")
target_compile_features(opticks_gltf_source PUBLIC cxx_std_20)
target_link_libraries(opticks_gltf_source PRIVATE tinygltf)

if(WIN32
   AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
   AND POLICY CMP0184
   AND NOT DEFINED CMAKE_MSVC_RUNTIME_CHECKS
   AND NOT CMAKE_CXX_FLAGS_DEBUG MATCHES "[-/]RTC"
   AND NOT CMAKE_CXX_FLAGS MATCHES "[-/]RTC")
  # Windows Debug editor saves took 75.160 s and 73.787 s. Fresh Windows
  # MSVC CMake 4+ builds reject /RTC1 with /O2 (D8016), and /RTC- does not
  # work. Clear runtime checks only for this target, then restore /RTC1 per
  # source; TinyGLTF alone gets /O2 in Debug to keep editor saves usable.
  # Existing caches and custom runtime-check flags bypass this block.
  set_target_properties(opticks_gltf_source PROPERTIES
    MSVC_RUNTIME_CHECKS "")
  get_target_property(gltf_source_files opticks_gltf_source SOURCES)
  foreach(source IN LISTS gltf_source_files)
    if(source STREQUAL "src/loader/TinyGltfImplementation.cpp"
       OR source MATCHES "/src/loader/TinyGltfImplementation[.]cpp$")
      set_property(SOURCE "${source}" APPEND PROPERTY COMPILE_OPTIONS
        "$<$<CONFIG:Debug>:/O2>"
        "$<$<CONFIG:Debug>:/Ob2>")
    elseif(source MATCHES "[.]cpp$")
      set_property(SOURCE "${source}" APPEND PROPERTY COMPILE_OPTIONS
        "$<$<CONFIG:Debug>:/RTC1>")
    endif()
  endforeach()
endif()

option(USE_SLANG "Use Slang shaders instead of GLSL" ON)
if(APPLE AND DEMO_ENABLE_METAL4 AND NOT USE_SLANG)
  message(FATAL_ERROR
    "The Metal 4 backend requires Slang as the shader source authority")
endif()
if(USE_SLANG)
  message(STATUS "Shader Authority: Slang is the single source of truth")
  message(STATUS "  - Slang compilation: ENABLED")
  message(STATUS "  - Reflection metadata: ENABLED")
  message(STATUS "  - GLSL compilation: DISABLED (compatibility mode only)")
else()
  message(WARNING "Shader Authority: GLSL mode is NOT RECOMMENDED for production")
  message(WARNING "  - Slang compilation: DISABLED")
  message(WARNING "  - Reflection metadata: DISABLED")
  message(WARNING "  - This mode is for testing only, not for authoritative shader contracts")
endif()

option(USE_SLANG "Use Slang shaders instead of GLSL" ON)
# GLSL remains a compatibility-only, non-authoritative shader path.
option(VK_SEMAPHORE_DEBUG "Enable semaphore debugging logs" OFF)
if(WIN32)
  option(DEMO_ENABLE_D3D12 "Build the Direct3D 12 RHI foundation on Windows" ON)
else()
  option(DEMO_ENABLE_D3D12 "Build the Direct3D 12 RHI foundation on Windows" OFF)
endif()
if(DEMO_ENABLE_D3D12 AND NOT WIN32)
  message(FATAL_ERROR "DEMO_ENABLE_D3D12 is supported only on Windows")
endif()
if(MSVC)
    add_compile_options(/utf-8)
    # Debug objects of the large render translation units exceed the default
    # 65k section limit (C1128); /bigobj raises it without changing codegen.
    add_compile_options(/bigobj)
endif()

set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")
include(CompilerSlangShader)
include(CompilerGlslShader)
include(DownloadPackage)
set(DEMO_VULKAN_HEADER_DIR "" CACHE PATH "Optional Vulkan header directory to use before the platform SDK headers")
if(DEMO_ENABLE_VULKAN)
  find_package(Vulkan REQUIRED)
endif()
if(DEMO_ENABLE_VULKAN AND DEMO_VULKAN_HEADER_DIR)
  include_directories(BEFORE "${DEMO_VULKAN_HEADER_DIR}")
endif()
if(ANDROID)
  add_compile_definitions(VK_USE_PLATFORM_ANDROID_KHR)
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -u ANativeActivity_onCreate")
  if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_definitions(NDEBUG)
  endif()

endif()
include(cmake/MobileRaster.cmake)
if(DEMO_PLATFORM_IOS AND HMOBILE_APPLE_TILE AND EXISTS "${HMOBILE_SCENE_DIR}/actor.skin")
  set(HMOBILE_DANCE ON)
  add_compile_definitions(MGIP_GPU_SKINNING=1 MGIP_DYNAMIC_CSM=1)
endif()

function(opticks_enable_dance target)
    # Ozz 0.14 reads the v6 animation / v2 skeleton archives supplied with this scene.
    foreach(part tools fbx gltf samples tests howtos data)
      set(ozz_build_${part} OFF CACHE BOOL "" FORCE)
    endforeach()
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    FetchContent_Declare(ozz
      URL https://github.com/guillaumeblanc/ozz-animation/archive/7fd3642f170f8ecaa31e911267e838eaf149b462.tar.gz
      EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(ozz)
    configure_file("${ozz_SOURCE_DIR}/LICENSE.md" "${CMAKE_BINARY_DIR}/_deps/ozz-license.txt" COPYONLY)
    target_sources(${target} PRIVATE src/animation/AnimationPlayer.cpp)
    target_include_directories(${target} PRIVATE "${ozz_SOURCE_DIR}/include")
    target_link_libraries(${target} PRIVATE ozz_animation ozz_base)
endfunction()
if(USE_SLANG)
  set(Slang_VERSION "2026.3.1")
  file(GLOB DEMO_STALE_SLANG_DIRS "${CMAKE_BINARY_DIR}/_deps/Slang-*")
  foreach(DEMO_STALE_SLANG_DIR IN LISTS DEMO_STALE_SLANG_DIRS)
    if(IS_DIRECTORY "${DEMO_STALE_SLANG_DIR}"
       AND NOT EXISTS "${DEMO_STALE_SLANG_DIR}/bin"
       AND NOT EXISTS "${DEMO_STALE_SLANG_DIR}/include")
      file(REMOVE_RECURSE "${DEMO_STALE_SLANG_DIR}")
    endif()
  endforeach()
  find_package(Slang REQUIRED)
endif()
if(NOT ANDROID)
  FetchContent_Declare(
    SDL
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.4.14
  )
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(SDL)
endif()
# volk is linked unconditionally by opticks_renderer, so it needs Vulkan headers even
# in Metal-only builds (iOS has no local Vulkan SDK for FindVulkan to use).
if(NOT DEMO_ENABLE_VULKAN)
  FetchContent_Declare(
    VulkanHeaders
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG v1.4.368
  )
  FetchContent_MakeAvailable(VulkanHeaders)
  set(VULKAN_HEADERS_INSTALL_DIR "${vulkanheaders_SOURCE_DIR}" CACHE PATH
    "Vulkan headers for volk in Metal-only builds" FORCE)
endif()
FetchContent_Declare(volk GIT_REPOSITORY https://github.com/zeux/volk.git GIT_TAG master)
FetchContent_MakeAvailable(volk)
FetchContent_Declare(
  meshoptimizer
  GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
  GIT_TAG v0.23
)
FetchContent_MakeAvailable(meshoptimizer)

# Tracy profiler. On by default so a plain build can be profiled without a second build tree; the
# client only costs a socket listener until a GUI connects, and the instrumentation is what the
# frame timeline needs. Set -DDEMO_ENABLE_TRACY=OFF to build without it.
option(DEMO_ENABLE_TRACY "Build with the Tracy frame profiler client" ON)
if(DEMO_ENABLE_TRACY)
  # Tracy gates its own implementation on this variable and defaults it to OFF, which would build a
  # client library without any of the code the instrumented translation units reference. Set it
  # before the dependency is configured, alongside the compile definition for our own targets.
  set(TRACY_ENABLE ON CACHE BOOL "Enable the Tracy client implementation" FORCE)
  FetchContent_Declare(
    tracy
    GIT_REPOSITORY https://github.com/wolfpld/tracy.git
    GIT_TAG v0.14.1
    GIT_SHALLOW TRUE
    GIT_PROGRESS TRUE
  )
  FetchContent_MakeAvailable(tracy)
endif()

if(DEMO_ENABLE_VULKAN)
  FetchContent_Declare(
    VulkanMemoryAllocator
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG master
  )
  FetchContent_MakeAvailable(VulkanMemoryAllocator)
endif()

if(ANDROID)
FetchContent_Declare(
  imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG fd13a1e8923a0a7077b404fc36fd063b25a0c0b5
)
FetchContent_MakeAvailable(imgui)
add_library(imgui_demo STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui.h
  ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
)
  target_sources(imgui_demo PRIVATE
    ${imgui_SOURCE_DIR}/backends/imgui_impl_android.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_android.h
  )
target_include_directories(imgui_demo PUBLIC
  ${imgui_SOURCE_DIR}
  ${imgui_SOURCE_DIR}/backends
)
  target_link_libraries(imgui_demo PUBLIC android)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

foreach(header stb_image.h stb_image_write.h)
  configure_file("${tinygltf_SOURCE_DIR}/${header}" "${CMAKE_CURRENT_BINARY_DIR}/${header}" COPYONLY)
endforeach()
set(STB_IMAGE_PATH "${CMAKE_CURRENT_BINARY_DIR}/stb_image.h")
set(STB_IMAGE_WRITE_PATH "${CMAKE_CURRENT_BINARY_DIR}/stb_image_write.h")
if(UNIX AND NOT APPLE AND NOT ANDROID)
  find_package(X11 REQUIRED)
  find_package(Threads REQUIRED)
endif()
file(GLOB SHADER_SLANG_FILES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_LIST_DIR}/shaders/*.slang")
# The hardware-RT DDGI variant uses inline RayQuery and is compiled via
# Slang->HLSL->DXC->MSC (tools/rt_demo/ddgi_compile.c), not Slang->Metal.
list(REMOVE_ITEM SHADER_SLANG_FILES
  "${CMAKE_CURRENT_LIST_DIR}/shaders/ddgi_flax_trace_rays_rt.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rtgi_trace.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_reflection_trace.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_direct_light.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rtao_trace.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_hit_shading.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_common.slang"
  # Header-only transport law module (feature 001-hybrid-rt-gi, T020): pure functions, no entry point,
  # included by the RT kernels. Same treatment as rt_common.slang.
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_transport.slang"
  # Header-only path-continuation lobe decision (feature 002, FR-009): shared by
  # rtgi_trace / rt_reflection_trace / intro_indirect_pt.
  "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_path_continuation.slang"
  # Header-only shared modules for the IntroSample-style pipeline (feature 002, T007/T009/T010/T013/T025).
  "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_common.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_sharc_common.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_material_simplified.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_hit_lighting.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_deferred_combine.slang"
  "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_reference.slang")
if(NOT WIN32 OR NOT DEMO_RUNTIME_REGRESSION_TESTS OR NOT DEMO_ENABLE_D3D12)
  list(REMOVE_ITEM SHADER_SLANG_FILES "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.frontier_query.slang")
endif()
if(WIN32 AND DEMO_ENABLE_D3D12 AND USE_SLANG)
  set_property(SOURCE src/render/frame/FrameOperations.cpp src/render/pipelines/ReferenceResources.cpp
    src/render/pipelines/ReferenceRecording.cpp APPEND PROPERTY COMPILE_DEFINITIONS DEMO_FRONTIER_DXIL_PT=1)
else()
  list(REMOVE_ITEM SHADER_SLANG_FILES "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.frontier_pt.slang")
endif()
file(GLOB SHADER_GLSL_FILES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_LIST_DIR}/shaders/*.glsl")
file(GLOB SHADER_H_FILES     "${CMAKE_CURRENT_LIST_DIR}/shaders/*.h")
list(FILTER SHADER_SLANG_FILES EXCLUDE REGEX "shader\\.ibl_common\\.slang$")
list(FILTER SHADER_SLANG_FILES EXCLUDE REGEX "sdf_common\\.slang$")
list(FILTER SHADER_SLANG_FILES EXCLUDE REGEX "ddgi_common\\.slang$")
list(FILTER SHADER_SLANG_FILES EXCLUDE REGEX "ddgi_sample_probe\\.slang$")
list(FILTER SHADER_SLANG_FILES EXCLUDE REGEX "surface_atlas_common\\.slang$")
list(FILTER SHADER_SLANG_FILES EXCLUDE REGEX "flax_ddgi_common\\.slang$")
# Defensive: meshlet culling lives in shader.gpu_culling.slang; a stub named meshlet_culling was removed.
list(FILTER SHADER_SLANG_FILES EXCLUDE REGEX "meshlet_culling\\.slang$")
list(FILTER SHADER_GLSL_FILES EXCLUDE REGEX "meshlet_culling\\.glsl$")
list(FIND SHADER_SLANG_FILES "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.light_gpu_driven.slang" DEMO_GPU_LIGHT_SHADER_INDEX)
if(DEMO_GPU_LIGHT_SHADER_INDEX EQUAL -1)
  list(APPEND SHADER_SLANG_FILES "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.light_gpu_driven.slang")
endif()
set(SHADER_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/_autogen")
set(MGIP_NRD_ROOT "" CACHE PATH "Official NRD 4.18.0 SDK with embedded DXIL")
if(WIN32 AND MGIP_NRD_ROOT AND DEMO_ENABLE_D3D12 AND USE_SLANG)
  set(MGIP_FRONTIER_NRD ON)
  set(MGIP_SHADER_FLAGS "-I${MGIP_NRD_ROOT}/Shaders")
else()
  list(REMOVE_ITEM SHADER_SLANG_FILES "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.frontier_hybrid.slang")
endif()
foreach(feature DYNAMIC_CSM TILE_DEFERRED GPU_SKINNING COMPACT_RASTER)
  if(MGIP_${feature})
    list(APPEND MGIP_SHADER_FLAGS "-DMGIP_${feature}=1")
  endif()
endforeach()
if(USE_SLANG)
  compile_slang(
    "${SHADER_SLANG_FILES}"
    "${SHADER_OUTPUT_DIR}"
    HEADERS_VAR GENERATED_SHADER_SLANG_HEADERS
    SPVS_VAR GENERATED_SHADER_SPV_BINARIES
    EXTRA_FLAGS "-I${CMAKE_CURRENT_LIST_DIR}" ${MGIP_SHADER_FLAGS}
  )
  if(APPLE AND DEMO_ENABLE_METAL4)
    execute_process(
      COMMAND xcodebuild -showComponent MetalToolchain -json
      OUTPUT_VARIABLE DEMO_METAL_COMPONENT_JSON
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE DEMO_METAL_COMPONENT_RESULT)
    if(DEMO_METAL_COMPONENT_RESULT EQUAL 0)
      string(JSON DEMO_METAL_TOOLCHAIN_IDENTIFIER
        ERROR_VARIABLE DEMO_METAL_JSON_ERROR
        GET "${DEMO_METAL_COMPONENT_JSON}" toolchainIdentifier)
    endif()
    if(NOT DEMO_METAL_COMPONENT_RESULT EQUAL 0 OR
       DEMO_METAL_JSON_ERROR OR
       NOT DEMO_METAL_TOOLCHAIN_IDENTIFIER)
      message(FATAL_ERROR
        "The selected Xcode's optional Metal Toolchain component is required. "
        "Install it with: xcodebuild -downloadComponent MetalToolchain")
    endif()

    execute_process(
      COMMAND /usr/bin/xcrun --sdk "${DEMO_METAL_SDK}" --toolchain
        "${DEMO_METAL_TOOLCHAIN_IDENTIFIER}" metal --version
      OUTPUT_QUIET ERROR_QUIET
      RESULT_VARIABLE DEMO_METAL_COMPILER_RESULT)
    execute_process(
      COMMAND /usr/bin/xcrun --sdk "${DEMO_METAL_SDK}" --toolchain
        "${DEMO_METAL_TOOLCHAIN_IDENTIFIER}" metallib --version
      OUTPUT_QUIET ERROR_QUIET
      RESULT_VARIABLE DEMO_METALLIB_TOOL_RESULT)
    if(NOT DEMO_METAL_COMPILER_RESULT EQUAL 0 OR
       NOT DEMO_METALLIB_TOOL_RESULT EQUAL 0)
      message(FATAL_ERROR
        "Xcode's Metal Toolchain component is installed but its tools could "
        "not be executed through xcrun")
    endif()
    set(DEMO_METAL_TOOLCHAIN_IDENTIFIER
      "${DEMO_METAL_TOOLCHAIN_IDENTIFIER}" CACHE STRING
      "Xcode Metal toolchain used for Metal shader libraries" FORCE)

    compile_slang_metal_embedded(
      "${CMAKE_CURRENT_LIST_DIR}/src/rhi/metal/MetalBuiltins.slang"
      "${SHADER_OUTPUT_DIR}"
      NAME MetalBuiltins
      VARIABLE_NAME mgip_metal_builtins_lib
      HEADER_VAR DEMO_METAL4_BUILTIN_SHADER_HEADER
      METAL_TOOLCHAIN "${DEMO_METAL_TOOLCHAIN_IDENTIFIER}"
      METAL_SDK "${DEMO_METAL_SDK}"
      ENTRY_POINTS
        "mgipMetal4Blit2D:compute"
        "mgipPrepareIndexedIndirectUInt32:compute"
        "mgipPrepareIndexedIndirectUInt16:compute"
      EXTRA_FLAGS "-I${CMAKE_CURRENT_LIST_DIR}")

    set(DEMO_METAL_SHADER_CATALOG
      "${SHADER_OUTPUT_DIR}/MetalShaderCatalog.h")
    set(DEMO_METAL_ICB_VARIANT_CATALOG
      "${SHADER_OUTPUT_DIR}/MetalShaderICBVariantCatalog.h")
    if(DEMO_PLATFORM_IOS AND HMOBILE_APPLE_TILE)
      set(hmobile_tile_flag "-DHMOBILE_APPLE_TILE=1")
      if(HMOBILE_CINEMATIC)
        list(APPEND hmobile_tile_flag -DHMOBILE_CINEMATIC=1)
        # Only the optional atlas scene needs per-fragment depth in the mask pass.
        # The scene asset glob below also reconfigures when this file appears/disappears.
        if(EXISTS "${HMOBILE_SCENE_DIR}/GroveOcta0.png")
          list(APPEND hmobile_tile_flag -DHMOBILE_GROVE_OCTA=1)
        endif()
      endif()
      if(HMOBILE_DANCE)
        list(APPEND hmobile_tile_flag -DMGIP_GPU_SKINNING=1 -DMGIP_DYNAMIC_CSM=1)
      endif()
    endif()
    compile_slang_metal(
      "${SHADER_SLANG_FILES}"
      "${SHADER_OUTPUT_DIR}"
      HEADERS_VAR GENERATED_SHADER_METAL_HEADERS
      CATALOG_HEADER "${DEMO_METAL_SHADER_CATALOG}"
      ICB_VARIANT_CATALOG_HEADER
        "${DEMO_METAL_ICB_VARIANT_CATALOG}"
      METAL_TOOLCHAIN "${DEMO_METAL_TOOLCHAIN_IDENTIFIER}"
      METAL_SDK "${DEMO_METAL_SDK}"
      EXTRA_FLAGS "-I${CMAKE_CURRENT_LIST_DIR}" ${hmobile_tile_flag}
      ICB_VARIANT_SHADERS
        "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.depth_prepass.slang"
        "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.gbuffer.slang"
        "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.shadow.slang"
        "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.forward.slang"
    )
    # Pure ray-traced GI: inline-RayQuery compute kernel (Slang->HLSL->DXC->MSC).
    compile_slang_metal_rt_kernel(
      NAME rtgi_trace
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/rtgi_trace.slang"
      ENTRY CS_TraceRTGI
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_RTGI_KERNEL_HEADER
      AVAILABLE_VAR DEMO_RTGI_KERNEL_AVAILABLE
      SRV 529
      UAV 4
      SMP 5)
    if(DEMO_RTGI_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_RTGI_KERNEL=1)
    endif()
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_RTGI_KERNEL_HEADER}")
    # RT specular reflection: shares the RTGI root signature / hit-shading module.
    compile_slang_metal_rt_kernel(
      NAME rt_reflection_trace
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_reflection_trace.slang"
      ENTRY CS_TraceRTReflection
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_RT_REFLECTION_KERNEL_HEADER
      SRV 529
      UAV 4
      SMP 5)
    compile_slang_metal_rt_kernel(
      NAME rt_direct_light
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/rt_direct_light.slang"
      ENTRY CS_StochasticDirectLight
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_RT_DIRECT_LIGHT_KERNEL_HEADER
      AVAILABLE_VAR DEMO_RT_DIRECT_LIGHT_KERNEL_AVAILABLE
      SRV 529
      UAV 4
      SMP 5)
    if(DEMO_RT_DIRECT_LIGHT_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_RT_DIRECT_LIGHT_KERNEL=1)
    endif()
    # Reference-mode path tracer (feature 002-rtxpt-hybrid-pipeline, T016). Primary rays are traced
    # here on purpose: a reference tracer must not depend on the G-Buffer it validates.
    compile_slang_metal_rt_kernel(
      NAME intro_reference_pt
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_reference_pt.slang"
      ENTRY CS_ReferencePathTrace
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_INTRO_REFERENCE_KERNEL_HEADER
      AVAILABLE_VAR DEMO_INTRO_REFERENCE_KERNEL_AVAILABLE
      SRV 529
      UAV 2
      SMP 2)
    if(DEMO_INTRO_REFERENCE_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_INTRO_REFERENCE_KERNEL=1)
    endif()
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_INTRO_REFERENCE_KERNEL_HEADER}")
    # ReSTIR DI temporal reuse for Step 8 (feature 002, T031).
    compile_slang_metal_rt_kernel(
      NAME intro_restir_di
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_restir_di.slang"
      ENTRY CS_ReSTIRDIReuse
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_INTRO_RESTIR_KERNEL_HEADER
      AVAILABLE_VAR DEMO_INTRO_RESTIR_KERNEL_AVAILABLE
      SRV 529
      UAV 4
      SMP 2)
    if(DEMO_INTRO_RESTIR_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_INTRO_RESTIR_KERNEL=1)
    endif()
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_INTRO_RESTIR_KERNEL_HEADER}")
    # ReSTIR DI unbiased pairwise-MIS spatial reuse for Step 8 (feature 002, T031).
    compile_slang_metal_rt_kernel(
      NAME intro_restir_di_spatial
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_restir_di_spatial.slang"
      ENTRY CS_ReSTIRDISpatial
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_INTRO_RESTIR_SPATIAL_KERNEL_HEADER
      AVAILABLE_VAR DEMO_INTRO_RESTIR_SPATIAL_KERNEL_AVAILABLE
      SRV 529
      UAV 4
      SMP 2)
    if(DEMO_INTRO_RESTIR_SPATIAL_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_INTRO_RESTIR_SPATIAL_KERNEL=1)
    endif()
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_INTRO_RESTIR_SPATIAL_KERNEL_HEADER}")
    # Unified diffuse+specular indirect pass for Step 6 (feature 002, T027).
    compile_slang_metal_rt_kernel(
      NAME intro_indirect_pt
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_indirect_pt.slang"
      ENTRY CS_IntroIndirectPT
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_INTRO_INDIRECT_KERNEL_HEADER
      AVAILABLE_VAR DEMO_INTRO_INDIRECT_KERNEL_AVAILABLE
      SRV 529
      UAV 4
      SMP 2)
    if(DEMO_INTRO_INDIRECT_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_INTRO_INDIRECT_KERNEL=1)
    endif()
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_INTRO_INDIRECT_KERNEL_HEADER}")
    # SHaRC quarter-res deep multi-bounce cache update kernel (feature 002, T026).
    compile_slang_metal_rt_kernel(
      NAME intro_sharc_update
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/intro/intro_sharc_update.slang"
      ENTRY CS_SharcUpdate
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_INTRO_SHARC_KERNEL_HEADER
      AVAILABLE_VAR DEMO_INTRO_SHARC_KERNEL_AVAILABLE
      SRV 529
      UAV 4
      SMP 2)
    if(DEMO_INTRO_SHARC_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_INTRO_SHARC_KERNEL=1)
    endif()
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_INTRO_SHARC_KERNEL_HEADER}")
    compile_slang_metal_rt_kernel(
      NAME rtao_trace
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/rtao_trace.slang"
      ENTRY CS_TraceRTAO
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_RTAO_KERNEL_HEADER
      AVAILABLE_VAR DEMO_RTAO_KERNEL_AVAILABLE
      SRV 529
      UAV 4
      SMP 5)
    if(DEMO_RTAO_KERNEL_AVAILABLE)
      add_compile_definitions(DEMO_HAS_RTAO_KERNEL=1)
    endif()
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_RT_REFLECTION_KERNEL_HEADER}"
      "${DEMO_RT_DIRECT_LIGHT_KERNEL_HEADER}"
      "${DEMO_RTAO_KERNEL_HEADER}")
    # Flax DDGI hardware-RT probe trace: GPU scene at t11..14, bindless textures at t16..527
    # (t10=TLAS, t528=world-space light masks, UAV u0..u1, CBV b0). The
    # "sdfmatch" variant is the SDF-marching twin of the same kernel, used to
    # cross-check the TLAS trace against the Global SDF (flaxGIHardwareRTMatchSDF).
    if(DEMO_PLATFORM_IOS AND HMOBILE_CINEMATIC)
      compile_slang_metal_rt_kernel(
        NAME hmobile_reflection
        SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/ddgi_flax_trace_rays_rt.slang"
        ENTRY CS_TraceRays
        EXTRA_FLAGS -DHMOBILE_REFLECTION=1
        OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
        HEADER_VAR HMOBILE_REFLECTION_HEADER
        SRV 529 UAV 2 SMP 5)
      compile_slang_metal_rt_kernel(
        NAME hmobile_resolve
        SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/ddgi_flax_trace_rays_rt.slang"
        ENTRY CS_TraceRays
        EXTRA_FLAGS -DHMOBILE_REFLECTION=1 -DHMOBILE_RESOLVE=1
        OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
        HEADER_VAR HMOBILE_RESOLVE_HEADER
        SRV 529 UAV 2 SMP 5)
      list(APPEND GENERATED_SHADER_METAL_HEADERS "${HMOBILE_REFLECTION_HEADER}" "${HMOBILE_RESOLVE_HEADER}")
    endif()
    compile_slang_metal_rt_kernel(
      NAME ddgi_flax_trace_rays_rt
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/ddgi_flax_trace_rays_rt.slang"
      ENTRY CS_TraceRays
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_FLAX_RT_TRACE_KERNEL_HEADER
      SRV 529
      UAV 2
      SMP 5)
    compile_slang_metal_rt_kernel(
      NAME ddgi_flax_trace_rays_sdfmatch
      SHADER_FILE "${CMAKE_CURRENT_LIST_DIR}/shaders/ddgi_flax_trace_rays.slang"
      ENTRY CS_TraceRays
      OUTPUT_DIR "${SHADER_OUTPUT_DIR}"
      HEADER_VAR DEMO_FLAX_RT_SDFMATCH_KERNEL_HEADER
      SRV 11
      UAV 2
      SMP 5)
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_FLAX_RT_TRACE_KERNEL_HEADER}"
      "${DEMO_FLAX_RT_SDFMATCH_KERNEL_HEADER}")
    list(APPEND GENERATED_SHADER_METAL_HEADERS
      "${DEMO_METAL4_BUILTIN_SHADER_HEADER}")
    add_custom_target(demo_metal_shader_libraries
      DEPENDS ${GENERATED_SHADER_METAL_HEADERS})
  else()
    set(GENERATED_SHADER_METAL_HEADERS "")
    set(DEMO_METAL4_VALIDATION_SHADER_HEADER "")
    set(DEMO_METAL_ICB_VARIANT_CATALOG "")
    # FlaxDDGIPass.cpp includes the two MSC kernel headers under USE_SLANG on
    # every platform. Non-Metal backends never dispatch them (the RT path is
    # Metal-only and null-pipeline gated), so emit empty stubs to keep the
    # translation unit compilable.
    file(MAKE_DIRECTORY "${SHADER_OUTPUT_DIR}")
    file(WRITE "${SHADER_OUTPUT_DIR}/ddgi_flax_trace_rays_rt.metallib.h"
      "static const unsigned char ddgi_flax_trace_rays_rt_metallib[] = {0u};\n")
    file(WRITE "${SHADER_OUTPUT_DIR}/ddgi_flax_trace_rays_sdfmatch.metallib.h"
      "static const unsigned char ddgi_flax_trace_rays_sdfmatch_metallib[] = {0u};\n")
  endif()
  # Reflection metadata will be extracted from SPIR-V at build time or runtime
  # For v1, we establish the contract structure; actual extraction is a follow-on task
else()
  set(GENERATED_SHADER_SLANG_HEADERS "")
  set(GENERATED_SHADER_SPV_BINARIES "")
  set(GENERATED_SHADER_METAL_HEADERS "")
endif()

# The Windows Vulkan final-color pass uses the same DXC downstream as D3D12 so
# UNORM quantization follows identical floating-point code generation. DXC emits
# separate image/sampler arrays; the renderer supplies a Vulkan-only public RHI
# layout for those two bindings while every other pass keeps the authoritative
# Slang SPIR-V module.
# Off by default after the SDL3/Metal merge. Upstream reworked shader.light to use
# separated Texture2D + SamplerState bindings so Metal can bind them independently,
# which changes the HLSL resource list. This path pins every HLSL resource with an
# explicit -fvk-bind-register argument, so it has to be re-derived each time those
# bindings move. Enable only after updating the list below against a fresh
# `slangc -target hlsl` dump. With it off, the final-color pass uses the same
# slangc -emit-spirv-directly module as every other pass.
option(DEMO_USE_DXC_FINAL_COLOR
  "Compile the final-color pass through DXC for D3D12-identical float codegen" OFF)

# Two consumers, two requirements, so the work is split in two:
#
#   1. The HLSL for the final-color entry point. The D3D12 backend compiles it at
#      runtime (D3D12Pipelines.cpp keys off the source name and entry point alone), so
#      the file has to exist whenever D3D12 is enabled, whether or not DXC is used.
#   2. The DXC-built SPIR-V module and its embedded header, which route the Vulkan
#      final-color pass through DXC so its float codegen matches D3D12. That is the
#      optional part, and it is what carries the hand-maintained bind list below.
set(DEMO_DXC_FINAL_HLSL "${SHADER_OUTPUT_DIR}/shader.light.final.dxc.hlsl")
set(DEMO_DXC_FINAL_SPV "${SHADER_OUTPUT_DIR}/shader.light.final.dxc.spv")
set(DEMO_DXC_FINAL_HEADER "${SHADER_OUTPUT_DIR}/shader.light.final.dxc.spv.h")
set(DEMO_DXC_FINAL_DEPFILE "${SHADER_OUTPUT_DIR}/shader.light.final.dxc.dep")

if(WIN32 AND USE_SLANG AND DEMO_ENABLE_D3D12)
  add_custom_command(
    OUTPUT
      "${DEMO_DXC_FINAL_HLSL}"
    COMMAND "${Slang_SLANGC_EXECUTABLE}"
      "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.light_gpu_driven.slang"
      -depfile "${DEMO_DXC_FINAL_DEPFILE}"
      -lang slang
      -matrix-layout-column-major
      -O0
      -g1
      -entry fragmentFinalColorMain
      -stage fragment
      -I "${CMAKE_CURRENT_LIST_DIR}"
      -DDEMO_D3D12=1
      -target hlsl
      -profile sm_6_6
      -o "${DEMO_DXC_FINAL_HLSL}"
    DEPENDS
      "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.light_gpu_driven.slang"
      "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.light.slang"
      "${CMAKE_CURRENT_LIST_DIR}/shaders/shader_io.h"
    DEPFILE "${DEMO_DXC_FINAL_DEPFILE}"
    COMMENT "Emitting final-color HLSL for the D3D12 backend"
    VERBATIM
  )
  # Attached to the generated-source list so the file exists in the autogen directory
  # that the D3D12 backend reads from at runtime. Marked header-only because the list is
  # passed to target_sources, and MSBuild would otherwise hand the .hlsl to FXC, which
  # cannot find a 'main' entry point in it (the entry point is fragmentFinalColorMain and
  # the D3D12 backend compiles it itself).
  set_source_files_properties("${DEMO_DXC_FINAL_HLSL}" PROPERTIES HEADER_FILE_ONLY TRUE)
  list(APPEND GENERATED_SHADER_SPV_BINARIES "${DEMO_DXC_FINAL_HLSL}")
endif()

if(WIN32 AND USE_SLANG AND DEMO_ENABLE_D3D12 AND DEMO_USE_DXC_FINAL_COLOR)
  get_filename_component(_VULKAN_TOOL_DIR "${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE}" DIRECTORY)
  find_program(DEMO_DXC_SPIRV_EXECUTABLE
    NAMES dxc
    HINTS "${_VULKAN_TOOL_DIR}"
    REQUIRED
  )

  add_custom_command(
    OUTPUT
      "${DEMO_DXC_FINAL_SPV}"
      "${DEMO_DXC_FINAL_HEADER}"
    COMMAND "${DEMO_DXC_SPIRV_EXECUTABLE}"
      -spirv
      -T ps_6_6
      -E fragmentFinalColorMain
      -Od
      -enable-16bit-types
      -HV 2021
      -fspv-target-env=vulkan1.3
      -fvk-use-scalar-layout
      -fspv-preserve-interface
      -fvk-bind-register t0 1 0 0
      -fvk-bind-register s0 2 12 0
      -fvk-bind-register b4 0 4 1
      -Fo "${DEMO_DXC_FINAL_SPV}"
      "${DEMO_DXC_FINAL_HLSL}"
    COMMAND "${CMAKE_COMMAND}"
      "-DINPUT_FILE=${DEMO_DXC_FINAL_SPV}"
      "-DOUTPUT_FILE=${DEMO_DXC_FINAL_HEADER}"
      "-DVARIABLE_NAME=shader_light_final_dxc_spv"
      -P "${CMAKE_CURRENT_LIST_DIR}/cmake/EmbedSpirv.cmake"
    DEPENDS
      "${DEMO_DXC_FINAL_HLSL}"
      "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.light_gpu_driven.slang"
      "${CMAKE_CURRENT_LIST_DIR}/shaders/shader.light.slang"
      "${CMAKE_CURRENT_LIST_DIR}/shaders/shader_io.h"
      "${CMAKE_CURRENT_LIST_DIR}/cmake/EmbedSpirv.cmake"
    COMMENT "Compiling DXC SPIR-V final-color shader"
    VERBATIM
  )
  list(APPEND GENERATED_SHADER_SLANG_HEADERS "${DEMO_DXC_FINAL_HEADER}")
  list(APPEND GENERATED_SHADER_SPV_BINARIES "${DEMO_DXC_FINAL_SPV}")
  set(DEMO_HAS_DXC_FINAL_SPIRV TRUE)
endif()

if(NOT USE_SLANG)
  if(NOT DEMO_ENABLE_VULKAN)
    message(FATAL_ERROR "GLSL compatibility shaders require DEMO_ENABLE_VULKAN=ON")
  endif()
  compile_glsl(
    "${SHADER_GLSL_FILES}"
    "${SHADER_OUTPUT_DIR}"
    GENERATED_SHADER_GLSL_HEADERS
    EXTRA_FLAGS "-I${CMAKE_CURRENT_LIST_DIR}"
  )
else()
  set(GENERATED_SHADER_GLSL_HEADERS "")
endif()

# Renderer objects compile against the public RHI, without platform or UI libraries.
# opticks_renderer collects them with the selected native backend for application linking.
add_library(opticks_renderer STATIC src/rhi/RHIFactory.cpp)
add_library(opticks_rendering OBJECT
  src/rhi/RHITypes.h
  src/rhi/RHIHandles.h
  src/rhi/RHIResult.h
  src/rhi/RHIResidency.h
  src/rhi/RHIDebugCounters.h
  src/rhi/RHIDebugValidation.h
  src/rhi/RHIBindlessTypes.h
  src/rhi/RHIStageBarrier.h
  src/rhi/RHIArgumentTable.h
  src/rhi/RHIEncoder.h
  src/rhi/RHICommandBuffer.h
  src/rhi/RHICommandAllocator.h
  src/rhi/RHISwapchain.h
  src/rhi/RHIDevice.h
  src/rhi/RHIFactory.h
  src/rhi/RHISurface.h
  src/rhi/RHIQueue.h
  src/rhi/RHIResourceLifetime.h
  src/rhi/RHIShaderReflection.h
  src/rhi/RHIPipeline.h
  src/render/features/DebugDraw/DebugDraw.cpp
  src/render/frame/FrameSubmission.cpp
  src/render/frame/FrameReadback.cpp
  src/render/resources/RasterTables.cpp
  src/render/frame/FrameBufferWrites.h
  src/render/features/Geometry/CullingStreams.cpp
  src/render/features/Lighting/LightUniforms.cpp
  src/render/gpu_scene/SceneAssetResources.cpp
  src/render/pipelines/RendererPipelines.cpp
  src/render/frame/FrameHistory.cpp
  src/render/frame/FrameHistory.h
  src/render/resources/PersistentRenderTargets.cpp
  src/render/resources/PersistentRenderTargets.h
  src/render/resources/ArgumentTableOwner.cpp
  src/render/resources/ArgumentTableOwner.h
  src/render/pipelines/RendererPipelines.h
  src/render/frame/FrameSubmission.h
  src/render/renderer/DeviceSession.h
  src/render/frame/RasterFrameResources.h
  src/render/gpu_scene/GPUScene.h
  src/render/graph/PassGenerations.h
  src/render/features/Presentation/ImGuiRhiTypes.h
  src/render/features/Presentation/ScreenOverlay.h
  src/render/diagnostics/RenderTelemetry.h
  src/render/diagnostics/DebugResourceRegistry.h
  src/render/renderer/RenderTypes.h
  src/render/gpu_scene/AsyncLoadingCoordinator.h
  src/render/gpu_scene/AsyncLoadingCoordinator.cpp
  src/render/frame/FrameOperations.cpp
  src/render/gpu_scene/SceneUpdates.cpp
  src/render/resources/EnvironmentPath.cpp
  src/render/pipelines/LightingSetup.cpp
  src/render/pipelines/SceneLighting.cpp
  src/render/pipelines/EnvironmentLighting.cpp
  src/render/renderer/FeatureSelection.h
  src/render/pipelines/TemporalBindings.h
  src/render/pipelines/TemporalBindings.cpp
  src/render/diagnostics/PassProfiler.cpp
  src/render/gpu_scene/GPUSceneBuilder.cpp
  src/render/gpu_scene/GPUSceneBuilder.h
  src/render/pipelines/ReferenceRecording.cpp
  src/render/pipelines/ReferenceResources.cpp
  src/render/pipelines/ReferenceResources.h
  src/render/features/RadianceCache/DDGIResources.cpp
  src/render/pipelines/IndirectLightingBindings.cpp
  src/render/pipelines/IndirectLightingLifecycle.cpp
  src/render/pipelines/IndirectLightingLifecycle.h
  src/render/gpu_scene/SceneConstruction.cpp
  src/render/gpu_scene/SceneDrawIndex.cpp
  src/render/gpu_scene/SceneDrawIndex.h
  src/render/frame/FrameRecording.cpp
  src/render/diagnostics/FrameDiagnostics.cpp
  src/render/graph/FrameExecutor.cpp
  src/render/graph/FrameExecutor.h
  src/render/frame/FrameTuning.h
  src/render/pipelines/LightingPipelineLifecycle.cpp
  src/render/pipelines/LightingPipelineLifecycle.h
  src/render/features/HybridRT/FurnaceResources.cpp
  src/render/features/HybridRT/FurnaceResources.h
  src/render/diagnostics/OwnershipDiagnostics.cpp
  src/render/diagnostics/OwnershipDiagnostics.h
  src/render/gpu_scene/SceneUploadState.cpp
  src/render/gpu_scene/SceneUploadState.h
  src/render/pipelines/RasterPipelineLifecycle.cpp
  src/render/pipelines/RasterPipelineLifecycle.h
  src/render/diagnostics/PassProfiler.h
  src/render/gpu_scene/SceneUploadMath.h
  src/render/frame/FrameOperations.h
  src/render/pipelines/SceneResourceBindings.cpp
  src/render/renderer/IRenderer.h
  src/render/renderer/RendererSettings.h
  src/render/renderer/RendererGraph.h
  src/render/frame/FrameSetup.h
  src/render/renderer/RendererManager.h
  src/render/renderer/RendererDisplay.h
  src/render/renderer/RendererFactory.h
  src/render/renderer/RendererFactory.cpp
  src/render/features/FrontierHybridRT/FrontierHybridFeature.cpp
  src/render/renderer/RendererCapabilities.h
  src/render/diagnostics/RendererDiagnostics.h
  src/render/pipelines/SceneResourceBindings.h
  src/render/features/Geometry/VisibilitySortFeature.h
  src/render/features/Geometry/VisibilitySortFeature.cpp
  src/render/renderer/FrontierRenderer.h
  src/render/pipelines/FrontierPipeline.h
  src/render/renderer/MobileRenderer.h
  src/render/pipelines/MobilePipeline.h
  src/render/renderer/HMobileRenderer.h
  src/render/pipelines/HMobilePipeline.h
  src/render/gpu_scene/MeshSDFQuality.h
  src/render/features/Lighting/LightResources.h
  src/render/features/Lighting/LightResources.cpp
  src/render/gpu_scene/GPUSceneRegistry.h
  src/render/gpu_scene/GPUSceneRegistry.cpp
  src/render/gpu_scene/SceneRegistryValidation.cpp
  src/render/resources/HiZDepthPyramid.h
  src/render/resources/HiZDepthPyramid.cpp
  src/scene/geometry/MeshletConverter.h
  src/scene/geometry/MeshletConverter.cpp
  src/render/gpu_scene/GPUMeshletBuffer.h
  src/render/gpu_scene/GPUMeshletBuffer.cpp
  src/render/features/Surface/DepthPyramidPass.h
  src/render/features/Surface/DepthPyramidPass.cpp
  src/render/features/Geometry/CullingPass.h
  src/render/features/Geometry/CullingPass.cpp
  src/render/features/Surface/DepthPrepass.h
  src/render/features/Surface/DepthPrepass.cpp
  src/render/features/Surface/ForwardPass.h
  src/render/features/Surface/ForwardPass.cpp
  src/render/features/Surface/GBufferPass.h
  src/render/features/Surface/GBufferPass.cpp
  src/render/features/Lighting/LightPass.h
  src/render/features/Lighting/LightPass.cpp
  src/render/features/Lighting/ClusteredLightCullingPass.h
  src/render/features/Lighting/ClusteredLightCullingPass.cpp
  src/render/features/ScreenSpace/AOPass.h
  src/render/features/ScreenSpace/AOPass.cpp
  src/render/features/RadianceCache/GlobalSDFPass.h
  src/render/features/RadianceCache/GlobalSDFPass.cpp
  src/render/features/RadianceCache/FlaxDDGIPass.h
  src/render/features/RadianceCache/FlaxDDGIPass.cpp
  src/render/features/DebugDraw/DDGIDebugPass.h
  src/render/features/DebugDraw/DDGIDebugPass.cpp
  src/render/features/RadianceCache/SurfaceAtlasResources.h
  src/render/features/RadianceCache/SurfaceAtlasResources.cpp
  src/render/resources/FlaxDDGIResources.h
  src/render/resources/FlaxDDGIResources.cpp
  src/render/renderer/FlaxGIDebugModel.h
  src/render/features/RadianceCache/GlobalSurfaceAtlasObject.h
  src/render/features/RadianceCache/GlobalSurfaceAtlasTilePacker.h
  src/render/gpu_scene/GlobalSurfaceAtlasData.h
  src/render/features/ScreenSpace/SSRPass.h
  src/render/features/ScreenSpace/SSRPass.cpp
  src/render/features/HybridRT/RTGITracePass.h
  src/render/features/HybridRT/RTGITracePass.cpp
  src/render/features/RadianceCache/SHaRCUpdatePass.h
  src/render/features/RadianceCache/SHaRCUpdatePass.cpp
  src/render/features/RadianceCache/SHaRCResolvePass.h
  src/render/features/RadianceCache/SHaRCResolvePass.cpp
  src/render/features/Presentation/PresentationFeature.h
  src/render/features/DebugDraw/PTDebugQuadPass.h
  src/render/features/FrontierHybridRT/FrontierHybridFeature.h
  src/render/features/FrontierHybridRT/HybridStagePass.h
  src/render/features/PathTracing/PathTracingFeature.h
  src/render/features/PathTracing/UnifiedPathTracePass.h
  src/render/features/PathTracing/UnifiedPathTracePass.cpp
  src/render/features/Reconstruction/RTGIDenoisePass.h
  src/render/features/Reconstruction/RTGIDenoisePass.cpp
  src/render/features/Surface/SurfaceHistoryCapturePass.h
  src/render/features/Surface/SurfaceHistoryCapturePass.cpp
  src/render/features/Shadow/ShadowAtlasPass.h
  src/render/features/Shadow/ShadowAtlasPass.cpp
  src/render/features/Lighting/SkyboxPass.h
  src/render/features/Lighting/SkyboxPass.cpp
  src/render/features/PostProcess/BloomPrefilterPass.h
  src/render/features/PostProcess/BloomPrefilterPass.cpp
  src/render/features/PostProcess/BloomDownsamplePass.h
  src/render/features/PostProcess/BloomDownsamplePass.cpp
  src/render/features/PostProcess/FinalColorPass.h
  src/render/features/PostProcess/FinalColorPass.cpp
  src/render/features/Surface/VelocityPass.h
  src/render/features/Surface/VelocityPass.cpp
  src/render/features/Reconstruction/TAAResolvePass.h
  src/render/features/Reconstruction/TAAResolvePass.cpp
  src/render/features/Shadow/CSMShadowPass.h
  src/render/features/Shadow/CSMShadowPass.cpp
  src/render/features/Presentation/PresentPass.h
  src/render/features/Presentation/PresentPass.cpp
  src/render/features/Presentation/ImguiPass.h
  src/render/features/Presentation/ImguiPass.cpp
  src/render/features/Geometry/VisibilitySortPass.h
  src/render/features/Geometry/VisibilitySortPass.cpp
  src/render/resources/ArgumentTables.h
  src/render/graph/Pass.h
  src/render/graph/PassBindings.h
  src/render/draw/VisibilityFrame.h
  src/render/resources/TransientAllocator.cpp
  src/render/resources/TransientAllocator.h
  src/render/graph/PassExecutor.cpp
  src/render/graph/RenderScope.h
  src/render/features/Geometry/GeometryFeature.h
  src/render/features/Surface/SurfaceFeature.h
  src/render/features/Shadow/ShadowFeature.h
  src/render/features/Shadow/ShadowFeature.cpp
  src/render/features/Lighting/LightingFeature.h
  src/render/features/ScreenSpace/ScreenSpaceFeature.h
  src/render/features/ScreenSpace/ScreenSpaceFeature.cpp
  src/render/features/RTScene/RTSceneFeature.h
  src/render/features/RTScene/RTSceneFeature.cpp
  src/render/features/HybridRT/HybridRTFeature.h
  src/render/features/HybridRT/HybridRTFeature.cpp
  src/render/features/RadianceCache/RadianceCacheFeature.h
  src/render/features/RadianceCache/RadianceCacheFeature.cpp
  src/render/features/Reconstruction/ReconstructionFeature.h
  src/render/features/PostProcess/PostProcessFeature.h
  src/render/features/DebugDraw/DebugDrawFeature.h
  src/render/features/DebugDraw/WorldDebugDraw.h
  src/render/graph/PassExecutor.h
  src/render/frame/FrameScheduler.h
  src/render/frame/FrameScheduler.cpp
  src/render/renderer/GPURuntime.h
  src/render/frame/FrameContext.h
  src/render/features/Presentation/Presentation.h
  src/render/features/Presentation/Presentation.cpp
  src/render/frame/RenderThread.h
  src/render/frame/RenderThread.cpp
  src/render/resources/UploadManager.h
  src/render/resources/UploadManager.cpp
  src/render/gpu_scene/SceneResources.cpp
  src/render/gpu_scene/SceneResources.h
  src/render/features/Lighting/LightingResources.cpp
  src/render/features/Lighting/LightingResources.h
  src/render/features/Lighting/IBLResources.cpp
  src/render/features/Lighting/IBLResources.h
  src/render/draw/DrawStream.h
  src/render/draw/DrawStreamDecoder.cpp
  src/render/draw/DrawStreamDecoder.h
  src/render/draw/DrawStreamRecorder.cpp
  src/render/draw/DrawStreamRecorder.h
  src/render/draw/DrawStreamWriter.cpp
  src/render/draw/DrawStreamWriter.h
  src/render/resources/BatchUploadContext.cpp
  src/render/resources/BatchUploadContext.h
  src/render/resources/MipmapGenerator.cpp
  src/render/resources/MipmapGenerator.h
  src/render/resources/UploadUtils.cpp
  src/render/resources/UploadUtils.h
  src/core/Common.h
  src/core/FrameDeferredValue.h
  src/core/Handles.h
  src/core/HandlePool.h
  src/core/ProfilerMarkers.h
  src/loader/GltfLoader.h
  src/loader/GltfLoader.cpp
  src/loader/GltfSource.cpp
  src/loader/Ktx2Loader.h
  src/loader/Ktx2Loader.cpp
  src/loader/SDFLoader.h
  src/loader/SDFLoader.cpp
  src/loader/SceneCacheSerializer.h
  src/loader/SceneCacheSerializer.cpp
  src/scene/SceneAsset.h
  src/scene/SceneCamera.h
  src/scene/SceneAssetView.h
  src/scene/SceneAssetBuilder.h
  src/scene/SceneAssetBuilder.cpp
  src/scene/SceneAssetSerializer.h
  src/scene/SceneAssetSerializer.cpp
  src/scene/SceneLoadJob.h
  src/scene/SceneLoadJobGraph.h
  src/scene/SceneJobSystem.h
  src/scene/SceneJobSystem.cpp
  src/render/gpu_scene/ParallelSceneLoader.h
  src/render/gpu_scene/ParallelSceneLoader.cpp
  src/render/gpu_scene/SceneUploadPlan.h
  src/render/gpu_scene/SceneUploadPlanner.h
  src/render/gpu_scene/SceneUploadPlanner.cpp
  src/scene/RuntimeSceneUpdate.cpp
  src/render/gpu_scene/SceneCandidate.cpp
  src/scene/TransformSystem.h
  src/scene/TransformSystem.cpp
  src/scene/geometry/MeshLodBuilder.h
  src/scene/geometry/MeshLodBuilder.cpp
  src/render/gpu_scene/MeshPool.h
  src/render/gpu_scene/MeshPool.cpp
  src/render/gpu_scene/AccelerationStructureManager.h
  src/render/gpu_scene/AccelerationStructureManager.cpp
  src/render/raytracing/RadianceCache.cpp
  src/render/raytracing/RayScheduler.cpp
  src/render/raytracing/SignalReconstruction.cpp
  src/render/features/HybridRT/StochasticDirectLightFeature.cpp
  src/render/raytracing/RTFeatures.h
  src/render/raytracing/RTFeature.h
  src/render/raytracing/RTFeature.cpp
  src/render/raytracing/RTTransport.h
  src/render/raytracing/HybridRTSettings.h
  src/render/raytracing/RTContext.h
  src/render/diagnostics/RTDiagnostics.h
  src/render/diagnostics/RTDiagnostics.cpp
  src/render/raytracing/RTSignalRegistry.h
  src/render/raytracing/RTSignalRegistry.cpp
  src/render/raytracing/RTSubstituteCounters.h
  src/render/diagnostics/RTHybridTelemetry.h
  src/render/diagnostics/RTHybridTelemetry.cpp
  src/render/pipelines/RTPipeline.h
  src/render/pipelines/RTPipeline.cpp
  src/render/pipelines/IntroStepPresets.h
  src/render/pipelines/IntroStepPresets.cpp
  src/render/pipelines/IntroHybridPipeline.h
  src/render/pipelines/IntroHybridPipeline.cpp
  src/render/features/HybridRT/IntroLightPreparer.h
  src/render/features/HybridRT/IntroLightPreparer.cpp
  src/render/raytracing/IntroGuideBuffers.h
  src/render/features/PathTracing/ReferencePathTracer.h
  src/render/features/PathTracing/ReferencePathTracer.cpp
  src/render/features/PathTracing/ReferenceTarget.h
  src/render/features/PathTracing/ReferenceTarget.cpp
  src/render/raytracing/ReferenceConstants.h
  src/render/raytracing/ReferenceConstants.cpp
  src/render/features/HybridRT/DirectLightingRenderer.h
  src/render/features/HybridRT/DirectLightingRenderer.cpp
  src/render/raytracing/SHaRCRenderer.h
  src/render/raytracing/SHaRCRenderer.cpp
  src/render/gpu_scene/MeshRecord.h
  src/render/gpu_scene/MaterialResources.h
  src/render/gpu_scene/MaterialResources.cpp
  src/render/gpu_scene/GPUGeometryMaterialDB.h
  src/render/gpu_scene/GPUGeometryMaterialDB.cpp
  src/render/gpu_scene/TemporalSurfaceHistory.h
  src/render/gpu_scene/TemporalSurfaceHistory.cpp
  src/render/view/Camera.h
  src/render/view/Camera.cpp
  src/render/view/SceneViewResolver.h
  src/render/view/SceneViewResolver.cpp
  src/render/features/Shadow/CSMShadowResources.h
  src/render/features/Shadow/CSMShadowResources.cpp
)
add_library(Opticks::RenderingObjects ALIAS opticks_rendering)
target_compile_features(opticks_rendering PUBLIC cxx_std_20)
target_link_libraries(opticks_renderer PUBLIC opticks_rendering)


if(DEMO_ENABLE_VULKAN)
  target_sources(opticks_renderer PRIVATE
    src/rhi/vulkan/VulkanFormatUtils.h
    src/rhi/vulkan/VulkanResourceConversions.h
    src/rhi/vulkan/VulkanShaderConversions.h
    src/rhi/vulkan/VulkanBarrierConversions.h
    src/rhi/vulkan/VulkanPipelineConversions.h
    src/rhi/vulkan/VulkanQueueConversions.h
    src/rhi/vulkan/VulkanSurface.h
    src/rhi/vulkan/VulkanSurface.cpp
    src/rhi/vulkan/VulkanDevice.h
    src/rhi/vulkan/VulkanDevice.cpp
    src/rhi/vulkan/VulkanCommandBuffer.h
    src/rhi/vulkan/VulkanCommandBuffer.cpp
    src/rhi/vulkan/VulkanCommandAllocator.h
    src/rhi/vulkan/VulkanCommandAllocator.cpp
    src/rhi/vulkan/VulkanQueue.h
    src/rhi/vulkan/VulkanQueue.cpp
    src/rhi/vulkan/VulkanResourceTable.h
    src/rhi/vulkan/VulkanResourceTable.cpp
    src/rhi/vulkan/VulkanPipelines.h
    src/rhi/vulkan/VulkanPipelines.cpp
    src/rhi/vulkan/VulkanSwapchain.h
    src/rhi/vulkan/VulkanSwapchain.cpp
  )
endif()

if(APPLE AND DEMO_ENABLE_METAL4)
  target_compile_definitions(opticks_rendering PUBLIC DEMO_HAS_TVB2=1)
  set(tvb2_lib "${SHADER_OUTPUT_DIR}/HMobileTVB2.metallib")
  set(tvb2_source "${CMAKE_CURRENT_SOURCE_DIR}/shaders/hmobile_tvb2.metal")
  set(tvb2_tools /usr/bin/xcrun --sdk "${DEMO_METAL_SDK}" --toolchain "${DEMO_METAL_TOOLCHAIN_IDENTIFIER}")
  add_custom_command(
    OUTPUT "${tvb2_lib}.h"
    BYPRODUCTS "${tvb2_lib}.air" "${tvb2_lib}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${SHADER_OUTPUT_DIR}"
    COMMAND ${tvb2_tools} metal ${DEMO_METAL_TARGET_FLAGS} -std=metal4.0 -fno-fast-math -c "${tvb2_source}" -o "${tvb2_lib}.air"
    COMMAND ${tvb2_tools} metallib "${tvb2_lib}.air" -o "${tvb2_lib}"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT_FILE=${tvb2_lib}" "-DOUTPUT_FILE=${tvb2_lib}.h"
      -DVARIABLE_NAME=tvb2_lib -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedBinary.cmake"
    DEPENDS "${tvb2_source}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedBinary.cmake"
    VERBATIM)
  target_sources(opticks_renderer PRIVATE src/render/features/Surface/TVB2Pass.cpp "${tvb2_lib}.h")
  if(DEMO_PLATFORM_IOS AND HMOBILE_CINEMATIC)
    set(grass_lib "${SHADER_OUTPUT_DIR}/HMobileGrass.metallib")
    set(grass_source "${CMAKE_CURRENT_SOURCE_DIR}/shaders/hmobile_grass.metal")
    add_custom_command(
      OUTPUT "${grass_lib}.h"
      BYPRODUCTS "${grass_lib}.air" "${grass_lib}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${SHADER_OUTPUT_DIR}"
      COMMAND ${tvb2_tools} metal ${DEMO_METAL_TARGET_FLAGS} -std=metal4.0 -c "${grass_source}" -o "${grass_lib}.air"
      COMMAND ${tvb2_tools} metallib "${grass_lib}.air" -o "${grass_lib}"
      COMMAND "${CMAKE_COMMAND}" "-DINPUT_FILE=${grass_lib}" "-DOUTPUT_FILE=${grass_lib}.h"
        -DVARIABLE_NAME=grass_lib -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedBinary.cmake"
      DEPENDS "${grass_source}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedBinary.cmake"
      VERBATIM)
    target_sources(opticks_renderer PRIVATE src/render/features/Surface/GrassRaster.cpp "${grass_lib}.h")
  endif()
  target_sources(opticks_renderer PRIVATE ${DEMO_METAL4_SOURCES})
  demo_configure_metal4_target(opticks_renderer)
endif()

if(WIN32 AND DEMO_ENABLE_D3D12)
  # The D3D12 backend compiles the final-color pass at runtime with DXC. Resolve it whenever D3D12
  # is enabled: it used to be found only for DEMO_USE_DXC_FINAL_COLOR, which left DEMO_DXC_PATH
  # empty and made the backend spawn an empty command, so a fresh build tree could not render.
  # The Vulkan SDK ships dxc beside glslangValidator, the directory the optional path searched.
  if(NOT DEMO_DXC_EXECUTABLE)
    get_filename_component(_DEMO_VULKAN_TOOL_DIR "${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE}" DIRECTORY)
    find_program(DEMO_DXC_EXECUTABLE
      NAMES dxc
      HINTS "${_DEMO_VULKAN_TOOL_DIR}"
      DOC "DXC the D3D12 backend uses for the runtime final-color pass"
    )
    if(NOT DEMO_DXC_EXECUTABLE)
      message(WARNING
        "DXC not found. The D3D12 backend needs it to compile the final-color pass at runtime; "
        "set -DDEMO_DXC_EXECUTABLE=<path>/dxc.exe or install the Vulkan SDK.")
    endif()
  endif()

  target_sources(opticks_renderer PRIVATE
    src/rhi/d3d12/D3D12Device.h
    src/rhi/d3d12/D3D12Device.cpp
    src/rhi/d3d12/D3D12RayQuery.cpp
    src/rhi/d3d12/D3D12Surface.h
    src/rhi/d3d12/D3D12Surface.cpp
    src/rhi/d3d12/D3D12Swapchain.h
    src/rhi/d3d12/D3D12Swapchain.cpp
    src/rhi/d3d12/D3D12Pipelines.h
    src/rhi/d3d12/D3D12Pipelines.cpp
    src/rhi/d3d12/D3D12PipelineDevice.cpp
    src/rhi/d3d12/D3D12CommandBuffer.h
    src/rhi/d3d12/D3D12CommandBuffer.cpp
    src/rhi/d3d12/D3D12CommandAllocator.h
    src/rhi/d3d12/D3D12CommandAllocator.cpp
    src/rhi/d3d12/D3D12Queue.h
    src/rhi/d3d12/D3D12Queue.cpp
  )
  target_compile_definitions(opticks_renderer PRIVATE
    DEMO_SLANGC_PATH="${Slang_SLANGC_EXECUTABLE}"
    DEMO_DXC_PATH="${DEMO_DXC_EXECUTABLE}"
    DEMO_SHADER_SOURCE_DIR="${CMAKE_CURRENT_LIST_DIR}/shaders"
    DEMO_SHADER_AUTOGEN_DIR="${SHADER_OUTPUT_DIR}"
  )
  # D3D12 Agility SDK: vendored runtime plus its headers. See cmake/D3D12Agility.cmake.
  include("${CMAKE_CURRENT_LIST_DIR}/cmake/D3D12Agility.cmake")
  demo_apply_d3d12_agility(opticks_renderer)

  target_compile_definitions(opticks_renderer PUBLIC DEMO_HAS_D3D12=1)
endif()
if(ANDROID)
  add_library(native_app_glue STATIC
    ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c
  )
  target_include_directories(native_app_glue PUBLIC
    ${ANDROID_NDK}/sources/android/native_app_glue
  )
endif()

if(DEMO_ENABLE_VULKAN)
  target_compile_definitions(opticks_rendering PUBLIC VK_NO_PROTOTYPES DEMO_HAS_VULKAN=1)
endif()
if(DEMO_PLATFORM_IOS)
  target_compile_definitions(opticks_gltf_source PUBLIC DEMO_PLATFORM_IOS=1)
  target_compile_definitions(opticks_rendering PUBLIC DEMO_PLATFORM_IOS=1)
  if(HMOBILE_APPLE_TILE)
    target_compile_definitions(opticks_rendering PUBLIC HMOBILE_APPLE_TILE=1)
    if(HMOBILE_CINEMATIC)
      target_compile_definitions(opticks_rendering PUBLIC HMOBILE_CINEMATIC=1)
    endif()
  endif()
endif()
if(APPLE AND DEMO_ENABLE_METAL4 AND NOT DEMO_ENABLE_VULKAN)
  target_compile_definitions(opticks_rendering PUBLIC DEMO_DEFAULT_RHI_METAL=1)
endif()
if(USE_SLANG)
  target_compile_definitions(opticks_rendering PUBLIC USE_SLANG)
endif()
if(APPLE AND DEMO_ENABLE_METAL4 AND USE_SLANG)
  target_compile_definitions(opticks_renderer PRIVATE DEMO_HAS_EMBEDDED_METAL_SHADERS=1)
  target_compile_definitions(opticks_rendering PRIVATE DEMO_HAS_EMBEDDED_METAL_SHADERS=1)
endif()
if(DEMO_HAS_DXC_FINAL_SPIRV)
  target_compile_definitions(opticks_renderer PRIVATE DEMO_HAS_DXC_FINAL_SPIRV=1)
  target_compile_definitions(opticks_rendering PRIVATE DEMO_HAS_DXC_FINAL_SPIRV=1)
endif()
if(VK_SEMAPHORE_DEBUG)
  target_compile_definitions(opticks_rendering PUBLIC NVVK_SEMAPHORE_DEBUG=1)
endif()

target_include_directories(opticks_rendering
  PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}
    ${meshoptimizer_SOURCE_DIR}/src
)
if(DEMO_ENABLE_VULKAN)
  target_include_directories(opticks_renderer PUBLIC
    ${volk_SOURCE_DIR}
    ${vulkanmemoryallocator_SOURCE_DIR}/include
  )
endif()

set(VKDEMO_NVTX_INCLUDE_DIR "" CACHE PATH "Optional NVTX3 include directory")
if(NOT VKDEMO_NVTX_INCLUDE_DIR)
  set(VKDEMO_NVTX_CANDIDATES
    "C:/Program Files/NVIDIA Corporation/Nsight Systems 2025.5.1/target-windows-x64/nvtx/include"
    "C:/Program Files/NVIDIA Corporation/Nsight Graphics 2025.5.0/target/Resources/NVTX3/include"
  )
  foreach(VKDEMO_NVTX_CANDIDATE IN LISTS VKDEMO_NVTX_CANDIDATES)
    if(EXISTS "${VKDEMO_NVTX_CANDIDATE}/nvtx3/nvToolsExt.h")
      set(VKDEMO_NVTX_INCLUDE_DIR "${VKDEMO_NVTX_CANDIDATE}" CACHE PATH "Optional NVTX3 include directory" FORCE)
      break()
    endif()
  endforeach()
endif()

if(VKDEMO_NVTX_INCLUDE_DIR AND EXISTS "${VKDEMO_NVTX_INCLUDE_DIR}/nvtx3/nvToolsExt.h")
  message(STATUS "NVTX markers: enabled (${VKDEMO_NVTX_INCLUDE_DIR})")
  target_include_directories(opticks_rendering PUBLIC "${VKDEMO_NVTX_INCLUDE_DIR}")
  target_compile_definitions(opticks_rendering PUBLIC VKDEMO_HAS_NVTX=1)
else()
  message(STATUS "NVTX markers: disabled (set VKDEMO_NVTX_INCLUDE_DIR to enable)")
endif()

if(DEMO_ENABLE_TRACY)
  message(STATUS "Tracy profiler: enabled (connect with the Tracy GUI on the same host)")
  # TRACY_ENABLE is what makes the client headers emit instrumentation, and it has to reach
  # every translation unit that includes ProfilerMarkers.h, hence PUBLIC. The client library
  # must be linked into the executable, not only the static core.
  target_compile_definitions(opticks_rendering PUBLIC TRACY_ENABLE=1 VKDEMO_HAS_TRACY=1)
  # The client defines the allocator hooks the instrumented translation units reference, so
  # every final executable links it directly. A static library cannot carry that resolution.
  target_link_libraries(opticks_rendering PUBLIC TracyClient)
  set(DEMO_TRACY_LINK_TARGETS TracyClient)
endif()


target_sources(opticks_rendering PRIVATE
  ${STB_IMAGE_PATH}
  ${GENERATED_SHADER_SLANG_HEADERS}
  ${GENERATED_SHADER_SPV_BINARIES}
  ${GENERATED_SHADER_METAL_HEADERS}
  ${DEMO_METAL_SHADER_CATALOG}
  ${DEMO_METAL_ICB_VARIANT_CATALOG}
  ${GENERATED_SHADER_GLSL_HEADERS}
  ${SHADER_H_FILES}
)
if(TARGET demo_metal_shader_libraries)
  add_dependencies(opticks_rendering demo_metal_shader_libraries)
endif()
if(DEMO_ENABLE_VULKAN)
  target_sources(opticks_renderer PRIVATE
    ${vulkanmemoryallocator_SOURCE_DIR}/include/vk_mem_alloc.h)
endif()

target_link_libraries(opticks_renderer PUBLIC volk)
target_link_libraries(opticks_rendering
  PUBLIC
    opticks_gltf_source
    glm
    tinygltf
    meshoptimizer
)
if(DEMO_ENABLE_VULKAN)
  target_link_libraries(opticks_renderer PUBLIC volk Vulkan::Vulkan)
endif()


if(ANDROID)
  target_link_libraries(opticks_renderer PUBLIC android nativewindow log native_app_glue)
else()
  target_link_libraries(opticks_renderer PUBLIC SDL3::SDL3)
endif()

if(DEMO_PLATFORM_IOS AND DEMO_ENABLE_METAL4)
  set(HMOBILE_SCENE_DIR "" CACHE PATH "Dedicated directory containing only the benchmark scene and dependencies")
  set(HMOBILE_SCENE "bistro.gltf" CACHE STRING "Scene filename relative to HMOBILE_SCENE_DIR")
  set(HMOBILE_SCALE "0.67" CACHE STRING "Fixed internal resolution scale for the soak run")
  option(HMOBILE_METALFX "Use MetalFX temporal reconstruction in HMobileSoak" OFF)
  option(HMOBILE_DYNAMIC "Adapt active resolution inside fixed-size attachments" OFF)
  set(HMOBILE_MOTION_NODE "-1" CACHE STRING "Animate one non-emissive scene node, -1 disables motion")
  if(HMOBILE_SCENE_DIR)
    if(NOT DEMO_RTGI_KERNEL_AVAILABLE)
      message(FATAL_ERROR "HMobileSoak requires DXC and Metal Shader Converter for hardware DDGI")
    endif()
    if(NOT HMOBILE_MOTION_NODE MATCHES "^(-1|0|[1-9][0-9]*)$")
      message(FATAL_ERROR "HMOBILE_MOTION_NODE must be -1 or a non-negative index")
    endif()
    if(HMOBILE_DYNAMIC AND NOT (HMOBILE_APPLE_TILE AND HMOBILE_METALFX))
      message(FATAL_ERROR "HMOBILE_DYNAMIC requires HMOBILE_APPLE_TILE and HMOBILE_METALFX")
    endif()
    cmake_path(IS_PREFIX HMOBILE_SCENE_DIR "${CMAKE_BINARY_DIR}" NORMALIZE scene_contains_build)
    if(scene_contains_build OR NOT IS_DIRECTORY "${HMOBILE_SCENE_DIR}")
      message(FATAL_ERROR "Use a separate asset directory outside the build tree")
    endif()
    if(NOT EXISTS "${HMOBILE_SCENE_DIR}/${HMOBILE_SCENE}" OR
       NOT HMOBILE_SCALE MATCHES "^(0[.][0-9]+|1[.]0+)$" OR HMOBILE_SCALE LESS 0.55)
      message(FATAL_ERROR "Check HMOBILE_SCENE_DIR, HMOBILE_SCENE and HMOBILE_SCALE (0.55 to 1.0)")
    endif()
    add_executable(HMobileSoak MACOSX_BUNDLE platforms/ios/HMobileSoak.cpp platforms/ios/Probe.mm)
    if(HMOBILE_DANCE)
      foreach(file actor.bin actor.png skeleton.ozz dance.ozz License.txt)
        if(NOT EXISTS "${HMOBILE_SCENE_DIR}/${file}")
          message(FATAL_ERROR "Missing Bistro animation asset: ${file}")
        endif()
      endforeach()
      opticks_enable_dance(HMobileSoak)
      set(ozz_license "${CMAKE_BINARY_DIR}/_deps/ozz-license.txt")
      set_source_files_properties("${ozz_license}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
      target_sources(HMobileSoak PRIVATE "${ozz_license}")
    endif()
    target_compile_definitions(HMobileSoak PRIVATE
      HMOBILE_MOTION_NODE=${HMOBILE_MOTION_NODE}
      HMOBILE_METALFX=$<BOOL:${HMOBILE_METALFX}> HMOBILE_DYNAMIC=$<BOOL:${HMOBILE_DYNAMIC}>)
    target_link_libraries(HMobileSoak PRIVATE opticks_renderer "-framework UIKit" "-framework Metal" "-framework Foundation")
    target_compile_definitions(HMobileSoak PRIVATE HMOBILE_SCENE="${HMOBILE_SCENE}" HMOBILE_SCALE=${HMOBILE_SCALE}f)
    set_target_properties(HMobileSoak PROPERTIES
      OUTPUT_NAME "Opticks"
      MACOSX_BUNDLE_BUNDLE_NAME "Opticks"
      MACOSX_BUNDLE_BUNDLE_VERSION "1"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
      XCODE_ATTRIBUTE_INFOPLIST_KEY_CFBundleDisplayName "Opticks"
      OBJCXX_STANDARD 20
      MACOSX_BUNDLE_GUI_IDENTIFIER "org.opticks.HMobileSoak"
      XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "org.opticks.HMobileSoak"
      XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
      XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES
      XCODE_ATTRIBUTE_GENERATE_INFOPLIST_FILE YES
      XCODE_ATTRIBUTE_INFOPLIST_KEY_UILaunchScreen_Generation YES
      XCODE_ATTRIBUTE_INFOPLIST_KEY_UISupportedInterfaceOrientations "UIInterfaceOrientationLandscapeLeft UIInterfaceOrientationLandscapeRight")
    # Let Xcode resolve the platform-specific bundle path and track asset changes.
    file(GLOB_RECURSE soak_assets CONFIGURE_DEPENDS LIST_DIRECTORIES false "${HMOBILE_SCENE_DIR}/*")
    foreach(asset IN LISTS soak_assets)
      file(RELATIVE_PATH rel "${HMOBILE_SCENE_DIR}" "${asset}")
      get_filename_component(folder "${rel}" DIRECTORY)
      set_source_files_properties("${asset}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/Scene/${folder}")
    endforeach()
    target_sources(HMobileSoak PRIVATE ${soak_assets})
    set(HMOBILE_ENVIRONMENT "" CACHE FILEPATH "Path to lilienstein_4k.ktx2")
    if(HMOBILE_CINEMATIC)
      if(NOT HMOBILE_APPLE_TILE OR NOT HMOBILE_METALFX OR NOT HMOBILE_ENVIRONMENT)
        message(FATAL_ERROR "Bistro quality needs Apple Tile, MetalFX and the environment")
      endif()
      set(HMOBILE_BAKED_DIR "${CMAKE_SOURCE_DIR}/build/QualityLighting" CACHE PATH "Baked Bistro lighting")
      foreach(map street0 street1 local_depth)
        set(file "${HMOBILE_BAKED_DIR}/${map}.ktx2")
        set_source_files_properties("${file}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/Environment")
        target_sources(HMobileSoak PRIVATE "${file}")
      endforeach()
    endif()
    if(HMOBILE_ENVIRONMENT)
      set_source_files_properties("${HMOBILE_ENVIRONMENT}" PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources/Environment")
      target_sources(HMobileSoak PRIVATE "${HMOBILE_ENVIRONMENT}")
    endif()
  endif()
endif()

if(WIN32)
  target_link_libraries(opticks_renderer PUBLIC winmm.lib)
  if(DEMO_ENABLE_D3D12)
    target_link_libraries(opticks_renderer PUBLIC d3d12.lib dxgi.lib dxguid.lib)
  endif()
endif()

add_library(Opticks::Renderer ALIAS opticks_renderer)
if(ANDROID)
# Only window hosts that provide a screen overlay need the ImGui implementation.
add_library(mgif_imgui_overlay STATIC
  src/render/features/Presentation/ImGuiRhiRenderer.h
  src/render/features/Presentation/ImguiAxis.h
  src/app/ui/IntroHybridUI.h
  src/render/features/Presentation/ImGuiRhiRenderer.cpp
  src/render/features/Presentation/ImguiAxis.cpp
  src/render/features/Presentation/ImGuiDebugOverlay.cpp
  src/app/ui/IntroHybridUI.cpp)
target_link_libraries(mgif_imgui_overlay PUBLIC opticks_renderer imgui_demo)
if(APPLE AND DEMO_ENABLE_METAL4 AND USE_SLANG)
  target_compile_definitions(mgif_imgui_overlay PRIVATE DEMO_HAS_EMBEDDED_METAL_SHADERS=1)
  if(TARGET demo_metal_shader_libraries)
    add_dependencies(mgif_imgui_overlay demo_metal_shader_libraries)
  endif()
endif()
target_include_directories(mgif_imgui_overlay PUBLIC
  "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
  add_library(DemoAndroid SHARED src/app/AndroidNativeApp.cpp)
  if(MGIP_PLAYBACK_HEIGHT)
    target_compile_definitions(DemoAndroid PRIVATE MGIP_PLAYBACK_HEIGHT=${MGIP_PLAYBACK_HEIGHT})
    if(MGIP_DISABLE_FRUSTUM)
      target_compile_definitions(DemoAndroid PRIVATE MGIP_DISABLE_FRUSTUM=1)
    endif()
  endif()
  target_link_libraries(DemoAndroid PRIVATE mgif_imgui_overlay)
  if(MGIP_GPU_SKINNING)
    opticks_enable_dance(DemoAndroid)
  endif()

endif()
if(WIN32 OR (APPLE AND DEMO_ENABLE_METAL4 AND NOT DEMO_PLATFORM_IOS))
  add_library(mgip_render_host STATIC EXCLUDE_FROM_ALL
    src/integration/FeatureCatalog.cpp src/integration/FeatureCatalog.h
    src/integration/RenderHost.cpp src/integration/RenderHost.h)
  target_link_libraries(mgip_render_host PUBLIC opticks_renderer tinygltf)
  add_executable(MGIPViewer EXCLUDE_FROM_ALL tools/viewer/Viewer.cpp)
  target_link_libraries(MGIPViewer PRIVATE mgip_render_host SDL3::SDL3)
  add_library(MGIPNative SHARED EXCLUDE_FROM_ALL tools/blender/Native.cpp)
  target_link_libraries(MGIPNative PRIVATE mgip_render_host)
  set_target_properties(MGIPNative PROPERTIES PREFIX "")
  if(WIN32 AND DEMO_ENABLE_D3D12)
    target_sources(MGIPViewer PRIVATE src/rhi/d3d12/D3D12AgilitySDK.cpp)
    demo_apply_d3d12_agility(MGIPViewer)
  endif()
  if(MGIP_FRONTIER_NRD)
    set(nrd_addon_files mgip_live/NRD.dll mgip_live/NRD-LICENSE.txt)
    set(nrd_stage COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${MGIP_NRD_ROOT}/_Bin/NRD.dll"
      "$<TARGET_FILE_DIR:MGIPNative>/addon/mgip_live/NRD.dll"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${MGIP_NRD_ROOT}/LICENSE.txt"
      "$<TARGET_FILE_DIR:MGIPNative>/addon/mgip_live/NRD-LICENSE.txt")
  endif()
  set(mgip_env resources/texture/environment/lilienstein_4k.ktx2)
  set(MGIP_BLENDER_ENVIRONMENT "${CMAKE_CURRENT_SOURCE_DIR}/${mgip_env}" CACHE FILEPATH
      "Optional equirectangular KTX2 environment to bundle with MGIP Live")
  if(EXISTS "${MGIP_BLENDER_ENVIRONMENT}")
    set(mgip_env_file mgip_live/${mgip_env})
    set(mgip_env_stage COMMAND "${CMAKE_COMMAND}" -E make_directory
      "$<TARGET_FILE_DIR:MGIPNative>/addon/mgip_live/resources/texture/environment"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${MGIP_BLENDER_ENVIRONMENT}" "$<TARGET_FILE_DIR:MGIPNative>/addon/${mgip_env_file}")
  endif()
  set(mgip_addon_dir "$<TARGET_FILE_DIR:MGIPNative>/addon")
  if(WIN32 AND DEMO_ENABLE_D3D12 AND USE_SLANG)
    add_executable(MGIPShaderBuild EXCLUDE_FROM_ALL src/rhi/d3d12/BlenderShaderBuild.cpp)
    target_link_libraries(MGIPShaderBuild PRIVATE opticks_renderer)
    set(dxil_file mgip_live/MGIPShaders.cbor)
    set(dxil_stage COMMAND "$<TARGET_FILE:MGIPShaderBuild>"
      "${CMAKE_CURRENT_SOURCE_DIR}/src/rhi/d3d12/BlenderShaders.txt"
      "${mgip_addon_dir}/${dxil_file}" "$<BOOL:${MGIP_FRONTIER_NRD}>")
  endif()
  add_custom_target(MGIPBlenderAddon
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${mgip_addon_dir}/mgip_live"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/blender/mgip_live.py" "${mgip_addon_dir}/mgip_live/__init__.py"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "$<TARGET_FILE:MGIPNative>" "${mgip_addon_dir}/mgip_live/$<TARGET_FILE_NAME:MGIPNative>"
    ${dxil_stage}
    ${mgip_env_stage}
    ${nrd_stage}
    COMMAND "${CMAKE_COMMAND}" -E chdir "${mgip_addon_dir}"
      "${CMAKE_COMMAND}" -E tar cf "$<TARGET_FILE_DIR:MGIPNative>/MGIP-Live.zip" --format=zip
      mgip_live/__init__.py mgip_live/$<TARGET_FILE_NAME:MGIPNative> ${nrd_addon_files} ${mgip_env_file} ${dxil_file}
    DEPENDS MGIPNative tools/blender/mgip_live.py
    VERBATIM)
endif()

# Keep the registry model runnable on desktop checkouts without the full editor test suite.
if(MGIP_FRONTIER_NRD)
  foreach(file Include/NRD.h Shaders/NRD.hlsli Shaders/NRDConfig.hlsli _Bin/NRD.dll LICENSE.txt)
    if(NOT EXISTS "${MGIP_NRD_ROOT}/${file}")
      message(FATAL_ERROR "Missing NRD 4.18.0 SDK file: ${file}")
    endif()
  endforeach()
  file(SHA256 "${MGIP_NRD_ROOT}/_Bin/NRD.dll" NRD_RUNTIME_HASH)
  message(STATUS "Frontier NRD 4.18.0 DLL SHA256: ${NRD_RUNTIME_HASH}")
  target_compile_definitions(opticks_renderer PRIVATE MGIP_NRD_SHADERS="${MGIP_NRD_ROOT}/Shaders")
  target_compile_definitions(opticks_rendering PRIVATE MGIP_FRONTIER_NRD=1)
  target_include_directories(opticks_rendering PRIVATE "${MGIP_NRD_ROOT}/Include")
  target_sources(opticks_rendering PRIVATE
    src/render/features/FrontierHybridRT/FrontierNrd.cpp
    src/render/features/FrontierHybridRT/HybridStageBindings.h
    src/render/features/FrontierHybridRT/HybridStagePass.cpp)
  foreach(app MGIPNative MGIPViewer)
    if(TARGET ${app})
      add_custom_command(TARGET ${app} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${MGIP_NRD_ROOT}/_Bin/NRD.dll" "$<TARGET_FILE_DIR:${app}>")
    endif()
  endforeach()
endif()

if(BUILD_TESTING AND NOT ANDROID)
  if(APPLE AND DEMO_ENABLE_METAL4 AND NOT DEMO_PLATFORM_IOS)
    compile_slang_metal_embedded(
      "${CMAKE_CURRENT_LIST_DIR}/tests/render/metal4_readback.slang"
      "${SHADER_OUTPUT_DIR}"
      NAME MetalReadback
      VARIABLE_NAME readback_lib
      HEADER_VAR METAL_READBACK_HEADER
      METAL_TOOLCHAIN "${DEMO_METAL_TOOLCHAIN_IDENTIFIER}"
      METAL_SDK "${DEMO_METAL_SDK}"
      ENTRY_POINTS "readbackVertex:vertex" "readbackFragment:fragment")
    add_executable(metal4_tvb2_tests tests/render/metal4_tvb2.cpp)
    target_link_libraries(metal4_tvb2_tests PRIVATE opticks_renderer)
    add_test(NAME metal4_tvb2 COMMAND metal4_tvb2_tests)
    set_tests_properties(metal4_tvb2 PROPERTIES TIMEOUT 90 LABELS "metal4;gpu")
    add_executable(metal4_readback_tests tests/render/metal4_readback.cpp ${METAL_READBACK_HEADER})
    target_link_libraries(metal4_readback_tests PRIVATE opticks_renderer)
    add_test(NAME metal4_readback COMMAND metal4_readback_tests)
    set_tests_properties(metal4_readback PROPERTIES TIMEOUT 90 LABELS "metal4;gpu")
  endif()

  add_executable(hmobile_sustained_tests tests/render/hmobile_sustained.cpp)
  add_test(NAME hmobile_sustained COMMAND hmobile_sustained_tests)
  add_executable(probe_light_grid_tests tests/render/probe_light_grid.cpp)
  target_link_libraries(probe_light_grid_tests PRIVATE opticks_renderer)
  add_test(NAME probe_light_grid COMMAND probe_light_grid_tests)
  add_executable(runtime_gltf_source_tests tests/render/runtime_gltf_source.cpp)
  target_link_libraries(runtime_gltf_source_tests PRIVATE opticks_gltf_source)
  add_executable(runtime_scene_update_tests tests/render/runtime_scene_update.cpp)
  target_link_libraries(runtime_scene_update_tests PRIVATE opticks_renderer)
  add_executable(renderer_selection_tests tests/render/renderer_selection.cpp)
  target_link_libraries(renderer_selection_tests PRIVATE opticks_renderer)
  add_executable(pass_execution_tests tests/render/pass_execution.cpp)
  target_link_libraries(pass_execution_tests PRIVATE opticks_renderer)
  add_executable(frame_history_tests tests/render/frame_history.cpp)
  target_link_libraries(frame_history_tests PRIVATE opticks_renderer)
  add_test(NAME runtime_gltf_source COMMAND runtime_gltf_source_tests
    "${CMAKE_CURRENT_LIST_DIR}/tests/assets/runtime_minimal.gltf")
  add_test(NAME runtime_scene_update COMMAND runtime_scene_update_tests)
  add_test(NAME renderer_selection COMMAND renderer_selection_tests)
  add_test(NAME pass_execution COMMAND pass_execution_tests)
  add_test(NAME frame_history COMMAND frame_history_tests)

  add_executable(rt_framework_contract_tests tests/render/rt_framework_contract_test.cpp)
  target_link_libraries(rt_framework_contract_tests PRIVATE opticks_renderer)
  add_test(NAME rt_framework_contract COMMAND rt_framework_contract_tests)
  if(WIN32 AND MGIP_FRONTIER_NRD)
      add_executable(frontier_nrd_tests tests/render/frontier_nrd.cpp src/rhi/d3d12/D3D12AgilitySDK.cpp)
      target_link_libraries(frontier_nrd_tests PRIVATE opticks_renderer)
      target_include_directories(frontier_nrd_tests PRIVATE "${MGIP_NRD_ROOT}/Include")
      demo_apply_d3d12_agility(frontier_nrd_tests)
      add_custom_command(TARGET frontier_nrd_tests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${MGIP_NRD_ROOT}/_Bin/NRD.dll" "$<TARGET_FILE_DIR:frontier_nrd_tests>")
      add_test(NAME frontier_nrd COMMAND frontier_nrd_tests)

  endif()
endif()
get_property(MGIF_CHARSET_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(MGIF_CHARSET_TARGET IN LISTS MGIF_CHARSET_TARGETS)
  get_target_property(MGIF_CHARSET_ALIAS ${MGIF_CHARSET_TARGET} ALIASED_TARGET)
  get_target_property(MGIF_CHARSET_IMPORTED ${MGIF_CHARSET_TARGET} IMPORTED)
  get_target_property(MGIF_CHARSET_TYPE ${MGIF_CHARSET_TARGET} TYPE)
  get_target_property(MGIF_CHARSET_OPTIONS ${MGIF_CHARSET_TARGET} COMPILE_OPTIONS)
  if(MSVC AND NOT MGIF_CHARSET_ALIAS AND NOT MGIF_CHARSET_IMPORTED
     AND MGIF_CHARSET_TYPE MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|OBJECT_LIBRARY|MODULE_LIBRARY|EXECUTABLE)$"
     AND NOT MGIF_CHARSET_OPTIONS MATCHES "/utf-8")
    target_compile_options(${MGIF_CHARSET_TARGET} PRIVATE /utf-8)
  endif()
endforeach()
# Editor hosts may consume the runtime, never the other way around.
function(mgif_check_runtime_scene_links root)
  set(pending "${root}")
  set(visited)
  set(host_targets imgui_demo mgif_imgui_overlay mgif_viewer_host)
  if(root STREQUAL "opticks_rendering")
    list(APPEND host_targets SDL3::SDL3 SDL3-shared SDL3-static native_app_glue opticks_renderer)
  endif()
  while(pending)
    list(POP_FRONT pending current)
    if(current IN_LIST visited OR NOT TARGET "${current}")
      continue()
    endif()
    list(APPEND visited "${current}")
    if(current IN_LIST host_targets)
      message(FATAL_ERROR "${root} depends on excluded target ${current}")
    endif()
    foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
      get_target_property(edges "${current}" "${property}")
      foreach(edge IN LISTS edges)
        if(edge MATCHES "^[$]<LINK_ONLY:([^>]+)>$")
          set(edge "${CMAKE_MATCH_1}")
        endif()
        if(TARGET "${edge}")
          get_target_property(real_target "${edge}" NAME)
          list(APPEND pending "${real_target}")
        endif()
      endforeach()
    endforeach()
  endwhile()
endfunction()
cmake_language(DEFER CALL mgif_check_runtime_scene_links opticks_rendering)
cmake_language(DEFER CALL mgif_check_runtime_scene_links opticks_renderer)
