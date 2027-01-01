/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

/* Read-only EPSS evidence. PERF_STATE is a request, not a measured clock. */
struct DitingCpuFrequencyDomain {
    uint32_t first, count, live, levels, enabled, per_core;
    uint32_t domain_state, limit_status, pdmem_index, highest_khz;
    uint32_t request[4], request_khz[4];
};
struct DitingCpuFrequencySnapshot {
    uint32_t version, bytes, sequence, mode;
    uint64_t timestamp_ns;
    struct DitingCpuFrequencyDomain domains[3];
};
#if defined(__cplusplus)
static_assert(sizeof(DitingCpuFrequencySnapshot)==240,"CPU frequency snapshot ABI");
#endif
/* Percent of each domain's cap still allowed, from the hottest on-die sensor in 0.1 C.
 * Stepped limiter (82 C trip, 74 C clear after 3 cool samples, 95 C critical floor 40%).
 * EPSS/LMh, TSENS reset and the PMIC still act on their own. */
static inline unsigned diting_cpu_thermal_limit(int hottest,unsigned limit)
{
    if(hottest>=950)return 40;
    if(hottest>=820)return limit>40?limit-10:40;
    if(hottest<740)return limit<100?limit+10:100;
    return limit;
}
