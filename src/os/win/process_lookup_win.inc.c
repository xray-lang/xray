/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * process_lookup_win.inc.c - The program file that a request names
 *
 * SearchPathW is of no use here: it also looks beside the running executable
 * and in the current directory, where anybody may have left a program.
 */
static const wchar_t *owned_process_path_variable(const wchar_t *environment) {
    for(const wchar_t *entry=environment;*entry;entry+=wcslen(entry)+1)
        if(!_wcsnicmp(entry,L"PATH=",5))return entry+5;
    return NULL;
}
/* Returns the first file of this name in an absolute directory of the list, or
 * NULL. Double quotes enclose text that may hold a semicolon. */
static wchar_t *owned_process_search(ProcBuild *text,const wchar_t *name,const wchar_t *list) {
    static const wchar_t suffix[]=L".exe";
    size_t name_length=0,list_length=0;
    if(!list||!proc_wlength(text,name,&name_length)||!proc_wlength(text,list,&list_length))return NULL;
    const size_t suffix_units=sizeof(suffix)/sizeof(*suffix);
    if(name_length>SIZE_MAX/sizeof(wchar_t)-list_length-suffix_units-1){text->status=XR_PROC_OVERFLOW;return NULL;}
    wchar_t *candidate=proc_alloc(text,(list_length+1+name_length+suffix_units)*sizeof(*candidate));
    if(!candidate)return NULL;
    for(size_t at=0;at<list_length&&proc_text_current(text);++at) {
        size_t length=0;
        for(bool quoted=false;at<list_length&&(quoted||list[at]!=L';');++at) {
            if(list[at]==L'"')quoted=!quoted;
            else candidate[length++]=list[at];
        }
        candidate[length]=0;
        if(!proc_absolute(candidate))continue;
        if(candidate[length-1]!=L'\\'&&candidate[length-1]!=L'/')candidate[length++]=L'\\';
        memcpy(candidate+length,name,(name_length+1)*sizeof(*name));
        if(!proc_has_extension(name))memcpy(candidate+length+name_length,suffix,sizeof(suffix));
        const DWORD attributes=GetFileAttributesW(candidate);
        if(attributes!=INVALID_FILE_ATTRIBUTES&&!(attributes&FILE_ATTRIBUTE_DIRECTORY))return candidate;
    }
    proc_free(text,candidate);return NULL;
}
/* Returns the absolute spelling of a path from the directory of the caller. It
 * names the file with .exe when only that one can exist. */
static wchar_t *owned_process_complete(ProcBuild *text,const wchar_t *path) {
    static const wchar_t suffix[]=L".exe";
    const DWORD needed=GetFullPathNameW(path,0,NULL,NULL);
    if(!needed){text->status=proc_build_last_error(text);return NULL;}
    wchar_t *whole=proc_alloc(text,((size_t)needed+sizeof(suffix)/sizeof(*suffix))*sizeof(*whole));
    if(!whole)return NULL;
    const DWORD length=GetFullPathNameW(path,needed,whole,NULL);
    if(!length||length>=needed) {
        /* The current directory may have changed between the two calls. */
        text->status=length?XR_PROC_IO:proc_build_last_error(text);
        proc_free(text,whole);return NULL;
    }
    if(!proc_has_extension(path)&&GetFileAttributesW(whole)==INVALID_FILE_ATTRIBUTES)
        memcpy(whole+length,suffix,sizeof(suffix));
    return whole;
}
/* Replaces the name of a program by its file. A name without a separator is
 * looked up in the PATH of this environment block and nowhere else. */
static void owned_process_lookup(ProcBuild *text,const wchar_t *environment,wchar_t **program,XrOsProcessRefusal *refused) {
    if(proc_exact_program(*program))return;
    wchar_t *found=wcspbrk(*program,L"\\/:")?owned_process_complete(text,*program):
        owned_process_search(text,*program,owned_process_path_variable(environment));
    if(!found){if(text->status==XR_PROC_OK)*refused=XR_OS_PROCESS_NOT_FOUND;return;}
    proc_free(text,*program);*program=found;
}
