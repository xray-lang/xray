/* Actual command parsing and the production formatter command. */
#include "app/cli/xcli.h"
#include "base/xwindows_utf8.h"

#if FMT_INJECTED
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"fmt fault invariant %d\n",__LINE__);exit(90);}}while(0)
#define xr_compile_resources_new fmt_real_new
#define xr_compile_resources_release fmt_real_release
#include "../build_source_owner/publication_faults.inc.h"
#undef xr_compile_resources_new
#undef xr_compile_resources_release
static XrCompileResourceStats recorded;
static unsigned memory_owners;
XR_FUNC XrCompileResourceStatus xr_compile_resources_new(const XrCompileResourceLimits *limits,XrCompileResources **out) {
    CHECK(limits->memory_mode==XR_COMPILE_MEMORY_ORDINARY && limits->memory_limit==0);
    ++memory_owners; XrCompileResourceLimits bound=*limits;bound.profile_allocations=true;const char *value;
    if((value=getenv("XR_FMT_TEST_HELD"))){bound.memory_mode=XR_COMPILE_MEMORY_FINITE;bound.memory_limit=strtoull(value,NULL,10);}
    return fmt_real_new(&bound,out);
}
XR_FUNC void xr_compile_resources_release(XrCompileResources *owner) {
    if(owner && owner->stats.peak_bytes>=recorded.peak_bytes)recorded=owner->stats;
    fmt_real_release(owner);
}
extern bool fmt_dir_open_failure,fmt_dir_next_failure;
static DWORD winapi_control(void) {
    DWORD cold=0,volume=0,random=0,again=0,last=0;CHECK(GetProcessHandleCount(GetCurrentProcess(),&cold));
    HANDLE dir=CreateFileW(L".",FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,
        OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,NULL);CHECK(dir!=INVALID_HANDLE_VALUE);
    wchar_t filesystem[16];CHECK(GetVolumeInformationByHandleW(dir,NULL,0,NULL,NULL,NULL,filesystem,16));CHECK(CloseHandle(dir));
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&volume));
    UCHAR nonce[16];CHECK(BCryptGenRandom(NULL,nonce,sizeof(nonce),BCRYPT_USE_SYSTEM_PREFERRED_RNG)>=0);
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&random));
    CHECK(BCryptGenRandom(NULL,nonce,sizeof(nonce),BCRYPT_USE_SYSTEM_PREFERRED_RNG)>=0);
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&again));
    CHECK(BCryptGenRandom(NULL,nonce,sizeof(nonce),BCRYPT_USE_SYSTEM_PREFERRED_RNG)>=0);
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&last));CHECK(again==last);
    fprintf(stderr,"raw WinAPI controls cold=%lu volume-closed=%lu BCrypt=%lu repeated=%lu/%lu\n",cold,volume,random,again,last);
    return last;
}

static void inject(void){
    const char *value;
    if((value=getenv("XR_FMT_TEST_ALLOC")))fail_allocation=(size_t)strtoull(value,NULL,10);
    if((value=getenv("XR_FMT_TEST_IO")))fail_io=(size_t)strtoull(value,NULL,10);
    if((value=getenv("XR_FMT_TEST_REFUSALS")))rename_refusals=(size_t)strtoull(value,NULL,10);
    if((value=getenv("XR_FMT_TEST_OS_ERROR")))injected_error=(DWORD)strtoul(value,NULL,10);
    if((value=getenv("XR_FMT_TEST_MODE"))){
        if(!strcmp(value,"published-close"))permanent_close=true;
        else if(!strcmp(value,"unpublished-close")){force_flush_failure=true;fail_disposition=true;}
        else if(!strcmp(value,"transient-close"))fail_close=0;
        else if(!strcmp(value,"dir-open"))fmt_dir_open_failure=true;
        else if(!strcmp(value,"dir-next"))fmt_dir_next_failure=true;
    }
}
#endif
XR_FUNC int cmd_fmt(const XrCliInvocation *inv);
int wmain(int argc,wchar_t **wide) {
#if FMT_INJECTED
    DWORD before_handles=winapi_control(),after_handles=0;
    inject();
#endif
    XrWinPathStatus status;
    char **argv=xr_win_utf16_arguments(argc,wide,&status);
    if(!argv)return 4;
    XrCliContext context={.program="xray"};
    XrCliInvocation invocation;
    int result=(int)xr_cli_parse_command(xr_cli_find_command("fmt"),argc-1,argv+1,&context,&invocation);
    if(!result){result=cmd_fmt(&invocation);xr_cli_invocation_free(&invocation);}
    xr_win_utf8_arguments_free(argc,argv);
#if FMT_INJECTED
    CHECK(!live_allocations);
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&after_handles) && after_handles==before_handles);
    fprintf(stderr,"FMT_HANDLES before=%lu after=%lu\n",before_handles,after_handles);
    fprintf(stderr,"FMT_STATS allocations=%zu io=%zu allocated=%llu peak=%llu owners=%u live=%zu\n",
        allocation_attempts,io_attempts,(unsigned long long)recorded.allocated_bytes,
        (unsigned long long)recorded.peak_bytes,memory_owners,live_allocations);
#endif
    return result;
}
