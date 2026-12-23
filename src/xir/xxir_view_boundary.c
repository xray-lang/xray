/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_view_boundary.c - Views that cross a function boundary
 *
 * KEY CONCEPT:
 *   Every returned view must come from one input, and only a view of plain
 *   elements may enter or leave a function.
 */
#include "../types/xty_data_union.h"
#include "xxir_view_types_internal.h"
#include "xxir_view_access_internal.h"
#include "xxir_construction_internal.h"
#include "xxir_native_callable.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_receive_control.h"
#include "../types/xty_view_internal.h"

#include "xxir_view_origins.inc.c"
#include "xxir_view_liveness_internal.h"
#include "xxir_view_roots.inc.c"
#include "xxir_buffer_scoped_boundary.inc.c"

static bool view_boundary_supported(const XrXirTypes *types,const uint8_t *flags,XrXirType type) {
    if (!view_flags_at(types,flags,type)) return true;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if (node && node->kind==XR_XIR_TYPE_NULLABLE && view_pointer(types,node->element))
        node=xr_xir_type_node(types,node->element);
    if (node && node->kind==XR_XIR_TYPE_SLICE)
        return xr_xir_array_window_element(node->element);
    return node && (node->kind==XR_XIR_TYPE_PTR || node->kind==XR_XIR_TYPE_MUT_PTR) && node->element==XR_XIR_U8;
}
XR_FUNC XrXirStatus xir_compile_view_module_boundary_input(const XrXirCompileContext *context,
    XirEffectInput input,XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    if(!input.construction)return XR_XIR_BAD_STRUCTURE;
    if (!xir_compile_context_valid(context) || !module) return XR_XIR_BAD_STRUCTURE;
    uint8_t *flags=NULL;
    XrXirStatus status=xir_compile_view_static_flags_new(context,module->types,&flags);
    if (status!=XR_XIR_OK || !flags) return status;
    status=view_origins_verify(context,module,input.construction,flags,diagnostic,input.control);
    if (status==XR_XIR_OK) status=view_roots_check(context,input,flags,NULL,NULL,diagnostic,NULL);
    for (uint32_t f=0;f<module->function_count && status==XR_XIR_OK;++f) {
        const XrXirFunction *body=&module->functions[f];
        const XrXirFunctionIdentity *identity=&module->declarations->functions[f];
        bool callback=false;
        status=xir_compile_buffer_scoped_callback(context,input,f,&callback);
        if(status!=XR_XIR_OK)break;
        bool begin=identity->native_callable==XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN;
        if(begin){status=xir_native_callable_verify(module,f);if(status!=XR_XIR_OK)break;}
        if (!view_boundary_supported(module->types,flags,body->result)&&!begin) {
            status=XR_XIR_BAD_TYPE;
            if (diagnostic) *diagnostic=(XrXirDiagnostic){status,f,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_VIEW_BOUNDARY,0};
            break;
        }
        for (uint32_t p=0;p<body->parameter_count && status==XR_XIR_OK;++p) {
            const XrXirTypeNode *type=xr_xir_type_node(module->types,body->parameters[p]);
            bool mutable_window_parameter=type && type->kind==XR_XIR_TYPE_MUT_SLICE &&
                xr_xir_unsigned_window_element(type->element) &&
                body->block_count && !identity->native_callable && !identity->capture_owner && !identity->capture_count &&
                !(identity->promises&(XR_XIR_FUNCTION_GENERATOR|XR_XIR_FUNCTION_REST|XR_XIR_FUNCTION_PACKAGE_C));
            if (!view_boundary_supported(module->types,flags,body->parameters[p])&&
                !mutable_window_parameter &&
                !(callback&&p+1u==body->parameter_count)) {
                status=XR_XIR_BAD_TYPE;
                if(diagnostic)*diagnostic=(XrXirDiagnostic){status,f,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_VIEW_BOUNDARY,0};
            }
        }
        for (uint32_t i=0;i<body->instruction_count && status==XR_XIR_OK;++i) {
            const XrXirInstruction *op=body->instructions+i;
            if(xr_xir_op_references_function(op->op) && op->immediate>=0 &&
                (uint64_t)op->immediate<module->function_count &&
                module->declarations->functions[op->immediate].native_callable==XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN) {
                bool scoped=false;
                status=xir_compile_buffer_scoped_site(context,input,f,i,&scoped);
                if(status==XR_XIR_OK&&!scoped)status=XR_XIR_BAD_TYPE;
                if(status!=XR_XIR_OK)break;
            }
            if (!view_boundary_supported(module->types,flags,body->instructions[i].type)) {
                const XrXirTypeNode *temporary=xr_xir_type_node(module->types,body->instructions[i].type);
                bool local=temporary && temporary->kind==XR_XIR_TYPE_MUT_SLICE &&
                    xr_xir_array_window_element(temporary->element);
                if (!local) {
                    status=XR_XIR_BAD_TYPE;
                    if (diagnostic) *diagnostic=(XrXirDiagnostic){status,f,UINT32_MAX,i,XR_XIR_DIAGNOSTIC_VIEW_BOUNDARY,0};
                }
            }
        }
    }
    xr_compile_resources_free(flags);

    return status;
}
