#include "Probe.h"
#import <Metal/Metal.h>
#import <UIKit/UIKit.h>
#include <mach/mach.h>

namespace soak
{
void present(void* drawable, std::shared_ptr<Presentation> sample)
{
    id<MTLDrawable> target = (__bridge id<MTLDrawable>)drawable;
    [target addPresentedHandler:^(id<MTLDrawable> frame) {
        const double t = frame.presentedTime;
        sample->seconds.store(t > 0 ? t : -1.);
    }];
    [target presentAfterMinimumDuration:1.0 / 60.0];
}

int thermal() { return int(NSProcessInfo.processInfo.thermalState); }

double footprintMB()
{
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count)
        != KERN_SUCCESS) return -1;
    return double(info.phys_footprint) / (1024 * 1024);
}

std::string documents()
{
    return [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES)
        firstObject].fileSystemRepresentation;
}

void keepAwake(bool enabled) { UIApplication.sharedApplication.idleTimerDisabled = enabled; }
}
