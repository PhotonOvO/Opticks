#include <cstdlib>
#include "EnvironmentPath.h"
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <dlfcn.h>
#endif

std::filesystem::path demo::defaultEnvironmentPath()
{
    if (const char* path = std::getenv("MGIP_ENVIRONMENT_PATH"); path && *path)
        return path;
    constexpr char relative[] = "resources/texture/environment/lilienstein_4k.ktx2";
#ifdef _WIN32
    // Blender owns the process working directory. Locate the add-on's own DLL.
    static const int anchor = 0;
    HMODULE module{};
    wchar_t path[32768]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&anchor), &module))
    {
        const auto length = GetModuleFileNameW(module, path, 32768);
        if (length && length < 32768)
        {
            auto local = std::filesystem::path(path).parent_path() / relative;
            if (std::filesystem::is_regular_file(local)) return local;
        }
    }
#elif defined(__APPLE__)
    // Blender's working directory is independent of the loaded add-on.
    static const int anchor = 0;
    Dl_info info{};
    if (dladdr(&anchor, &info) && info.dli_fname)
    {
        auto local = std::filesystem::path(info.dli_fname).parent_path() / relative;
#ifdef DEMO_PLATFORM_IOS
        auto bundled = std::filesystem::path(info.dli_fname).parent_path() / "Environment/lilienstein_4k.ktx2";
        if (std::filesystem::is_regular_file(bundled)) return bundled;
#endif
        if (std::filesystem::is_regular_file(local)) return local;
    }
#endif
    return relative;
}
