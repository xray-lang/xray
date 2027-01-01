/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_config.c - Take the settings of xray.toml over into the server
 */

#include "xlsp_source_config.h"
#include "../../api/xsource_compile.h"
#include "../../base/xmalloc.h"

XR_FUNC void xlsp_config_free_ignores(XlspConfig *config) {
    if (!config) return;
    for (int i = 0; i < config->ignore_pattern_count; ++i)
        xr_free(config->ignore_patterns[i].pattern);
    xr_free(config->ignore_patterns);
    config->ignore_patterns = NULL;
    config->ignore_pattern_count = config->ignore_pattern_capacity = 0;
}

XR_FUNC bool xlsp_config_load_from_toml(XlspConfig *config, const char *root_path) {
    if (!config || !root_path) return false;
    XrCompileResourceLimits resources_limits = xr_source_compile_default_resource_limits();
    XrTomlParseLimits parse_limits = xr_source_compile_default_manifest_limits();
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&resources_limits, &resources) != XR_COMPILE_RESOURCE_OK)
        return false;
    XlspSourceConfig *owner = NULL;
    XrXirStatus status = xlsp_source_config_read(resources, root_path, config, &parse_limits, &owner);
    if (status == XR_XIR_OK) status = xlsp_source_config_apply(owner, config);
    xlsp_source_config_free(owner);
    xr_compile_resources_release(resources);
    return status == XR_XIR_OK;
}
