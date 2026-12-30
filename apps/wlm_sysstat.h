/* ========================================================================= */
/**
 * @file wlm_sysstat.h
 *
 * Helpers for reading system statistics (CPU, memory) from /proc.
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
#ifndef __WLM_SYSSTAT_H__
#define __WLM_SYSSTAT_H__

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/** Aggregate CPU times, in jiffies, as reported by /proc/stat. */
typedef struct {
    /** Time spent in user mode. */
    uint64_t                  user;
    /** Time spent in user mode with low priority. */
    uint64_t                  nice;
    /** Time spent in system mode, including irq, softirq and steal. */
    uint64_t                  system;
    /** Time spent idle. */
    uint64_t                  idle;
    /** Time spent waiting for I/O. */
    uint64_t                  iowait;
} wlm_cpu_times_t;

/** Memory statistics, in kB, as reported by /proc/meminfo. */
typedef struct {
    /** Total memory. */
    uint64_t                  total;
    /** Available memory. */
    uint64_t                  available;
    /** Total swap. */
    uint64_t                  swap_total;
    /** Free swap. */
    uint64_t                  swap_free;
} wlm_mem_info_t;

/**
 * Reads aggregate CPU times from /proc/stat.
 *
 * @param times_ptr
 *
 * @return true on success.
 */
bool wlm_sysstat_read_cpu(wlm_cpu_times_t *times_ptr);

/** @return Sum of all fields of `times_ptr`. */
uint64_t wlm_sysstat_cpu_total(const wlm_cpu_times_t *times_ptr);

/**
 * Computes the CPU load between two samples.
 *
 * @param prev_ptr
 * @param curr_ptr
 *
 * @return The share of non-idle time, in [0, 1].
 */
double wlm_sysstat_cpu_load(const wlm_cpu_times_t *prev_ptr,
                            const wlm_cpu_times_t *curr_ptr);

/**
 * Reads memory information from /proc/meminfo.
 *
 * @param info_ptr
 *
 * @return true on success.
 */
bool wlm_sysstat_read_mem(wlm_mem_info_t *info_ptr);

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLM_SYSSTAT_H__ */
/* == End of wlm_sysstat.h ================================================= */
