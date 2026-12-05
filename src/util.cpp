// 基础工具：日志、坐标
#include "app.h"
#include <psapi.h>
#include <cstdio>
#include <cstdarg>

static void GetExeDir(wchar_t* out, size_t cch)
{
    GetModuleFileNameW(nullptr, out, (DWORD)cch);
    wchar_t* p = wcsrchr(out, L'\\');
    if (p) *p = L'\0';
}

void LogF(const char* fmt, ...)
{
    wchar_t dir[MAX_PATH];
    GetExeDir(dir, MAX_PATH);
    wchar_t path[MAX_PATH];
    swprintf_s(path, L"%s\\s1-metrics.log", dir);

    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a") != 0 || !f) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void LogMem(const char* tag)
{
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
        LogF("%s | workingSet=%.2f MB  private=%.2f MB", tag,
             pmc.WorkingSetSize / 1048576.0, pmc.PrivateUsage / 1048576.0);
    }
}
