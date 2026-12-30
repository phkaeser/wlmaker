/* ========================================================================= */
/**
 * @file wlm_sysstat.c
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "wlm_sysstat.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
bool wlm_sysstat_read_cpu(wlm_cpu_times_t *times_ptr)
{
    FILE *fp = fopen("/proc/stat", "r");
    if (NULL == fp) return false;

    uint64_t user = 0, nice = 0, system = 0, idle = 0, iowait = 0;
    uint64_t irq = 0, softirq = 0, steal = 0;
    int n = fscanf(fp, "cpu %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64
                   " %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64,
                   &user, &nice, &system, &idle,
                   &iowait, &irq, &softirq, &steal);
    fclose(fp);
    if (4 > n) return false;

    times_ptr->user = user;
    times_ptr->nice = nice;
    times_ptr->system = system + irq + softirq + steal;
    times_ptr->idle = idle;
    times_ptr->iowait = iowait;
    return true;
}

/* ------------------------------------------------------------------------- */
uint64_t wlm_sysstat_cpu_total(const wlm_cpu_times_t *times_ptr)
{
    return times_ptr->user + times_ptr->nice + times_ptr->system +
        times_ptr->idle + times_ptr->iowait;
}

/* ------------------------------------------------------------------------- */
double wlm_sysstat_cpu_load(const wlm_cpu_times_t *prev_ptr,
                            const wlm_cpu_times_t *curr_ptr)
{
    uint64_t total_prev = wlm_sysstat_cpu_total(prev_ptr);
    uint64_t total_curr = wlm_sysstat_cpu_total(curr_ptr);
    if (total_curr <= total_prev) return 0.0;

    uint64_t idle_prev = prev_ptr->idle + prev_ptr->iowait;
    uint64_t idle_curr = curr_ptr->idle + curr_ptr->iowait;
    uint64_t idle = idle_curr >= idle_prev ? idle_curr - idle_prev : 0;
    double load = 1.0 - (double)idle / (double)(total_curr - total_prev);
    return load < 0.0 ? 0.0 : (load > 1.0 ? 1.0 : load);
}

/* ------------------------------------------------------------------------- */
bool wlm_sysstat_read_mem(wlm_mem_info_t *info_ptr)
{
    FILE *fp = fopen("/proc/meminfo", "r");
    if (NULL == fp) return false;

    memset(info_ptr, 0, sizeof(*info_ptr));
    char line[256];
    unsigned found = 0;
    while (NULL != fgets(line, sizeof(line), fp)) {
        uint64_t value;
        if (1 == sscanf(line, "MemTotal: %" SCNu64, &value)) {
            info_ptr->total = value;
            found++;
        } else if (1 == sscanf(line, "MemAvailable: %" SCNu64, &value)) {
            info_ptr->available = value;
            found++;
        } else if (1 == sscanf(line, "SwapTotal: %" SCNu64, &value)) {
            info_ptr->swap_total = value;
        } else if (1 == sscanf(line, "SwapFree: %" SCNu64, &value)) {
            info_ptr->swap_free = value;
        }
    }
    fclose(fp);
    return 2 <= found && 0 < info_ptr->total;
}

/* == End of wlm_sysstat.c ================================================= */
