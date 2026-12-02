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

inline int test_message(HWND parent, LPCWSTR text, LPCWSTR caption, UINT type) {
    wchar_t mode[16];
    if (GetEnvironmentVariableW(L"ZPAQ_TEST_WRITE_FAILURE", mode, 16) && (type & MB_TYPEMASK) == MB_OK)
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

#define WriteFile test_write_file
#define MessageBoxW test_message
#define SystemTimeToTzSpecificLocalTime test_local_time
