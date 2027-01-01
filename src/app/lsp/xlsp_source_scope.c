/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_scope.c - Follow imports from the files that could use a file
 */
#include "xlsp_source_scope.h"
#include "xlsp_index_scan.h"
#include "xlsp_source_buffer.h"
#include "xlsp_source_imports.h"
#include "../../api/xsource_authority.h"
#include "../../api/xsource_compile.h"
#include "../../base/xchecks.h"
#include "../../base/xfileio.h"
#include "../../base/xhashmap.h"
#include "../../os/os_fs.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

typedef struct ScopeFile {
    char *path, *key; // The key has one spelling for both separators of Windows
    char *uri;
    XlspSourceBuffer *buffer; // Missing until the file is read, or when it cannot be
    int64_t version;
    bool known;    // Open in the editor
    bool starts;   // Could start a program
    bool visited;  // Its imports are among the edges, or will be
    bool leads;    // Leads to the file in question
    bool imported; // By a file that leads there as well
    bool needed;   // Belongs to one of the programs
} ScopeFile;
typedef struct ScopeEdge {
    size_t from, to;
} ScopeEdge;
struct XlspSourceScope {
    ScopeFile *files;
    size_t file_count, file_capacity;
    XlspSourceDocument *documents;
    bool *known;
    size_t *programs;
    size_t document_count, program_count, entry;
};
typedef struct ScopeWork {
    const XlspSourceScopeOptions *options;
    XrCompileResources *resources;
    XlspSourceScope *scope;
    XrHashMap *index; // From the key of a file to its number plus one
    ScopeEdge *edges;
    size_t edge_count, edge_capacity;
    size_t *pending; // Files whose imports are still to follow
    size_t pending_count, pending_capacity;
    size_t *targets; // The file in question, and then the homes
    size_t target_count;
    char *project;
    bool whole_project; // Otherwise the directories of the search are not entered
    XrXirStatus ignore_status;
} ScopeWork;

static XrXirStatus scope_io(XrOsIoStatus status) {
    switch (status) {
    case XR_OS_IO_OK: return XR_XIR_OK;
    case XR_OS_IO_MEMORY_LIMIT: return XR_XIR_MEMORY_LIMIT;
    case XR_OS_IO_CANCELLED: return XR_XIR_CANCELLED;
    case XR_OS_IO_DEADLINE: return XR_XIR_DEADLINE;
    case XR_OS_IO_CLOCK_FAILURE: return XR_XIR_CLOCK_FAILURE;
    case XR_OS_IO_OUT_OF_MEMORY: return XR_XIR_OUT_OF_MEMORY;
    case XR_OS_IO_OVERFLOW: return XR_XIR_BUDGET;
    default: return XR_XIR_IO;
    }
}
/* True when the request has to end, as opposed to one file that is no use. */
static bool scope_ends(XrXirStatus status) {
    return status == XR_XIR_OUT_OF_MEMORY || status == XR_XIR_MEMORY_LIMIT || status == XR_XIR_CANCELLED ||
        status == XR_XIR_DEADLINE || status == XR_XIR_CLOCK_FAILURE;
}
static XrXirStatus scope_room(ScopeWork *w, void **items, size_t count, size_t *capacity, size_t size) {
    if (count < *capacity) return XR_XIR_OK;
    size_t next = *capacity ? *capacity * 2 : 32;
    if (next > SIZE_MAX / size) return XR_XIR_BUDGET;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_resize(w->resources, items, next * size));
    if (status == XR_XIR_OK) *capacity = next;
    return status;
}
static XrXirStatus scope_copy(ScopeWork *w, const char *text, size_t length, char **output) {
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_alloc(w->resources, length + 1, (void **)output));
    if (status != XR_XIR_OK) return status;
    memcpy(*output, text, length);
    (*output)[length] = '\0';
    return status;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

static void scope_slashes(char *path) {
#ifdef XR_OS_WINDOWS
    for (; *path; ++path) if (*path == '\\') *path = '/';
#else
    (void)path;
#endif
}
static XrXirStatus scope_find(ScopeWork *w, const char *path, size_t *output) {
    char *key = NULL;
    void *found = NULL;
    XrXirStatus status = scope_copy(w, path, strlen(path), &key);
    if (status == XR_XIR_OK) {
        scope_slashes(key);
        status = scope_io(xr_hashmap_owned_get(w->index, key, &found));
    }
    xr_compile_resources_free(key);
    *output = found ? (size_t)(uintptr_t)found - 1 : SIZE_MAX;
    return status;
}
/* Takes the path. A file that is there already keeps its number. */
static XrXirStatus scope_add(ScopeWork *w, char **path, size_t *output) {
    XlspSourceScope *scope = w->scope;
    XrXirStatus status = scope_find(w, *path, output);
    if (status != XR_XIR_OK || *output != SIZE_MAX) return status;
    status = scope_room(w, (void **)&scope->files, scope->file_count, &scope->file_capacity, sizeof(*scope->files));
    if (status != XR_XIR_OK) return status;
    size_t at = scope->file_count++;
    ScopeFile *file = &scope->files[at];
    *file = (ScopeFile){.path = *path};
    *path = NULL;
    status = scope_copy(w, file->path, strlen(file->path), &file->key);
    if (status != XR_XIR_OK) return status;
    scope_slashes(file->key);
    status = scope_io(xr_hashmap_owned_set(w->index, file->key, (void *)(uintptr_t)(at + 1)));
    *output = at;
    return status;
}
/* A file on the disk under the name that the operating system gives it. */
static XrXirStatus scope_add_disk(ScopeWork *w, const char *path, size_t *output) {
    XrOsIoPolicy policy = xr_compile_io_policy(w->resources);
    char *real = NULL;
    XrXirStatus status = scope_io(xr_file_probe_owned(&policy, path, true));
    if (status == XR_XIR_OK) status = scope_io(xr_realpath_owned(&policy, path, &real));
    if (status == XR_XIR_OK) status = scope_add(w, &real, output);
    xr_compile_resources_free(real);
    return status;
}
static XrXirStatus scope_visit(ScopeWork *w, size_t at) {
    if (w->scope->files[at].visited) return XR_XIR_OK;
    XrXirStatus status = scope_room(w, (void **)&w->pending, w->pending_count, &w->pending_capacity, sizeof(*w->pending));
    if (status != XR_XIR_OK) return status;
    w->scope->files[at].visited = true;
    w->pending[w->pending_count++] = at;
    return XR_XIR_OK;
}
/* The path that the compiler will give a text of the editor. */
static XrXirStatus scope_text_path(ScopeWork *w, const XlspSourceDocument *document, char **output) {
    char *path = NULL;
    XrSourceAuthority *authority = NULL;
    XrXirStatus status = xlsp_source_uri_path(w->resources, document->uri, document->uri_length, &path);
    if (status != XR_XIR_OK) return status;
    XrSourceEntryInput input = {XR_SOURCE_ENTRY_TEXT, path, document->text, document->length};
    XrTomlParseLimits limits = xr_source_compile_default_manifest_limits();
    XrManifestStatus opened = xr_source_authority_open_input(w->options->context, &input, NULL, &limits, &authority, NULL);
    status = opened == XR_MANIFEST_OK ? XR_XIR_OK : opened == XR_MANIFEST_OUT_OF_MEMORY ? XR_XIR_OUT_OF_MEMORY :
        opened == XR_MANIFEST_MEMORY_LIMIT ? XR_XIR_MEMORY_LIMIT : XR_XIR_IO;
    if (status == XR_XIR_OK) {
        const char *real = xr_source_authority_source_path(authority);
        status = scope_copy(w, real, strlen(real), output);
    }
    xr_source_authority_close(authority);
    xr_compile_resources_free(path);
    return status;
}
static XrXirStatus scope_open_document(ScopeWork *w, const XlspSourceDocument *document, size_t *output) {
    char *path = NULL;
    XrXirStatus status = scope_text_path(w, document, &path);
    if (status == XR_XIR_OK) status = scope_add(w, &path, output);
    xr_compile_resources_free(path);
    if (status != XR_XIR_OK) return status;
    ScopeFile *file = &w->scope->files[*output];
    if (file->known) return XR_XIR_OK; // Two URIs of one file
    file->known = true;
    file->version = document->version;
    status = scope_copy(w, document->uri, document->uri_length, &file->uri);
    if (status != XR_XIR_OK) return status;
    return xlsp_source_buffer_new(w->resources, document->text, document->length, 0, &file->buffer);
}
/* A file by its URI, open or not. */
static XrXirStatus scope_target(ScopeWork *w, const char *uri, size_t length, size_t *output) {
    for (size_t i = 0; i < w->scope->file_count; ++i) {
        const ScopeFile *file = &w->scope->files[i];
        if (!file->uri || strlen(file->uri) != length || memcmp(file->uri, uri, length)) continue;
        *output = i;
        return XR_XIR_OK;
    }
    char *path = NULL;
    XrXirStatus status = xlsp_source_uri_path(w->resources, uri, length, &path);
    if (status == XR_XIR_OK) status = scope_add_disk(w, path, output);
    xr_compile_resources_free(path);
    return status;
}
/* An open text that belongs to no usable project leaves the others usable. */
static XrXirStatus scope_open_documents(ScopeWork *w) {
    const XlspSourceScopeOptions *options = w->options;
    size_t asked = SIZE_MAX;
    for (size_t i = 0; i < options->count; ++i) {
        const XlspSourceDocument *document = &options->documents[i];
        const bool here = document->uri_length == options->uri_length && !memcmp(document->uri, options->uri, options->uri_length);
        size_t at = SIZE_MAX;
        XrXirStatus status = scope_open_document(w, document, &at);
        if (status != XR_XIR_OK && (here || scope_ends(status))) return status;
        if (here) asked = at;
    }
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_calloc(w->resources, options->home_count + 1, sizeof(*w->targets), (void **)&w->targets));
    if (status == XR_XIR_OK && asked == SIZE_MAX) status = scope_target(w, options->uri, options->uri_length, &asked);
    if (status != XR_XIR_OK) return status;
    w->targets[w->target_count++] = asked;
    for (size_t i = 0; i < options->home_count; ++i) {
        status = scope_target(w, options->homes[i], strlen(options->homes[i]), &asked);
        if (status != XR_XIR_OK) return status;
        w->targets[w->target_count++] = asked;
    }
    return XR_XIR_OK;
}

// ---------------------------------------------------------------------------
// Files that could start a program
// ---------------------------------------------------------------------------

static bool scope_ignore(const char *name, bool directory, void *context) {
    ScopeWork *w = context;
    bool ignored = directory && !w->whole_project;
    if (!ignored && w->ignore_status == XR_XIR_OK)
        w->ignore_status = xlsp_source_ignore(w->resources, w->options->configuration, name, directory, &ignored);
    return ignored || w->ignore_status != XR_XIR_OK;
}
static bool scope_inside(const char *path, const char *folder) {
    size_t length = strlen(folder);
    while (length && (folder[length - 1] == '/' || folder[length - 1] == '\\')) --length;
    for (size_t i = 0; i < length; ++i)
        if (path[i] != folder[i] && !((path[i] == '/' || path[i] == '\\') && (folder[i] == '/' || folder[i] == '\\')))
            return false;
    return path[length] == '/' || path[length] == '\\' || !path[length];
}
/* A text that was never saved can start a program like a file of its directory. */
static XrXirStatus scope_texts(ScopeWork *w, const char *directory) {
    XrXirStatus status = XR_XIR_OK;
    for (size_t i = 0; i < w->scope->file_count && status == XR_XIR_OK; ++i) {
        ScopeFile *file = &w->scope->files[i];
        if (!file->known || !scope_inside(file->path, directory)) continue;
        const char *rest = file->path + strlen(directory);
        while (*rest == '/' || *rest == '\\') ++rest;
        if (!w->whole_project && strpbrk(rest, "/\\")) continue;
        file->starts = true;
        status = scope_visit(w, i);
    }
    return status;
}
static XrXirStatus scope_scan(ScopeWork *w, const char *directory) {
    XlspIndexPaths paths = {0};
    XlspIndexScanOptions scan = {w->resources, &directory, 1, scope_ignore, w};
    XrXirStatus status = scope_texts(w, directory);
    if (status == XR_XIR_OK) status = xlsp_index_scan(&scan, &paths);
    if (status == XR_XIR_OK) status = w->ignore_status;
    for (size_t i = 0; i < paths.count && status == XR_XIR_OK; ++i) {
        size_t at = SIZE_MAX;
        status = scope_add_disk(w, paths.values[i], &at);
        if (status == XR_XIR_OK) {
            w->scope->files[at].starts = true;
            status = scope_visit(w, at);
        } else if (!scope_ends(status)) status = XR_XIR_OK;
    }
    xlsp_index_paths_free(&paths);
    return status;
}
/* Whether one of the workspace folders has this directory and its parent. */
static XrXirStatus scope_climbs(ScopeWork *w, const char *parent, bool *output) {
    XrOsIoPolicy policy = xr_compile_io_policy(w->resources);
    *output = false;
    for (size_t i = 0; i < w->options->folder_count && !*output; ++i) {
        char *folder = NULL;
        XrXirStatus status = scope_io(xr_realpath_owned(&policy, w->options->folders[i], &folder));
        if (status == XR_XIR_OK) *output = scope_inside(parent, folder);
        xr_compile_resources_free(folder);
        if (scope_ends(status)) return status;
    }
    return XR_XIR_OK;
}
/* The whole project of the file, if it has one that was not searched before. */
static XrXirStatus scope_search_project(ScopeWork *w, const char *directory) {
    XrOsIoPolicy policy = xr_compile_io_policy(w->resources);
    char *project = NULL;
    const XrOsIoStatus found = xr_source_find_project_root(&policy, directory, &project);
    w->whole_project = found == XR_OS_IO_OK;
    if (!w->whole_project) return found == XR_OS_IO_NOT_FOUND ? XR_XIR_OK : scope_io(found);
    const bool searched = w->project && !strcmp(w->project, project);
    xr_compile_resources_free(w->project);
    w->project = project;
    return searched ? XR_XIR_OK : scope_scan(w, project);
}
static XrXirStatus scope_search(ScopeWork *w, size_t target) {
    XrOsIoPolicy policy = xr_compile_io_policy(w->resources);
    char *directory = NULL;
    XrXirStatus status = scope_io(xr_path_dirname_owned(&policy, w->scope->files[target].path, &directory));
    if (status == XR_XIR_OK) status = scope_search_project(w, directory);
    for (bool climbs = !w->whole_project; climbs && status == XR_XIR_OK;) {
        char *parent = NULL;
        status = scope_scan(w, directory);
        /* A text that was never saved can be in a directory that is not there. */
        if (status != XR_XIR_OK && !scope_ends(status)) status = XR_XIR_OK;
        if (status == XR_XIR_OK) status = scope_io(xr_path_dirname_owned(&policy, directory, &parent));
        climbs = status == XR_XIR_OK && strcmp(parent, directory);
        if (climbs) status = scope_climbs(w, parent, &climbs);
        xr_compile_resources_free(directory);
        directory = parent;
    }
    xr_compile_resources_free(directory);
    return status;
}

// ---------------------------------------------------------------------------
// Imports
// ---------------------------------------------------------------------------

/* Joins an import to the directory of its file and removes "." and "..".
 * Returns NULL in the output for a path above the root. */
static XrXirStatus scope_join(ScopeWork *w, const char *importer, const char *specifier, const char *suffix, char **output) {
    size_t base = strlen(importer), length = strlen(specifier);
    while (base && importer[base - 1] != '/' && importer[base - 1] != '\\') --base;
    if (!base) return XR_XIR_OK;
    size_t used = base - 1;
    char *path = NULL;
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_alloc(w->resources, base + length + strlen(suffix) + 2, (void **)&path));
    if (status != XR_XIR_OK) return status;
    memcpy(path, importer, used);
    for (size_t start = 0, end; start < length; start = end + 1) {
        for (end = start; end < length && specifier[end] != '/' && specifier[end] != '\\';) ++end;
        size_t size = end - start;
        if (!size || (size == 1 && specifier[start] == '.')) continue;
        if (size == 2 && specifier[start] == '.' && specifier[start + 1] == '.') {
            while (used && path[used - 1] != '/' && path[used - 1] != '\\') --used;
            if (!used) {
                xr_compile_resources_free(path);
                return XR_XIR_OK;
            }
            --used;
            continue;
        }
        path[used++] = '/';
        memcpy(path + used, specifier + start, size);
        used += size;
    }
    memcpy(path + used, suffix, strlen(suffix) + 1);
    *output = path;
    return XR_XIR_OK;
}
/* The two places of a module, in the order of the compiler. */
static XrXirStatus scope_follow(ScopeWork *w, size_t from, const char *specifier) {
    static const char *const suffixes[] = {".xr", "/index.xr"};
    size_t to = SIZE_MAX;
    XrXirStatus status = XR_XIR_OK;
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(*suffixes) && to == SIZE_MAX && status == XR_XIR_OK; ++i) {
        char *path = NULL;
        status = scope_join(w, w->scope->files[from].path, specifier, suffixes[i], &path);
        if (status == XR_XIR_OK && path) status = scope_find(w, path, &to);
        if (status == XR_XIR_OK && path && to == SIZE_MAX) status = scope_add_disk(w, path, &to);
        xr_compile_resources_free(path);
        if (status != XR_XIR_OK && !scope_ends(status)) status = XR_XIR_OK;
    }
    if (status != XR_XIR_OK || to == SIZE_MAX) return status;
    status = scope_room(w, (void **)&w->edges, w->edge_count, &w->edge_capacity, sizeof(*w->edges));
    if (status != XR_XIR_OK) return status;
    w->edges[w->edge_count++] = (ScopeEdge){from, to};
    return scope_visit(w, to);
}
static XrXirStatus scope_read(ScopeWork *w, ScopeFile *file) {
    if (file->buffer) return XR_XIR_OK;
    XrOsIoPolicy policy = xr_compile_io_policy(w->resources);
    uint8_t *bytes = NULL;
    size_t length = 0;
    XrXirStatus status = scope_io(xr_os_io_read_regular_file(&policy, file->path, w->options->maximum_file_bytes, &bytes, &length));
    if (status == XR_XIR_OK) status = xlsp_source_buffer_new(w->resources, (const char *)bytes, length, 0, &file->buffer);
    xr_compile_resources_free(bytes);
    return status;
}
static bool scope_relative(const char *specifier) {
    return !strncmp(specifier, "./", 2) || !strncmp(specifier, "../", 3);
}
static XrXirStatus scope_imports(ScopeWork *w, size_t at) {
    ScopeFile *file = &w->scope->files[at];
    XrXirStatus status = scope_read(w, file);
    if (status != XR_XIR_OK) return status;
    /* Most scripts import no file, and a search is cheaper than a parse. */
    const char *text = xlsp_source_buffer_text(file->buffer);
    if (!strstr(text, "./")) return XR_XIR_OK;
    static const char uri[] = "file:///import.xr"; // Only the specifiers matter here
    XlspSourceDocument document = {uri, text, sizeof(uri) - 1, xlsp_source_buffer_length(file->buffer), 0};
    XlspSourceImports *imports = NULL;
    size_t count = 0;
    status = xlsp_source_imports_build(w->resources, &document, &imports);
    const XlspSourceImport *items = xlsp_source_imports_items(imports, &count);
    for (size_t i = 0; i < count && status == XR_XIR_OK; ++i)
        if (items[i].quoted && scope_relative(items[i].specifier)) status = scope_follow(w, at, items[i].specifier);
    xlsp_source_imports_free(imports);
    return status;
}
static XrXirStatus scope_graph(ScopeWork *w) {
    XrXirStatus status = XR_XIR_OK;
    for (size_t i = 0; i < w->target_count && status == XR_XIR_OK; ++i) status = scope_visit(w, w->targets[i]);
    while (w->pending_count && status == XR_XIR_OK) {
        size_t at = w->pending[--w->pending_count];
        if (w->options->control) status = xir_compile_resource_status(xr_compile_request_control_poll(w->options->control));
        if (status != XR_XIR_OK) break;
        status = scope_imports(w, at);
        if (!scope_ends(status) && !(at == w->targets[0] && !w->scope->files[at].buffer)) status = XR_XIR_OK;
    }
    return status;
}

// ---------------------------------------------------------------------------
// Programs
// ---------------------------------------------------------------------------

static void scope_mark_leading(ScopeWork *w) {
    ScopeFile *files = w->scope->files;
    for (size_t i = 0; i < w->target_count; ++i) files[w->targets[i]].leads = true;
    for (size_t i = 0; w->options->everything && i < w->scope->file_count; ++i) files[i].leads |= files[i].starts;
    for (bool more = true; more;) {
        more = false;
        for (size_t i = 0; i < w->edge_count; ++i) {
            ScopeEdge edge = w->edges[i];
            if (!files[edge.to].leads || files[edge.from].leads) continue;
            files[edge.from].leads = more = true;
        }
    }
}
/* One more program, with everything that it imports. */
static void scope_start(ScopeWork *w, size_t at) {
    ScopeFile *files = w->scope->files;
    files[at].starts = files[at].needed = true;
    for (bool more = true; more;) {
        more = false;
        for (size_t i = 0; i < w->edge_count; ++i) {
            ScopeEdge edge = w->edges[i];
            if (!files[edge.from].needed || files[edge.to].needed) continue;
            files[edge.to].needed = more = true;
        }
    }
}
static void scope_mark(ScopeWork *w) {
    ScopeFile *files = w->scope->files;
    scope_mark_leading(w);
    for (size_t i = 0; i < w->edge_count; ++i)
        if (files[w->edges[i].from].leads) files[w->edges[i].to].imported = true;
    for (size_t i = 0; i < w->scope->file_count; ++i) {
        const bool starts = files[i].starts && files[i].leads && !files[i].imported;
        files[i].starts = false;
        if (starts) scope_start(w, i);
    }
    for (size_t i = 0; i < w->target_count; ++i) if (!files[w->targets[i]].needed) scope_start(w, w->targets[i]);
}
static XrXirStatus scope_publish(ScopeWork *w) {
    XlspSourceScope *scope = w->scope;
    size_t count = scope->file_count;
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_calloc(w->resources, count, sizeof(*scope->documents), (void **)&scope->documents));
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(xr_compile_resources_calloc(w->resources, count, sizeof(bool), (void **)&scope->known));
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(
            xr_compile_resources_calloc(w->resources, count, sizeof(size_t), (void **)&scope->programs));
    for (size_t i = 0; i < count && status == XR_XIR_OK; ++i) {
        ScopeFile *file = &scope->files[i];
        if (!file->needed || !file->buffer) continue;
        if (!file->uri) status = xlsp_index_file_uri(w->resources, file->path, &file->uri);
        if (status != XR_XIR_OK) break;
        size_t at = scope->document_count++;
        scope->documents[at] = (XlspSourceDocument){file->uri, xlsp_source_buffer_text(file->buffer), strlen(file->uri),
            xlsp_source_buffer_length(file->buffer), file->version};
        scope->known[at] = file->known;
        if (file->starts) scope->programs[scope->program_count++] = at;
        if (i == w->targets[0]) scope->entry = at;
    }
    return status;
}
XR_FUNC void xlsp_source_scope_free(XlspSourceScope *scope) {
    if (!scope) return;
    for (size_t i = 0; i < scope->file_count; ++i) {
        xr_compile_resources_free(scope->files[i].path);
        xr_compile_resources_free(scope->files[i].key);
        xr_compile_resources_free(scope->files[i].uri);
        xlsp_source_buffer_free(scope->files[i].buffer);
    }
    xr_compile_resources_free(scope->files);
    xr_compile_resources_free(scope->documents);
    xr_compile_resources_free(scope->known);
    xr_compile_resources_free(scope->programs);
    xr_compile_resources_free(scope);
}
XR_FUNC XlspSourceCorpus xlsp_source_scope_corpus(const XlspSourceScope *scope) {
    XR_DCHECK(scope && scope->program_count && scope->entry < scope->document_count, "a scope has a program with its file");
    return (XlspSourceCorpus){scope->documents, scope->known, scope->document_count, scope->programs, scope->program_count,
        scope->entry, NULL};
}
XR_FUNC XrXirStatus xlsp_source_scope_capture(const XlspSourceScopeOptions *options, XlspSourceScope **output) {
    if (!options || !options->context || !options->context->resources || !options->uri || !options->configuration ||
        !options->maximum_file_bytes || (!options->documents && options->count) ||
        (!options->folders && options->folder_count) || (!options->homes && options->home_count) || !output || *output) return XR_XIR_BAD_STRUCTURE;
    ScopeWork w = {.options = options, .resources = options->context->resources};
    XrOsIoPolicy policy = xr_compile_io_policy(w.resources);
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_calloc(w.resources, 1, sizeof(*w.scope), (void **)&w.scope));
    if (status == XR_XIR_OK) status = scope_io(xr_hashmap_owned_new(&policy, &w.index));
    if (status == XR_XIR_OK) status = scope_open_documents(&w);
    for (size_t i = 0; i < w.target_count && status == XR_XIR_OK; ++i) status = scope_search(&w, w.targets[i]);
    if (status == XR_XIR_OK) status = scope_graph(&w);
    if (status == XR_XIR_OK) {
        scope_mark(&w);
        status = scope_publish(&w);
    }
    xr_hashmap_owned_free(w.index);
    xr_compile_resources_free(w.targets);
    xr_compile_resources_free(w.project);
    xr_compile_resources_free(w.edges);
    xr_compile_resources_free(w.pending);
    if (status == XR_XIR_OK) *output = w.scope;
    else xlsp_source_scope_free(w.scope);
    return status;
}
