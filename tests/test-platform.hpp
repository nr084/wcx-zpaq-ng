// Compiled only by build.ps1 -TestPlatform into a separate test directory.
#pragma once
#include <windows.h>
#include <cwchar>

inline BOOL test_write_file(HANDLE file, LPCVOID bytes, DWORD count, LPDWORD written, LPOVERLAPPED overlap) {
    wchar_t mode[16] = {};
    if (GetEnvironmentVariableW(L"ZPAQ_TEST_WRITE_FAILURE", mode, 16)) {
        LARGE_INTEGER zero = {}, position = {}, size = {};
        if (SetFilePointerEx(file, zero, &position, FILE_CURRENT) && GetFileSizeEx(file, &size)) {
            const bool commit = position.QuadPart < size.QuadPart;
            if ((!wcscmp(mode,L"data") && !commit) || (!wcscmp(mode,L"header") && commit)) {
                *written = 0;
                SetLastError(ERROR_DISK_FULL);
                return FALSE;
            }
        }
    }
    return WriteFile(file,bytes,count,written,overlap);
}

inline BOOL test_read_file(HANDLE file, LPVOID buf, DWORD count, LPDWORD read, LPOVERLAPPED overlap) {
    wchar_t mode[16], path[1024];
    if (GetEnvironmentVariableW(L"ZPAQ_TEST_READ_FAILURE", mode, 16)) {
        const DWORD length = GetFinalPathNameByHandleW(file,path,1024,0);
        if (length < 1024 && ((length >= 8 && !_wcsicmp(path+length-8,L"\\new.bin")) || (!wcscmp(mode,L"archive") && length >= 5 && !_wcsicmp(path+length-5,L".zpaq")))) {
            *read = 0;
            SetLastError(ERROR_READ_FAULT);
            return FALSE;
        }
    }
    return ReadFile(file,buf,count,read,overlap);
}

inline BOOL test_seek(HANDLE file, LARGE_INTEGER move, PLARGE_INTEGER position, DWORD method) {
    wchar_t value[16];
    if (method == FILE_END && GetEnvironmentVariableW(L"ZPAQ_TEST_SEEK_FAILURE",value,16)) {
        SetLastError(ERROR_SEEK);
        return FALSE;
    }
    return SetFilePointerEx(file,move,position,method);
}

inline int test_message(HWND parent, LPCWSTR text, LPCWSTR caption, UINT type) {
    wchar_t mode[16];
    if (GetEnvironmentVariableW(L"ZPAQ_TEST_PROFILE_FAILURE",mode,16) && caption && !wcscmp(caption,L"ZPAQ-ng: cannot save profile")) {
        SetEnvironmentVariableW(L"ZPAQ_TEST_PROFILE_REPORTED",L"1");
        PostMessageW(parent, WM_COMMAND, IDCANCEL, 0);
        return IDOK;
    }
    if ((GetEnvironmentVariableW(L"ZPAQ_TEST_WRITE_FAILURE", mode, 16) || GetEnvironmentVariableW(L"ZPAQ_TEST_READ_FAILURE", mode, 16) || GetEnvironmentVariableW(L"ZPAQ_TEST_THREAD_FAILURE", mode, 16) || GetEnvironmentVariableW(L"ZPAQ_TEST_FLUSH_FAILURE", mode, 16)) && (type & MB_TYPEMASK) == MB_OK)
        return IDOK;
    return MessageBoxW(parent,text,caption,type);
}

inline BOOL test_local_time(const TIME_ZONE_INFORMATION* zone, const SYSTEMTIME* utc, SYSTEMTIME* local) {
    wchar_t value[16];
    if (!zone && GetEnvironmentVariableW(L"ZPAQ_TEST_ZONE_BIAS",value,16)) {
        TIME_ZONE_INFORMATION selected = {};
        selected.Bias = static_cast<LONG>(wcstol(value,nullptr,10));
        return SystemTimeToTzSpecificLocalTime(&selected,utc,local);
    }
    return SystemTimeToTzSpecificLocalTime(zone,utc,local);
}

inline HANDLE test_start_thread(const wchar_t* role, LPTHREAD_START_ROUTINE fn, void* job) {
    wchar_t mode[32] = {};
    static volatile LONG failedWriter = 0;
    GetEnvironmentVariableW(L"ZPAQ_TEST_THREAD_FAILURE", mode, 32);
    if (!wcscmp(role, mode) || (!wcscmp(mode,L"writer-once") && !wcscmp(role,L"writer") &&
            InterlockedCompareExchange(&failedWriter,1,0)==0)) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    return CreateThread(nullptr, 0, fn, job, 0, nullptr);
}
inline BOOL test_flush(HANDLE file) {
    wchar_t mode[32] = {};
    if (GetEnvironmentVariableW(L"ZPAQ_TEST_FLUSH_FAILURE", mode, 32)) {
        LARGE_INTEGER zero = {}, pos = {}, size = {};
        if (SetFilePointerEx(file, zero, &pos, FILE_CURRENT) && GetFileSizeEx(file, &size) &&
            !wcscmp(mode, pos.QuadPart == size.QuadPart ? L"blocks" : L"commit")) {
            SetLastError(ERROR_WRITE_FAULT);
            return FALSE;
        }
    }
    return FlushFileBuffers(file);
}
inline HANDLE test_semaphore(LPSECURITY_ATTRIBUTES attrs,LONG initial,LONG maximum,LPCWSTR name) {
    wchar_t mode[32] = {};
    if (GetEnvironmentVariableW(L"ZPAQ_TEST_THREAD_FAILURE",mode,32) && !wcscmp(mode,L"semaphore")) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    return CreateSemaphoreW(attrs,initial,maximum,name);
}
#define CreateSemaphoreW test_semaphore
#define ZPAQ_START_THREAD(role, fn, job) test_start_thread(role, fn, job)
#define FlushFileBuffers test_flush
#define SetFilePointerEx test_seek
#define ReadFile test_read_file
#define WriteFile test_write_file
#define MessageBoxW test_message
#define SystemTimeToTzSpecificLocalTime test_local_time
