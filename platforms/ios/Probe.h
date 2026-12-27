#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace soak
{
struct Presentation
{
    std::atomic<double> seconds{};
};
void present(void* drawable, std::shared_ptr<Presentation> sample);
inline constexpr unsigned lumaBytes = 128 * 72;
void encodeLuma(void* buffer, void* texture, uint64_t serial);
const uint8_t* readLuma(uint64_t serial);
void saveTextures(void* drawable, void* history, const char* name);
void showStats(void* layer, const char* text);
void fitDrawable(void* layer, int width, int height);
int thermal();
double footprintMB(double& peakMiB);
double metalAllocatedMB(void* layer);
std::string documents();
void keepAwake(bool enabled);
}
