/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_model.h - Stable AOT toolchain provider/target domain model
 */

#ifndef XTC_MODEL_H
#define XTC_MODEL_H

#include "../../base/xdefs.h"

#include <stdbool.h>
#include <stddef.h>

typedef enum XrToolchainSelector {
    XR_TOOLCHAIN_SELECTOR_AUTO = 0,
    XR_TOOLCHAIN_SELECTOR_HOST,
    XR_TOOLCHAIN_SELECTOR_CLANG,
    XR_TOOLCHAIN_SELECTOR_GCC,
    XR_TOOLCHAIN_SELECTOR_MSVC,
    XR_TOOLCHAIN_SELECTOR_ZIG,
} XrToolchainSelector;

typedef enum XrToolchainTargetArch {
    XR_TOOLCHAIN_TARGET_ARCH_X86 = 0,
    XR_TOOLCHAIN_TARGET_ARCH_X86_64,
    XR_TOOLCHAIN_TARGET_ARCH_ARM,
    XR_TOOLCHAIN_TARGET_ARCH_AARCH64,
    XR_TOOLCHAIN_TARGET_ARCH_POWERPC64,
    XR_TOOLCHAIN_TARGET_ARCH_LOONGARCH64,
    XR_TOOLCHAIN_TARGET_ARCH_RISCV32,
    XR_TOOLCHAIN_TARGET_ARCH_RISCV64,
    XR_TOOLCHAIN_TARGET_ARCH_THUMB,
} XrToolchainTargetArch;

typedef enum XrToolchainTargetOs {
    XR_TOOLCHAIN_TARGET_OS_NONE = 0,
    XR_TOOLCHAIN_TARGET_OS_DARWIN,
    XR_TOOLCHAIN_TARGET_OS_LINUX,
    XR_TOOLCHAIN_TARGET_OS_WINDOWS,
} XrToolchainTargetOs;

typedef enum XrToolchainTargetAbi {
    XR_TOOLCHAIN_TARGET_ABI_NONE = 0,
    XR_TOOLCHAIN_TARGET_ABI_DARWIN,
    XR_TOOLCHAIN_TARGET_ABI_GNU,
    XR_TOOLCHAIN_TARGET_ABI_MUSL,
    XR_TOOLCHAIN_TARGET_ABI_MSVC,
    XR_TOOLCHAIN_TARGET_ABI_EABI,
} XrToolchainTargetAbi;

typedef enum XrToolchainTargetEndian {
    XR_TOOLCHAIN_TARGET_ENDIAN_LITTLE = 0,
    XR_TOOLCHAIN_TARGET_ENDIAN_BIG,
} XrToolchainTargetEndian;

typedef struct XrToolchainTarget {
    const char *requested_name;
    const char *name;
    const char *zig_triple;
    const char *cpu;
    const char *exe_suffix;
    XrToolchainTargetArch arch;
    XrToolchainTargetOs os;
    XrToolchainTargetAbi abi;
    XrToolchainTargetEndian endian;
    int pointer_bits;
    bool is_native;
} XrToolchainTarget;

XR_FUNC bool xtc_target_parse(const char *text, XrToolchainTarget *out, char *err, size_t err_size);

XR_FUNC bool xtc_selector_parse(const char *text, XrToolchainSelector *out, char *err,
                                size_t err_size);
XR_FUNC const char *xtc_selector_name(XrToolchainSelector selector);

#endif /* XTC_MODEL_H */
