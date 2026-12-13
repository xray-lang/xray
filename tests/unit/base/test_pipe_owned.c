/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_pipe_owned.c - Owned byte I/O, real child stdio and cancellation recovery
 */
#include "os/os_pipe_owned.h"
#include "os/os_thread.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <limits.h>
#include <time.h>
#define CHECK(c) do{if(!(c)){fprintf(stderr,"owned pipe %d: %s\n",__LINE__,#c);exit(1);}}while(0)

typedef struct PipeCompletionProbe {
    uint64_t caller;
    atomic_uint inline_count, worker_count;
} PipeCompletionProbe;

static void count_completion(void *context) {
    PipeCompletionProbe *probe = context;
    atomic_uint *count = xr_thread_current_id() == probe->caller ? &probe->inline_count : &probe->worker_count;
    atomic_fetch_add_explicit(count, 1, memory_order_release);
}

static void check_completions(PipeCompletionProbe *probe, unsigned inline_count, unsigned worker_count) {
    CHECK(atomic_load_explicit(&probe->inline_count, memory_order_acquire) == inline_count);
    CHECK(atomic_load_explicit(&probe->worker_count, memory_order_acquire) == worker_count);
}

static void wait_worker_completions(PipeCompletionProbe *probe, unsigned count) {
    /* Only observe the C notification. Polling the provider here could hide
     * a missing worker notification behind a ready result. */
    for (unsigned attempt = 0; attempt < 10000; ++attempt) {
        if (atomic_load_explicit(&probe->worker_count, memory_order_acquire) >= count) return;
#if defined(XR_OS_WINDOWS)
        Sleep(1);
#else
        const struct timespec delay = {.tv_nsec=1000000};
        (void)nanosleep(&delay, NULL);
#endif
    }
    CHECK(false);
}

#if defined(XR_OS_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <wchar.h>

static DWORD caller_thread;
static size_t live_blocks;
static bool fail_allocate,misalign_allocate,current=true;
static uint8_t *misaligned_memory;
static size_t fail_size;
static _Atomic(bool) gate_read,partial_write,fail_pipe_close,fail_cancel;
static HANDLE entered,proceed;

static XrOsIoStatus test_allocate(void *context,size_t bytes,void **output){
 CHECK(context&&GetCurrentThreadId()==caller_thread);
 if(fail_allocate||(fail_size&&bytes==fail_size)){fail_allocate=false;fail_size=0;return XR_OS_IO_OUT_OF_MEMORY;}
 void *memory=xr_malloc(bytes+(misalign_allocate?1u:0u));if(!memory)return XR_OS_IO_OUT_OF_MEMORY;
 if(misalign_allocate){misalign_allocate=false;misaligned_memory=memory;memory=misaligned_memory+1;}
 ++live_blocks;*output=memory;return XR_OS_IO_OK;
}
static void test_free(void *context,void *memory){
 CHECK(context&&GetCurrentThreadId()==caller_thread&&memory&&live_blocks);--live_blocks;
 if(misaligned_memory&&memory==misaligned_memory+1){memory=misaligned_memory;misaligned_memory=NULL;}
 xr_free(memory);
}
static bool test_current(void *context){CHECK(context&&GetCurrentThreadId()==caller_thread);return current;}
static BOOL WINAPI test_read(HANDLE handle,LPVOID buffer,DWORD length,LPDWORD count,LPOVERLAPPED overlap){
 if(atomic_exchange_explicit(&gate_read,false,memory_order_acq_rel)){
  CHECK(SetEvent(entered));CHECK(WaitForSingleObject(proceed,30000)==WAIT_OBJECT_0);
 }
 return ReadFile(handle,buffer,length,count,overlap);
}
static BOOL WINAPI test_write(HANDLE handle,LPCVOID buffer,DWORD length,LPDWORD count,LPOVERLAPPED overlap){
 if(atomic_exchange_explicit(&partial_write,false,memory_order_acq_rel))length/=2;
 return WriteFile(handle,buffer,length,count,overlap);
}
static BOOL WINAPI test_close(HANDLE handle){
 if(GetFileType(handle)==FILE_TYPE_PIPE&&atomic_exchange_explicit(&fail_pipe_close,false,memory_order_acq_rel)){
  SetLastError(ERROR_ACCESS_DENIED);return FALSE;
 }
 return CloseHandle(handle);
}
static BOOL WINAPI test_cancel(HANDLE handle){
 if(atomic_exchange_explicit(&fail_cancel,false,memory_order_acq_rel)){SetLastError(ERROR_ACCESS_DENIED);return FALSE;}
 return CancelSynchronousIo(handle);
}
#define ReadFile test_read
#define WriteFile test_write
#define CloseHandle test_close
#define CancelSynchronousIo test_cancel
#include "os/win/pipe_owned_win.c"
#undef ReadFile
#undef WriteFile
#undef CloseHandle
#undef CancelSynchronousIo

static XrOsIoPolicy memory={&live_blocks,test_allocate,test_free};
static XrOsPipeQuery query={&current,test_current};
static void bytes_fill(uint8_t data[53]){for(unsigned n=0;n<53;++n)data[n]=(uint8_t)(n*37u);data[0]=0;data[17]=255;}
static XrOsPipeProgress finish(XrOsPipeOperation *operation){
 ULONGLONG end=GetTickCount64()+30000;XrOsPipeProgress progress={0};
 do{CHECK(xr_os_io_pipe_poll(operation,&progress)==XR_OS_IO_OK);if(progress.terminal)return progress;Sleep(1);}while(GetTickCount64()<end);
 CHECK(false);return progress;
}
static void close_operation(XrOsPipeOperation *operation){
 ULONGLONG end=GetTickCount64()+30000;bool closed=false;
 do{CHECK(xr_os_io_pipe_operation_close(operation,&closed)==XR_OS_IO_OK);if(closed)return;Sleep(1);}while(GetTickCount64()<end);
 CHECK(false);
}
static void open_pipe(XrOsPipeOwner *owner){bool opened=false;CHECK(xr_os_io_pipe_open(&memory,&query,owner,&opened)==XR_OS_IO_OK&&opened);}
static void dispose_pipe(XrOsPipeOwner *owner){bool closed=false;CHECK(xr_os_io_pipe_dispose(owner,&closed)==XR_OS_IO_OK&&closed);}
static void close_end(XrOsPipeOwner *owner,XrOsPipeEnd end){bool closed=false;CHECK(xr_os_io_pipe_close_end(owner,end,&closed)==XR_OS_IO_OK&&closed);}

static void byte_operations(bool partial){
 XrOsPipeOwner owner={0};open_pipe(&owner);uint8_t source[53],expected[53];bytes_fill(source);memcpy(expected,source,sizeof(source));
 PipeCompletionProbe notifications={.caller=xr_thread_current_id()};
 XrOsPipeCompletion completion={&notifications,count_completion};
 XrOsPipeOperation read={0},write={0};
 XrOsPipeRequest reading={.end=XR_OS_PIPE_READ,.length=128,.completion=completion};
 XrOsPipeRequest writing={.end=XR_OS_PIPE_WRITE,.bytes=source,.length=53,.completion=completion};
 CHECK(xr_os_io_pipe_begin(&owner,&reading,&query,&read)==XR_OS_IO_OK);
 check_completions(&notifications,0,0);
 atomic_store_explicit(&partial_write,partial,memory_order_release);
 CHECK(xr_os_io_pipe_begin(&owner,&writing,&query,&write)==XR_OS_IO_OK);memset(source,0,sizeof(source));
 wait_worker_completions(&notifications,2);
 XrOsPipeProgress sent={0},received={0};
 CHECK(xr_os_io_pipe_poll(&write,&sent)==XR_OS_IO_OK&&sent.terminal);
 CHECK(xr_os_io_pipe_poll(&read,&received)==XR_OS_IO_OK&&received.terminal);
 size_t count=partial?26u:53u;
 CHECK(sent.status==XR_OS_IO_OK&&sent.count==count&&received.status==XR_OS_IO_OK&&received.count==count&&!memcmp(received.bytes,expected,count));
 close_operation(&read);close_operation(&write);close_end(&owner,XR_OS_PIPE_WRITE);
 check_completions(&notifications,0,2);
 CHECK(xr_os_io_pipe_begin(&owner,&reading,&query,&read)==XR_OS_IO_OK);
 XrOsPipeProgress eof=finish(&read);CHECK(eof.status==XR_OS_IO_OK&&!eof.count);close_operation(&read);dispose_pipe(&owner);CHECK(!live_blocks);
 check_completions(&notifications,0,3);
}

static void notify_before_exit(void *context) {
 HANDLE *events=context;
 CHECK(SetEvent(events[0]));
 CHECK(WaitForSingleObject(events[1],30000)==WAIT_OBJECT_0);
}

static void result_while_notifying(void) {
 XrOsPipeOwner owner={0};
 open_pipe(&owner);
 HANDLE events[]={CreateEventW(NULL,TRUE,FALSE,NULL),CreateEventW(NULL,TRUE,FALSE,NULL)};
 CHECK(events[0]&&events[1]);
 uint8_t byte=42;
 const XrOsPipeRequest write={.end=XR_OS_PIPE_WRITE,.bytes=&byte,.length=1,
     .completion={events,notify_before_exit}};
 XrOsPipeOperation operation={0};
 CHECK(xr_os_io_pipe_begin(&owner,&write,NULL,&operation)==XR_OS_IO_OK);
 CHECK(WaitForSingleObject(events[0],30000)==WAIT_OBJECT_0);
 XrOsPipeProgress progress={0};
 CHECK(xr_os_io_pipe_poll(&operation,&progress)==XR_OS_IO_OK&&progress.terminal);
 CHECK(progress.status==XR_OS_IO_OK&&progress.count==1);
 CHECK(SetEvent(events[1]));
 close_operation(&operation);
 CHECK(CloseHandle(events[0])&&CloseHandle(events[1]));
 dispose_pipe(&owner);
 CHECK(!live_blocks);
}

static void cancellation_and_close(void){
 XrOsPipeOwner owner={0};open_pipe(&owner);XrOsPipeOperation operation={0};
 PipeCompletionProbe notifications={.caller=xr_thread_current_id()};
 XrOsPipeRequest reading={.end=XR_OS_PIPE_READ,.length=128,.completion={&notifications,count_completion}};
 current=false;CHECK(xr_os_io_pipe_begin(&owner,&reading,&query,&operation)==XR_OS_IO_CANCELLED);current=true;
 check_completions(&notifications,0,0);
 entered=CreateEventW(NULL,TRUE,FALSE,NULL);proceed=CreateEventW(NULL,TRUE,FALSE,NULL);CHECK(entered&&proceed);
 atomic_store_explicit(&gate_read,true,memory_order_release);
 CHECK(xr_os_io_pipe_begin(&owner,&reading,&query,&operation)==XR_OS_IO_OK);
 CHECK(WaitForSingleObject(entered,30000)==WAIT_OBJECT_0);
 bool closed=true;CHECK(xr_os_io_pipe_close_end(&owner,XR_OS_PIPE_READ,&closed)==XR_OS_IO_OK&&!closed);
 closed=true;CHECK(xr_os_io_pipe_dispose(&owner,&closed)==XR_OS_IO_OK&&!closed);
 atomic_store_explicit(&fail_cancel,true,memory_order_release);
 CHECK(xr_os_io_pipe_cancel(&operation)==XR_OS_IO_IO);
 CHECK(xr_os_io_pipe_cancel(&operation)==XR_OS_IO_OK);
 check_completions(&notifications,0,0);
 CHECK(SetEvent(proceed));XrOsPipeProgress result=finish(&operation);
 CHECK(result.status==XR_OS_IO_CANCELLED&&result.native_error==ERROR_OPERATION_ABORTED&&!result.count);
 atomic_store_explicit(&fail_pipe_close,true,memory_order_release);closed=true;
 CHECK(xr_os_io_pipe_operation_close(&operation,&closed)==XR_OS_IO_IO&&closed);
 close_operation(&operation);CHECK(CloseHandle(entered)&&CloseHandle(proceed));entered=proceed=NULL;
 check_completions(&notifications,0,1);
 atomic_store_explicit(&fail_pipe_close,true,memory_order_release);closed=false;
 CHECK(xr_os_io_pipe_close_end(&owner,XR_OS_PIPE_WRITE,&closed)==XR_OS_IO_IO&&!closed);
 close_end(&owner,XR_OS_PIPE_WRITE);dispose_pipe(&owner);CHECK(!live_blocks);
}
static void failed_preparation(void){
 XrOsPipeOwner owner={0};bool opened=true;fail_allocate=true;
 CHECK(xr_os_io_pipe_open(&memory,&query,&owner,&opened)==XR_OS_IO_OUT_OF_MEMORY&&opened);dispose_pipe(&owner);
 misalign_allocate=true;CHECK(xr_os_io_pipe_open(&memory,&query,&owner,&opened)==XR_OS_IO_BAD_ARGUMENT&&opened&&!live_blocks);
 open_pipe(&owner);uint8_t bytes[53];bytes_fill(bytes);XrOsPipeOperation operation={0};
 PipeCompletionProbe notifications={.caller=xr_thread_current_id()};
 XrOsPipeRequest request={.end=XR_OS_PIPE_WRITE,.bytes=bytes,.length=53,
     .completion={&notifications,count_completion}};
 misalign_allocate=true;CHECK(xr_os_io_pipe_begin(&owner,&request,&query,&operation)==XR_OS_IO_BAD_ARGUMENT);
 check_completions(&notifications,0,0);
 fail_size=53;CHECK(xr_os_io_pipe_begin(&owner,&request,&query,&operation)==XR_OS_IO_OUT_OF_MEMORY);close_operation(&operation);
 check_completions(&notifications,1,0);
 const XrOsPipeRequest empty={.end=XR_OS_PIPE_READ,.completion=request.completion};
 CHECK(xr_os_io_pipe_begin(&owner,&empty,&query,&operation)==XR_OS_IO_OK);
 check_completions(&notifications,2,0);
 close_operation(&operation);
 XrOsPipeOwner copy=owner;intptr_t borrowed=7;
 CHECK(xr_os_io_pipe_borrow(&copy,XR_OS_PIPE_READ,&borrowed)==XR_OS_IO_BAD_ARGUMENT&&borrowed==7);
 CHECK(xr_os_io_pipe_borrow(&owner,(XrOsPipeEnd)-1,&borrowed)==XR_OS_IO_BAD_ARGUMENT&&borrowed==7);
 request.end=(XrOsPipeEnd)-1;CHECK(xr_os_io_pipe_begin(&owner,&request,&query,&operation)==XR_OS_IO_BAD_ARGUMENT);
 dispose_pipe(&owner);CHECK(!live_blocks);
}

typedef struct PipeChild { HANDLE process,job; } PipeChild;
static bool spawn_child_on_handle(intptr_t raw,bool writer,PipeChild *child){
 HANDLE redirect=NULL,null=NULL,job=NULL;STARTUPINFOEXW startup={0};PROCESS_INFORMATION process={0};
 LPPROC_THREAD_ATTRIBUTE_LIST attributes=NULL;SIZE_T bytes=0;bool initialized=false,okay=false;
 wchar_t path[32768],command[32768];DWORD count=GetModuleFileNameW(NULL,path,32768);
 if(!count||count>=32768||swprintf_s(command,32768,L"\"%ls\" --child-%ls",path,raw?(writer?L"write":L"read"):L"neutral")<0)goto done;
 if(raw&&!DuplicateHandle(GetCurrentProcess(),(HANDLE)raw,GetCurrentProcess(),&redirect,0,TRUE,DUPLICATE_SAME_ACCESS))
  goto done;
 SECURITY_ATTRIBUTES security={sizeof(security),NULL,TRUE};
 null=CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&security,OPEN_EXISTING,0,NULL);
 if(null==INVALID_HANDLE_VALUE){null=NULL;goto done;}
 if(!raw&&!DuplicateHandle(GetCurrentProcess(),null,GetCurrentProcess(),&redirect,0,TRUE,DUPLICATE_SAME_ACCESS))goto done;
 job=CreateJobObjectW(NULL,NULL);if(!job)goto done;JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits={0};
 limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;if(!SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))goto done;
 (void)InitializeProcThreadAttributeList(NULL,1,0,&bytes);attributes=xr_malloc(bytes);if(!attributes)goto done;
 if(!InitializeProcThreadAttributeList(attributes,1,0,&bytes))goto done;initialized=true;
 HANDLE inherited[2]={redirect,null};if(!UpdateProcThreadAttribute(attributes,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,inherited,sizeof(inherited),NULL,NULL))goto done;
 startup.StartupInfo.cb=sizeof(startup);startup.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
 startup.StartupInfo.hStdInput=writer?null:redirect;startup.StartupInfo.hStdOutput=writer?redirect:null;startup.StartupInfo.hStdError=null;startup.lpAttributeList=attributes;
 if(!CreateProcessW(path,command,NULL,NULL,TRUE,CREATE_NO_WINDOW|CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT,NULL,NULL,&startup.StartupInfo,&process))goto done;
 if(!AssignProcessToJobObject(job,process.hProcess)||ResumeThread(process.hThread)==(DWORD)-1)goto done;
 child->process=process.hProcess;child->job=job;process.hProcess=NULL;job=NULL;okay=true;
done:
 if(process.hProcess){(void)TerminateProcess(process.hProcess,1);(void)WaitForSingleObject(process.hProcess,30000);CloseHandle(process.hProcess);}
 if(process.hThread)CloseHandle(process.hThread);
 if(job)CloseHandle(job);if(redirect)CloseHandle(redirect);if(null)CloseHandle(null);
 if(initialized)DeleteProcThreadAttributeList(attributes);xr_free(attributes);return okay;
}
static bool spawn_child(XrOsPipeOwner *owner,bool writer,PipeChild *child){
 intptr_t source = 0;
 return (!owner || xr_os_io_pipe_borrow(owner,writer?XR_OS_PIPE_WRITE:XR_OS_PIPE_READ,&source)==XR_OS_IO_OK) &&
    spawn_child_on_handle(source,writer,child);
}
static void join_child(PipeChild *child){
 DWORD waited=WaitForSingleObject(child->process,30000),code=1;
 if(waited!=WAIT_OBJECT_0){CHECK(TerminateJobObject(child->job,1));CHECK(WaitForSingleObject(child->process,30000)==WAIT_OBJECT_0);}
 CHECK(GetExitCodeProcess(child->process,&code));CHECK(CloseHandle(child->process)&&CloseHandle(child->job));
 CHECK(waited==WAIT_OBJECT_0&&code==0);memset(child,0,sizeof(*child));
}
/* Win32 pipe and process services retain their own process-lifetime handles.
 * Establish those services without exercising an owned pipe or policy. */
static void native_services_baseline(void){
 HANDLE reading=NULL,writing=NULL;CHECK(CreatePipe(&reading,&writing,NULL,0));
 CHECK(CloseHandle(reading)&&CloseHandle(writing));
 PipeChild child={0};CHECK(spawn_child(NULL,false,&child));join_child(&child);
 CHECK(!live_blocks);
}
static int child_main(bool writer){
 uint8_t expected[53];bytes_fill(expected);
 CHECK(_setmode(_fileno(stdin),_O_BINARY)!=-1&&_setmode(_fileno(stdout),_O_BINARY)!=-1);
 if(writer){CHECK(fwrite(expected,1,sizeof(expected),stdout)==sizeof(expected)&&!fflush(stdout));return 0;}
 uint8_t buffer[128];size_t total=0,count=0;
 while((count=fread(buffer,1,sizeof(buffer),stdin))!=0){CHECK(total<=sizeof(expected)&&count<=sizeof(expected)-total&&!memcmp(buffer,expected+total,count));total+=count;}
 CHECK(!ferror(stdin)&&total==sizeof(expected));return 0;
}
static void child_stdio(bool writer,bool alias){
 XrOsPipeOwner owner={0};open_pipe(&owner);PipeChild child={0};
 XrOsPipeEnd redirected=writer?XR_OS_PIPE_WRITE:XR_OS_PIPE_READ;
 if(alias){
  XrOsPipeEndCopy source={0};CHECK(xr_os_io_pipe_copy_end(&owner,redirected,&source)==XR_OS_IO_OK);
  DWORD flags;CHECK(GetHandleInformation((HANDLE)source.handle,&flags)&&!(flags&HANDLE_FLAG_INHERIT));
  close_end(&owner,redirected);
  CHECK(spawn_child_on_handle(source.handle,writer,&child));
  atomic_store_explicit(&fail_pipe_close,true,memory_order_release);
  CHECK(xr_os_io_pipe_end_copy_close(&source)==XR_OS_IO_IO&&source.anchor==&source&&source.handle);
  CHECK(xr_os_io_pipe_end_copy_close(&source)==XR_OS_IO_OK&&!source.anchor&&!source.handle);
 }else{
  CHECK(spawn_child(&owner,writer,&child));
  close_end(&owner,redirected);
 }
 uint8_t data[53],expected[53];bytes_fill(data);memcpy(expected,data,sizeof(data));XrOsPipeOperation operation={0};
 XrOsPipeRequest request={.end=writer?XR_OS_PIPE_READ:XR_OS_PIPE_WRITE,
     .bytes=writer?NULL:data,.length=writer?128u:53u};
 CHECK(xr_os_io_pipe_begin(&owner,&request,&query,&operation)==XR_OS_IO_OK);memset(data,0,sizeof(data));
 XrOsPipeProgress result=finish(&operation);CHECK(result.status==XR_OS_IO_OK&&result.count==53);
 if(writer)CHECK(!memcmp(result.bytes,expected,53));close_operation(&operation);
 if(!writer)close_end(&owner,XR_OS_PIPE_WRITE);
 join_child(&child);
 if(writer){CHECK(xr_os_io_pipe_begin(&owner,&request,&query,&operation)==XR_OS_IO_OK);result=finish(&operation);CHECK(result.status==XR_OS_IO_OK&&!result.count);close_operation(&operation);}
 dispose_pipe(&owner);CHECK(!live_blocks);
}
#else
#include <errno.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include "os/os_pipe.h"

static bool fail_retired_close;

static int pipe_posix_probe_close(XrPipeHandle handle) {
    int result = xr_pipe_close(handle);
    if (result == 0 && fail_retired_close) {
        fail_retired_close = false;
        errno = EIO;
        return -1;
    }
    return result;
}

static bool refuse_pipe_key, refuse_pipe_thread, refuse_key_delete;
static atomic_bool refuse_key_binding;
static unsigned keys_created, keys_deleted;

static int pipe_probe_key_create(pthread_key_t *key, void (*retire)(void *)) {
    if (refuse_pipe_key) return EAGAIN;
    int error = pthread_key_create(key, retire);
    if (!error) ++keys_created;
    return error;
}

static int pipe_probe_key_delete(pthread_key_t key) {
    if (refuse_key_delete) return EBUSY;
    int error = pthread_key_delete(key);
    if (!error) ++keys_deleted;
    return error;
}

static int pipe_probe_key_bind(pthread_key_t key, const void *value) {
    if (atomic_exchange(&refuse_key_binding, false)) return ENOMEM;
    return pthread_setspecific(key, value);
}

static int pipe_probe_thread_create(pthread_t *thread, const pthread_attr_t *attrs,
    void *(*worker)(void *), void *context) {
    return refuse_pipe_thread ? EAGAIN : pthread_create(thread, attrs, worker, context);
}

#define pthread_create pipe_probe_thread_create
#define pthread_key_create pipe_probe_key_create
#define pthread_key_delete pipe_probe_key_delete
#define pthread_setspecific pipe_probe_key_bind
#define xr_pipe_close pipe_posix_probe_close
#include "os/unix/pipe_owned_unix.c"
#undef xr_pipe_close
#undef pthread_setspecific
#undef pthread_key_delete
#undef pthread_key_create
#undef pthread_create
#include "pipe_probe_posix_cases.h"

extern char **environ;
static const uint8_t pipe_posix_bytes[] = {0, 13, 10, 128, 255};

typedef struct PipeTestBudget {
    size_t live;
    bool refuse;
} PipeTestBudget;

static XrOsIoStatus pipe_test_alloc(void *context, size_t bytes, void **out) {
    PipeTestBudget *budget = context;
    if (budget->refuse) return XR_OS_IO_OUT_OF_MEMORY;
    *out = xr_malloc(bytes);
    if (!*out) return XR_OS_IO_OUT_OF_MEMORY;
    ++budget->live;
    return XR_OS_IO_OK;
}

static void pipe_test_free(void *context, void *memory) {
    PipeTestBudget *budget = context;
    CHECK(budget->live && memory);
    --budget->live;
    xr_free(memory);
}

static bool pipe_test_current(void *context) {
    unsigned *checks = context;
    return ++*checks < 3;
}

static void pipe_owned_posix(void) {
    PipeTestBudget budget = {.refuse=true};
    XrOsIoPolicy memory = {&budget, pipe_test_alloc, pipe_test_free};
    XrOsPipeOwner owner = {0};
    bool opened = false, closed = false;
    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OUT_OF_MEMORY);
    CHECK(!owner.state && !opened && !budget.live);
    budget.refuse = false;
    unsigned checks = 0;
    const XrOsPipeQuery query = {&checks, pipe_test_current};
    CHECK(xr_os_io_pipe_open(&memory, &query, &owner, &opened) == XR_OS_IO_CANCELLED);
    CHECK(owner.state && !opened && budget.live == 1);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);

    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OK && opened);
    intptr_t reader = -1, writer = -1;
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_READ, &reader) == XR_OS_IO_OK);
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_WRITE, &writer) == XR_OS_IO_OK);
    XrOsPipeOwner clone = owner;
    CHECK(xr_os_io_pipe_borrow(&clone, XR_OS_PIPE_READ, &reader) == XR_OS_IO_BAD_ARGUMENT);
    const uint8_t bytes[] = {0, 42, 255};
    uint8_t result[sizeof(bytes)] = {0};
    CHECK(xr_pipe_write(writer, bytes, sizeof(bytes)) == (int64_t)sizeof(bytes));
    CHECK(xr_os_io_pipe_close_end(&owner, XR_OS_PIPE_WRITE, &closed) == XR_OS_IO_OK && closed);
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_WRITE, &writer) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_pipe_read(reader, result, sizeof(result)) == (int64_t)sizeof(bytes));
    CHECK(!memcmp(result, bytes, sizeof(bytes)) && xr_pipe_read(reader, result, sizeof(result)) == 0);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed);
}

static void pipe_posix_close_reports_retirement(void) {
    PipeTestBudget budget = {0};
    XrOsIoPolicy memory = {&budget, pipe_test_alloc, pipe_test_free};
    XrOsPipeOwner owner = {0};
    bool opened = false, closed = false;
    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OK && opened);
    fail_retired_close = true;
    CHECK(xr_os_io_pipe_close_end(&owner, XR_OS_PIPE_WRITE, &closed) == XR_OS_IO_IO && closed);
    intptr_t writer = -1;
    CHECK(!fail_retired_close && xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_WRITE, &writer) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);
}

static XrOsPipeProgress pipe_posix_finish_at(XrOsPipeOperation *operation, int caller_line) {
    const struct timespec step = {.tv_nsec=1000000};
    for (unsigned attempt = 0; attempt < 10000; ++attempt) {
        XrOsPipeProgress progress = {0};
        CHECK(xr_os_io_pipe_poll(operation, &progress) == XR_OS_IO_OK);
        if (progress.terminal) return progress;
        (void)nanosleep(&step, NULL);
    }
    fprintf(stderr, "owned pipe %d: operation did not complete\n", caller_line);
    exit(1);
    return (XrOsPipeProgress){0};
}
#define pipe_posix_finish(operation) pipe_posix_finish_at(operation, __LINE__)

static void pipe_posix_close_operation(XrOsPipeOperation *operation) {
    bool closed = false;
    CHECK(xr_os_io_pipe_operation_close(operation, &closed) == XR_OS_IO_OK && closed && !operation->state);
}

static void pipe_posix_worker_exit(void) {
    PipeTestBudget budget = {0};
    XrOsIoPolicy memory = {&budget, pipe_test_alloc, pipe_test_free};
    XrOsPipeOwner first = {0}, second = {0};
    bool opened = false, closed = false;
    CHECK(xr_os_io_pipe_open(&memory, NULL, &first, &opened) == XR_OS_IO_OK && opened);
    CHECK(xr_os_io_pipe_open(&memory, NULL, &second, &opened) == XR_OS_IO_OK && opened);
    PipeCompletionProbe notifications = {.caller=xr_thread_current_id()};
    const XrOsPipeRequest read = {.end=XR_OS_PIPE_READ, .length=1, .completion={&notifications, count_completion}};
    XrOsPipeOperation a = {0}, b = {0};
    unsigned before = keys_created;
    refuse_pipe_key = true;
    CHECK(xr_os_io_pipe_begin(&first, &read, NULL, &a) == XR_OS_IO_MEMORY_LIMIT);
    refuse_pipe_key = false;
    CHECK(pipe_posix_finish(&a).status == XR_OS_IO_MEMORY_LIMIT);
    pipe_posix_close_operation(&a);
    CHECK(keys_created == before && keys_deleted == before);
    refuse_pipe_thread = true;
    CHECK(xr_os_io_pipe_begin(&first, &read, NULL, &a) == XR_OS_IO_MEMORY_LIMIT);
    refuse_pipe_thread = false;
    CHECK(pipe_posix_finish(&a).status == XR_OS_IO_MEMORY_LIMIT);
    pipe_posix_close_operation(&a);
    CHECK(keys_created == before + 1 && keys_deleted == keys_created);
    atomic_store(&refuse_key_binding, true);
    CHECK(xr_os_io_pipe_begin(&first, &read, NULL, &a) == XR_OS_IO_OK);
    wait_worker_completions(&notifications, 1);
    XrOsPipeProgress progress = pipe_posix_finish(&a);
    CHECK(progress.status == XR_OS_IO_OUT_OF_MEMORY && progress.native_error == ENOMEM && !progress.bytes);
    refuse_key_delete = true;
    CHECK(xr_os_io_pipe_operation_close(&a, &closed) == XR_OS_IO_IO && a.state);
    refuse_key_delete = false;
    pipe_posix_close_operation(&a);
    CHECK(keys_created == before + 2 && keys_deleted == keys_created);
    check_completions(&notifications, 2, 1);

    /* Two pairs share one key. Joining the first cannot disarm the
     * cancellation notification of a still-blocked second reader. */
    CHECK(xr_os_io_pipe_begin(&first, &read, NULL, &a) == XR_OS_IO_OK);
    CHECK(xr_os_io_pipe_begin(&second, &read, NULL, &b) == XR_OS_IO_OK);
    CHECK(xr_os_io_pipe_cancel(&a) == XR_OS_IO_OK);
    wait_worker_completions(&notifications, 2);
    CHECK(pipe_posix_finish(&a).status == XR_OS_IO_CANCELLED);
    pipe_posix_close_operation(&a);
    CHECK(keys_created == before + 3 && keys_deleted == before + 2);
    CHECK(xr_os_io_pipe_cancel(&b) == XR_OS_IO_OK);
    wait_worker_completions(&notifications, 3);
    CHECK(pipe_posix_finish(&b).status == XR_OS_IO_CANCELLED);
    pipe_posix_close_operation(&b);
    check_completions(&notifications, 2, 3);
    CHECK(keys_deleted == keys_created);
    CHECK(xr_os_io_pipe_dispose(&first, &closed) == XR_OS_IO_OK && closed);
    CHECK(xr_os_io_pipe_dispose(&second, &closed) == XR_OS_IO_OK && closed && !budget.live);
}

static void pipe_posix_workers(void) {
    PipeTestBudget budget = {0};
    XrOsIoPolicy memory = {&budget, pipe_test_alloc, pipe_test_free};
    XrOsPipeOwner owner = {0};
    bool opened = false;
    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OK && opened);
    PipeCompletionProbe notifications = {.caller=xr_thread_current_id()};
    XrOsPipeCompletion completion = {&notifications, count_completion};
    XrOsPipeRequest read = {.end=XR_OS_PIPE_READ, .length=16, .completion=completion};
    XrOsPipeOperation reading = {0}, writing = {0};
    budget.refuse = true;
    CHECK(xr_os_io_pipe_begin(&owner, &read, NULL, &reading) == XR_OS_IO_OUT_OF_MEMORY && !reading.state);
    check_completions(&notifications, 0, 0);
    budget.refuse = false;
    const XrOsPipeRequest empty = {.end=XR_OS_PIPE_READ, .completion=completion};
    CHECK(xr_os_io_pipe_begin(&owner, &empty, NULL, &reading) == XR_OS_IO_OK);
    check_completions(&notifications, 1, 0);
    XrOsPipeProgress progress = pipe_posix_finish(&reading);
    CHECK(progress.status == XR_OS_IO_OK && progress.count == 0);
    pipe_posix_close_operation(&reading);
    CHECK(xr_os_io_pipe_begin(&owner, &read, NULL, &reading) == XR_OS_IO_OK);
    CHECK(xr_os_io_pipe_poll(&reading, &progress) == XR_OS_IO_OK && !progress.terminal);
    check_completions(&notifications, 1, 0);
    bool closed = true;
    CHECK(xr_os_io_pipe_close_end(&owner, XR_OS_PIPE_READ, &closed) == XR_OS_IO_OK && !closed);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && !closed);

    const uint8_t *expected = pipe_posix_bytes;
    uint8_t input[sizeof(pipe_posix_bytes)];
    memcpy(input, expected, sizeof(input));
    XrOsPipeRequest write = {.end=XR_OS_PIPE_WRITE, .length=sizeof(input), .bytes=input, .completion=completion};
#if defined(XR_OS_MACOS)
    intptr_t writer = -1;
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_WRITE, &writer) == XR_OS_IO_OK);
    int original_signal_flag = fcntl((int)writer, F_GETNOSIGPIPE);
    CHECK(original_signal_flag == 0);
#endif
    CHECK(xr_os_io_pipe_begin(&owner, &write, NULL, &writing) == XR_OS_IO_OK);
#if defined(XR_OS_MACOS)
    intptr_t unavailable = -1;
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_WRITE, &unavailable) == XR_OS_IO_BAD_ARGUMENT && unavailable == -1);
    CHECK(fcntl((int)writer, F_GETNOSIGPIPE) == 1);
#endif
    memset(input, 0, sizeof(input));
    wait_worker_completions(&notifications, 2);
    CHECK(xr_os_io_pipe_poll(&writing, &progress) == XR_OS_IO_OK && progress.terminal);
    CHECK(progress.status == XR_OS_IO_OK && progress.count == sizeof(input) && !progress.bytes);
    pipe_posix_close_operation(&writing);
#if defined(XR_OS_MACOS)
    CHECK(fcntl((int)writer, F_GETNOSIGPIPE) == original_signal_flag);
#endif
    CHECK(xr_os_io_pipe_poll(&reading, &progress) == XR_OS_IO_OK && progress.terminal);
    CHECK(progress.status == XR_OS_IO_OK && progress.count == sizeof(input) &&
        !memcmp(progress.bytes, expected, sizeof(input)));
    pipe_posix_close_operation(&reading);
    check_completions(&notifications, 1, 2);

    /* Closing a live operation first requests cancellation. The pair still
     * owns both endpoints, and the cancelled reader cannot consume later bytes. */
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        CHECK(xr_os_io_pipe_begin(&owner, &read, NULL, &reading) == XR_OS_IO_OK);
        CHECK(xr_os_io_pipe_operation_close(&reading, &closed) == XR_OS_IO_OK && !closed);
        progress = pipe_posix_finish(&reading);
        CHECK(progress.status == XR_OS_IO_CANCELLED && !progress.count && !progress.bytes && reading.state);
        pipe_posix_close_operation(&reading);
        check_completions(&notifications, 1, attempt + 3);
    }
    /* Make a read wait with a real open writer and no data before cancellation. */
    CHECK(xr_os_io_pipe_begin(&owner, &read, NULL, &reading) == XR_OS_IO_OK);
    const struct timespec settle = {.tv_nsec=20000000};
    (void)nanosleep(&settle, NULL);
    CHECK(xr_os_io_pipe_poll(&reading, &progress) == XR_OS_IO_OK && !progress.terminal);
    CHECK(xr_os_io_pipe_cancel(&reading) == XR_OS_IO_OK);
    wait_worker_completions(&notifications, 19);
    progress = pipe_posix_finish(&reading);
    CHECK(progress.status == XR_OS_IO_CANCELLED && !progress.bytes);
    pipe_posix_close_operation(&reading);
    check_completions(&notifications, 1, 19);
    write.bytes = expected;
    CHECK(xr_os_io_pipe_begin(&owner, &write, NULL, &writing) == XR_OS_IO_OK);
    CHECK(pipe_posix_finish(&writing).status == XR_OS_IO_OK);
    pipe_posix_close_operation(&writing);
    CHECK(xr_os_io_pipe_close_end(&owner, XR_OS_PIPE_WRITE, &closed) == XR_OS_IO_OK && closed);
    CHECK(xr_os_io_pipe_begin(&owner, &read, NULL, &reading) == XR_OS_IO_OK);
    progress = pipe_posix_finish(&reading);
    CHECK(progress.status == XR_OS_IO_OK && progress.count == sizeof(pipe_posix_bytes) &&
        !memcmp(progress.bytes, expected, sizeof(pipe_posix_bytes)));
    pipe_posix_close_operation(&reading);
    CHECK(xr_os_io_pipe_begin(&owner, &read, NULL, &reading) == XR_OS_IO_OK);
    progress = pipe_posix_finish(&reading);
    CHECK(progress.status == XR_OS_IO_OK && progress.count == 0);
    pipe_posix_close_operation(&reading);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);
    check_completions(&notifications, 1, 22);

    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OK && opened);
    CHECK(xr_os_io_pipe_close_end(&owner, XR_OS_PIPE_READ, &closed) == XR_OS_IO_OK && closed);
    CHECK(xr_os_io_pipe_begin(&owner, &write, NULL, &writing) == XR_OS_IO_OK);
    progress = pipe_posix_finish(&writing);
    CHECK(progress.status == XR_OS_IO_END && progress.native_error == EPIPE && !progress.count);
    pipe_posix_close_operation(&writing);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);
    check_completions(&notifications, 1, 23);
}

/* Use a genuine nonblocking descriptor to obtain a positive short write.
 * The production provider still owns and returns that one syscall's progress. */
static void pipe_posix_partial_write(void) {
    PipeTestBudget budget = {0};
    const XrOsIoPolicy memory = {&budget, pipe_test_alloc, pipe_test_free};
    XrOsPipeOwner owner = {0};
    bool opened = false, closed = false;
    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OK && opened);
    intptr_t reader = -1, writer = -1;
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_READ, &reader) == XR_OS_IO_OK);
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_WRITE, &writer) == XR_OS_IO_OK);
    int flags = fcntl((int)writer, F_GETFL);
    CHECK(flags >= 0 && fcntl((int)writer, F_SETFL, flags | O_NONBLOCK) == 0);

    const size_t length = 2 * 1024 * 1024;
    uint8_t *bytes = xr_malloc(length);
    CHECK(bytes);
    for (size_t index = 0; index < length; ++index) bytes[index] = (uint8_t)(index * 13u);
    XrOsPipeOperation operation = {0};
    const XrOsPipeRequest write = {.end=XR_OS_PIPE_WRITE, .bytes=bytes, .length=length};
    CHECK(xr_os_io_pipe_begin(&owner, &write, NULL, &operation) == XR_OS_IO_OK);
    xr_free(bytes);
    const XrOsPipeProgress progress = pipe_posix_finish(&operation);
    CHECK(progress.status == XR_OS_IO_OK && progress.count > 0 && progress.count < length);
    pipe_posix_close_operation(&operation);
    CHECK(fcntl((int)writer, F_SETFL, flags) == 0);
    CHECK(xr_os_io_pipe_close_end(&owner, XR_OS_PIPE_WRITE, &closed) == XR_OS_IO_OK && closed);

    size_t consumed = 0;
    uint8_t buffer[4096];
    for (;;) {
        int64_t count = xr_pipe_read(reader, buffer, sizeof(buffer));
        CHECK(count >= 0);
        if (!count) break;
        for (size_t index = 0; index < (size_t)count; ++index)
            CHECK(buffer[index] == (uint8_t)((consumed + index) * 13u));
        consumed += (size_t)count;
        CHECK(consumed <= progress.count);
    }
    CHECK(consumed == progress.count);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);
}

static void pipe_posix_cancel_full_write(void) {
    PipeTestBudget budget = {0};
    const XrOsIoPolicy memory = {&budget, pipe_test_alloc, pipe_test_free};
    XrOsPipeOwner owner = {0};
    bool opened = false;
    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OK && opened);
    intptr_t descriptor = -1;
    CHECK(xr_os_io_pipe_borrow(&owner, XR_OS_PIPE_WRITE, &descriptor) == XR_OS_IO_OK);
    const uint8_t page[4096] = {0};
    int64_t written;
    XrPipeIoStatus status = XR_PIPE_IO_OK;
    for (unsigned writes = 0; writes < 1024 && status == XR_PIPE_IO_OK; ++writes)
        status = xr_pipe_try_write(descriptor, page, sizeof(page), &written);
    CHECK(status == XR_PIPE_IO_WOULD_BLOCK);
    status = XR_PIPE_IO_OK;
    for (unsigned writes = 0; writes < sizeof(page) && status == XR_PIPE_IO_OK; ++writes)
        status = xr_pipe_try_write(descriptor, page, 1, &written);
    CHECK(status == XR_PIPE_IO_WOULD_BLOCK);

    XrOsPipeOperation operation = {0};
    const XrOsPipeRequest write = {.end=XR_OS_PIPE_WRITE, .bytes=page, .length=1};
    CHECK(xr_os_io_pipe_begin(&owner, &write, NULL, &operation) == XR_OS_IO_OK);
    const struct timespec settle = {.tv_nsec=20000000};
    (void)nanosleep(&settle, NULL);
    XrOsPipeProgress progress = {0};
    CHECK(xr_os_io_pipe_poll(&operation, &progress) == XR_OS_IO_OK && !progress.terminal);
    bool closed = true;
    CHECK(xr_os_io_pipe_close_end(&owner, XR_OS_PIPE_WRITE, &closed) == XR_OS_IO_OK && !closed);
    CHECK(xr_os_io_pipe_cancel(&operation) == XR_OS_IO_OK);
    progress = pipe_posix_finish(&operation);
    CHECK(progress.status == XR_OS_IO_CANCELLED && !progress.count);
    pipe_posix_close_operation(&operation);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);
}

static void pipe_posix_child_stdio(const char *self, bool child_writes) {
    PipeTestBudget budget = {0};
    const XrOsIoPolicy memory = {&budget, pipe_test_alloc, pipe_test_free};
    XrOsPipeOwner owner = {0};
    bool opened = false;
    CHECK(xr_os_io_pipe_open(&memory, NULL, &owner, &opened) == XR_OS_IO_OK && opened);
    const XrOsPipeEnd child_end = child_writes ? XR_OS_PIPE_WRITE : XR_OS_PIPE_READ;
    intptr_t descriptor = -1;
    CHECK(xr_os_io_pipe_borrow(&owner, child_end, &descriptor) == XR_OS_IO_OK);
    CHECK(!(fcntl((int)descriptor, F_GETFL) & O_NONBLOCK));
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    CHECK(!posix_spawn_file_actions_adddup2(&actions, (int)descriptor, child_writes ? STDOUT_FILENO : STDIN_FILENO));
    char *const args[] = {(char *)self, (char *)(child_writes ? "--child-write" : "--child-read"), NULL};
    pid_t child;
    CHECK(!posix_spawn(&child, self, &actions, NULL, args, environ));
    CHECK(!posix_spawn_file_actions_destroy(&actions));
    bool closed = false;
    CHECK(xr_os_io_pipe_close_end(&owner, child_end, &closed) == XR_OS_IO_OK && closed);

    XrOsPipeOperation operation = {0};
    const XrOsPipeRequest request = {.end=child_writes ? XR_OS_PIPE_READ : XR_OS_PIPE_WRITE,
        .bytes=child_writes ? NULL : pipe_posix_bytes, .length=sizeof(pipe_posix_bytes)};
    CHECK(xr_os_io_pipe_begin(&owner, &request, NULL, &operation) == XR_OS_IO_OK);
    XrOsPipeProgress progress = pipe_posix_finish(&operation);
    CHECK(progress.status == XR_OS_IO_OK && progress.count == sizeof(pipe_posix_bytes));
    if (child_writes) CHECK(!memcmp(progress.bytes, pipe_posix_bytes, sizeof(pipe_posix_bytes)));
    pipe_posix_close_operation(&operation);
    CHECK(xr_os_io_pipe_dispose(&owner, &closed) == XR_OS_IO_OK && closed && !budget.live);
    pid_t waited;
    int result;
    do { waited = waitpid(child, &result, 0); } while (waited < 0 && errno == EINTR);
    CHECK(waited == child && WIFEXITED(result) && WEXITSTATUS(result) == 0);
}
#endif

int main(int argc,char **argv){
#if defined(XR_OS_WINDOWS)
 if(argc==2&&!strcmp(argv[1],"--child-neutral"))return 0;
 if(argc==2&&!strcmp(argv[1],"--child-write"))return child_main(true);
 if(argc==2&&!strcmp(argv[1],"--child-read"))return child_main(false);
 CHECK(argc==1);caller_thread=GetCurrentThreadId();native_services_baseline();
 DWORD before=0,after=0;CHECK(GetProcessHandleCount(GetCurrentProcess(),&before));
 failed_preparation();byte_operations(false);byte_operations(true);result_while_notifying();
 cancellation_and_close();child_stdio(true,false);
 child_stdio(false,false);
 child_stdio(true,true);
 child_stdio(false,true);
 CHECK(GetProcessHandleCount(GetCurrentProcess(),&after)&&after==before&&!live_blocks);
#else
 if (argc == 2 && !strcmp(argv[1], "--child-write"))
     return xr_pipe_write(STDOUT_FILENO, pipe_posix_bytes, sizeof(pipe_posix_bytes)) != (int64_t)sizeof(pipe_posix_bytes);
 if (argc == 2 && !strcmp(argv[1], "--child-read")) {
     uint8_t bytes[sizeof(pipe_posix_bytes)];
     return xr_pipe_read(STDIN_FILENO, bytes, sizeof(bytes)) != (int64_t)sizeof(bytes) ||
         memcmp(bytes, pipe_posix_bytes, sizeof(bytes)) != 0;
 }
 CHECK(argc == 1);
 pipe_owned_posix();
 pipe_posix_close_reports_retirement();
 pipe_posix_worker_exit();
 pipe_posix_workers();
 pipe_posix_partial_write();
 pipe_posix_cancel_full_write();
 pipe_posix_child_stdio(argv[0], true);
 pipe_posix_child_stdio(argv[0], false);
 pipe_probe_closed_tail();
 CHECK(keys_created == keys_deleted);
#endif
 puts("42");return 0;
}
