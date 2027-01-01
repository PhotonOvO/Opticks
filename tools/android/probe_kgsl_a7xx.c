// Build with the Android NDK and Mesa src/freedreno/vulkan on the include path.
// A7xx event ids from freedreno/registers/adreno/a7xx_perfcntrs.xml.
// These are GPU-wide samples. They are not attributed to a process or a draw.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#ifndef __user
#define __user
#endif
#include "msm_kgsl.h"

struct event {
    unsigned group, selector;
    const char *name;
};

static const struct event events[] = {
    {KGSL_PERFCOUNTER_GROUP_SP, 0, "SP_BUSY_CYCLES"},
    {KGSL_PERFCOUNTER_GROUP_SP, 1, "SP_ALU_WORKING_CYCLES"},
    {KGSL_PERFCOUNTER_GROUP_SP, 4, "SP_STALL_CYCLES_TP"},
    {KGSL_PERFCOUNTER_GROUP_SP, 5, "SP_STALL_CYCLES_UCHE"},
    {KGSL_PERFCOUNTER_GROUP_TP, 6, "TP_L1_CACHELINE_REQUESTS"},
    {KGSL_PERFCOUNTER_GROUP_TP, 7, "TP_L1_CACHELINE_MISSES"},
    {KGSL_PERFCOUNTER_GROUP_UCHE, 4, "UCHE_VBIF_READ_BEATS_TP"},
    {KGSL_PERFCOUNTER_GROUP_UCHE, 5, "UCHE_VBIF_READ_BEATS_VFD"},
};
enum { N = sizeof(events) / sizeof(events[0]) };

int main(void)
{
    int fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    struct kgsl_perfcounter_query q = {.groupid = KGSL_PERFCOUNTER_GROUP_SP};
    struct kgsl_perfcounter_read_group groups[N] = {0};
    struct kgsl_perfcounter_read r = {.reads = groups};
    unsigned long long before[N] = {0};
    const char *stage = "open";
    if (fd < 0) goto done;
    stage = "query";
    if (ioctl(fd, IOCTL_KGSL_PERFCOUNTER_QUERY, &q)) goto done;
    for (unsigned i = 0; i < N; ++i) {
        struct kgsl_perfcounter_get g = {.groupid = events[i].group, .countable = events[i].selector};
        stage = "get";
        if (ioctl(fd, IOCTL_KGSL_PERFCOUNTER_GET, &g)) goto done;
        groups[i].groupid = g.groupid;
        groups[i].countable = g.countable;
        ++r.count;
        // Test read access before reserving the rest of the slots.
        stage = "read";
        if (!i && ioctl(fd, IOCTL_KGSL_PERFCOUNTER_READ, &r)) goto done;
    }
    if (ioctl(fd, IOCTL_KGSL_PERFCOUNTER_READ, &r)) goto done;
    for (unsigned i = 0; i < N; ++i) before[i] = groups[i].value;
    stage = "sample";
    if (usleep(100000)) goto done;
    stage = "read";
    if (ioctl(fd, IOCTL_KGSL_PERFCOUNTER_READ, &r)) goto done;
    stage = NULL;
done:
    {
        int error = stage ? errno : 0;
        unsigned released = 0;
        for (unsigned i = 0; i < r.count; ++i) {
            struct kgsl_perfcounter_put p = {.groupid = events[i].group, .countable = events[i].selector};
            if (!ioctl(fd, IOCTL_KGSL_PERFCOUNTER_PUT, &p)) ++released;
        }
        if (fd >= 0) close(fd);
        const char *status = !stage ? "readable" :
            (error == EPERM || error == EACCES) ? "permission_denied" : "unavailable";
        printf("{\"status\":\"%s\",\"stage\":\"%s\",\"errno\":%d,\"sp_slots\":%u,"
               "\"reserved\":%u,\"released\":%u,\"device_wide_delta\":{",
               status, stage ? stage : "complete", error, q.max_counters, r.count, released);
        if (!stage) {
            for (unsigned i = 0; i < N; ++i)
                printf("%s\"%s\":%llu", i ? "," : "", events[i].name, groups[i].value-before[i]);
        }
        puts("}}");
        return r.count != released;
    }
}
