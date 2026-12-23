/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_xir_sysroot_windows.inc.c - Local Windows file and directory leases
 */
_Static_assert(XTC_XIR_TARGET_PATH_LIMIT * sizeof(wchar_t) >= 65536,
    "The input scratch buffer must cover every hash read");
static bool sysroot_length(XtcXirLeaseStorage *storage, const wchar_t *text, size_t *length) {
    for (size_t i = 0; i < XTC_XIR_TARGET_PATH_LIMIT; ++i) {
        if (storage->status != XR_XIR_TARGET_OK) return false;
        if (!text[i]) { *length = i; return true; }
    }
    return xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET);
}
static bool sysroot_error(XtcXirLeaseStorage *storage, DWORD error) {
    XrXirTargetStatus status = error == ERROR_NOT_ENOUGH_MEMORY || error == ERROR_OUTOFMEMORY ?
        XR_XIR_TARGET_OUT_OF_MEMORY : error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ?
        XR_XIR_TARGET_UNRESOLVED : error == ERROR_NO_UNICODE_TRANSLATION || error == ERROR_INVALID_NAME ?
        XR_XIR_TARGET_INVALID : XR_XIR_TARGET_IO;
    return xtc_xir_target_fail(storage, status);
}
/* DOS aliases name the same entry but differ from its handle's normalized
 * spelling. Expand them before the ancestor walk; every expanded component
 * still has to pass the retained-handle identity and no-reparse checks. */
static wchar_t *sysroot_expand_alias(XtcXirLeaseStorage *storage, wchar_t *path) {
    if (!wcschr(path, L'~')) return path;
    DWORD capacity = GetLongPathNameW(path, NULL, 0);
    if (!capacity) { sysroot_error(storage, GetLastError()); return NULL; }
    if (capacity > XTC_XIR_TARGET_PATH_LIMIT) {
        xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET); return NULL;
    }
    wchar_t *expanded = xtc_xir_target_allocate(storage, (size_t)capacity * sizeof(*expanded));
    if (!expanded) return NULL;
    DWORD length = GetLongPathNameW(path, expanded, capacity);
    if (!length) { sysroot_error(storage, GetLastError()); return NULL; }
    if (length >= capacity) { xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET); return NULL; }
    return expanded;
}
static wchar_t *sysroot_path(XtcXirLeaseStorage *storage, const char *input, bool directory) {
    char *text = xtc_xir_target_text(storage, input);
    if (!text) return NULL;
    size_t length;
    if (!xtc_xir_target_length(storage, text, &length) || storage->status != XR_XIR_TARGET_OK) return NULL;
    if (length < 3 || text[1] != ':' || (text[2] != '/' && text[2] != '\\') ||
        !((text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z'))) {
        xtc_xir_target_fail(storage, XR_XIR_TARGET_UNSUPPORTED); return NULL;
    }
    if (length > XTC_XIR_TARGET_PATH_LIMIT * 4) { xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET); return NULL; }
    if (storage->status != XR_XIR_TARGET_OK) return NULL;
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, NULL, 0);
    if (count <= 0) { sysroot_error(storage, GetLastError()); return NULL; }
    if ((uint32_t)count + 5 >= XTC_XIR_TARGET_PATH_LIMIT) {
        xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET); return NULL;
    }
    wchar_t *path = xtc_xir_target_allocate(storage, ((size_t)count + 5) * sizeof(*path));
    if (!path) return NULL;
    if (storage->status != XR_XIR_TARGET_OK) return NULL;
    memcpy(path, L"\\\\?\\", 4 * sizeof(*path));
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, path + 4, count) != count) {
        sysroot_error(storage, GetLastError()); return NULL;
    }
    for (int i = 4; i < count + 4; ++i) {
        if (storage->status != XR_XIR_TARGET_OK) return NULL;
        if (path[i] == '/') path[i] = '\\';
    }
    if (directory && count == 3) return path;
    size_t start = 7;
    for (size_t i = 7; i <= (size_t)count + 4; ++i) {
        if (storage->status != XR_XIR_TARGET_OK) return NULL;
        wchar_t c = path[i];
        if (!c || c == '\\') {
            size_t part = i - start;
            if (!part || path[i - 1] == '.' || path[i - 1] == ' ') {
                xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID); return NULL;
            }
            start = i + 1;
        } else if (c < 32 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID); return NULL;
        }
    }
    return sysroot_expand_alias(storage, path);
}
static bool sysroot_same_path(XtcXirLeaseStorage *storage, const wchar_t *left,
    const wchar_t *right, bool *same) {
    if (storage->status != XR_XIR_TARGET_OK) return false;
    int comparison=CompareStringOrdinal(left,-1,right,-1,TRUE);
    if (!comparison) {
        DWORD error=GetLastError();
        return xtc_xir_target_fail(storage,error==ERROR_NOT_ENOUGH_MEMORY||error==ERROR_OUTOFMEMORY?
            XR_XIR_TARGET_OUT_OF_MEMORY:XR_XIR_TARGET_IO);
    }
    *same=comparison==CSTR_EQUAL;return true;
}
static bool sysroot_check_handle(XtcXirLeaseStorage *storage, HANDLE handle,
    const wchar_t *expected, bool directory) {
    if (storage->status != XR_XIR_TARGET_OK) return false;
    BY_HANDLE_FILE_INFORMATION info = {0};
    if (!GetFileInformationByHandle(handle, &info)) return sysroot_error(storage, GetLastError());
    if (storage->status != XR_XIR_TARGET_OK) return false;
    SetLastError(NO_ERROR); DWORD kind = GetFileType(handle);
    if (kind == FILE_TYPE_UNKNOWN && GetLastError() != NO_ERROR) return sysroot_error(storage, GetLastError());
    if (kind != FILE_TYPE_DISK || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory)
        return xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID);
    if (storage->status != XR_XIR_TARGET_OK) return false;
    DWORD capacity = GetFinalPathNameByHandleW(handle, NULL, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!capacity) return sysroot_error(storage, GetLastError());
    if (capacity > XTC_XIR_TARGET_PATH_LIMIT) return xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET);
    if (storage->status != XR_XIR_TARGET_OK) return false;
    DWORD count = GetFinalPathNameByHandleW(handle, storage->scratch, capacity,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!count) return sysroot_error(storage, GetLastError());
    if (count >= capacity) return xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET);
    storage->scratch_length = count;
    if (storage->status != XR_XIR_TARGET_OK) return false;
    bool same=false;
    if (!sysroot_same_path(storage,expected,storage->scratch,&same))return false;
    if (!same)
        return xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID);
    return true;
}
static bool sysroot_id(XtcXirLeaseStorage *storage, HANDLE handle, uint64_t *volume, uint8_t id[16]) {
    FILE_ID_INFO identity = {0};
    if (storage->status != XR_XIR_TARGET_OK) return false;
    if (!GetFileInformationByHandleEx(handle, FileIdInfo, &identity, sizeof(identity))) {
        DWORD error = GetLastError();
        if (error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_PARAMETER)
            return xtc_xir_target_fail(storage, XR_XIR_TARGET_UNSUPPORTED);
        return sysroot_error(storage, error);
    }
    if (storage->status != XR_XIR_TARGET_OK) return false;
    *volume = identity.VolumeSerialNumber; memcpy(id, identity.FileId.Identifier, 16); return true;
}
static XtcXirLock *sysroot_lock(XtcXirLeaseStorage *storage, const wchar_t *path, size_t length, bool directory) {
    for (XtcXirLock *p = storage->locks; p; p = p->next) {
        if (storage->status != XR_XIR_TARGET_OK) return NULL;
        bool same=false;
        if (!sysroot_same_path(storage,path,p->path,&same))return NULL;
        if (!same)continue;
        if (!directory) xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID);
        return directory ? p : NULL;
    }
    XtcXirLock *lock = xtc_xir_target_allocate(storage, sizeof(*lock) + (length + 1) * sizeof(*path));
    if (!lock) return NULL;
    lock->path = (wchar_t *)(lock + 1);
    if (storage->status != XR_XIR_TARGET_OK) return NULL;
    memcpy(lock->path, path, (length + 1) * sizeof(*path));
    if (storage->status != XR_XIR_TARGET_OK) return NULL;
    HANDLE handle = CreateFileW(path, directory ? FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY : GENERIC_READ,
        FILE_SHARE_READ | (directory ? FILE_SHARE_WRITE : 0), NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS |
        (directory ? 0 : FILE_FLAG_SEQUENTIAL_SCAN), NULL);
    if (handle == INVALID_HANDLE_VALUE) { sysroot_error(storage, GetLastError()); return NULL; }
    lock->handle = handle; lock->next = storage->locks; storage->locks = lock;
    if (!sysroot_check_handle(storage, handle, path, directory)) return NULL;
    /* Input files are accepted only from volumes with 128-bit file identities. */
    uint64_t volume; uint8_t id[16];
    if (!directory && !sysroot_id(storage, handle, &volume, id)) return NULL;
    return lock;
}
static const char *sysroot_canonical_text(XtcXirLeaseStorage *storage) {
    const wchar_t *path = storage->scratch + 4;
    size_t length = storage->scratch_length - 4;
    if (storage->status != XR_XIR_TARGET_OK) return NULL;
    int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, (int)length, NULL, 0, NULL, NULL);
    if (bytes <= 0) { sysroot_error(storage, GetLastError()); return NULL; }
    char *output = xtc_xir_target_allocate(storage, (size_t)bytes + 1);
    if (!output) return NULL;
    if (storage->status != XR_XIR_TARGET_OK) return NULL;
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, (int)length, output, bytes, NULL, NULL) != bytes) {
        sysroot_error(storage, GetLastError()); return NULL;
    }
    for (int i = 0; i < bytes; ++i) {
        if (storage->status != XR_XIR_TARGET_OK) return NULL;
        if (output[i] == '\\') output[i] = '/';
    }
    return output;
}
static bool sysroot_hash(XtcXirLeaseStorage *storage, XtcXirLock *lock, XtcXirFileFacts *file) {
    LARGE_INTEGER size = {0};
    if (storage->status != XR_XIR_TARGET_OK) return false;
    if (!GetFileSizeEx(lock->handle, &size)) return sysroot_error(storage, GetLastError());
    if (size.QuadPart < 0) return xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID);
    file->length = (uint64_t)size.QuadPart;
    if (storage->status != XR_XIR_TARGET_OK) return false;
    XrSHA256Context hash; xr_sha256_init(&hash);
    uint64_t left = file->length;
    while (left) {
        DWORD amount = (DWORD)(left > 65536 ? 65536 : left), actual = 0;
        if (storage->status != XR_XIR_TARGET_OK) return false;
        if (!ReadFile(lock->handle, storage->scratch, amount, &actual, NULL)) return sysroot_error(storage, GetLastError());
        if (actual != amount) return xtc_xir_target_fail(storage, XR_XIR_TARGET_IO);
        if (storage->status != XR_XIR_TARGET_OK) return false;
        xr_sha256_update(&hash, (const uint8_t *)storage->scratch, actual); left -= actual;
    }
    if (storage->status != XR_XIR_TARGET_OK) return false;
    xr_sha256_final(&hash, file->digest);
    return true;
}
static bool sysroot_open_path(XtcXirLeaseStorage *storage, const char *input, bool directory,
    const char **canonical, XtcXirLock **output) {
    wchar_t *path = sysroot_path(storage, input, directory);
    if (!path) return false;
    size_t length;
    if (!sysroot_length(storage, path, &length)) return false;
    wchar_t first = path[7]; path[7] = 0;
    XtcXirLock *root = sysroot_lock(storage, path, 7, true); path[7] = first;
    if (!root) return false;
    for (size_t i = 7; i < length; ++i) {
        if (storage->status != XR_XIR_TARGET_OK) return false;
        if (path[i] != '\\') continue;
        path[i] = 0; XtcXirLock *ancestor = sysroot_lock(storage, path, i, true); path[i] = '\\';
        if (!ancestor) return false;
    }
    XtcXirLock *lock = sysroot_lock(storage, path, length, directory);
    if (!lock) return false;
    /* The final directory may already be an ancestor lease. Refresh scratch
     * from that actual handle before deriving its canonical text. */
    if (directory && !sysroot_check_handle(storage, lock->handle, path, true)) return false;
    *canonical = sysroot_canonical_text(storage);
    if (!*canonical) return false;
    *output = lock;
    return true;
}
static void sysroot_close(XtcXirLeaseStorage *storage) {
    for (XtcXirLock *lock = storage->locks; lock; lock = lock->next)
        XR_CHECK(CloseHandle(lock->handle), "Owned target input handle could not be closed");
}
