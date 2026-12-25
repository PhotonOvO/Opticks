#pragma once
#include <atomic>
#include <memory>
#include <string>

namespace soak
{
struct Presentation
{
    std::atomic<double> seconds{};
};
void present(void* drawable, std::shared_ptr<Presentation> sample);
int thermal();
double footprintMB();
std::string documents();
void keepAwake(bool enabled);
}
