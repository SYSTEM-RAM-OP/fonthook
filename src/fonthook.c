#include <windows.h>
#include <wchar.h>
#include <wctype.h>
#include <string.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

typedef HANDLE(WINAPI* CreateFileW_t)(LPCWSTR, DWORD, DWORD,
        LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static CreateFileW_t s_origCreateFileW = NULL;

static HMODULE g_self = NULL;

static void RawLog(const char *msg)
{
    HANDLE h = CreateFileW(L"D:\\inject\\fonthook_debug.log",
                           FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, msg, (DWORD)strlen(msg), &w, NULL);
        WriteFile(h, "\r\n", 2, &w, NULL);
        CloseHandle(h);
    }
}

void RawLogPub(const char *msg) { RawLog(msg); }

void InstallCustomFontPack(void);

void GetDllDirW(WCHAR *out, int cap)
{
    if (!g_self) { wcsncpy(out, L"D:\\inject", cap - 1); out[cap - 1] = 0; return; }
    DWORD n = GetModuleFileNameW(g_self, out, cap);
    if (n == 0 || n >= (DWORD)cap) { wcsncpy(out, L"D:\\inject", cap - 1); out[cap - 1] = 0; return; }
    WCHAR *s = wcsrchr(out, L'\\');
    if (s) *s = 0;
}

static WCHAR g_customFont[MAX_PATH] = L"D:\\inject\\myfont.ttf";

#ifdef _MSC_VER
#define THREAD_LOCAL __declspec(thread)
#else
#define THREAD_LOCAL __thread
#endif

static THREAD_LOCAL int s_inHook = 0;

static int s_callCount = 0;

static void LogMsg(const char* fmt, ...);

static int IsUnderGameDir(const WCHAR* lower)
{
    static WCHAR cached[MAX_PATH];
    static int cachedLen = -1;
    int i;

    if (cachedLen < 0) {
        WCHAR cwd[MAX_PATH];
        DWORD n = GetCurrentDirectoryW(MAX_PATH, cwd);
        if (n == 0 || n >= MAX_PATH) {
            cachedLen = 0;
            cached[0] = 0;
        } else {
            for (i = 0; i < (int)n; i++) cached[i] = (WCHAR)towlower(cwd[i]);
            cached[n] = 0;
            cachedLen = (int)n;
        }
    }
    if (cachedLen <= 0) return 0;
    return wcsncmp(lower, cached, (size_t)cachedLen) == 0;
}

static int IsFontFile(const WCHAR* path)
{
    WCHAR lower[MAX_PATH];
    int i, len;

    if (path == NULL) return 0;
    len = (int)wcslen(path);
    if (len >= MAX_PATH) len = MAX_PATH - 1;
    for (i = 0; i < len; i++)
        lower[i] = (WCHAR)towlower(path[i]);
    lower[len] = 0;

    if (wcsstr(lower, L".ttf") == NULL && wcsstr(lower, L".otf") == NULL)
        return 0;

    if (wcsstr(lower, L"\\windows\\") != NULL)
        return 0;

    if (!IsUnderGameDir(lower))
        return 0;

    if (wcsstr(lower, L"\\font\\") != NULL || wcsstr(lower, L"\\fonts\\") != NULL)
        return 1;

    return 0;
}

HANDLE WINAPI MyCreateFileW(LPCWSTR lpFileName, DWORD dwDesiredAccess,
        DWORD dwShareMode, LPSECURITY_ATTRIBUTES lpSecurityAttributes,
        DWORD dwCreationDisposition, DWORD dwFlagsAndAttributes,
        HANDLE hTemplateFile)
{
    HANDLE h;
    char pathbuf[MAX_PATH];

    s_callCount++;

    if (s_callCount <= 8) {
        wcstombs(pathbuf, lpFileName ? lpFileName : L"", MAX_PATH);
        LogMsg("[fonthook] MyCreateFileW 调用 #%d: %s", s_callCount, pathbuf);
    }

    if (!s_inHook && IsFontFile(lpFileName)) {
        wcstombs(pathbuf, lpFileName, MAX_PATH);
        LogMsg("[fonthook] 命中字体请求: %s", pathbuf);
        s_inHook = 1;
        h = CreateFileW(g_customFont, dwDesiredAccess, dwShareMode,
                lpSecurityAttributes, dwCreationDisposition,
                dwFlagsAndAttributes, hTemplateFile);
        s_inHook = 0;
        if (h != INVALID_HANDLE_VALUE) {
            LogMsg("[fonthook] 已用自定义字体顶替: %s", pathbuf);
            return h;
        }

        LogMsg("[fonthook] 自定义字体打开失败，回退原函数: %s", pathbuf);
    }
    return s_origCreateFileW(lpFileName, dwDesiredAccess, dwShareMode,
            lpSecurityAttributes, dwCreationDisposition,
            dwFlagsAndAttributes, hTemplateFile);
}

typedef BOOL(WINAPI* K32EnumProcessModules_t)(HANDLE, HMODULE*, DWORD, PDWORD);

static int PatchModuleIat(HMODULE mod, HMODULE self)
{
    BYTE* base = (BYTE*)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    IMAGE_NT_HEADERS64* nt;
    IMAGE_IMPORT_DESCRIPTOR* imp;
    DWORD impRva, sizeOfImage, i;
    int patched = 0;

    if (mod == self) return 0;
    if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    if (dos->e_lfanew <= 0 || (DWORD)dos->e_lfanew > 0x1000) return 0;

    nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;

    sizeOfImage = nt->OptionalHeader.SizeOfImage;
    if (sizeOfImage < 0x1000 || sizeOfImage > 0x40000000) return 0;

    impRva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (impRva == 0 || impRva >= sizeOfImage) return 0;
    imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + impRva);

    for (i = 0; i < 4096 && imp[i].Name; i++) {
        char* dllName;
        IMAGE_THUNK_DATA64* ilt = NULL;
        IMAGE_THUNK_DATA64* iat;
        DWORD t;

        if ((BYTE*)&imp[i] >= base + sizeOfImage) break;
        if (imp[i].Name >= sizeOfImage) break;
        dllName = (char*)(base + imp[i].Name);
        if (_stricmp(dllName, "kernel32.dll") != 0) continue;
        if (imp[i].FirstThunk == 0 || imp[i].FirstThunk >= sizeOfImage) continue;
        iat = (IMAGE_THUNK_DATA64*)(base + imp[i].FirstThunk);

        if (imp[i].OriginalFirstThunk != 0 &&
            imp[i].OriginalFirstThunk < sizeOfImage)
            ilt = (IMAGE_THUNK_DATA64*)(base + imp[i].OriginalFirstThunk);

        for (t = 0; t < 8192 && iat[t].u1.AddressOfData; t++) {
            DWORD oldProtect = 0;
            int hit = 0;

            if ((BYTE*)&iat[t] >= base + sizeOfImage) break;

            if (ilt != NULL) {
                IMAGE_IMPORT_BY_NAME* ibh;
                LPCSTR name;
                if ((ilt[t].u1.Ordinal & 0x80000000) != 0) continue;
                if (ilt[t].u1.AddressOfData >= sizeOfImage) continue;
                ibh = (IMAGE_IMPORT_BY_NAME*)(base + ilt[t].u1.AddressOfData);
                name = (LPCSTR)ibh->Name;

                if (_stricmp(name, "CreateFileW") == 0 &&
                    iat[t].u1.AddressOfData != (ULONGLONG)(ULONG_PTR)MyCreateFileW)
                    hit = 1;
            } else {

                if (iat[t].u1.AddressOfData == (ULONGLONG)(ULONG_PTR)s_origCreateFileW)
                    hit = 1;
            }
            if (!hit) continue;

            if (!VirtualProtect(&iat[t], sizeof(iat[t]),
                    PAGE_EXECUTE_READWRITE, &oldProtect))
                continue;
            iat[t].u1.AddressOfData = (ULONGLONG)(ULONG_PTR)MyCreateFileW;
            VirtualProtect(&iat[t], sizeof(iat[t]), oldProtect, &oldProtect);
            patched++;
        }
    }
    return patched;
}

static int IsPatchTarget(const WCHAR* name)
{
    static const WCHAR* allow[] = {
        L"nio.dll", L"java.dll", L"net.dll", L"zip.dll",
        L"jimage.dll", L"management.dll", L"instrument.dll", NULL
    };
    int i;
    for (i = 0; allow[i]; i++)
        if (_wcsicmp(name, allow[i]) == 0) return 1;
    return 0;
}

static int PatchAllModules(HMODULE self)
{
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    K32EnumProcessModules_t enumProc =
        (K32EnumProcessModules_t)GetProcAddress(k32, "K32EnumProcessModules");
    HMODULE* modules = NULL;
    DWORD needed = 0;
    DWORD count = 0;
    DWORD i;
    int total = 0;

    if (!enumProc) {
        LogMsg("[fonthook] 取 K32EnumProcessModules 失败");
        return 0;
    }
    if (!enumProc(GetCurrentProcess(), NULL, 0, &needed) || needed == 0) {
        LogMsg("[fonthook] K32EnumProcessModules 探测失败");
        return 0;
    }

    modules = (HMODULE*)VirtualAlloc(NULL, needed, MEM_COMMIT | MEM_RESERVE,
                                     PAGE_READWRITE);
    if (!modules) {
        LogMsg("[fonthook] VirtualAlloc 失败");
        return 0;
    }

    if (enumProc(GetCurrentProcess(), modules, needed, &count)) {
        LogMsg("[fonthook] 共 %u 个模块，只给白名单模块打补丁", count);
        for (i = 0; i < count; i++) {
            WCHAR wpath[MAX_PATH];
            const WCHAR* wbase;
            char name[MAX_PATH];
            int r;

            if (!GetModuleFileNameW(modules[i], wpath, MAX_PATH)) continue;
            wbase = wcsrchr(wpath, L'\\');
            wbase = wbase ? wbase + 1 : wpath;
            if (!IsPatchTarget(wbase)) continue;

            WideCharToMultiByte(CP_ACP, 0, wbase, -1, name, MAX_PATH, NULL, NULL);
            LogMsg("[fonthook] 打补丁: %s (%p)", name, (void*)modules[i]);
            r = PatchModuleIat(modules[i], self);
            if (r > 0) {
                total += r;
                LogMsg("[fonthook] 模块 %s 补丁 %d 处", name, r);
            }
        }
        LogMsg("[fonthook] 补丁统计：成功 %d 处", total);
    } else {
        LogMsg("[fonthook] K32EnumProcessModules 枚举失败");
    }

    VirtualFree(modules, 0, MEM_RELEASE);
    return total;
}

static void FixExecutablePermissions(HMODULE self);

__declspec(dllexport) int FonthookStart(void);

static void LogMsg(const char* fmt, ...)
{
    char buf[512];
    va_list ap;
    FILE* f;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    f = fopen("D:\\inject\\fonthook_debug.log", "a");
    if (f) {
        fputs(buf, f);
        fputc('\n', f);
        fclose(f);
    }
}

static void FixExecutablePermissions(HMODULE self)
{
    PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)self;
    PIMAGE_NT_HEADERS64 nt;
    PIMAGE_SECTION_HEADER sec;
    DWORD i, n;

    if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    if (dos->e_lfanew <= 0 || (DWORD)dos->e_lfanew > 0x1000) return;
    nt = (PIMAGE_NT_HEADERS64)((BYTE*)self + dos->e_lfanew);
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE) return;

    sec = IMAGE_FIRST_SECTION(nt);
    n = nt->FileHeader.NumberOfSections;
    for (i = 0; i < n; i++) {
        DWORD oldProtect = 0;
        LPVOID secAddr;
        SIZE_T secSize;

        if ((sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
            continue;
        secAddr = (LPVOID)((BYTE*)self + sec[i].VirtualAddress);
        secSize = sec[i].Misc.VirtualSize;
        if (secSize == 0) secSize = sec[i].SizeOfRawData;

        if (!VirtualProtect(secAddr, secSize, PAGE_EXECUTE_READ, &oldProtect))
            VirtualProtect(secAddr, secSize, PAGE_EXECUTE_READWRITE, &oldProtect);
    }
    FlushInstructionCache(GetCurrentProcess(), self,
                          nt->OptionalHeader.SizeOfImage);
}

static LONG s_watchStarted = 0;

static int PatchByName(const wchar_t* name)
{
    HMODULE m = GetModuleHandleW(name);
    char an[MAX_PATH];
    int r;

    if (!m) return 0;
    r = PatchModuleIat(m, g_self);
    if (r > 0) {
        WideCharToMultiByte(CP_ACP, 0, name, -1, an, MAX_PATH, NULL, NULL);
        LogMsg("[fonthook] 延迟补丁: %s (%p) 共 %d 处", an, (void*)m, r);
    }
    return r;
}

static DWORD WINAPI WatchThread(LPVOID p)
{
    static const wchar_t* names[] = {
        L"nio.dll", L"java.dll", L"net.dll", L"zip.dll",
        L"jimage.dll", L"management.dll", L"instrument.dll", L"jli.dll",
        L"zipfs.dll", L"extnet.dll"
    };
    int i, round;

    (void)p;
    RawLog("[fonthook] 监视线程启动");
    for (round = 0; round < 720; round++) {
        for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
            PatchByName(names[i]);
        Sleep(250);
    }
    RawLog("[fonthook] 监视线程结束");
    return 0;
}

static void ResolveFontPath(void)
{
    WCHAR self[MAX_PATH];
    WCHAR cand[MAX_PATH];
    WCHAR* p;
    char buf[MAX_PATH];

    if (GetModuleFileNameW(g_self, self, MAX_PATH)) {
        p = wcsrchr(self, L'\\');
        if (p) {
            *(p + 1) = 0;
            wcsncpy(cand, self, MAX_PATH - 1);
            cand[MAX_PATH - 1] = 0;
            wcsncat(cand, L"myfont.ttf", MAX_PATH - wcslen(cand) - 1);
            if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
                wcsncpy(g_customFont, cand, MAX_PATH - 1);
                g_customFont[MAX_PATH - 1] = 0;
            }
        }
    }
    wcstombs(buf, g_customFont, MAX_PATH);
    LogMsg("[fonthook] 自定义字体路径 = %s", buf);
}

__declspec(dllexport) int FonthookStart(void)
{
    HMODULE k32;

    LogMsg("[fonthook] FonthookStart 进入, self=%p", (void*)g_self);
    FixExecutablePermissions(g_self);
    ResolveFontPath();

    k32 = GetModuleHandleW(L"kernel32.dll");
    s_origCreateFileW = (CreateFileW_t)GetProcAddress(k32, "CreateFileW");
    LogMsg("[fonthook] origCreateFileW=%p", (void*)s_origCreateFileW);
    if (!s_origCreateFileW) return 0;

    LogMsg("[fonthook] 开始打 IAT 补丁");
    PatchAllModules(g_self);
    LogMsg("[fonthook] IAT 补丁完成");

    if (InterlockedCompareExchange(&s_watchStarted, 1, 0) == 0)
        CreateThread(NULL, 0, WatchThread, NULL, 0, NULL);

    return 1;
}

__declspec(dllexport) int __stdcall Agent_OnLoad(void *vm, char *options, void *reserved)
{
    (void)vm;
    (void)options;
    (void)reserved;
    RawLog("[fonthook] Agent_OnLoad 触发（JVMTI -agentpath）");
    FonthookStart();

    InstallCustomFontPack();
    return 0;
}

__declspec(dllexport) int __stdcall Agent_OnAttach(void *vm, char *options, void *reserved)
{
    (void)vm;
    (void)options;
    (void)reserved;
    RawLog("[fonthook] Agent_OnAttach 触发（动态附加）");
    FonthookStart();
    return 0;
}

__declspec(dllexport) void __stdcall Agent_OnUnload(void *vm)
{
    (void)vm;
    RawLog("[fonthook] Agent_OnUnload");
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved)
{
    (void)reserved;

    if (reason == DLL_PROCESS_ATTACH) {
        g_self = (HMODULE)hInst;
        RawLog("[fonthook] DllMain 进入 (ATTACH)");
        DisableThreadLibraryCalls(hInst);
        RawLog("[fonthook] DllMain 完成");
    }
    return TRUE;
}
