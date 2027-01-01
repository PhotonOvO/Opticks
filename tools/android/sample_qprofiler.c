// Optional Android shell sampler. Compile against the local QProfiler Realtime SDK.
// Usage: sample_qprofiler PERIOD_US COUNT 'GPU Average Frequency' ['% Shaders Busy' ...]
// The timestamps bracket the host API read, not the GPU counter latch.
#include <QProfiler/Interface/QPRealtime.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { MAX_METRICS = 24, MAX_SAMPLES = 120000 };

static long positive(const char *value, long max)
{
    char *end = NULL;
    long n = strtol(value, &end, 10);
    return *end || n <= 0 || n > max ? 0 : n;
}

static int64_t boot_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) return -1;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int read_sample(const qpRealtimeMetricID *ids, int n)
{
    const qpRealtimeData *data = NULL;
    size_t size = 0;
    int64_t before = boot_ns();
    qpResultCode result = qprofiler_GetRealtimeValues(&data, &size);
    int64_t after = boot_ns();
    if (before < 0 || after < before || result != qpResultSuccess || !data || size != (size_t)n) {
        fprintf(stderr, "Invalid sample: result %d, metrics %zu/%d\n", result, size, n);
        return 1;
    }
    double values[MAX_METRICS];
    for (int i = 0; i < n; i++) {
        int found = 0;
        for (size_t j = 0; j < size; j++) {
            if (data[j].metricId == ids[i]) {
                values[i] = data[j].value;
                found++;
            }
        }
        if (found != 1 || !isfinite(values[i])) return 1;
    }
    printf("%" PRId64 ",%" PRId64, before, after);
    for (int i = 0; i < n; i++) printf(",%.12g", values[i]);
    return puts("") == EOF;
}

static int run(long us, long samples, int n, char **names)
{
    const qpRealtimeMetricProperties *catalog = NULL;
    size_t items = 0;
    if (qprofiler_GetAvailableRealtimeMetrics(&catalog, &items) != qpResultSuccess || !catalog)
        return 1;
    qpRealtimeMetricID ids[MAX_METRICS];
    for (int i = 0; i < n; i++) {
        if (!*names[i] || strpbrk(names[i], ",\"\r\n")) return 1;
        int found = 0;
        for (size_t j = 0; j < items; j++) {
            const qpRealtimeMetricProperties *p = &catalog[j];
            if (p->category && p->name && !strcmp(p->category, "GPU") && !strcmp(p->name, names[i])) {
                ids[i] = p->metricId;
                found++;
            }
        }
        if (found != 1) {
            fprintf(stderr, "GPU metric matched %d entries: %s\n", found, names[i]);
            return 1;
        }
        for (int j = 0; j < i; j++) if (ids[i] == ids[j]) return 1;
    }

    const qpRealtimeMetricID *missing = NULL;
    size_t unavailable = 0;
    qpResultCode rc = qprofiler_StartRealtimeMonitor(ids, n, &missing, &unavailable);
    if (rc != qpResultSuccess || unavailable) {
        fprintf(stderr, "Monitor failed: %d, unavailable %zu\n", rc, unavailable);
        if (rc == qpResultSuccess) qprofiler_StopRealtimeMonitor();
        return 1;
    }

    printf("before_ns,after_ns");
    for (int i = 0; i < n; i++) printf(",%s", names[i]);
    puts("");
    int failed = 0;
    // Include an initial reading so subsequent samples have two known endpoints.
    for (long i = 0; i <= samples && !failed; i++) {
        struct timespec wait = { .tv_sec = us / 1000000, .tv_nsec = us % 1000000 * 1000 };
        while (nanosleep(&wait, &wait) != 0) {
            if (errno == EINTR) continue;
            failed = 1;
            break;
        }
        if (!failed) failed = read_sample(ids, n);
    }
    if (qprofiler_StopRealtimeMonitor() != qpResultSuccess) failed = 1;
    return failed || fflush(stdout) || ferror(stdout);
}

int main(int argc, char **argv)
{
    if (argc < 4 || argc > MAX_METRICS + 3) return 2;
    long us = positive(argv[1], 1000000);
    long samples = positive(argv[2], MAX_SAMPLES);
    if (us < 1000 || !samples) return 2;
    qpConfig config = { .enableHighFrequencyRealtime = us < 50000 };
    int32_t version = 0;
    qpResultCode rc = qprofiler_Init(&config, &version);
    fprintf(stderr, "QProfiler %d.%d, highFrequency=%u, init=%d\n",
            version >> 16, version & 65535, config.enableHighFrequencyRealtime, rc);
    if (rc != qpResultSuccess) return 1;
    int failed = run(us, samples, argc - 3, argv + 3);
    if (qprofiler_Shutdown() != qpResultSuccess) failed = 1;
    return failed;
}
