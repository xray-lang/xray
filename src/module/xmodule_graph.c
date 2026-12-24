/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmodule_graph.c - Owned source discovery and transactional Tarjan ordering
 */
#include "xmodule_graph.h"
#include "xmodule_compile_internal.h"
#include "../xir/xxir_library_catalog_internal.h"
#include "xstdlib_embedded.h"
#include "xsemver.h"
#include "../frontend/parser/xast.h"
#include "../frontend/parser/xparse.h"
#include "../toolchain/xcompiler_session.h"
#include "../frontend/xsource_input_control.h"
#include "../toolchain/xcompiler_arena_backing.h"
#include "../os/os_file_read.h"
#include "../base/xchecks.h"
#include <limits.h>
#define GRAPH_INITIAL_CAP 16
#define GRAPH_EMBEDDED_STDLIB_PREFIX "<embedded stdlib>/"
extern void xr_program_destroy(struct AstNode *ast);
static XrModuleStatus graph_failure(XrModuleGraph *graph, XrModuleStatus status) {
    if (graph->resolution_status == XR_MODULE_OK) graph->resolution_status = status;
    return graph->resolution_status;
}
static void spec_cleanup(XrModuleSpec *spec) {
    xr_compile_resources_free(spec->canonical); xr_compile_resources_free(spec->logical_path);
    xr_compile_resources_free(spec->source_path); xr_compile_resources_free((char *)spec->authority.namespace_id);
    xr_compile_resources_free(spec->source_text);
    xr_compile_resources_free((char *)spec->authority.physical_root); xr_compile_resources_free(spec->dep_indices);
    if (spec->ast && !spec->ast_borrowed) xr_program_destroy(spec->ast);
    xr_hashmap_owned_free(spec->export_symbols); *spec = (XrModuleSpec){0};
}
XR_FUNC void xr_compile_module_graph_free(XrModuleGraph *graph) {
    if (!graph) return;
    for (int i = 0; i < graph->spec_count; ++i) {
        spec_cleanup(&graph->specs[i]);
    }
    xr_compile_resources_free(graph->specs); xr_hashmap_owned_free(graph->id_index);
    xr_compile_resources_free(graph->topo_order); xr_compile_resources_free(graph->cycle_desc);
    xr_compile_resources_free(graph->unresolved_error); xr_compile_resources_free(graph->source_diagnostics);
    xr_compile_resources_free(graph);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_new(XrCompileResources *resources,
    XrCompilerSession *session, XrModuleResolver *resolver, XrModuleGraph **output) {
    if (!resources || !session || !resolver || !output || resolver->resources != resources ||
        xr_compile_session_resources(session) != resources) return XR_MODULE_INVALID;
    ModuleWork work = {resources,XR_MODULE_OK};
    XrModuleGraph *graph = module_calloc(&work,1,sizeof(*graph));
    if (!graph) return work.status;
    graph->resources = resources; graph->resolver = resolver; graph->compiler_session = session; graph->entry_index = -1;
    graph->specs = module_calloc(&work,GRAPH_INITIAL_CAP,sizeof(*graph->specs)); graph->spec_capacity = GRAPH_INITIAL_CAP;
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    if (work.status == XR_MODULE_OK) module_io(&work,xr_hashmap_owned_new(&policy,&graph->id_index));
    if (work.status != XR_MODULE_OK) { xr_compile_module_graph_free(graph); return work.status; }
    *output = graph; return XR_MODULE_OK;
}
XR_FUNC XrModuleStatus xr_compile_module_graph_find(const XrModuleGraph *graph, const char *canonical, int *output) {
    if (!graph || !graph->resources || !canonical || !output) return XR_MODULE_INVALID;
    void *value = NULL; XrModuleStatus status = xr_module_status_from_io(xr_hashmap_owned_get(graph->id_index,canonical,&value));
    if (status == XR_MODULE_OK) *output = value ? (int)(intptr_t)value-1 : -1;
    return status;
}
XR_FUNC XrModuleStatus xr_compile_module_graph_find_source(const XrModuleGraph *graph, const char *path, int *output) {
    if (!graph || !graph->resources || !path || !output) return XR_MODULE_INVALID;
    ModuleWork work = {graph->resources,XR_MODULE_OK}; int found = -1;
    for (int i = 0; i < graph->spec_count && ((&work)->status == XR_MODULE_OK); ++i)
        if (graph->specs[i].source_path && module_equal(&work,graph->specs[i].source_path,path)) { found = i; break; }
    if (work.status == XR_MODULE_OK) *output = found;
    return work.status;
}
XR_FUNC XrModuleStatus xr_compile_module_graph_find_named_dependency(const XrModuleGraph *graph,
    const char *importer_path, const char *specifier, int *output) {
    if (!graph || !graph->resources || !importer_path || !specifier || !output) return XR_MODULE_INVALID;
    ModuleWork work = {graph->resources,XR_MODULE_OK}; int importer = -1, match = -1;
    module_status(&work,xr_compile_module_graph_find_source(graph,importer_path,&importer));
    if (work.status == XR_MODULE_OK && importer < 0) module_status(&work,xr_compile_module_graph_find(graph,importer_path,&importer));
    if (work.status != XR_MODULE_OK) return work.status;
    if (importer < 0) { *output = -1; return XR_MODULE_OK; }
    size_t length = module_length(&work,specifier);
    const XrModuleSpec *owner = &graph->specs[importer]; XrOsIoPolicy policy = xr_compile_io_policy(graph->resources);
    for (int edge = 0; edge < owner->dep_count && ((&work)->status == XR_MODULE_OK); ++edge) {
        int index = owner->dep_indices[edge];
        if (index < 0 || index >= graph->spec_count) { module_status(&work,XR_MODULE_INVALID); break; }
        const XrModuleSpec *candidate = &graph->specs[index]; const char *coordinate = candidate->authority.namespace_id;
        bool matches = candidate->kind == XR_MOD_STDLIB && coordinate && module_equal(&work,coordinate,specifier);
        if (!matches && candidate->kind == XR_MOD_PACKAGE && coordinate) {
            size_t n = module_length(&work,coordinate);
            if (n > length && n-length > 1 && module_prefix(&work,coordinate,specifier) &&
                ((&work)->status == XR_MODULE_OK) && coordinate[length] == '@')
                module_io(&work,xr_semver_is_valid_owned(&policy,coordinate+length+1,&matches));
        }
        if (!matches || work.status != XR_MODULE_OK) continue;
        char *expected = NULL;
        module_status(&work,xr_compile_module_identity_from_logical(graph->resources,&candidate->authority,candidate->logical_path,&expected));
        if (work.status == XR_MODULE_OK && (!candidate->canonical || !module_equal(&work,expected,candidate->canonical) ||
            (candidate->kind == XR_MOD_STDLIB && candidate->authority.kind != XR_MODULE_IDENTITY_STDLIB) ||
            (candidate->kind == XR_MOD_PACKAGE && candidate->authority.kind != XR_MODULE_IDENTITY_PACKAGE) || match >= 0))
            module_status(&work,XR_MODULE_INVALID);
        xr_compile_resources_free(expected); match = index;
    }
    if (work.status == XR_MODULE_OK) *output = match;
    return work.status;
}
static bool graph_grow_capacity(ModuleWork *work, int current, size_t element_size, int *output) {
    uint64_t capacity = current ? (uint64_t)current * 2 : 4;
    if (capacity > XR_MODULE_GRAPH_MAX_MODULES) capacity = XR_MODULE_GRAPH_MAX_MODULES;
    if (capacity <= (uint64_t)current || capacity > SIZE_MAX / element_size)
        return module_status(work,XR_MODULE_BUDGET);
    *output = (int)capacity;
    return true;
}
static int graph_add_spec(ModuleWork *work, XrModuleGraph *graph, const char *canonical, const char *logical,
    const char *path, XrModuleKind kind, const XrModuleIdentityAuthority *authority) {
    if (graph->spec_count >= XR_MODULE_GRAPH_MAX_MODULES) { module_status(work,XR_MODULE_BUDGET); return -1; }
    if (graph->spec_count >= graph->spec_capacity) {
        int capacity = 0; void *memory = graph->specs;
        if (!graph_grow_capacity(work,graph->spec_capacity,sizeof(*graph->specs),&capacity)) return -1;
        if (!module_resize(work,&memory,(size_t)capacity*sizeof(*graph->specs))) return -1;
        graph->specs = memory; graph->spec_capacity = capacity;
    }
    XrModuleSpec spec = {0}; spec.kind = kind; spec.authority.kind = authority->kind;
    spec.canonical = module_dup(work,canonical); spec.logical_path = module_dup(work,logical); spec.source_path = module_dup(work,path);
    spec.authority.namespace_id = module_dup(work,authority->namespace_id);
    spec.authority.physical_root = module_dup(work,authority->physical_root); spec.topo_index = spec.scc_id = -1;
    int index = graph->spec_count;
    if (work->status == XR_MODULE_OK) module_io(work,xr_hashmap_owned_set(graph->id_index,spec.canonical,(void *)(intptr_t)(index+1)));
    if (work->status != XR_MODULE_OK) { spec_cleanup(&spec); return -1; }
    graph->specs[index] = spec; ++graph->spec_count; return index;
}
static void spec_add_dep(ModuleWork *work, XrModuleSpec *spec, int index) {
    for (int i = 0; i < spec->dep_count && ((work)->status == XR_MODULE_OK); ++i) if (spec->dep_indices[i] == index) return;
    if (spec->dep_count == spec->dep_capacity) {
        int capacity = 0; void *memory = spec->dep_indices;
        if (!graph_grow_capacity(work,spec->dep_capacity,sizeof(int),&capacity)) return;
        if (!module_resize(work,&memory,(size_t)capacity*sizeof(int))) return;
        spec->dep_indices = memory; spec->dep_capacity = capacity;
    }
    if ((work)->status == XR_MODULE_OK) spec->dep_indices[spec->dep_count++] = index;
}
XR_FUNC int xr_module_graph_written_import(const XrModuleGraph *graph, int module, const char *specifier) {
    static const char prefix[] = "module/";
    if (!graph || module < 0 || module >= graph->spec_count || !graph->specs[module].host || !specifier ||
        strncmp(specifier,prefix,sizeof(prefix)-1)) return -1;
    int at = 0;
    const char *digit = specifier+sizeof(prefix)-1;
    for (; *digit >= '0' && *digit <= '9' && at < XR_MODULE_GRAPH_MAX_MODULES/10; ++digit) at = at*10+(*digit-'0');
    return digit[-1] != '/' && !*digit && at < graph->specs[module].dep_count ? graph->specs[module].dep_indices[at] : -1;
}
static void graph_resolve_dependency(ModuleWork *work, XrModuleGraph *graph, int from, const char *specifier) {
    if (!specifier) { module_status(work,XR_MODULE_INVALID); return; }
    XrModuleSpec *source = &graph->specs[from]; XrModuleId id = {0};
    if (source->host) {
        /* Its dependencies stand already. */
        if (xr_module_graph_written_import(graph,from,specifier) < 0) module_status(work,XR_MODULE_NOT_FOUND);
        return;
    }
    module_status(work,xr_module_resolve_import(graph->resolver, source, specifier, &id, NULL));
    if (work->status != XR_MODULE_OK) return;
    bool embedded = false;
    if (!id.source_path && (id.kind == XR_MOD_STDLIB || id.kind == XR_MOD_PACKAGE)) {
        if (id.kind == XR_MOD_STDLIB ? !xr_get_embedded_stdlib_source(id.logical_path)
                                     : !xr_get_embedded_stdlib(id.authority.namespace_id)) {
            xr_compile_module_id_cleanup(&id);
            return;
        }
        if (id.kind == XR_MOD_STDLIB)
            id.source_path = module_format(work, GRAPH_EMBEDDED_STDLIB_PREFIX "%s", id.logical_path);
        else
            id.source_path = module_format(work, GRAPH_EMBEDDED_STDLIB_PREFIX "%s/%s.xr",
                id.authority.namespace_id, id.authority.namespace_id);
        embedded = true;
    }
    int target = -1;
    if (work->status == XR_MODULE_OK) module_status(work,xr_compile_module_graph_find(graph,id.canonical,&target));
    bool fresh = target < 0;
    if (fresh && work->status == XR_MODULE_OK) target = graph_add_spec(work,graph,id.canonical,id.logical_path,id.source_path,id.kind,&id.authority);
    if (work->status == XR_MODULE_OK) {
        XrModuleSpec *spec = &graph->specs[target];
        if (!fresh && (spec->representation != id.representation ||
            (id.representation == XR_MODULE_CHECKED_LIBRARY && spec->resource != id.resource))) module_status(work,XR_MODULE_INVALID);
        else if (id.representation == XR_MODULE_CHECKED_LIBRARY && (!id.resource || !id.resource->checked)) module_status(work,XR_MODULE_INVALID);
        else { spec->representation = id.representation; spec->resource = id.resource; spec->embedded_source = embedded; }
    }
    xr_compile_module_id_cleanup(&id);
    /* Adding a spec may move the entire array. Resolve the source again by index. */
    if (work->status == XR_MODULE_OK) spec_add_dep(work,&graph->specs[from],target);
}
/* A module of a checked package that comes in with the module `owner`. */
static int graph_receive_binding(ModuleWork *work, XrModuleGraph *graph,
    const XrModuleResourceBinding *owner, const XrModuleResourceBinding *edge) {
    const XrXirModule *checked=xr_xir_compile_artifact_module(owner->checked);
    if (!xir_library_catalog_owns(graph->resolver->config.catalog,edge) || edge->checked != owner->checked ||
        !edge->canonical || edge->checked_module>=checked->declarations->module_count) {
        module_status(work,XR_MODULE_INVALID); return -1;
    }
    bool internal=edge->authority.kind==XR_MODULE_IDENTITY_MEMORY;
    if (internal ? edge->logical_path || edge->source_locator || edge->authority.physical_root ||
            edge->checked_module==checked->declarations->root_module :
        !edge->logical_path || !edge->source_locator) {module_status(work,XR_MODULE_INVALID);return -1;}
    if (internal) {
        char *identity=NULL;
        module_status(work,xr_compile_module_identity_from_logical(graph->resources,&edge->authority,NULL,&identity));
        const XrXirSourceModule *module=&checked->declarations->modules[edge->checked_module];
        XrCompileState *state=xr_compile_session_compile_state(graph->compiler_session);
        XrCompileRequestControl *control=xr_compile_session_request(graph->compiler_session);size_t length=0,canonical=0;
        if (work->status==XR_MODULE_OK) module_status(work,xr_module_status_from_resource(xr_source_input_length(
            state,control,identity,XR_SOURCE_INPUT_CHUNK_BYTES,&length)));
        if (work->status==XR_MODULE_OK) module_status(work,xr_module_status_from_resource(xr_source_input_length(
            state,control,edge->canonical,XR_SOURCE_INPUT_CHUNK_BYTES,&canonical)));
        if (work->status==XR_MODULE_OK && (length!=canonical || length!=module->name_length)) module_status(work,XR_MODULE_INVALID);
        for (size_t offset=0;offset<length && work->status==XR_MODULE_OK;) {
            module_status(work,xr_module_status_from_resource(xr_compile_session_poll(graph->compiler_session)));
            size_t count=length-offset;if (count>XR_SOURCE_INPUT_CHUNK_BYTES) count=XR_SOURCE_INPUT_CHUNK_BYTES;
            if (work->status==XR_MODULE_OK && (memcmp(identity+offset,edge->canonical+offset,count) ||
                memcmp(identity+offset,module->name+offset,count))) module_status(work,XR_MODULE_INVALID);
            offset+=count;
        }
        xr_compile_resources_free(identity);
    }
    int target = -1;
    if (work->status == XR_MODULE_OK) module_status(work,xr_compile_module_graph_find(graph,edge->canonical,&target));
    if (work->status != XR_MODULE_OK) return -1;
    bool fresh = target < 0;
    XrModuleKind kind = internal?XR_MOD_MEMORY:edge->authority.kind == XR_MODULE_IDENTITY_STDLIB ? XR_MOD_STDLIB : XR_MOD_FILE;
    if (fresh) target = graph_add_spec(work,graph,edge->canonical,edge->logical_path,edge->source_locator,kind,&edge->authority);
    if (work->status != XR_MODULE_OK) return -1;
    XrModuleSpec *spec = &graph->specs[target];
    if (!fresh && (spec->representation != XR_MODULE_CHECKED_LIBRARY || spec->resource != edge)) {
        module_status(work,XR_MODULE_INVALID); return -1;
    }
    spec->representation = XR_MODULE_CHECKED_LIBRARY; spec->resource = edge;
    return target;
}
static void graph_checked_imports(ModuleWork *work, XrModuleGraph *graph, int from) {
    const XrModuleResourceBinding *owner = graph->specs[from].resource;
    const XrXirLibraryCatalog *catalog=graph->resolver->config.catalog;
    if (!xir_library_catalog_owns(catalog,owner) || (owner->dependency_count && !owner->dependencies) ||
        (owner->written_count && !owner->written)) {
        module_status(work,XR_MODULE_INVALID); return;
    }
    const XrXirModule *checked=xr_xir_compile_artifact_module(owner->checked);
    if (!checked || !checked->declarations || owner->checked_module>=checked->declarations->module_count) {
        module_status(work,XR_MODULE_INVALID);return;
    }
    const XrXirSourceModule *actual=&checked->declarations->modules[owner->checked_module];
    if (actual->dependency_count!=owner->dependency_count) {module_status(work,XR_MODULE_INVALID);return;}
    for (uint32_t e = 0; e < owner->dependency_count && ((work)->status == XR_MODULE_OK); ++e) {
        if (!(e&63u) && !module_status(work,xr_module_status_from_resource(xr_compile_session_poll(graph->compiler_session)))) break;
        if (owner->dependencies[e] && owner->dependencies[e]->checked_module!=actual->dependencies[e]) {
            module_status(work,XR_MODULE_INVALID); break;
        }
        int target = graph_receive_binding(work,graph,owner,owner->dependencies[e]);
        /* graph_add_spec may have moved graph->specs. */
        if (target >= 0) spec_add_dep(work,&graph->specs[from],target);
    }
    for (uint32_t w = 0; w < owner->written_count && work->status == XR_MODULE_OK; ++w) {
        int target = graph_receive_binding(work,graph,owner,owner->written[w]);
        if (target >= 0) graph->specs[target].host = from+1;
    }
    if (work->status == XR_MODULE_OK) graph->specs[from].status = XR_MODSPEC_RESOLVED;
}
typedef struct GraphSourceRoot {
    const char *canonical, *logical, *path;
    XrModuleKind kind;
    const XrModuleIdentityAuthority *authority;
    const char *source;
    AstNode *ast;
    const XrStdlibLogicalSource *embedded;
    const XrModuleWritten *written;
} GraphSourceRoot;
static XrModuleStatus parse_status(XrParseStatus status) {
    switch (status) {
    case XR_PARSE_OK: return XR_MODULE_OK;
    case XR_PARSE_BUDGET: return XR_MODULE_BUDGET;
    case XR_PARSE_MEMORY_LIMIT: return XR_MODULE_MEMORY_LIMIT;
    case XR_PARSE_OVERFLOW: return XR_MODULE_OVERFLOW;
    case XR_PARSE_CANCELLED: return XR_MODULE_CANCELLED;
    case XR_PARSE_DEADLINE: return XR_MODULE_DEADLINE;
    case XR_PARSE_CLOCK_FAILURE: return XR_MODULE_CLOCK_FAILURE;
    case XR_PARSE_OUT_OF_MEMORY: return XR_MODULE_OUT_OF_MEMORY;
    case XR_PARSE_IO: return XR_MODULE_IO;
    default: return XR_MODULE_INVALID;
    }
}
typedef struct GraphParseCapture {
    ModuleWork *work;
    XrModuleGraph *graph;
    uint32_t module;
    const char *text;
} GraphParseCapture;
enum { GRAPH_SOURCE_DIAGNOSTICS = 20 };
static XrModuleSourceDiagnostic *graph_source_diagnostic(GraphParseCapture *capture,
    XrModuleSourceDiagnosticOrigin origin,int line,int column,const char *message) {
    XrModuleGraph *graph=capture->graph;
    if(graph->source_diagnostic_count==GRAPH_SOURCE_DIAGNOSTICS)return NULL;
    if(!graph->source_diagnostics)
        graph->source_diagnostics=module_calloc(capture->work,GRAPH_SOURCE_DIAGNOSTICS,sizeof(*graph->source_diagnostics));
    if(!graph->source_diagnostics)return NULL;
    XrModuleSourceDiagnostic *diagnostic=&graph->source_diagnostics[graph->source_diagnostic_count++];
    diagnostic->origin=origin;diagnostic->module=capture->module;
    diagnostic->line=line;diagnostic->column=column;
    if(!message){module_status(capture->work,XR_MODULE_INVALID);return diagnostic;}
    size_t length=0;
    while(length+1<sizeof(diagnostic->message) && ((capture->work)->status == XR_MODULE_OK)) {
        if(!message[length])break;
        ++length;
    }
    if(module_copy(capture->work,diagnostic->message,message,length))diagnostic->message[length]=0;
    return diagnostic;
}
static void graph_parse_diagnostic(void *context,int line,int column,int end_line,int end_column,
    const char *message) {
    (void)end_line;(void)end_column;
    GraphParseCapture *capture=context;
    XrModuleSourceDiagnostic *diagnostic=
        graph_source_diagnostic(capture,XR_MODULE_DIAGNOSTIC_PARSE,line,column,message);
    if(!diagnostic||!capture->text||capture->work->status!=XR_MODULE_OK)return;
    size_t source_length=module_length(capture->work,capture->text);
    if(capture->work->status!=XR_MODULE_OK)return;
    XrModuleSourcePosition position={0};
    XrModuleStatus projected=xr_module_source_position(
        capture->text,source_length,line,column,&position);
    if(projected==XR_MODULE_OK){diagnostic->utf16_position=position;diagnostic->has_utf16_position=true;}
    else if(projected!=XR_MODULE_INVALID)module_status(capture->work,projected);
}
static const char *graph_import_specifier(const AstNode *statement) {
    return statement->type == AST_IMPORT_STMT ? statement->as.import_stmt.module_name :
        statement->type == AST_EXPORT_STMT ? statement->as.export_stmt.from_path : NULL;
}
/* A mistake in one module leaves the others readable. It is on record, and the
 * graph fails with the first such status once every module has been read. */
static void graph_set_aside(ModuleWork *work, XrModuleStatus *failed) {
    if (*failed == XR_MODULE_OK) *failed = work->status;
    work->status = XR_MODULE_OK;
}
/* `owner/name` is a package, and only the lock file says which one that is. */
static const char *graph_import_words(XrModuleStatus status, const char *specifier) {
    if (status == XR_MODULE_NOT_FOUND) return "E0501: module '%.140s' not found";
    const bool package = specifier[0] != '.' && specifier[0] != '/' && strchr(specifier,'/') && strncmp(specifier,"std/",4);
    return package ? "package '%.140s' has no valid entry in the lock file, or its files differ from that entry" :
        "E0502: module '%.140s' cannot be imported from here";
}
static bool graph_import_failure(ModuleWork *work, XrModuleGraph *graph, int importer, const AstNode *statement,
    XrModuleStatus *failed) {
    if ((work->status != XR_MODULE_NOT_FOUND && work->status != XR_MODULE_INVALID) || !statement) return false;
    const char *specifier = graph_import_specifier(statement);
    char message[sizeof(((XrModuleSourceDiagnostic *)0)->message)];
    if (!specifier) return false;
    snprintf(message,sizeof(message),graph_import_words(work->status,specifier),specifier);
    graph_set_aside(work,failed);
    const XrModuleSpec *source = &graph->specs[importer];
    GraphParseCapture capture = {.work=work,.graph=graph,.module=(uint32_t)importer,.text=source->source_text};
    graph_parse_diagnostic(&capture,statement->line,statement->column,0,0,message);
    return true;
}
static void graph_imports(ModuleWork *work, XrModuleGraph *graph, int index, AstNode *ast, XrModuleStatus *failed) {
    if (ast->type != AST_PROGRAM) { module_status(work,XR_MODULE_INVALID); return; }
    for (int i = 0; i < ast->as.program.count && ((work)->status == XR_MODULE_OK); ++i) {
        const AstNode *statement = ast->as.program.statements[i];
        if (!statement || (statement->type != AST_IMPORT_STMT && !graph_import_specifier(statement))) continue;
        int known = graph->spec_count;
        graph_resolve_dependency(work,graph,index,graph_import_specifier(statement));
        if (graph->spec_count > known) {
            graph->specs[known].import = statement;
            graph->specs[known].importer = index;
        }
        (void)graph_import_failure(work,graph,index,statement,failed);
    }
    if (work->status == XR_MODULE_OK) graph->specs[index].status = XR_MODSPEC_RESOLVED;
}
static XrModuleStatus read_status(XrFileReadStatus status) {
    switch (status) {
    case XR_FILE_READ_OK: return XR_MODULE_OK;
    case XR_FILE_READ_LIMIT: return XR_MODULE_BUDGET;
    case XR_FILE_READ_MEMORY_LIMIT: return XR_MODULE_MEMORY_LIMIT;
    case XR_FILE_READ_OVERFLOW: return XR_MODULE_OVERFLOW;
    case XR_FILE_READ_OUT_OF_MEMORY: return XR_MODULE_OUT_OF_MEMORY;
    case XR_FILE_READ_MISSING: return XR_MODULE_NOT_FOUND;
    case XR_FILE_READ_IO: return XR_MODULE_IO;
    default: return XR_MODULE_INVALID;
    }
}
static char *graph_source_copy(ModuleWork *work,XrModuleGraph *graph,const char *text,size_t *length) {
    if(work->status!=XR_MODULE_OK)return NULL;
    XrCompileState *state=xr_compile_session_compile_state(graph->compiler_session);
    XrCompileRequestControl *control=xr_compile_session_request(graph->compiler_session);
    size_t size=0;
    if(!module_status(work,xr_module_status_from_resource(xr_source_input_length(
        state,control,text,XR_SOURCE_INPUT_CHUNK_BYTES,&size))))return NULL;
    char *copy=module_alloc(work,size+1);
    if(copy) {
        copy[size]=0;
        module_status(work,xr_module_status_from_resource(xr_source_input_copy(
            state,control,copy,text,size,XR_SOURCE_INPUT_CHUNK_BYTES)));
        if(work->status!=XR_MODULE_OK){xr_compile_resources_free(copy);return NULL;}
        *length=size;
    }
    return copy;
}
static void graph_expand(ModuleWork *work, XrModuleGraph *graph, const GraphSourceRoot *root) {
    int entry = -1; module_status(work,xr_compile_module_graph_find(graph,root->canonical,&entry));
    if (entry >= 0 && work->status == XR_MODULE_OK) {
        const XrModuleSpec *found = &graph->specs[entry];
        if (found->kind != root->kind || found->authority.kind != root->authority->kind ||
            !module_equal(work,found->source_path,root->path) ||
            !module_equal(work,found->authority.namespace_id,root->authority->namespace_id) ||
            !module_equal(work,found->authority.physical_root,root->authority->physical_root)) { module_status(work,XR_MODULE_INVALID); return; }
        if (found->status >= XR_MODSPEC_RESOLVED) {
            if (root->embedded || root->source) {
                XrFingerprint content = {0};
                if (root->embedded) content = root->embedded->fingerprint;
                else xr_module_source_fingerprint(root->source,&content);
                if (((work)->status == XR_MODULE_OK) &&
                    memcmp(content.bytes,found->source_content_fingerprint.bytes,sizeof(content.bytes)))
                    module_status(work,XR_MODULE_INVALID);
            }
            return;
        }
    }
    if (work->status != XR_MODULE_OK) return;
    xr_compile_resources_free(graph->topo_order); graph->topo_order = NULL; graph->topo_count = 0;
    xr_compile_resources_free(graph->cycle_desc); graph->cycle_desc = NULL; graph->has_cycle = false;
    for (int i = 0; i < graph->spec_count && ((work)->status == XR_MODULE_OK); ++i) graph->specs[i].topo_index = graph->specs[i].scc_id = -1;
    if (entry < 0 && work->status == XR_MODULE_OK) entry = graph_add_spec(work,graph,root->canonical,root->logical,root->path,root->kind,root->authority);
    if (work->status != XR_MODULE_OK) return;
    if (root->written) {
        graph->specs[entry].host = root->written->targets[0]+1;
        for (int i = 0; i < root->written->target_count; ++i)
            spec_add_dep(work,&graph->specs[entry],root->written->targets[i]);
    }
    if (graph->entry_index < 0) graph->entry_index = entry;
    XrOsIoPolicy policy = xr_compile_io_policy(graph->resources);
    XrModuleStatus failed = XR_MODULE_OK;
    for (int index = 0; index < graph->spec_count && ((work)->status == XR_MODULE_OK); ++index) {
        XrModuleSpec *spec = &graph->specs[index];
        if (spec->representation == XR_MODULE_CHECKED_LIBRARY) {
            if (!spec->resource || !spec->resource->checked) { module_status(work,XR_MODULE_INVALID); break; }
            if (spec->status < XR_MODSPEC_RESOLVED) graph_checked_imports(work,graph,index);
            continue;
        }
        if (index == entry && root->ast) {
            if(root->source) {
                size_t length=0;char *owned=graph_source_copy(work,graph,root->source,&length);
                if(work->status!=XR_MODULE_OK)break;
                xr_compile_resources_free(spec->source_text);spec->source_text=owned;
                spec->source_length=length;
                xr_module_source_fingerprint(root->source,&spec->source_content_fingerprint);
            }
            spec->ast = root->ast; spec->ast_borrowed = true;
            spec->status = XR_MODSPEC_PARSED;
            graph_imports(work,graph,index,root->ast,&failed);
            continue;
        }
        const XrStdlibLogicalSource *embedded = index == entry ? root->embedded : NULL;
        const char *text = embedded ? embedded->text : root->source;
        bool supplied = index == entry && text;
        XrFileBytes bytes = {0};
        if (graph->resolver->overlay) {
            const XrModuleOverlayEntry *overlay = NULL;
            if(spec->authority.kind==XR_MODULE_IDENTITY_MEMORY)
                module_status(work,xr_compile_module_overlay_lookup(graph->resolver->overlay,spec->canonical,&spec->authority,&overlay));
            else if(spec->source_path)
                module_status(work,xr_compile_module_overlay_bind(graph->resolver->overlay,&spec->authority,spec->source_path,&overlay));
            if (overlay && work->status == XR_MODULE_OK) {
                if (supplied && text != overlay->source.text && !module_equal(work,text,overlay->source.text))
                    module_status(work,XR_MODULE_INVALID);
                text = overlay->source.text; supplied = true; embedded = NULL;
            }
            if (work->status != XR_MODULE_OK) break;
        }
        if ((!spec->source_path && !supplied) || spec->status >= XR_MODSPEC_RESOLVED) continue;
        if (!supplied && spec->embedded_source) {
            if (spec->kind == XR_MOD_STDLIB) {
                embedded = xr_get_embedded_stdlib_source(spec->logical_path);
                text = embedded ? embedded->text : NULL;
            } else text = xr_get_embedded_stdlib(spec->authority.namespace_id);
            if (!text) module_status(work,XR_MODULE_INVALID);
        } else if (!supplied) {
            module_status(work,read_status(xr_os_io_read_under_root(&policy,spec->authority.physical_root,spec->logical_path,SIZE_MAX-1,&bytes)));
            XrCompileInputNul nul={0};
            if(work->status==XR_MODULE_OK)module_status(work,xr_module_status_from_resource(xr_source_input_nul(
                xr_compile_session_compile_state(graph->compiler_session),
                xr_compile_session_request(graph->compiler_session),bytes.data,bytes.size,XR_SOURCE_INPUT_CHUNK_BYTES,&nul)));
            if(work->status==XR_MODULE_OK&&nul.found) {
                GraphParseCapture capture={.work=work,.graph=graph,.module=(uint32_t)index,.text=text};
                (void)graph_source_diagnostic(&capture,XR_MODULE_DIAGNOSTIC_INPUT,nul.line,nul.column,
                    "source text contains an embedded NUL");
                module_status(work,XR_MODULE_INVALID);
            }
            text = bytes.data;
        }
        /* The import names the missing module; its own file has no line to show. */
        if (!text && graph_import_failure(work,graph,spec->importer,spec->import,&failed)) {
            spec->status = XR_MODSPEC_RESOLVED;
            continue;
        }
        const uint32_t reported = graph->source_diagnostic_count;
        AstNode *ast = NULL;
        if (work->status == XR_MODULE_OK) {
            GraphParseCapture capture={.work=work,.graph=graph,.module=(uint32_t)index,.text=text};
            const XrParseDiagnostics diagnostics={graph_parse_diagnostic,&capture,GRAPH_SOURCE_DIAGNOSTICS};
            module_status(work,parse_status(xr_compile_parse_with_diagnostics(
                graph->compiler_session,text,spec->source_path,&diagnostics,&ast)));
        }
        if (work->status == XR_MODULE_OK) {
            if (embedded) spec->source_content_fingerprint = embedded->fingerprint;
            else xr_module_source_fingerprint(text,&spec->source_content_fingerprint);
            size_t length=bytes.size;
            char *owned=bytes.data?bytes.data:graph_source_copy(work,graph,text,&length);
            if(work->status==XR_MODULE_OK) {
                xr_compile_resources_free(spec->source_text);
                spec->source_text=owned;spec->source_length=length;
                if(owned==bytes.data)bytes.data=NULL;
            }
        }
        if(bytes.data) {
            xr_compile_resources_free(spec->source_text);
            spec->source_text=bytes.data;spec->source_length=bytes.size;bytes.data=NULL;
        }
        if (work->status != XR_MODULE_OK) {
            if (ast) xr_program_destroy(ast);
            if (work->status != XR_MODULE_INVALID || graph->source_diagnostic_count == reported) break;
            graph_set_aside(work,&failed);
            spec->status = XR_MODSPEC_RESOLVED;
            continue;
        }
        spec->ast = ast; spec->status = XR_MODSPEC_PARSED;
        graph_imports(work,graph,index,ast,&failed);
    }
    if (work->status == XR_MODULE_OK) work->status = failed;
}
static XrModuleKind authority_kind(const XrModuleIdentityAuthority *authority) {
    return authority->kind == XR_MODULE_IDENTITY_MEMORY ? XR_MOD_MEMORY :
        authority->kind == XR_MODULE_IDENTITY_STDLIB ? XR_MOD_STDLIB :
        authority->kind == XR_MODULE_IDENTITY_PACKAGE ? XR_MOD_PACKAGE : XR_MOD_FILE;
}
static XrModuleStatus graph_result(ModuleWork *work, XrModuleGraph *graph, char **error) {
    if (work->status != XR_MODULE_OK) {
        if (work->status != XR_MODULE_BUDGET && work->status != XR_MODULE_OUT_OF_MEMORY) {
            XrModuleStatus published = module_error(graph->resources,error,
                work->status == XR_MODULE_NOT_FOUND ? "module not found" : "module graph build failed");
            if (published != XR_MODULE_OK) work->status = published;
        }
        graph_failure(graph,work->status);
    }
    return work->status;
}
static XrModuleStatus graph_include_path(XrModuleGraph *graph, const char *path,
    const XrModuleIdentityAuthority *authority, char **error) {
    if (!path || !authority) return XR_MODULE_INVALID;
    ModuleWork work = {graph->resources,graph->resolution_status}; XrOsIoPolicy policy = xr_compile_io_policy(graph->resources);
    char *absolute = NULL, *identity = NULL, *logical = NULL;
    if (work.status == XR_MODULE_OK) module_io(&work,xr_realpath_owned(&policy,path,&absolute));
    if (work.status == XR_MODULE_OK) module_status(&work,xr_compile_module_identity_from_source(graph->resources,authority,absolute,&identity,&logical));
    if (work.status == XR_MODULE_OK) {
        GraphSourceRoot root = {identity,logical,absolute,authority_kind(authority),authority,NULL,NULL,NULL,NULL}; graph_expand(&work,graph,&root);
    }
    xr_compile_resources_free(absolute); xr_compile_resources_free(identity); xr_compile_resources_free(logical);
    return graph_result(&work,graph,error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_build(XrModuleGraph *graph, const char *path,
    const XrModuleIdentityAuthority *authority, char **error) {
    if (!graph || !graph->resources || graph->spec_count) return XR_MODULE_INVALID;
    return graph_include_path(graph,path,authority,error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_include(XrModuleGraph *graph, const char *path,
    const XrModuleIdentityAuthority *authority, char **error) {
    if (!graph || !graph->resources || graph->entry_index < 0) return XR_MODULE_INVALID;
    return graph_include_path(graph,path,authority,error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_build_source(XrModuleGraph *graph,
    const XrModuleIdentityAuthority *authority, const char *source, char **error) {
    if (!authority || authority->kind != XR_MODULE_IDENTITY_MEMORY) return XR_MODULE_INVALID;
    return xr_compile_module_graph_build_logical_source(graph,authority,NULL,NULL,source,error);
}
typedef struct GraphLogicalInput { const char *source; AstNode *ast; } GraphLogicalInput;
static XrModuleStatus graph_include_logical_input(XrModuleGraph *graph,
    const XrModuleIdentityAuthority *authority, const char *logical, const char *path,
    GraphLogicalInput input, char **error) {
    if ((!input.source && !input.ast) || !authority) return XR_MODULE_INVALID;
    ModuleWork work = {graph->resources,graph->resolution_status};
    char *identity = NULL, *physical = NULL, *physical_logical = NULL;
    if (work.status == XR_MODULE_OK) module_status(&work,xr_compile_module_identity_from_logical(graph->resources,authority,logical,&identity));
    if (work.status == XR_MODULE_OK) {
        if (authority->kind == XR_MODULE_IDENTITY_MEMORY) { if (path) module_status(&work,XR_MODULE_INVALID); }
        else if (authority->physical_root) {
            module_status(&work,xr_compile_module_identity_from_source(graph->resources,authority,path,&physical,&physical_logical));
            if (work.status == XR_MODULE_OK && !module_equal(&work,identity,physical)) module_status(&work,XR_MODULE_INVALID);
        } else if (authority->kind != XR_MODULE_IDENTITY_STDLIB) module_status(&work,XR_MODULE_INVALID);
    }
    if (work.status == XR_MODULE_OK) {
        GraphSourceRoot root = {identity,logical,path,authority_kind(authority),authority,input.source,input.ast,NULL,NULL};
        graph_expand(&work,graph,&root);
    }
    xr_compile_resources_free(identity); xr_compile_resources_free(physical); xr_compile_resources_free(physical_logical);
    return graph_result(&work,graph,error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_build_logical_source(XrModuleGraph *graph,
    const XrModuleIdentityAuthority *authority, const char *logical, const char *path, const char *source, char **error) {
    if (!graph || !graph->resources || graph->spec_count) return XR_MODULE_INVALID;
    return graph_include_logical_input(graph,authority,logical,path,(GraphLogicalInput){source,NULL},error);
}
XR_FUNC XrCompileState *xr_module_source_ast_state(const AstNode *program) {
    return xr_compiler_arena_compile_state(program->as.program.arena);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_build_ast(XrModuleGraph *graph,
    const XrModuleSourceAstInput *input, char **error) {
    if (!graph || !graph->resources || graph->spec_count || !input || !input->program ||
        input->program->type != AST_PROGRAM || !input->program->as.program.owns_arena ||
        input->program->as.program.count < 0 ||
        input->program->as.program.capacity < input->program->as.program.count ||
        (input->program->as.program.count && !input->program->as.program.statements)) return XR_MODULE_INVALID;
    XrCompileState *state = xr_module_source_ast_state(input->program);
    if (!state || (state != xr_compile_session_compile_state(graph->compiler_session) &&
        xr_compile_state_has_sessions(state))) return XR_MODULE_INVALID;
    /* The caller pins detached input syntax through this synchronous build.
     * The graph borrows it and owns all newly resolved modules independently. */
    XrCompileResourceStatus status = xr_compiler_arena_capture_status(input->program->as.program.arena,state);
    if (status != XR_COMPILE_RESOURCE_OK) return graph_failure(graph,xr_module_status_from_resource(status));
    if (graph->resolver->overlay) return XR_MODULE_INVALID;
    return graph_include_logical_input(graph,input->authority,input->logical_path,input->source_path,
        (GraphLogicalInput){input->source,input->program},error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_include_logical_source(XrModuleGraph *graph,
    const XrModuleIdentityAuthority *authority, const char *logical, const char *path, const char *source, char **error) {
    if (!graph || !graph->resources || graph->entry_index < 0) return XR_MODULE_INVALID;
    return graph_include_logical_input(graph,authority,logical,path,(GraphLogicalInput){source,NULL},error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_include_written(XrModuleGraph *graph,
    const XrModuleWritten *written, int *output, char **error) {
    if (!graph || !graph->resources || !graph->resolver || graph->entry_index < 0 || !written ||
        !written->source || !written->targets || written->target_count <= 0 || !output) return XR_MODULE_INVALID;
    ModuleWork work = {graph->resources, graph->resolution_status};
    XrFingerprint digest = {0};
    xr_module_source_fingerprint(written->source, &digest);
    for (int i = 0; i < written->target_count; ++i) {
        if (written->targets[i] < 0 || written->targets[i] >= graph->spec_count) return XR_MODULE_INVALID;
        xr_module_written_fingerprint(&digest, graph->specs[written->targets[i]].canonical, &digest);
    }
    enum { PREFIX = sizeof("written-") - 1, DIGEST = 16 };
    static const char digits[] = "0123456789abcdef";
    char name[PREFIX + 2 * DIGEST + 1] = "written-", *identity = NULL;
    for (size_t i = 0; i < DIGEST; ++i) {
        name[PREFIX + 2 * i] = digits[digest.bytes[i] >> 4];
        name[PREFIX + 2 * i + 1] = digits[digest.bytes[i] & 15];
    }
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, name, NULL};
    int index = -1;
    if (work.status == XR_MODULE_OK)
        module_status(&work, xr_compile_module_identity_from_logical(graph->resources, &authority, NULL, &identity));
    if (work.status == XR_MODULE_OK) module_status(&work, xr_compile_module_graph_find(graph, identity, &index));
    if (work.status == XR_MODULE_OK && index < 0) {
        const GraphSourceRoot root = {.canonical = identity, .kind = XR_MOD_MEMORY, .authority = &authority,
            .source = written->source, .written = written};
        graph_expand(&work, graph, &root);
        if (work.status == XR_MODULE_OK) module_status(&work, xr_compile_module_graph_find(graph, identity, &index));
    }
    xr_compile_resources_free(identity);
    if (work.status == XR_MODULE_OK) *output = index;
    return graph_result(&work, graph, error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_include_stdlib_source(XrModuleGraph *graph,
    const char *owner, const char *logical, char **error) {
    if (!graph || !graph->resources || !graph->resolver || graph->entry_index < 0) return XR_MODULE_INVALID;
    ModuleWork work = {graph->resources, graph->resolution_status};
    XrModuleId id = {0};
    if (work.status == XR_MODULE_OK)
        module_status(&work, xr_compile_module_resolver_stdlib_source(graph->resolver, owner, logical, &id));
    if (work.status == XR_MODULE_OK) {
        const XrStdlibLogicalSource *embedded = id.source_path ? NULL : xr_get_embedded_stdlib_source(logical);
        GraphSourceRoot root = {id.canonical, id.logical_path, id.source_path, id.kind, &id.authority, NULL, NULL, embedded, NULL};
        if (!id.source_path && !embedded) module_status(&work, XR_MODULE_INVALID);
        else graph_expand(&work, graph, &root);
    }
    xr_compile_module_id_cleanup(&id);
    return graph_result(&work, graph, error);
}
XR_FUNC XrModuleStatus xr_compile_module_graph_include_catalog_logical(XrModuleGraph *graph,
    const XrModuleIdentityAuthority *authority, const char *logical, int *output) {
    if (!graph || !graph->resources || !graph->resolver || !authority || !logical || !output ||
        graph->entry_index < 0 || authority->kind != XR_MODULE_IDENTITY_STDLIB || authority->physical_root)
        return XR_MODULE_INVALID;
    ModuleWork work={graph->resources,graph->resolution_status};
    const XrXirLibraryCatalog *catalog=graph->resolver->config.catalog;
    const XrXirCompileContext *owner=xr_xir_compile_library_catalog_context(catalog);
    if (catalog && (!owner || owner->resources != graph->resources)) return graph_failure(graph,XR_MODULE_INVALID);
    char *canonical=NULL;
    module_status(&work,xr_compile_module_identity_from_logical(graph->resources,authority,logical,&canonical));
    size_t count=0;
    const XrModuleResourceBinding *bindings=xr_xir_compile_library_catalog_resources_v2(catalog,&count), *selected=NULL;
    for (size_t i=0;i<count && ((&work)->status == XR_MODULE_OK);++i) {
        if (bindings[i].canonical && module_equal(&work,bindings[i].canonical,canonical)) {
            if (selected) { module_status(&work,XR_MODULE_INVALID); break; }
            selected=&bindings[i];
        }
    }
    int index=-1;
    if (selected && work.status==XR_MODULE_OK) {
        if (!selected->checked || selected->authority.kind!=authority->kind ||
            !selected->authority.physical_root || !selected->source_locator ||
            !module_equal(&work,selected->authority.namespace_id,authority->namespace_id) ||
            !module_equal(&work,selected->logical_path,logical)) module_status(&work,XR_MODULE_INVALID);
        /* The physical root remains I/O authority, separate from canonical identity. */
        if (work.status==XR_MODULE_OK && graph->resolver->config.stdlib_path) {
            XrOsIoPolicy policy=xr_compile_io_policy(graph->resources); char *physical=NULL;
            module_io(&work,xr_realpath_owned(&policy,graph->resolver->config.stdlib_path,&physical));
            if (work.status == XR_MODULE_OK &&
                !module_checked_stdlib_root_equal(&work, physical, selected->authority.physical_root))
                module_status(&work,XR_MODULE_INVALID);
            xr_compile_resources_free(physical);
        }
        if (work.status==XR_MODULE_OK) module_status(&work,xr_compile_module_graph_find(graph,canonical,&index));
        bool fresh=index<0;
        if (fresh && work.status==XR_MODULE_OK)
            index=graph_add_spec(&work,graph,canonical,logical,selected->source_locator,XR_MOD_STDLIB,&selected->authority);
        if (work.status==XR_MODULE_OK) {
            XrModuleSpec *spec=&graph->specs[index];
            if (!fresh && (spec->representation!=XR_MODULE_CHECKED_LIBRARY || spec->resource!=selected))
                module_status(&work,XR_MODULE_INVALID);
            else { spec->representation=XR_MODULE_CHECKED_LIBRARY; spec->resource=selected; }
        }
        /* Expand the real artifact's dependency views by ordinary graph ownership. */
        for (int m=0;m<graph->spec_count && ((&work)->status == XR_MODULE_OK);++m)
            if (graph->specs[m].representation==XR_MODULE_CHECKED_LIBRARY && graph->specs[m].status!=XR_MODSPEC_RESOLVED)
                graph_checked_imports(&work,graph,m);
        if (work.status==XR_MODULE_OK && fresh) {
            xr_compile_resources_free(graph->topo_order); graph->topo_order=NULL; graph->topo_count=0;
        }
    }
    xr_compile_resources_free(canonical);
    if (work.status!=XR_MODULE_OK) return graph_failure(graph,work.status);
    *output=index; return XR_MODULE_OK;
}

XR_FUNC XrModuleStatus xr_compile_module_graph_add_dependency(XrModuleGraph *graph, int from, int to) {
    if (!graph || !graph->resources || from < 0 || to < 0 || from >= graph->spec_count ||
        to >= graph->spec_count || graph->entry_index < 0) return XR_MODULE_INVALID;
    ModuleWork work = {graph->resources,graph->resolution_status};
    XrModuleSpec *source = &graph->specs[from];
    int count = source->dep_count;
    spec_add_dep(&work,source,to);
    if (work.status == XR_MODULE_OK && count != source->dep_count) {
        xr_compile_resources_free(graph->topo_order); graph->topo_order = NULL; graph->topo_count = 0;
        xr_compile_resources_free(graph->cycle_desc); graph->cycle_desc = NULL; graph->has_cycle = false;
        for (int i = 0; i < graph->spec_count && ((&work)->status == XR_MODULE_OK); ++i)
            graph->specs[i].topo_index = graph->specs[i].scc_id = -1;
    }
    return graph_result(&work,graph,NULL);
}
/* All Tarjan metadata remains private until a complete order and any cycle
 * description have passed admission. A failed retry preserves the prior order. */
typedef struct GraphTarjanNode { int index, lowlink, scc; bool on_stack; } GraphTarjanNode;
typedef struct GraphDfsFrame { int vertex, next_edge; } GraphDfsFrame;
typedef struct GraphTarjanCtx {
    ModuleWork *work; XrModuleGraph *graph; GraphTarjanNode *nodes; int *stack, *sizes;
    GraphDfsFrame *frames;
    int stack_top, next_index, next_scc;
} GraphTarjanCtx;
static void strongconnect(GraphTarjanCtx *context, int vertex) {
    int depth = 1;
    context->frames[0] = (GraphDfsFrame){vertex,0};
    while (depth && context->work->status == XR_MODULE_OK) {
        GraphDfsFrame *frame = &context->frames[depth-1];
        GraphTarjanNode *node = &context->nodes[frame->vertex];
        const XrModuleSpec *spec = &context->graph->specs[frame->vertex];
        if (node->index < 0) {
            if (spec->dep_count < 0 || (spec->dep_count && !spec->dep_indices)) {
                module_status(context->work,XR_MODULE_INVALID); return;
            }
            node->index = node->lowlink = context->next_index++;
            context->stack[context->stack_top++] = frame->vertex;
            node->on_stack = true;
        }
        if (frame->next_edge < spec->dep_count) {
            int next = spec->dep_indices[frame->next_edge++];
            if (next < 0 || next >= context->graph->spec_count) {
                module_status(context->work,XR_MODULE_INVALID); return;
            }
            GraphTarjanNode *child = &context->nodes[next];
            if (child->index < 0) {
                XR_DCHECK(depth < context->graph->spec_count,"DFS frames contain distinct active modules");
                context->frames[depth++] = (GraphDfsFrame){next,0};
            } else if (child->on_stack && child->index < node->lowlink) node->lowlink = child->index;
            continue;
        }
        if (node->lowlink == node->index) {
            int scc = context->next_scc++, next;
            do {
                next = context->stack[--context->stack_top];
                context->nodes[next].on_stack = false;
                context->nodes[next].scc = scc;
                ++context->sizes[scc];
            } while (next != frame->vertex);
        }
        --depth;
        if (depth) {
            GraphTarjanNode *parent = &context->nodes[context->frames[depth-1].vertex];
            if (node->lowlink < parent->lowlink) parent->lowlink = node->lowlink;
        }
    }
}
static const char *cycle_name(ModuleWork *work, const XrModuleSpec *spec) {
    if (spec->logical_path && ((work)->status == XR_MODULE_OK) && spec->logical_path[0]) return spec->logical_path;
    const char *name = spec->canonical ? spec->canonical : "?", *last = name;
    for (const char *p = name; (work)->status == XR_MODULE_OK; ++p) { if (!*p) break; if (*p == '/') last = p+1; }
    return last;
}
static char *format_cycle(ModuleWork *work, const XrModuleGraph *graph, const int *path, int count) {
    static const char prefix[] = "E0504: circular dependency: "; size_t total = sizeof(prefix);
    for (int i = 0; i < count && ((work)->status == XR_MODULE_OK); ++i) {
        size_t n = module_length(work,cycle_name(work,&graph->specs[path[i]]));
        size_t separator = i ? 4 : 0;
        if (n > SIZE_MAX-total || separator > SIZE_MAX-total-n) { module_status(work,XR_MODULE_BUDGET); break; }
        total += n+separator;
    }
    char *text = module_alloc(work,total); size_t pos = sizeof(prefix)-1;
    if (!text) return NULL;
    module_copy(work,text,prefix,pos);
    for (int i = 0; i < count && ((work)->status == XR_MODULE_OK); ++i) {
        if (i) { module_copy(work,text+pos," -> ",4); pos += 4; }
        const char *name = cycle_name(work,&graph->specs[path[i]]); size_t n = module_length(work,name);
        if (module_copy(work,text+pos,name,n)) pos += n;
    }
    if ((work)->status == XR_MODULE_OK) text[pos] = 0;
    if (work->status != XR_MODULE_OK) { xr_compile_resources_free(text); return NULL; }
    return text;
}
static bool cycle_dfs(GraphTarjanCtx *context, int scc, int start, bool *seen, int *path, int *length) {
    int depth = 1;
    context->frames[0] = (GraphDfsFrame){start,0};
    seen[start] = true; path[0] = start;
    while (depth && context->work->status == XR_MODULE_OK) {
        GraphDfsFrame *frame = &context->frames[depth-1];
        const XrModuleSpec *spec = &context->graph->specs[frame->vertex];
        if (frame->next_edge == spec->dep_count) {
            seen[frame->vertex] = false; --depth;
            continue;
        }
        int next = spec->dep_indices[frame->next_edge++];
        if (context->nodes[next].scc != scc) continue;
        if (next == start && depth > 1) { path[depth] = start; *length = depth+1; return true; }
        if (!seen[next]) {
            XR_DCHECK(depth < context->graph->spec_count,"Cycle frames contain distinct active modules");
            context->frames[depth] = (GraphDfsFrame){next,0};
            path[depth++] = next; seen[next] = true;
        }
    }
    return false;
}
static char *cycle_description(GraphTarjanCtx *context) {
    ModuleWork *work = context->work; XrModuleGraph *graph = context->graph; int n = graph->spec_count;
    for (int scc = 0; scc < context->next_scc && ((work)->status == XR_MODULE_OK); ++scc) {
        if (context->sizes[scc] <= 1) continue;
        bool *seen = module_calloc(work,(size_t)n,sizeof(bool)); int *path = module_calloc(work,(size_t)n+1,sizeof(int));
        char *description = NULL;
        for (int i = 0; i < n && ((work)->status == XR_MODULE_OK); ++i) {
            if (context->nodes[i].scc != scc) continue;
            if (!((work)->status == XR_MODULE_OK)) break;
            memset(seen,0,(size_t)n*sizeof(bool)); int length = 0;
            if (cycle_dfs(context,scc,i,seen,path,&length)) { description = format_cycle(work,graph,path,length); break; }
        }
        xr_compile_resources_free(seen); xr_compile_resources_free(path);
        if (!description && work->status == XR_MODULE_OK) module_status(work,XR_MODULE_INVALID);
        return description;
    }
    for (int i = 0; i < n && ((work)->status == XR_MODULE_OK); ++i)
        for (int edge = 0; edge < graph->specs[i].dep_count && ((work)->status == XR_MODULE_OK); ++edge)
            if (graph->specs[i].dep_indices[edge] == i) { int path[] = {i,i}; return format_cycle(work,graph,path,2); }
    return NULL;
}
XR_FUNC XrModuleStatus xr_compile_module_graph_topological_sort(XrModuleGraph *graph) {
    if (!graph || !graph->resources || graph->spec_count < 0 || graph->spec_count > XR_MODULE_GRAPH_MAX_MODULES ||
        (graph->spec_count && !graph->specs)) return XR_MODULE_INVALID;
    if (graph->resolution_status != XR_MODULE_OK) return graph->resolution_status;
    if (!graph->spec_count) return XR_MODULE_OK;
    ModuleWork work = {graph->resources,XR_MODULE_OK}; int n = graph->spec_count;
    GraphTarjanNode *nodes = module_calloc(&work,(size_t)n,sizeof(*nodes));
    int *stack = module_calloc(&work,(size_t)n,sizeof(int)), *sizes = module_calloc(&work,(size_t)n,sizeof(int));
    int *order = module_calloc(&work,(size_t)n,sizeof(int));
    GraphDfsFrame *frames = module_calloc(&work,(size_t)n,sizeof(*frames));
    for (int i = 0; i < n && ((&work)->status == XR_MODULE_OK); ++i) nodes[i].index = nodes[i].lowlink = nodes[i].scc = -1;
    GraphTarjanCtx context = {.work=&work,.graph=graph,.nodes=nodes,.stack=stack,.sizes=sizes,.frames=frames};
    for (int i = 0; i < n && ((&work)->status == XR_MODULE_OK); ++i) if (nodes[i].index < 0) strongconnect(&context,i);
    char *description = work.status == XR_MODULE_OK ? cycle_description(&context) : NULL;
    int position = 0;
    /* Preserve SCC and discovery order without rescanning every module per SCC. */
    for (int scc = 0; scc < context.next_scc && work.status == XR_MODULE_OK; ++scc) {
        int count = sizes[scc]; sizes[scc] = position; position += count;
    }
    if (work.status == XR_MODULE_OK && position != n) module_status(&work,XR_MODULE_INVALID);
    for (int i = 0; i < n && work.status == XR_MODULE_OK; ++i) order[sizes[nodes[i].scc]++] = i;
    if ((&work)->status == XR_MODULE_OK) {
        for (int i = 0; i < n; ++i) { int index = order[i]; graph->specs[index].topo_index = i; graph->specs[index].scc_id = nodes[index].scc; }
        xr_compile_resources_free(graph->topo_order); xr_compile_resources_free(graph->cycle_desc);
        graph->topo_order = order; order = NULL; graph->topo_count = n;
        graph->cycle_desc = description; description = NULL; graph->has_cycle = graph->cycle_desc != NULL;
    }
    xr_compile_resources_free(nodes); xr_compile_resources_free(stack); xr_compile_resources_free(sizes);
    xr_compile_resources_free(frames);
    xr_compile_resources_free(order); xr_compile_resources_free(description);
    return work.status != XR_MODULE_OK ? work.status : graph->has_cycle ? XR_MODULE_INVALID : XR_MODULE_OK;
}
XR_FUNC const char *xr_module_spec_import_name(const XrModuleSpec *spec) {
    return !spec ? NULL : spec->kind == XR_MOD_STDLIB ? spec->authority.namespace_id : spec->source_path;
}
