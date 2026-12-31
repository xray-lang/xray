/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_cpu_limit.c - Unit tests for the CPU limit a process may use
 *
 * KEY CONCEPT:
 *   The cgroup files are interpreted from their text, so every host checks
 *   the Linux parsing: the CPU controller's path, the mount that holds it,
 *   and the bandwidth limit rounded up. Shares never limit. The live query
 *   always reports a limit within the available CPUs.
 */

#include "../test_framework.h"
#include "base/xchecks.h"
#include "os/os_thread.h"
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "os/cgroup_cpu.inc.c"

#define BYTES(s) (s), (sizeof(s) - 1)

static XrCgroupVersion path_of(const char *text, size_t length, char *out, size_t capacity) {
    const char *path = NULL;
    size_t path_length = 0;
    XrCgroupVersion version = cgroup_cpu_path(text, length, &path, &path_length);
    if (version != XR_CGROUP_NONE && path_length < capacity) {
        memcpy(out, path, path_length);
        out[path_length] = '\0';
    }
    return version;
}

/* The first line of a mountinfo text that matches, as the reader scans it. */
static bool directory_of(const char *mountinfo, size_t length, XrCgroupVersion version, const char *cgroup,
                         char *out, size_t capacity) {
    for (size_t at = 0, end = 0, next = 0; at < length; at = next) {
        next = cgroup_line(mountinfo, length, at, &end);
        if (cgroup_mount_line(mountinfo + at, end - at, version, cgroup, strlen(cgroup), out, capacity))
            return true;
    }
    return false;
}

TEST(cgroup_v2_path) {
    char path[256];
    ASSERT_EQ_INT(path_of(BYTES("0::/user.slice/app.scope\n"), path, sizeof path), XR_CGROUP_V2);
    ASSERT_STR_EQ(path, "/user.slice/app.scope");
}

TEST(cgroup_v1_cpu_wins_over_v2) {
    char path[256];
    ASSERT_EQ_INT(path_of(BYTES("12:cpuset:/a\n"
                               "4:cpu,cpuacct:/docker/abc\n"
                               "0::/system.slice\n"), path, sizeof path), XR_CGROUP_V1);
    ASSERT_STR_EQ(path, "/docker/abc");
}

TEST(cgroup_v1_without_cpu_controller) {
    char path[256];
    ASSERT_EQ_INT(path_of(BYTES("12:cpuset:/a\n3:cpuacct:/b\n"), path, sizeof path), XR_CGROUP_NONE);
    ASSERT_EQ_INT(path_of(BYTES("garbage\n"), path, sizeof path), XR_CGROUP_NONE);
}

TEST(mount_v2_container_root) {
    static const char mountinfo[] =
        "22 1 0:21 / /proc rw,nosuid - proc proc rw\n"
        "30 25 0:26 / /sys/fs/cgroup rw,nosuid shared:4 - cgroup2 cgroup2 rw,nsdelegate\n";
    char out[512];
    ASSERT_TRUE(directory_of(BYTES(mountinfo), XR_CGROUP_V2, "/", out, sizeof out));
    ASSERT_STR_EQ(out, "/sys/fs/cgroup/");
    ASSERT_TRUE(directory_of(BYTES(mountinfo), XR_CGROUP_V2, "/user.slice", out, sizeof out));
    ASSERT_STR_EQ(out, "/sys/fs/cgroup/user.slice");
    ASSERT_FALSE(directory_of(BYTES(mountinfo), XR_CGROUP_V1, "/user.slice", out, sizeof out));
}

TEST(mount_v1_nested_root_and_escapes) {
    static const char mountinfo[] =
        "40 30 0:35 /docker /sys/fs/cgroup/cpu\\040set rw - cgroup cgroup rw,cpuset\n"
        "41 30 0:36 /docker /sys/fs/cgroup/cpu,cpuacct rw - cgroup cgroup rw,cpu,cpuacct\n";
    char out[512];
    ASSERT_TRUE(directory_of(BYTES(mountinfo), XR_CGROUP_V1, "/docker/abc", out, sizeof out));
    ASSERT_STR_EQ(out, "/sys/fs/cgroup/cpu,cpuacct/abc");
    /* "/dockerx" is not under the root "/docker". */
    ASSERT_FALSE(directory_of(BYTES(mountinfo), XR_CGROUP_V1, "/dockerx/abc", out, sizeof out));
    static const char escaped[] = "41 30 0:36 / /mnt/cg\\040x rw - cgroup cgroup rw,cpu\n";
    ASSERT_TRUE(directory_of(BYTES(escaped), XR_CGROUP_V1, "/a", out, sizeof out));
    ASSERT_STR_EQ(out, "/mnt/cg x/a");
}

TEST(mount_outside_namespace) {
    static const char mountinfo[] = "30 25 0:26 /sandbox /sys/fs/cgroup rw - cgroup2 cgroup2 rw\n";
    char out[512];
    ASSERT_FALSE(directory_of(BYTES(mountinfo), XR_CGROUP_V2, "/../../init", out, sizeof out));
    ASSERT_TRUE(directory_of(BYTES(mountinfo), XR_CGROUP_V2, "/sandbox/job", out, sizeof out));
    ASSERT_STR_EQ(out, "/sys/fs/cgroup/job");
}

TEST(v2_limits_round_up) {
    unsigned cpus = 99;
    ASSERT_TRUE(cgroup_v2_cpus(BYTES("max 100000\n"), &cpus));
    ASSERT_EQ_UINT(cpus, 0u);
    ASSERT_TRUE(cgroup_v2_cpus(BYTES("200000 100000\n"), &cpus));
    ASSERT_EQ_UINT(cpus, 2u);
    ASSERT_TRUE(cgroup_v2_cpus(BYTES("150000 100000\n"), &cpus));
    ASSERT_EQ_UINT(cpus, 2u);
    ASSERT_TRUE(cgroup_v2_cpus(BYTES("50000 100000"), &cpus));
    ASSERT_EQ_UINT(cpus, 1u);
    ASSERT_FALSE(cgroup_v2_cpus(BYTES("200000 0\n"), &cpus));
    ASSERT_FALSE(cgroup_v2_cpus(BYTES("200000\n"), &cpus));
    ASSERT_FALSE(cgroup_v2_cpus(BYTES("-1 100000\n"), &cpus));
    ASSERT_FALSE(cgroup_v2_cpus(BYTES("12345678901234567890 100000\n"), &cpus));
}

TEST(v1_limits_round_up) {
    unsigned cpus = 99;
    ASSERT_TRUE(cgroup_v1_cpus(BYTES("-1\n"), BYTES("100000\n"), &cpus));
    ASSERT_EQ_UINT(cpus, 0u);
    ASSERT_TRUE(cgroup_v1_cpus(BYTES("250000\n"), BYTES("100000\n"), &cpus));
    ASSERT_EQ_UINT(cpus, 3u);
    ASSERT_FALSE(cgroup_v1_cpus(BYTES("250000\n"), BYTES("0\n"), &cpus));
    ASSERT_FALSE(cgroup_v1_cpus(BYTES("x\n"), BYTES("100000\n"), &cpus));
}

TEST(live_limit_within_available) {
    XrOsCpuLimit cpus = xr_os_cpu_limit();
    ASSERT_GE(cpus.limit, 1u);
    ASSERT_LE(cpus.limit, cpus.available);
    ASSERT_LE(cpus.available, xr_os_cpu_count());
}

#if defined(XR_OS_LINUX)
#include <sched.h>
/* The live query follows the affinity mask the process runs under. */
TEST(live_limit_follows_affinity) {
    cpu_set_t original, narrowed;
    CPU_ZERO(&original);
    ASSERT_EQ_INT(sched_getaffinity(0, sizeof(original), &original), 0);
    if (CPU_COUNT(&original) < 3) return;
    CPU_ZERO(&narrowed);
    int kept = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE && kept < 2; ++cpu)
        if (CPU_ISSET(cpu, &original)) { CPU_SET(cpu, &narrowed); ++kept; }
    ASSERT_EQ_INT(sched_setaffinity(0, sizeof(narrowed), &narrowed), 0);
    XrOsCpuLimit cpus = xr_os_cpu_limit();
    ASSERT_EQ_INT(sched_setaffinity(0, sizeof(original), &original), 0);
    ASSERT_EQ_UINT(cpus.available, 2u);
    ASSERT_LE(cpus.limit, 2u);
}
#endif

TEST_MAIN_BEGIN()

RUN_TEST_SUITE("CPU limit - cgroup membership");
RUN_TEST(cgroup_v2_path);
RUN_TEST(cgroup_v1_cpu_wins_over_v2);
RUN_TEST(cgroup_v1_without_cpu_controller);

RUN_TEST_SUITE("CPU limit - cgroup mounts");
RUN_TEST(mount_v2_container_root);
RUN_TEST(mount_v1_nested_root_and_escapes);
RUN_TEST(mount_outside_namespace);

RUN_TEST_SUITE("CPU limit - bandwidth");
RUN_TEST(v2_limits_round_up);
RUN_TEST(v1_limits_round_up);
RUN_TEST(live_limit_within_available);
#if defined(XR_OS_LINUX)
RUN_TEST(live_limit_follows_affinity);
#endif

TEST_MAIN_END()
