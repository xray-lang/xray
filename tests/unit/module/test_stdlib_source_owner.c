/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_stdlib_source_owner.c - Source metadata without runtime binders
 */
#include "module/xstdlib_embedded.h"
#include "module/xmodule_fingerprint.h"
#include "base/xsha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)

static const char *logical_source(const char *path) {
    const XrStdlibLogicalSource *row=xr_get_embedded_stdlib_source(path);
    CHECK(row && row->text && !strcmp(row->logical_path,path));
    XrFingerprint computed;
    xr_module_source_fingerprint(row->text,&computed);
    CHECK(!memcmp(row->fingerprint.bytes,computed.bytes,sizeof(computed.bytes)));
    return row->text;
}
static void source_identity(const char *name) {
    const XrStdlibSourceDescriptor *descriptor=xr_stdlib_source_descriptor(name);
    const char *source=xr_get_embedded_stdlib(name);
    CHECK(descriptor && !strcmp(descriptor->name,name) && source && descriptor->source==source);
    CHECK(descriptor==xr_stdlib_source_descriptor(name) && source==xr_get_embedded_stdlib(name));
    uint8_t digest[32]; size_t length=strlen(source);
    xr_sha256((const uint8_t *)source,length,digest);
    printf("SOURCE %s %zu ",name,length);
    for(unsigned i=0;i<sizeof(digest);++i)printf("%02x",(unsigned)digest[i]);
    putchar('\n');
}
int main(void) {
    source_identity("io");source_identity("path");
    CHECK(logical_source("io/io.xr")==xr_get_embedded_stdlib("io"));
    CHECK(logical_source("path/path.xr")==xr_get_embedded_stdlib("path"));
    CHECK(logical_source("path/_lexical.xr") && !xr_get_embedded_stdlib("_lexical"));
    CHECK(!xr_get_embedded_stdlib_source("path/path") && !xr_get_embedded_stdlib_source(NULL));
    const XrStdlibSourceDescriptor *io=xr_stdlib_source_descriptor("io");
    CHECK(io && io->source == xr_get_embedded_stdlib("io"));
    CHECK(!xr_stdlib_source_descriptor("?") && !xr_get_embedded_stdlib("?"));
    CHECK(!xr_stdlib_source_descriptor(NULL) && !xr_get_embedded_stdlib(NULL));
    puts("source metadata: immutable borrowed descriptors, original source bytes, no runtime binder linkage PASS");
    return 0;
}
