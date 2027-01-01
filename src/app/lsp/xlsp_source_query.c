/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "xlsp_source_snapshot_internal.h"
#include "xlsp_source_signature.h"
#include "../../base/xfileio.h"
#include "../../module/xmodule_fingerprint.h"
#include "../../os/os_fs.h"
#include "../../xir/xxir_source_calls.h"
#include "../../xir/xxir_source_corpus.h"
#include "../../shared/xr_utf8_core.h"
#include "../../types/xcompile_memory.h"
#include "../../toolchain/xcompiler_session.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct LspSourceText {
    char *uri, *text, *path, *logical, *identity;
    size_t uri_length, length;
    int64_t version;
    uint32_t module;
    uint32_t *modules;size_t module_count;
    bool on_disk; /* Read from its file, as opposed to a document of the caller. */
    XlspSourceLines *lines;
} LspSourceText;
struct XlspSourceSnapshot {
    XrCompileResources *resources; /* The allocated owner itself pins this ledger. */
    LspSourceText *texts;
    size_t count, entry;
    XrXirSourceSnapshot *query;
};
XR_FUNC bool xlsp_source_snapshot_uses_resources(const XlspSourceSnapshot *s,const XrCompileResources *resources) {
    return s&&resources&&s->resources==resources;
}
/* The text of an open document may hold a NUL: a mistake, and not an end. */
static XrXirStatus lsp_copy_text(const XlspSourceSnapshot *s, const char *bytes, size_t length, char **out) {
    if (!bytes || length == SIZE_MAX) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_alloc(s->resources, length + 1, (void **)out));
    if (status != XR_XIR_OK) return status;
    memcpy(*out, bytes, length); (*out)[length] = 0;
    return XR_XIR_OK;
}
static XrXirStatus lsp_copy(const XlspSourceSnapshot *s, const char *bytes, size_t length, char **out) {
    return bytes && length != SIZE_MAX && memchr(bytes, 0, length) ? XR_XIR_BAD_STRUCTURE :
        lsp_copy_text(s, bytes, length, out);
}
static XrXirStatus lsp_equal(const char *a, const char *b, size_t length, bool *equal) {
    *equal = !memcmp(a, b, length);
    return XR_XIR_OK;
}
static XrXirStatus lsp_text_has_module(const LspSourceText *d,uint32_t module,bool *out) {
    for(size_t i=0;i<d->module_count;++i) {
        if(d->modules[i]==module){*out=true;return XR_XIR_OK;}
    }
    *out=false;return XR_XIR_OK;
}
static int lsp_hex(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
/* URI syntax is decoded once, before authoritative identity construction.
 * No filesystem case, symlink, device-path or path-equivalence guesses occur. */
static XrXirStatus lsp_uri_path(const XlspSourceSnapshot *s, LspSourceText *d) {
    if (d->uri_length < 8) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status;
    if (memcmp(d->uri, "file://", 7)) return XR_XIR_BAD_STRUCTURE;
    size_t start = 7, host_end = start;
    while (host_end < d->uri_length) {
        unsigned char c = (unsigned char)d->uri[host_end];
        if (c == '/') break;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '.')) return XR_XIR_BAD_STRUCTURE;
        ++host_end;
    }
    if (host_end == d->uri_length) return XR_XIR_BAD_STRUCTURE;
    bool local = host_end == start;
    if (host_end - start == 9) {
        local = !memcmp(d->uri + start, "localhost", 9);
    }
    status = xir_compile_resource_status(xr_compile_resources_alloc(s->resources, d->uri_length + 1, (void **)&d->path));
    if (status != XR_XIR_OK) return status;
    size_t used = 0;
    if (!local) {
#if defined(XR_OS_WINDOWS)
        d->path[used++] = '/'; d->path[used++] = '/';
        memcpy(d->path + used, d->uri + start, host_end - start); used += host_end - start;
#else
        return XR_XIR_UNSUPPORTED;
#endif
    }
    for (size_t i = host_end; i < d->uri_length; ++i) {
        unsigned char c = (unsigned char)d->uri[i];
        if (c == '?' || c == '#' || c == '\\' || c <= 32 || c == 127) return XR_XIR_BAD_STRUCTURE;
        if (c == '%') {
            if (d->uri_length - i < 3) return XR_XIR_BAD_STRUCTURE;
            int high = lsp_hex((unsigned char)d->uri[i+1]), low = lsp_hex((unsigned char)d->uri[i+2]);
            if (high < 0 || low < 0) return XR_XIR_BAD_STRUCTURE;
            c = (unsigned char)((high << 4) | low); i += 2;
            /* Encoded separators cannot change URI path structure. */
            if (!c || c == '/' || c == '\\' || c < 32 || c == 127) return XR_XIR_BAD_STRUCTURE;
        }
        d->path[used++] = (char)c;
    }
#if defined(XR_OS_WINDOWS)
    if (local && used >= 3) {
        unsigned char drive = (unsigned char)d->path[1];
        if (d->path[0] == '/' && d->path[2] == ':' &&
            ((drive >= 'a' && drive <= 'z') || (drive >= 'A' && drive <= 'Z'))) {
            memmove(d->path, d->path + 1, --used);
        }
    }
#endif
    for (size_t offset = 0; offset < used;) {
        XrUtf8Step step = xr_utf8_core_decode_step((const uint8_t *)d->path + offset, used - offset);
        if (step.error != XR_UTF8_OK) return XR_XIR_BAD_STRUCTURE;
        offset += step.consumed;
    }
    d->path[used] = 0;
    return XR_XIR_OK;
}
/* From a place of the client, or to one. */
static XrXirStatus lsp_position(const LspSourceText *d,
    bool from_lsp,XrLspPosition *lsp,int *line,int *column) {
    if(!from_lsp)return xlsp_source_lines_position(d->lines,*line,*column,lsp);
    XlspSourceCursor cursor;XrXirStatus status=xlsp_source_lines_cursor(d->lines,*lsp,&cursor);
    if(status==XR_XIR_OK){*line=cursor.line;*column=cursor.column;}
    return status;
}
static void lsp_text_free(LspSourceText *d) {
    xr_compile_resources_free(d->modules);xlsp_source_lines_free(d->lines);
    xr_compile_resources_free(d->uri); xr_compile_resources_free(d->text);
    xr_compile_resources_free(d->path); xr_compile_resources_free(d->logical);
    xr_compile_resources_free(d->identity);
}
void xlsp_source_snapshot_free(XlspSourceSnapshot *s) {
    if (!s) return;
    xr_xir_compile_source_snapshot_free(s->query);
    for (size_t i = 0; i < s->count; ++i) lsp_text_free(&s->texts[i]);
    xr_compile_resources_free(s->texts); xr_compile_resources_free(s);
}
XR_FUNC void xlsp_source_mistake_describe(const XrXirSourceFailure *failure, XlspSourceMistake *output) {
    XrFrontendRoot root = {0};
    output->text[0] = '\0';
    if (!failure->report || !xr_frontend_report_root(failure->report, 0, &root) || !root.message) return;
    int line = root.primary.flags & XR_FRONTEND_LOCATION_LINE ? root.primary.line : 1;
    int size = snprintf(output->text, sizeof(output->text), "%s:%d: %s", root.primary.path ? root.primary.path : "?", line, root.message);
    /* The end may cut a character, and a path need not be a text at all. */
    size_t length = size < 0 ? 0 : (size_t)size < sizeof(output->text) ? (size_t)size : sizeof(output->text) - 1;
    output->text[xr_utf8_core_scan_strict((const uint8_t *)output->text, length).byte_offset] = '\0';
}
XrXirStatus xlsp_source_snapshot_build(const XrXirSourceRequest *request,
    const XlspSourceAdmittedDocument *admitted, size_t count, size_t entry,
    XlspSourceSnapshot **output, XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    if (!request || !request->context || !request->context->resources || !request->session ||
        !request->authority || request->authority->kind == XR_MODULE_IDENTITY_MEMORY ||
        !admitted || !count || entry >= count || !output || *output || !xr_xir_compile_source_failure_empty(failure) ||
        count > SIZE_MAX / sizeof(LspSourceText) || count > SIZE_MAX / sizeof(XrModuleOverlayInput)) return XR_XIR_BAD_STRUCTURE;
    XlspSourceSnapshot *s = NULL; XrModuleOverlayInput *inputs = NULL; XrXirSourceResult result = {0};
    XrXirStatus status = xir_compile_resource_status(xr_compile_session_poll(request->session));
    if (status != XR_XIR_OK) return status;
    status = xir_compile_resource_status(xr_compile_resources_calloc(request->context->resources, 1, sizeof(*s), (void **)&s));
    if (status != XR_XIR_OK) return status;
    s->resources = request->context->resources; s->entry = entry;
    status = xir_compile_resource_status(xr_compile_resources_calloc(s->resources, count, sizeof(*s->texts), (void **)&s->texts));
    if (status != XR_XIR_OK) goto done;
    s->count = count;
    status = xir_compile_resource_status(xr_compile_resources_calloc(s->resources, count, sizeof(*inputs), (void **)&inputs));
    if (status != XR_XIR_OK) goto done;
    for (size_t i = 0; i < count; ++i) {
        status = xir_compile_resource_status(xr_compile_session_poll(request->session));
        if (status != XR_XIR_OK) goto done;
        const XlspSourceDocument *input = admitted[i].document;
        const XrModuleOverlayInput *binding = admitted[i].binding;
        if (!input || !binding || !binding->source_path || binding->length != input->length ||
            (i == entry && (&binding->authority != request->authority || binding->source_path != request->entry_path))) {
            status = XR_XIR_BAD_STRUCTURE; goto done;
        }
        const XrModuleIdentityAuthority *authority = &binding->authority;
        LspSourceText *d = &s->texts[i];
        d->module = UINT32_MAX; d->uri_length = input->uri_length; d->length = input->length; d->version = input->version;
        status = lsp_copy(s, input->uri, input->uri_length, &d->uri); if (status != XR_XIR_OK) goto done;
        status = lsp_copy_text(s, binding->text, input->length, &d->text); if (status != XR_XIR_OK) goto done;
        status = xir_compile_resource_status(xlsp_source_lines_new(s->resources, d->text, d->length, &d->lines)); if (status != XR_XIR_OK) goto done;
        /* The workspace already decoded this URI and opened the TEXT authority.
         * Keep its URI for the client and its canonical entry for all Source work. */
        status = lsp_copy(s, binding->source_path, strlen(binding->source_path), &d->path);
        if (status != XR_XIR_OK) goto done;
        XrModuleStatus identity = xr_compile_module_identity_from_source(s->resources, authority,
            d->path, &d->identity, &d->logical);
        if (identity != XR_MODULE_OK) {
            switch (identity) {
            case XR_MODULE_BUDGET: status = XR_XIR_BUDGET; break;
            case XR_MODULE_OUT_OF_MEMORY: status = XR_XIR_OUT_OF_MEMORY; break;
            case XR_MODULE_MEMORY_LIMIT: status = XR_XIR_MEMORY_LIMIT; break;
            case XR_MODULE_OVERFLOW: status = XR_XIR_OVERFLOW; break;
            case XR_MODULE_CANCELLED: status = XR_XIR_CANCELLED; break;
            case XR_MODULE_DEADLINE: status = XR_XIR_DEADLINE; break;
            case XR_MODULE_CLOCK_FAILURE: status = XR_XIR_CLOCK_FAILURE; break;
            default: status = XR_XIR_BAD_STRUCTURE; break;
            }
            goto done;
        }
        inputs[i] = (XrModuleOverlayInput){*authority, d->logical, d->path, d->text, d->length};
    }
    for(size_t i=0;i<count;++i)for(size_t j=0;j<i;++j) {
        status = xir_compile_resource_status(xr_compile_session_poll(request->session));
        if (status != XR_XIR_OK) goto done;
        if(!xlsp_source_path_equal(s->texts[i].path,s->texts[j].path))continue;
        if(s->texts[i].version!=s->texts[j].version||s->texts[i].length!=s->texts[j].length){status=XR_XIR_BAD_STRUCTURE;goto done;}
        bool same=false;status=lsp_equal(s->texts[i].text,s->texts[j].text,s->texts[i].length,&same);
        if(status!=XR_XIR_OK)goto done;
        if(!same){status=XR_XIR_BAD_STRUCTURE;goto done;}
    }
    {
        XrXirSourceRequest selected = *request; selected.entry_path = s->texts[entry].path;
        XrXirSourceCorpusRequest corpus={&selected,inputs,count,admitted[entry].native_package};
        status = xr_xir_compile_source_check_corpus(&corpus,&result,diagnostic,failure);
        if (status != XR_XIR_OK) goto done;
        const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(result.snapshot);
        if (!view || !view->complete) { status = XR_XIR_BAD_STRUCTURE; goto done; }
        for(size_t i=0;i<count;++i) {
            LspSourceText *d=&s->texts[i];
            if(view->module_count) {
                status=xir_compile_resource_status(xr_compile_resources_calloc(s->resources,view->module_count,sizeof(*d->modules),(void **)&d->modules));
                if(status!=XR_XIR_OK)goto done;
            }
            for(uint32_t m=0;m<view->module_count;++m) {
                status = xir_compile_resource_status(xr_compile_session_poll(request->session));
                if (status != XR_XIR_OK) goto done;
                if(!xlsp_source_path_equal(d->path,view->modules[m].path))continue;
                d->modules[d->module_count++]=m;d->module=m;
            }
        }
        s->query = result.snapshot; result.snapshot = NULL;
    }
    status = xir_compile_resource_status(xr_compile_session_poll(request->session));
    if (status != XR_XIR_OK) goto done;
    *output = s; s = NULL;
done:
    xr_xir_compile_source_result_free(&result); xr_compile_resources_free(inputs);
    xlsp_source_snapshot_free(s); return status;
}
static XrXirStatus lsp_io(XrOsIoStatus status) {
    switch(status) {
    case XR_OS_IO_OK: return XR_XIR_OK;
    case XR_OS_IO_MEMORY_LIMIT: return XR_XIR_MEMORY_LIMIT;
    case XR_OS_IO_CANCELLED: return XR_XIR_CANCELLED;
    case XR_OS_IO_DEADLINE: return XR_XIR_DEADLINE;
    case XR_OS_IO_CLOCK_FAILURE: return XR_XIR_CLOCK_FAILURE;
    case XR_OS_IO_OUT_OF_MEMORY: return XR_XIR_OUT_OF_MEMORY;
    default: return XR_XIR_IO;
    }
}
static XrXirStatus lsp_read_text(XlspSourceSnapshot *s, const XrXirSourceQueryModule *module, size_t maximum, LspSourceText *d) {
    XrOsIoPolicy policy=xr_compile_io_policy(s->resources);uint8_t *bytes=NULL;
    XrXirStatus status=lsp_io(xr_os_io_read_regular_file(&policy,module->path,maximum,&bytes,&d->length));
    if(status==XR_XIR_OK)status=lsp_copy(s,(const char *)bytes,d->length,&d->text);
    xr_compile_resources_free(bytes);if(status!=XR_XIR_OK)return status;
    XrFingerprint read;xr_module_source_fingerprint(d->text,&read);
    if(memcmp(&read,&module->fingerprint,sizeof(read)))return XR_XIR_UNRESOLVED;
    status=lsp_copy(s,module->path,strlen(module->path),&d->path);
    if(status==XR_XIR_OK)status=xlsp_index_file_uri(s->resources,module->path,&d->uri);
    if(status!=XR_XIR_OK)return status;
    d->uri_length=strlen(d->uri);
    return xir_compile_resource_status(xlsp_source_lines_new(s->resources,d->text,d->length,&d->lines));
}
static bool lsp_has_text(const XlspSourceSnapshot *s, uint32_t module) {
    for(size_t i=0;i<s->count;++i) {
        bool found=false;(void)lsp_text_has_module(&s->texts[i],module,&found);if(found)return true;
    }
    return false;
}
XrXirStatus xlsp_source_snapshot_read_files(XlspSourceSnapshot *s, size_t maximum) {
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(s->query);
    for(uint32_t m=0;m<view->module_count;++m) {
        if(!view->modules[m].path||lsp_has_text(s,m))continue;
        if(s->count>=SIZE_MAX/sizeof(*s->texts))return XR_XIR_BUDGET;
        XrXirStatus status=xir_compile_resource_status(xr_compile_resources_resize(s->resources,(void **)&s->texts,(s->count+1)*sizeof(*s->texts)));
        if(status!=XR_XIR_OK)return status;
        LspSourceText *d=&s->texts[s->count];*d=(LspSourceText){.module=UINT32_MAX,.on_disk=true};
        status=lsp_read_text(s,&view->modules[m],maximum,d);
        if(status==XR_XIR_OK)status=xir_compile_resource_status(xr_compile_resources_calloc(s->resources,1,sizeof(*d->modules),(void **)&d->modules));
        if(status==XR_XIR_OK){d->modules[d->module_count++]=m;d->module=m;++s->count;continue;}
        lsp_text_free(d);
        if(status!=XR_XIR_IO&&status!=XR_XIR_UNRESOLVED&&status!=XR_XIR_BAD_STRUCTURE)return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus lsp_target(const XrXirSourceView *view, uint32_t *id) {
    for (uint32_t n = 0; n < view->declaration_count; ++n) {
        if (!*id || *id > view->declaration_count) return XR_XIR_UNRESOLVED;
        const XrXirSourceDeclaration *d = &view->declarations[*id - 1];
        if (!d->target || d->target == *id) return XR_XIR_OK;
        *id = d->target;
    }
    return XR_XIR_BAD_STRUCTURE;
}
static bool lsp_contains(XrXirSourceRange r, uint32_t module, int line, int column) {
    return r.module == module && (line > r.line || (line == r.line && column >= r.column)) &&
        (line < r.end_line || (line == r.end_line && column < r.end_column));
}
static XrXirStatus lsp_location(const XlspSourceSnapshot *,XrXirSourceRange,const char *,XlspSourceLocation *);
static XrXirStatus lsp_symbol_equal(const XrXirSourceView *view,
    uint32_t a_id,uint32_t b_id,bool *equal) {
    if(a_id==b_id){*equal=true;return XR_XIR_OK;}
    XrXirSourceRange a=view->declarations[a_id-1].range,b=view->declarations[b_id-1].range;
    if(a.module>=view->module_count||b.module>=view->module_count)return XR_XIR_BAD_STRUCTURE;
    bool same=a.module==b.module||xlsp_source_path_equal(view->modules[a.module].path,view->modules[b.module].path);
    *equal=same&&a.line==b.line&&a.column==b.column&&a.end_line==b.end_line&&a.end_column==b.end_column;
    return XR_XIR_OK;
}
static XrXirStatus lsp_choose_symbol(const XrXirSourceView *view,
    uint32_t candidate,uint32_t *chosen) {
    XrXirStatus status=lsp_target(view,&candidate);if(status!=XR_XIR_OK)return status;
    if(!*chosen){*chosen=candidate;return XR_XIR_OK;}
    bool equal=false;status=lsp_symbol_equal(view,*chosen,candidate,&equal);
    return status!=XR_XIR_OK?status:equal?XR_XIR_OK:XR_XIR_BAD_STRUCTURE;
}
static bool lsp_absent_selection(XrXirSourceRange range) {
    return !range.line&&!range.column&&!range.end_line&&!range.end_column;
}
static const XrXirSourceSyntaxView *lsp_syntax(const XlspSourceSnapshot *s,const XrXirSourceView *view) {
    const XrXirSourceSyntaxView *syntax=xr_xir_compile_source_snapshot_syntax(s->query);
    return syntax&&syntax->declaration_count==view->declaration_count&&syntax->reference_count==view->reference_count?syntax:NULL;
}
/* Authenticate a producer-selected name against owned bytes. Identity was
 * already resolved by Source; this does not perform name-based resolution. */
static XrXirStatus lsp_name_selection(const LspSourceText *text,
    XrXirSourceRange range,const char *name) {
    if(!name||range.line<=0||range.column<=0||range.end_line!=range.line||range.end_column<=range.column)return XR_XIR_UNSUPPORTED;
    size_t length=0;
    for(;;) {
        if(!name[length])break;
        if(length==SIZE_MAX-1)return XR_XIR_BUDGET;
        ++length;
    }
    if(length!=(size_t)(range.end_column-range.column))return XR_XIR_UNSUPPORTED;
    size_t begin=0;XrXirStatus status=xlsp_source_lines_offset(text->lines,range.line,range.column,&begin);
    if(status!=XR_XIR_OK)return status;
    if(length>text->length-begin)return XR_XIR_UNSUPPORTED;
    bool equal=false;status=lsp_equal(text->text+begin,name,length,&equal);
    return status!=XR_XIR_OK?status:equal?XR_XIR_OK:XR_XIR_UNSUPPORTED;
}
/* A derived comparison selects a declared method with a different spelling.
 * Only a checked call can do this. Declarations still match byte for byte. */
static bool lsp_comparison_method(const XrXirSourceDeclaration *decl, const XrXirSourceDeclarationSyntax *fact) {
    return decl->kind == XR_XIR_SOURCE_FUNCTION && fact->role == XR_XIR_SOURCE_SYNTAX_METHOD &&
        (fact->flags & XR_XIR_SOURCE_SYNTAX_STATIC) && decl->name &&
        (!strcmp(decl->name, "==") || !strcmp(decl->name, "<"));
}
static bool lsp_comparison_reference(const XrXirSourceView *view, const XrXirSourceSyntaxView *syntax,
    const XrXirSourceReference *ref) {
    return ref->access == XR_XIR_SOURCE_CALL && lsp_comparison_method(&view->declarations[ref->declaration - 1],
        &syntax->declarations[ref->declaration - 1]);
}
static XrXirStatus lsp_selection(const LspSourceText *text, XrXirSourceRange range, const char *name,
    bool comparison) {
    XrXirStatus status = lsp_name_selection(text, range, name);
    if (!comparison || status != XR_XIR_UNSUPPORTED) return status;
    if (!strcmp(name, "==")) return lsp_name_selection(text, range, "!=");
    status = lsp_name_selection(text, range, ">");
    if (status == XR_XIR_UNSUPPORTED) status = lsp_name_selection(text, range, "<=");
    if (status == XR_XIR_UNSUPPORTED) status = lsp_name_selection(text, range, ">=");
    return status;
}
/* The name that stands at a reference. */
static const char *lsp_reference_name(const XrXirSourceView *view, const XrXirSourceReference *r) {
    return r->member ? r->member : view->declarations[xlsp_source_named(view, r) - 1].name;
}
/* The declaration that the name at a place means, and the member of a built-in
 * type as which the text names it. */
typedef struct LspSymbol {
    uint32_t declaration;
    const char *member;
    bool named; /* in: what the name stands for instead of what it runs */
} LspSymbol;
static XrXirStatus lsp_symbol_named(const XlspSourceSnapshot *s, const char *uri, size_t length,
    XrLspPosition position, LspSymbol *symbol) {
    uint32_t *id = &symbol->declaration;
    if (!s || !uri) return XR_XIR_BAD_STRUCTURE;
    const LspSourceText *d = NULL;
    for (size_t i = 0; i < s->count; ++i) {
        if (s->texts[i].uri_length != length) continue;
        bool equal = false; XrXirStatus status = lsp_equal(s->texts[i].uri, uri, length, &equal);
        if (status != XR_XIR_OK) return status;
        if (equal) { d = &s->texts[i]; break; }
    }
    if (!d || d->module == UINT32_MAX) return XR_XIR_UNRESOLVED;
    XlspSourceCursor cursor; XrXirStatus status = xlsp_source_lines_name(d->lines, position, &cursor);
    if (status != XR_XIR_OK) return status;
    int line = cursor.line, column = cursor.column;
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(s->query);
    const XrXirSourceSyntaxView *syntax=lsp_syntax(s,view);if(!syntax)return XR_XIR_UNRESOLVED;
    for (uint32_t i = 0; i < view->reference_count; ++i) {
        const XrXirSourceReference *r = &view->references[i];
        XrXirSourceRange selection=syntax->references[i];if(lsp_absent_selection(selection))continue;
        bool matches=false;status=lsp_text_has_module(d,r->range.module,&matches);
        if(status!=XR_XIR_OK)return status;
        if(matches&&lsp_contains(selection,selection.module,line,column)) {
            status = lsp_selection(d, selection, lsp_reference_name(view, r),
                lsp_comparison_reference(view, syntax, r));
            if (status != XR_XIR_OK) return status;
            status=lsp_choose_symbol(view,symbol->named||!r->target?xlsp_source_named(view,r):r->target,id);
            if(status!=XR_XIR_OK)return status;
            symbol->member=r->member;
        }
    }
    if(*id)return XR_XIR_OK;
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *declaration = &view->declarations[i];
        XrXirSourceRange selection=syntax->declarations[i].name;if(lsp_absent_selection(selection))continue;
        bool matches=false;status=lsp_text_has_module(d,declaration->range.module,&matches);
        if(status!=XR_XIR_OK)return status;
        if(matches&&lsp_contains(selection,selection.module,line,column)) {
            if(syntax->declarations[i].role==XR_XIR_SOURCE_SYNTAX_UNRESOLVED)return XR_XIR_UNSUPPORTED;
            status=lsp_name_selection(d,selection,declaration->name);if(status!=XR_XIR_OK)return status;
            status=lsp_choose_symbol(view,declaration->id,id);if(status!=XR_XIR_OK)return status;
        }
    }
    return *id?XR_XIR_OK:XR_XIR_UNRESOLVED;
}
static XrXirStatus lsp_symbol(const XlspSourceSnapshot *s, const char *uri, size_t length,
    XrLspPosition position, uint32_t *id) {
    LspSymbol symbol = {0};
    XrXirStatus status = lsp_symbol_named(s, uri, length, position, &symbol);
    *id = symbol.declaration;
    return status;
}
/* Whether the place names the declaration or runs it. */
static XrXirStatus lsp_reference_means(const XrXirSourceView *view, const XrXirSourceReference *r, uint32_t id,
    bool *means) {
    uint32_t meant[2] = {r->target ? r->target : r->declaration, xlsp_source_named(view, r)};
    *means = false;
    for (uint32_t i = 0; i < 2 && !*means; ++i) {
        XrXirStatus status = lsp_target(view, &meant[i]);
        if (status == XR_XIR_OK) status = lsp_symbol_equal(view, id, meant[i], means);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus lsp_symbol_text_equal(const char *a,const char *b,bool *equal) {
    if(!a||!b)return XR_XIR_BAD_STRUCTURE;
    for(;;++a,++b) {
        if(*a!=*b){*equal=false;return XR_XIR_OK;}
        if(!*a){*equal=true;return XR_XIR_OK;}
    }
}
static XrXirStatus lsp_symbol_version(const XlspSourceSnapshot *s,uint32_t module,bool *known,int64_t *version) {
    bool found=false;int64_t selected=0;
    for(size_t i=0;i<s->count;++i) {
        XrXirStatus status;
        bool matches=false;status=lsp_text_has_module(&s->texts[i],module,&matches);if(status!=XR_XIR_OK)return status;
        if(!matches||s->texts[i].on_disk)continue;
        if(found&&selected!=s->texts[i].version)return XR_XIR_BAD_STRUCTURE;
        found=true;selected=s->texts[i].version;
    }
    *known=found;*version=selected;return XR_XIR_OK;
}
XrXirStatus xlsp_source_same_symbol(const XlspSourceSnapshot *left,const XlspSourceSnapshot *right,
    const char *uri,size_t length,XrLspPosition position,bool *equal) {
    if(!left||!right||!uri||length==SIZE_MAX||!equal||left->resources!=right->resources)return XR_XIR_BAD_STRUCTURE;
    uint32_t a_id=0,b_id=0;XrXirStatus status=lsp_symbol(left,uri,length,position,&a_id);
    if(status!=XR_XIR_OK)return status;
    status=lsp_symbol(right,uri,length,position,&b_id);if(status!=XR_XIR_OK)return status;
    const XrXirSourceView *a_view=xr_xir_compile_source_snapshot_view(left->query);
    const XrXirSourceView *b_view=xr_xir_compile_source_snapshot_view(right->query);
    const XrXirSourceDeclaration *a=&a_view->declarations[a_id-1],*b=&b_view->declarations[b_id-1];
    if(a->range.module>=a_view->module_count||b->range.module>=b_view->module_count)return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceQueryModule *a_module=&a_view->modules[a->range.module],*b_module=&b_view->modules[b->range.module];
    bool same=a->kind==b->kind&&a->native_identity==b->native_identity&&a->range.line==b->range.line&&
        a->range.column==b->range.column&&a->range.end_line==b->range.end_line&&a->range.end_column==b->range.end_column&&
        !memcmp(a_module->fingerprint.bytes,b_module->fingerprint.bytes,sizeof(a_module->fingerprint.bytes));
    if(same){status=lsp_symbol_text_equal(a_module->identity,b_module->identity,&same);if(status!=XR_XIR_OK)return status;}
    if(same){status=lsp_symbol_text_equal(a->name,b->name,&same);if(status!=XR_XIR_OK)return status;}
    if(same) {
        bool a_known=false,b_known=false;int64_t a_version=0,b_version=0;
        status=lsp_symbol_version(left,a->range.module,&a_known,&a_version);if(status!=XR_XIR_OK)return status;
        status=lsp_symbol_version(right,b->range.module,&b_known,&b_version);if(status!=XR_XIR_OK)return status;
        same=a_known==b_known&&(!a_known||a_version==b_version);
    }
    *equal=same;return XR_XIR_OK;
}
static XrXirStatus lsp_selected_location(const XlspSourceSnapshot *s, XrXirSourceRange r, const char *name,
    bool comparison, XlspSourceLocation *out) {
    for (size_t i = 0; i < s->count; ++i) {
        XrXirStatus status;
        const LspSourceText *d = &s->texts[i];bool matches=false;
        status=lsp_text_has_module(d,r.module,&matches);if(status!=XR_XIR_OK)return status;
        if(!matches)continue;
        status=lsp_selection(d,r,name,comparison);if(status!=XR_XIR_OK)return status;
        XlspSourceLocation location = {d->uri, {{0,0},{0,0}}, d->version, XR_XIR_SOURCE_READ};
        status = lsp_position(d, false, &location.range.start, &r.line, &r.column);
        if (status != XR_XIR_OK) return status;
        status = lsp_position(d, false, &location.range.end, &r.end_line, &r.end_column);
        if (status == XR_XIR_OK) *out = location;
        return status;
    }
    return XR_XIR_UNRESOLVED;
}
static XrXirStatus lsp_location(const XlspSourceSnapshot *s, XrXirSourceRange r, const char *name,
    XlspSourceLocation *out) {
    return lsp_selected_location(s, r, name, false, out);
}
XrXirStatus xlsp_source_definition(const XlspSourceSnapshot *s, const char *uri,
    size_t length, XrLspPosition position, XlspSourceLocation *output) {
    if (!output) return XR_XIR_BAD_STRUCTURE;
    uint32_t id = 0; XrXirStatus status = lsp_symbol(s, uri, length, position, &id);
    if (status != XR_XIR_OK) return status;
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(s->query);
    const XrXirSourceSyntaxView *syntax=lsp_syntax(s,view);
    if(!syntax||lsp_absent_selection(syntax->declarations[id-1].name))return XR_XIR_UNRESOLVED;
    return lsp_location(s, syntax->declarations[id-1].name,view->declarations[id-1].name, output);
}
void xlsp_source_locations_free(XlspSourceLocations *locations) {
    if (!locations) return;
    xr_compile_resources_free(locations->items); *locations = (XlspSourceLocations){0};
}
static XrXirStatus lsp_locations_append(const XlspSourceSnapshot *s, XlspSourceLocations *locations,
    size_t *capacity, XlspSourceLocation **item) {
    if (locations->count == *capacity) {
        const size_t next = *capacity ? *capacity * 2 : 16;
        if (next < *capacity || next > SIZE_MAX / sizeof(**item)) return XR_XIR_BUDGET;
        XrXirStatus status = xir_compile_resource_status(xr_compile_resources_resize(s->resources,
            (void **)&locations->items, next * sizeof(**item)));
        if (status != XR_XIR_OK) return status;
        *capacity = next;
    }
    *item = &locations->items[locations->count];
    **item = (XlspSourceLocation){0};
    return XR_XIR_OK;
}
XrXirStatus xlsp_source_references(const XlspSourceSnapshot *s, const char *uri,
    size_t length, XrLspPosition position, bool include_declaration, XlspSourceLocations *output) {
    if (!output || output->items || output->count) return XR_XIR_BAD_STRUCTURE;
    LspSymbol symbol = {.named = true};
    XrXirStatus status = lsp_symbol_named(s, uri, length, position, &symbol);
    if (status != XR_XIR_OK) return status;
    const uint32_t id = symbol.declaration;
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(s->query);
    const XrXirSourceSyntaxView *syntax = lsp_syntax(s, view);
    if (!syntax) return XR_XIR_UNRESOLVED;
    XlspSourceLocations locations = {0};
    XlspSourceLocation *item = NULL;
    size_t capacity = 0;
    if (include_declaration && !lsp_absent_selection(syntax->declarations[id - 1].name)) {
        status = lsp_locations_append(s, &locations, &capacity, &item);
        if (status == XR_XIR_OK)
            status = lsp_location(s, syntax->declarations[id - 1].name, view->declarations[id - 1].name, item);
        if (status != XR_XIR_OK) goto done;
        item->access = XR_XIR_SOURCE_WRITE;
        ++locations.count;
    }
    for (uint32_t i = 0; i < view->reference_count; ++i) {
        const XrXirSourceReference *r = &view->references[i];
        if (lsp_absent_selection(syntax->references[i])) continue;
        bool means = false;
        status = lsp_reference_means(view, r, id, &means);
        if (status != XR_XIR_OK) goto done;
        if (!means) continue;
        status = lsp_locations_append(s, &locations, &capacity, &item);
        if (status == XR_XIR_OK)
            status = lsp_selected_location(s, syntax->references[i], lsp_reference_name(view, r),
                lsp_comparison_reference(view, syntax, r), item);
        if (status != XR_XIR_OK) goto done;
        item->access = r->access;
        ++locations.count;
    }
    *output = locations;
    return XR_XIR_OK;
done:
    xlsp_source_locations_free(&locations);
    return status;
}

XrXirStatus xlsp_source_uri_path(XrCompileResources *resources,const char *uri,size_t length,char **out) {
    if(!resources||!uri||length==SIZE_MAX||!out||*out)return XR_XIR_BAD_STRUCTURE;
    XlspSourceSnapshot s={0};s.resources=resources;
    LspSourceText d={0};d.uri=(char *)uri;d.uri_length=length;
    XrXirStatus status=lsp_uri_path(&s,&d);
    if(status==XR_XIR_OK)*out=d.path;else xr_compile_resources_free(d.path);
    return status;
}
XrXirStatus xlsp_source_snapshot_contains(const XlspSourceSnapshot *s,const char *uri,size_t length,bool *out) {
    if(!s||!uri||!out)return XR_XIR_BAD_STRUCTURE;
    for(size_t i=0;i<s->count;++i) {
        XrXirStatus status;
        if(s->texts[i].uri_length!=length)continue;
        bool equal=false;status=lsp_equal(s->texts[i].uri,uri,length,&equal);
        if(status!=XR_XIR_OK)return status;
        if(equal){*out=s->texts[i].module!=UINT32_MAX;return XR_XIR_OK;}
    }
    *out=false;return XR_XIR_OK;
}

#include "xlsp_source_hover_impl.h"
#include "xlsp_source_signature_query.inc.c"

#include "xlsp_source_semantic_impl.h"
#include "xlsp_source_type_identity.inc.c"
#include "xlsp_source_inlay_query.inc.c"
#include "xlsp_source_parameter_hints.inc.c"
