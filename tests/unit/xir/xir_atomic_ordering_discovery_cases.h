/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_atomic_ordering_discovery_cases.h - Discovery through declaration and aggregate type slots
 */
#ifndef XIR_ATOMIC_ORDERING_DISCOVERY_CASES_H
#define XIR_ATOMIC_ORDERING_DISCOVERY_CASES_H
#include "types/xty_declarations.h"
#include "shared/xnative_declaration.h"
static void atomic_ordering_dependencies(void) {
    char foreign[XR_TEST_PATH_MAX];CHECK(snprintf(foreign,sizeof(foreign),"%s/foreign.xr",directory_path)>0);
    FILE *f=fopen(foreign,"wb");CHECK(f);CHECK(fputs("export fn normal()->i64{return 1}\n",f)>=0 && fclose(f)==0);
    write_source("import \"./foreign\" as lib\nconst order=Ordering.SeqCst\nconst n=lib.normal()\n");
    LibraryCompileOwner owner={0};CHECK(library_compile_owner_new(&owner,&library_compile_limits)==XR_XIR_OK);
    XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(owner.context.resources,&session)==XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,directory_path};
    XrXirSourceRequest request={session,root_path,&authority,&owner.context,XR_ATOMIC_STDLIB,NULL,XR_XIR_PROGRAM,NULL, XR_XIR_HOST_TARGET};
    XrXirSourceResult source={0};CHECK(xr_xir_compile_source_check(&request,&source,NULL,NULL)==XR_XIR_OK);
    xr_compile_session_free(session);
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(source.snapshot);
    const XrXirModule *module=xr_xir_compile_artifact_module(source.checked);CHECK(view&&module&&module->declarations);
    /* The query snapshot also owns declarations for native prelude methods.
     * Only the two scripts and governed Ordering source participate in the Checked dependency graph. */
    const char *const checked[] = {
        "module-id-v1:kind=6:script:namespace=0::path=7:main.xr",
        "module-id-v1:kind=6:script:namespace=0::path=10:foreign.xr",
        "stdlib-module-v1:module=7:prelude:path=27:prelude/builtin_symbols.def"
    };
    CHECK(module->declarations->module_count == 3);
    uint32_t id[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
    for (uint32_t n = 0; n < 3; ++n) {
        const XrXirSourceModule *row = &module->declarations->modules[n];
        for (uint32_t k = 0; k < 3; ++k) {
            if (row->name_length != strlen(checked[k]) || memcmp(row->name, checked[k], row->name_length)) continue;
            CHECK(id[k] == UINT32_MAX);
            id[k] = n;
        }
    }
    CHECK(id[0] == module->declarations->root_module && id[1] != UINT32_MAX && id[2] != UINT32_MAX);
    unsigned seen = 0;
    const char prefix[] = "xray-native:prelude/";
    for (uint32_t n = 0; n < view->module_count; ++n) {
        const XrXirSourceQueryModule *row = &view->modules[n];
        CHECK(row->identity);
        for (uint32_t p = 0; p < n; ++p) CHECK(strcmp(row->identity, view->modules[p].identity));
        uint32_t k = 0;
        while (k < 3 && strcmp(row->identity, checked[k])) ++k;
        if (k < 3) {
            seen |= 1u << k;
            continue;
        }
        CHECK(!strncmp(row->identity, prefix, sizeof(prefix) - 1));
        const XrNativeTypeDeclaration *native = xr_native_declaration_by_name(row->identity + sizeof(prefix) - 1);
        CHECK(native && !strcmp(row->identity, native->identity));
        CHECK(row->path && !strcmp(row->path, native->source_path));
        CHECK(!memcmp(&row->fingerprint, &native->source_fingerprint, sizeof(row->fingerprint)));
    }
    CHECK(seen == 7u);
    const XrXirSourceModule *root = &module->declarations->modules[id[0]];
    CHECK(root->dependency_count == 2);
    CHECK((root->dependencies[0] == id[1] && root->dependencies[1] == id[2]) ||
          (root->dependencies[0] == id[2] && root->dependencies[1] == id[1]));
    CHECK(module->declarations->modules[id[1]].dependency_count == 0);
    CHECK(module->declarations->modules[id[2]].dependency_count == 0);
    atomic_source_query(view,AS_ORDERING);
    xr_xir_compile_source_result_free(&source);library_compile_owner_drop(&owner);CHECK(remove(foreign)==0);
}
static void atomic_ordering_discovery_controls(void) {
    AtomicSourceCase cases[]={
        {"struct literal only","struct Box<T> {}\nconst x=Box<Ordering>{}\n",XR_XIR_OK,AS_ORDERING},
        {"unused generic constraint only","interface Witness<A> {}\nfn unused<T:Witness<Ordering>>() {}\n",XR_XIR_OK,AS_ORDERING},
        {"implements only","interface Witness<A> {}\nstruct S implements Witness<Ordering> {}\n",XR_XIR_OK,AS_ORDERING},
        {"extends only","interface Witness<A> {}\ninterface Child extends Witness<Ordering> {}\n",XR_XIR_OK,AS_ORDERING},
        {"nested return","fn unused()->Array<Ordering?> {return []}\n",XR_XIR_OK,AS_ORDERING},
        {"generic constraint not authorization","interface Witness<A> {}\nfn unused<T:Witness<Ordering>>(a:Atomic<T>) {}\n",XR_XIR_BAD_TYPE,0}
    };
    for(unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i){
        write_source(cases[i].source);LibraryCompileOwner owner={0};CHECK(library_compile_owner_new(&owner,&library_compile_limits)==XR_XIR_OK);
        CHECK(atomic_source_control(&owner.context,&cases[i])==cases[i].expected);library_compile_owner_drop(&owner);
    }
    atomic_ordering_dependencies();fprintf(stderr,"Ordering discovery: five legal pipelines, one definition rejection, unrelated module dependency0/physical0\n");
}
#endif
