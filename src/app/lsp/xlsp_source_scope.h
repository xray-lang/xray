/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_scope.h - The programs that contain one file
 *
 * KEY CONCEPT:
 *   Who uses a file follows from the imports of the files around it. Files that
 *   do not lead to it are read but never compiled, so a folder with thousands
 *   of scripts costs a question about one of them little.
 */
#ifndef XLSP_SOURCE_SCOPE_H
#define XLSP_SOURCE_SCOPE_H
#include "xlsp_ignore.h"
#include "xlsp_source_query.h"
#include "../../base/xcompile_request.h"

typedef struct XlspSourceScope XlspSourceScope;
typedef struct XlspSourceScopeOptions {
    const XrXirCompileContext *context;
    const XlspSourceDocument *documents; // Open in the editor; they replace their files
    size_t count;
    const char *uri;                     // The file in question, open or not
    size_t uri_length;
    /* A name in that file can be declared elsewhere, and then all users of the
     * declaring files matter as well; of one in the library, every program. */
    const char *const *homes;
    size_t home_count;
    bool everything;
    const char *const *folders;          // Workspace folders as absolute paths
    size_t folder_count, maximum_file_bytes;
    const XlspConfig *configuration;     // Says which files are ignored
    XrCompileRequestControl *control;    // Optional
} XlspSourceScopeOptions;
/* A file of a project can be used by every file of that project. Any other file
 * can only be used from its own directory and from those above it, because a
 * script reaches no file outside of its directory; the search ends at the
 * workspace folder. Of the files that lead to the file in question or to one of
 * the homes, those that nothing else imports start the programs. Such a file
 * itself starts one when it has no user or when the imports form a cycle.
 *
 * The result owns all texts, also those that the programs import by a path.
 * Modules of the library and of packages are not among them. A file that cannot
 * be read or parsed counts as one without imports. */
XR_FUNC XrXirStatus xlsp_source_scope_capture(const XlspSourceScopeOptions *,XlspSourceScope **);
XR_FUNC void xlsp_source_scope_free(XlspSourceScope *);
XR_FUNC XlspSourceCorpus xlsp_source_scope_corpus(const XlspSourceScope *);
#endif // XLSP_SOURCE_SCOPE_H
