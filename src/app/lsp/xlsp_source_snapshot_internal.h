/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef XLSP_SOURCE_SNAPSHOT_INTERNAL_H
#define XLSP_SOURCE_SNAPSHOT_INTERNAL_H
#include "xlsp_source_query.h"
#include "../../module/xmodule_overlay.h"

/* Private to the synchronous workspace build. Each binding is the immutable
 * TEXT overlay opened for this exact document, never a caller-supplied path.
 * Snapshot publication retains neither pointer. */
typedef struct XlspSourceAdmittedDocument {
    const XlspSourceDocument *document;
    const XrModuleOverlayInput *binding;
} XlspSourceAdmittedDocument;
/* Compare Source paths as emitted. No case folding or extra disk lookup. */
static inline bool xlsp_source_path_equal(const char *a,const char *b) {
    if(!a||!b)return false;
    for(;;++a,++b) {
        char ac=*a,bc=*b;
#if defined(XR_OS_WINDOWS)
        if(ac=='\\')ac='/';
        if(bc=='\\')bc='/';
#endif
        if(ac!=bc)return false;
        if(!ac)return true;
    }
}
XR_FUNC XrXirStatus xlsp_source_snapshot_build_admitted(const XrXirSourceRequest *,
    const XlspSourceAdmittedDocument *,size_t,size_t,
    XlspSourceSnapshot **,XrXirSourceDiagnostic *,XrXirSourceFailure *);
#endif
