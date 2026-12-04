/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_vm_package.c - Retain the exact verified text behind typed VM bridges
 * KEY CONCEPT:
 *   The compiler produces a narrow position-independent image. Its accepted
 *   text belongs to an executable mapping that never depends on a loader path.
 */
#include "xcli_vm_package.h"

#if XR_CLI_NATIVE_VM_MACHO || XR_CLI_NATIVE_VM_PE
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include "os/os_mem.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#if XR_CLI_NATIVE_VM_PE
#include <windows.h>
#endif

typedef struct PackageText {
    _Atomic uint32_t references;
    void *address;
    size_t size;
} PackageText;

static bool package_text_retain(void *context) {
    PackageText *self = context;
    uint32_t count = atomic_load_explicit(&self->references, memory_order_relaxed);
    while (count && count != UINT32_MAX) {
        if (atomic_compare_exchange_weak_explicit(&self->references, &count, count + 1,
            memory_order_relaxed, memory_order_relaxed)) return true;
    }
    return false;
}

static void package_text_release(void *context) {
    PackageText *self = context;
    uint32_t count = atomic_fetch_sub_explicit(&self->references, 1, memory_order_acq_rel);
    XR_CHECK(count, "only a provider lease can retire mapped text");
    if (count == 1) {
        XR_CHECK(xr_mem_unmap(self->address, self->size), "provider owns one exact executable mapping");
        xr_free(self);
    }
}

static PackageText *image_publish(const uint8_t *image, const XrCliVmImageText *section) {
    PackageText *text = xr_malloc(sizeof(*text));
    if (!text) return NULL;
    text->size = section->mapping_size;
    text->address = xr_mem_map(text->size, XR_MEM_PROT_READ | XR_MEM_PROT_WRITE);
    if (!text->address) {
        xr_free(text);
        return NULL;
    }
    atomic_init(&text->references, 1);
#if XR_CLI_NATIVE_VM_PE
    char *code = text->address;
#else
    char *code = (char *)text->address + section->offset;
#endif
    memcpy(code, image + section->offset, section->length);
    if (!xr_mem_protect(text->address, text->size, XR_MEM_PROT_READ | XR_MEM_PROT_EXEC)) {
        package_text_release(text);
        return NULL;
    }
#if XR_CLI_NATIVE_VM_PE
    if (!FlushInstructionCache(GetCurrentProcess(), code, section->length)) {
        package_text_release(text);
        return NULL;
    }
#else
    __builtin___clear_cache(code, code + section->length);
#endif
    return text;
}

static XrRbcCompileStatus package_image_error(XrRbcCompileDiagnostic *diagnostic,
    XrRbcCompileStatus status, const char *message) {
    if (diagnostic) {
        *diagnostic = (XrRbcCompileDiagnostic){.status = status};
        snprintf(diagnostic->message, sizeof(diagnostic->message), "%s", message);
    }
    return status;
}
#endif

XR_FUNC XrRbcCompileStatus xr_cli_lir_compile_vm_package(XrCompileResources *resources,
    const XrCliNativeOptions *options, XrLirFunction entry, XrRbcProgram **program,
    XrRbcCompileDiagnostic *diagnostic) {
#if XR_CLI_NATIVE_VM_MACHO || XR_CLI_NATIVE_VM_PE
    uint8_t *bytes = NULL;
    XrCliVmImageText section = {0};
    if (!xr_cli_lir_vm_image(resources, options, &bytes, &section))
        return package_image_error(diagnostic, XR_RBC_COMPILE_UNSUPPORTED, "cannot compile the package VM image");
    PackageText *text = image_publish(bytes, &section);
    xr_compile_resources_free(bytes);
    if (!text)
        return package_image_error(diagnostic, XR_RBC_COMPILE_UNSUPPORTED,
            "cannot publish verified package VM text as executable memory");
    XrRbcLirPackageI64Symbol symbol = {0};
    for (uint32_t i = 0; i < xr_lir_function_count(options->module); ++i) {
        XrLirFunctionView view;
        if (!xr_cli_lir_package_function(options->module, i, &symbol.declaration, &view)) continue;
        symbol.symbol = view.name;
        symbol.symbol_length = view.name_length;
        break;
    }
    XR_CHECK(symbol.symbol, "the checked module has exactly one package declaration");
    void *address = (char *)text->address + section.entry;
    _Static_assert(sizeof(symbol.bridge) == sizeof(address), "host uses flat C function pointers");
    memcpy(&symbol.bridge, &address, sizeof(address));
    XrRbcLirPackageI64Provider provider = {
        &symbol, 1, {text, package_text_retain, package_text_release}
    };
    XrRbcCompileStatus result = xr_rbc_compile_with_package_i64(options->module, entry, &provider, program, diagnostic);
    package_text_release(text);
    return result;
#else
    (void)resources;
    return xr_rbc_compile(options->module, entry, program, diagnostic);
#endif
}
