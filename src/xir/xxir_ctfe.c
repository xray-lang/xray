/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe.c - Independent finite compiler instruction execution
 *
 * KEY CONCEPT:
 *   Only the common scalar kernel is linked; no native-cache bootstrap dependency.
 */
#include "xxir_ctfe.h"
#include "xxir_intrinsic.h"
#include "xxir_ctfe_batch_internal.h"
#include "xxir_internal.h"
#include "xxir_prelude_classes.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_pool.h"
#include "xxir_value_internal.h"
#include "xxir_interpreter_state.h"
#include "xxir_scalar_core.h"
#include <string.h>
typedef XirScalarCoreRun ScalarRun;
#include "xxir_ctfe.inc.c"
