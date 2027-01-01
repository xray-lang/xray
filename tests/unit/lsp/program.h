/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * program.h - A workspace with the program that starts at the first document
 */
#ifndef LSP_TEST_PROGRAM_H
#define LSP_TEST_PROGRAM_H
#include "app/lsp/xlsp_source_workspace.h"
static inline XrXirStatus program_build(const XrXirCompileContext *context, const XlspSourceDocument *documents,
    size_t count, XrCompileRequestControl *control, XlspSourceWorkspace **workspace, XlspWorkspaceStage *stage) {
    static const size_t entry = 0;
    const XlspSourceCorpus corpus = {.documents = documents, .count = count, .programs = &entry, .program_count = 1};
    return xlsp_source_workspace_build(context, &corpus, workspace, stage, NULL, control);
}
#endif // LSP_TEST_PROGRAM_H
