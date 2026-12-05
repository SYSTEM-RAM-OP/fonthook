#include <windows.h>
#include <wchar.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>

long inflate_raw(const unsigned char *src, size_t srclen,
                 unsigned char *dst, size_t dstcap);

extern void RawLogPub(const char *msg);

extern void GetDllDirW(WCHAR *out, int cap);

static void PLog(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    RawLogPub(buf);
}

static void GetGameDirW(WCHAR *out, int cap)
{
    DWORD n = GetCurrentDirectoryW(cap, out);
    if (n == 0 || n >= (DWORD)cap) {
        WCHAR *cl = GetCommandLineW();
        WCHAR *p = wcsstr(cl, L"--gameDir");
        if (p) {
            p += wcslen(L"--gameDir");
            while (*p == L' ') p++;
            if (*p == L'=') { p++; while (*p == L' ') p++; }
            if (*p == L'"') {
                p++; WCHAR *e = wcschr(p, L'"');
                int l = (int)(e ? e - p : wcslen(p));
                if (l > cap - 1) l = cap - 1;
                wcsncpy(out, p, l); out[l] = 0;
                return;
            }
            wcsncpy(out, p, cap - 1); out[cap - 1] = 0;
            return;
        }
        wcsncpy(out, L"C:\\", cap - 1); out[cap - 1] = 0;
    }
}

static unsigned ReadU16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static unsigned ReadU32(const unsigned char *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
}

static unsigned char *ReadWholeFile(const WCHAR *path, size_t *len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 22 || sz.QuadPart > (1 << 30)) {
        CloseHandle(h); return NULL;
    }
    size_t size = (size_t)sz.QuadPart;
    unsigned char *buf = (unsigned char *)malloc(size);
    if (!buf) { CloseHandle(h); return NULL; }
    DWORD got = 0, total = 0;
    while (total < size) {
        if (!ReadFile(h, buf + total, (DWORD)(size - total > 1 << 20 ? 1 << 20 : size - total), &got, NULL) || got == 0)
            break;
        total += got;
    }
    CloseHandle(h);
    if (total != size) { free(buf); return NULL; }
    *len = size;
    return buf;
}

static int FindVersionJsonDeflate(const WCHAR *jarPath,
                                  unsigned char **out, size_t *outLen,
                                  unsigned *outMethod)
{
    size_t fileSize;
    unsigned char *f = ReadWholeFile(jarPath, &fileSize);
    if (!f) return 0;
    int ok = 0;
    *out = NULL; *outLen = 0;
    if (outMethod) *outMethod = 8;
    if (fileSize < 22) { free(f); return 0; }

    long eocd = -1;
    for (long i = (long)fileSize - 22; i >= 0; i--) {
        if (f[i] == 0x50 && f[i + 1] == 0x4b && f[i + 2] == 0x05 && f[i + 3] == 0x06) { eocd = i; break; }
    }
    if (eocd < 0) { free(f); return 0; }

    unsigned cdCount = ReadU16(f + eocd + 10);
    unsigned cdOffset = ReadU32(f + eocd + 16);
    (void)cdCount;

    size_t p = cdOffset;
    size_t n = 0;
    while (p + 46 <= fileSize) {
        if (f[p] != 0x50 || f[p + 1] != 0x4b || f[p + 2] != 0x01 || f[p + 3] != 0x02) break;
        unsigned method   = ReadU16(f + p + 10);
        unsigned csize    = ReadU32(f + p + 20);
        unsigned nlen     = ReadU16(f + p + 28);
        unsigned elen     = ReadU16(f + p + 30);
        unsigned lho      = ReadU32(f + p + 42);
        char name[512];
        if (nlen < sizeof(name)) {
            for (unsigned k = 0; k < nlen; k++) name[k] = (char)f[p + 46 + k];
            name[nlen] = 0;
            if (strcmp(name, "version.json") == 0 && (method == 8 || method == 0)) {

                if (lho + 30 + nlen + elen + csize <= fileSize) {
                    unsigned char *raw = (unsigned char *)malloc(csize ? csize : 1);
                    if (raw) {
                        memcpy(raw, f + lho + 30 + nlen + elen, csize);
                        *out = raw; *outLen = csize; ok = 1;
                        if (outMethod) *outMethod = method;
                    }
                }
                break;
            }
        }
        p += 46 + nlen + elen;
        n++;
        if (n > 100000) break;
    }
    free(f);
    return ok;
}

static void ParseVersionId(const unsigned char *json, size_t len, char *out, int cap)
{
    out[0] = 0;

    for (size_t i = 0; i + 4 < len; i++) {
        if (json[i] == '"' && json[i + 1] == 'i' && json[i + 2] == 'd' && json[i + 3] == '"') {
            size_t j = i + 4;
            while (j < len && json[j] != ':') j++;
            while (j < len && (json[j] == ':' || json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) j++;
            if (j < len && json[j] == '"') {
                j++;
                size_t k = 0;
                while (j < len && json[j] != '"' && k < (size_t)cap - 1) out[k++] = (char)json[j++];
                out[k] = 0;
                return;
            }
        }
    }
}

static void VersionFromDirName(const WCHAR *gameDir, char *out, int cap)
{
    out[0] = 0;
    const WCHAR *p = gameDir + wcslen(gameDir);
    while (p > gameDir && p[-1] != L'\\') p--;
    char narrow[MAX_PATH * 3];
    if (!WideCharToMultiByte(CP_UTF8, 0, p, -1, narrow, sizeof(narrow), NULL, NULL)) return;
    for (char *q = narrow; *q; q++) {
        if (*q < '0' || *q > '9') continue;
        char *s = q, *e = q;
        int dots = 0;
        while (*e) {
            if (*e >= '0' && *e <= '9') { e++; }
            else if (*e == '.' && dots < 2) { dots++; e++; }
            else break;
        }
        int len = (int)(e - s);
        if (dots >= 1 && len > 1 && len < cap) {
            memcpy(out, s, len); out[len] = 0;
            return;
        }
        q = e - 1;
    }
}

static void DetectVersion(const WCHAR *gameDir, char *versionOut, int cap)
{
    versionOut[0] = 0;

    WCHAR pat[MAX_PATH];
    wsprintfW(pat, L"%s\\*.jar", gameDir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        VersionFromDirName(gameDir, versionOut, cap);
        return;
    }
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        WCHAR jarPath[MAX_PATH];
        wsprintfW(jarPath, L"%s\\%s", gameDir, fd.cFileName);
        unsigned char *def = NULL; size_t defLen = 0; unsigned method = 8;
        if (FindVersionJsonDeflate(jarPath, &def, &defLen, &method)) {
            unsigned char *json = (unsigned char *)malloc(1 << 20);
            long got = -1;
            if (method == 0) {
                if (defLen < (1u << 20)) { memcpy(json, def, defLen); got = (long)defLen; }
            } else {
                got = inflate_raw(def, defLen, json, 1 << 20);
            }
            free(def);
            if (got > 0) {
                ParseVersionId(json, (size_t)got, versionOut, cap);
                free(json);
                if (versionOut[0]) break;
            } else {
                free(json);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!versionOut[0]) VersionFromDirName(gameDir, versionOut, cap);
}

static int CompareVer(const char *a, const char *b)
{

    int seg[6];
    const char *p[2];
    p[0] = a; p[1] = b;
    for (int s = 0; s < 2; s++) {
        const char *q = p[s];
        for (int k = 0; k < 3; k++) {
            int v = 0, dig = 0;
            while (*q && *q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; dig = 1; }
            seg[s * 3 + k] = dig ? v : 0;
            if (*q == '.') q++;
        }
    }
    for (int k = 0; k < 3; k++) {
        if (seg[k] != seg[3 + k]) return seg[k] - seg[3 + k];
    }
    return 0;
}

static int PackFormatOf(const char *ver)
{

    if (CompareVer(ver, "26.0") >= 0) return 65;
    if (CompareVer(ver, "1.21.9") >= 0) return 65;
    if (CompareVer(ver, "1.21.7") >= 0) return 64;
    if (CompareVer(ver, "1.21.6") >= 0) return 63;
    if (CompareVer(ver, "1.21.5") >= 0) return 55;
    if (CompareVer(ver, "1.21.4") >= 0) return 46;
    if (CompareVer(ver, "1.21.2") >= 0) return 42;
    if (CompareVer(ver, "1.21.0") >= 0) return 34;
    if (CompareVer(ver, "1.20.5") >= 0) return 32;
    if (CompareVer(ver, "1.20.2") >= 0) return 18;
    if (CompareVer(ver, "1.20.0") >= 0) return 15;
    if (CompareVer(ver, "1.19.4") >= 0) return 13;
    if (CompareVer(ver, "1.19.3") >= 0) return 12;
    if (CompareVer(ver, "1.19.0") >= 0) return 9;
    if (CompareVer(ver, "1.18.0") >= 0) return 8;
    if (CompareVer(ver, "1.17.0") >= 0) return 7;
    if (CompareVer(ver, "1.16.2") >= 0) return 6;
    if (CompareVer(ver, "1.16.0") >= 0) return 5;
    if (CompareVer(ver, "1.15.0") >= 0) return 5;
    if (CompareVer(ver, "1.13.0") >= 0) return 4;
    return -1;
}

static int WriteUtf8(const WCHAR *path, const char *data)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD w = 0;
    BOOL ok = WriteFile(h, data, (DWORD)strlen(data), &w, NULL);
    CloseHandle(h);
    return ok ? 1 : 0;
}

static int WriteBytes(const WCHAR *path, const unsigned char *data, size_t len)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD w = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &w, NULL);
    CloseHandle(h);
    return (ok && w == (DWORD)len) ? 1 : 0;
}

static void EnsureDir(const WCHAR *path)
{
    WCHAR tmp[MAX_PATH];
    wcsncpy(tmp, path, MAX_PATH - 1); tmp[MAX_PATH - 1] = 0;
    for (WCHAR *p = tmp; *p; p++) {
        if (*p == L'\\') {
            WCHAR save = *p;
            *p = 0;
            if (*tmp) CreateDirectoryW(tmp, NULL);
            *p = save;
        }
    }
    CreateDirectoryW(tmp, NULL);
}

static int CopyFont(const WCHAR *srcDir, const WCHAR *destPath)
{
    WCHAR src[MAX_PATH];
    wsprintfW(src, L"%s\\myfont.ttf", srcDir);
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) return 0;
    return CopyFileW(src, destPath, FALSE) ? 1 : 0;
}

#define PACK_NAME "FonthookFont"

#define FONT_SIZE_STR "10.0"

static void RewriteOptions(const WCHAR *gameDir, const char *packEntry)
{
    WCHAR optPath[MAX_PATH];
    wsprintfW(optPath, L"%s\\options.txt", gameDir);
    HANDLE h = CreateFileW(optPath, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    size_t cap = sz.QuadPart + 8192;
    char *buf = (char *)malloc(cap);
    char *out = (char *)malloc(cap);
    if (!buf || !out) { if(buf)free(buf); if(out)free(out); CloseHandle(h); return; }
    DWORD got = 0;
    ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL);
    buf[got] = 0;

    char *srcp = buf;
    char *dstp = out;
    int wroteResource = 0;
    int wroteForceUnicode = 0;
    while (*srcp) {
        char *nl = strchr(srcp, '\n');
        int hasNl = (nl != NULL);
        int linelen = (int)(nl ? nl - srcp : strlen(srcp));

        int trim = linelen;
        if (trim > 0 && srcp[trim - 1] == '\r') trim--;

        if (strncmp(srcp, "resourcePacks:", 14) == 0) {

            char *entries[64];
            int n = 0;
            char tmp[4096];
            int tlen = trim > (int)sizeof(tmp) - 1 ? (int)sizeof(tmp) - 1 : trim;
            memcpy(tmp, srcp, tlen); tmp[tlen] = 0;
            char *q = tmp;
            while (q && *q) {
                char *open = strchr(q, '"');
                if (!open) break;
                char *close = strchr(open + 1, '"');
                if (!close) break;
                int elen = (int)(close - open - 1);
                char *e = (char *)malloc(elen + 1);
                if (e) { memcpy(e, open + 1, elen); e[elen] = 0;
                         if (n < 64) entries[n++] = e; else free(e); }
                q = close + 1;
            }

            for (int i = 0; i < n; i++) {
                if (strcmp(entries[i], "file/CustomFont") == 0 ||
                    strstr(entries[i], "fonthook_font") ||
                    strcmp(entries[i], "file/" PACK_NAME) == 0 ||
                    strcmp(entries[i], PACK_NAME) == 0 ||
                    strcmp(entries[i], "FonthookFont18.zip") == 0) {
                    free(entries[i]); entries[i] = NULL;
                }
            }

            dstp += sprintf(dstp, "resourcePacks:[");
            int wrote = 0;
            for (int i = 0; i < n; i++) {
                if (entries[i] && strcmp(entries[i], "vanilla") == 0) {
                    if (wrote) *dstp++ = ',';
                    dstp += sprintf(dstp, "\"vanilla\""); wrote = 1;
                    free(entries[i]); entries[i] = NULL;
                }
            }
            for (int i = 0; i < n; i++) {
                if (entries[i]) {
                    if (wrote) *dstp++ = ',';
                    dstp += sprintf(dstp, "\"%s\"", entries[i]); wrote = 1;
                    free(entries[i]);
                }
            }
            if (wrote) *dstp++ = ',';
            dstp += sprintf(dstp, "\"%s\"", packEntry);
            *dstp++ = ']';
            wroteResource = 1;
        } else if (strncmp(srcp, "incompatibleResourcePacks:", 26) == 0) {
            dstp += sprintf(dstp, "incompatibleResourcePacks:[]");
        } else if (strncmp(srcp, "forceUnicodeFont:", 17) == 0) {

            dstp += sprintf(dstp, "forceUnicodeFont:false");
            wroteForceUnicode = 1;
        } else {
            memcpy(dstp, srcp, linelen); dstp += linelen;
        }
        if (hasNl) { *dstp++ = '\n'; }
        srcp += linelen + (hasNl ? 1 : 0);
    }

    if (!wroteForceUnicode) {
        dstp += sprintf(dstp, "forceUnicodeFont:false\n");
    }
    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    SetEndOfFile(h);
    WriteFile(h, out, (DWORD)(dstp - out), &got, NULL);
    CloseHandle(h);
    free(buf); free(out);
}

#if 0
static void InstallLegacyFontPack(const WCHAR *gameDir)
{
    WCHAR rpDir[MAX_PATH], zipPath[MAX_PATH];
    wsprintfW(rpDir, L"%s\\resourcepacks", gameDir);
    EnsureDir(rpDir);
    wsprintfW(zipPath, L"%s\\FonthookFont18.zip", rpDir);

    if (WriteBytes(zipPath, FONT18_ZIP, FONT18_ZIP_LEN))
        PLog("[fonthook] 已写入 1.8 位图字体包 %ls (%d 字节)", zipPath, (int)FONT18_ZIP_LEN);
    else
        PLog("[fonthook] 写入 1.8 位图字体包失败: %ls", zipPath);

    RewriteOptions(gameDir, "FonthookFont18.zip");
    PLog("[fonthook] options.txt 已更新，加入 FonthookFont18.zip");
}
#endif

void InstallCustomFontPack(void)
{
    WCHAR gameDir[MAX_PATH];
    GetGameDirW(gameDir, MAX_PATH);

    char ver[64];
    DetectVersion(gameDir, ver, sizeof(ver));
    int fmt = PackFormatOf(ver);
    PLog("[fonthook] 游戏目录 = %ls", gameDir);
    PLog("[fonthook] 探测版本 = %s (pack_format=%d)", ver[0] ? ver : "(unknown)", fmt);

    if (fmt < 15) {
        PLog("[fonthook] 版本 %s 低于 1.20.1，跳过资源包安装（钩子仍然生效）",
             ver[0] ? ver : "(unknown)");
        return;
    }

    WCHAR packDir[MAX_PATH], fontDir[MAX_PATH], mcmeta[MAX_PATH], defJson[MAX_PATH], uniJson[MAX_PATH], fontTtf[MAX_PATH];
    wsprintfW(packDir, L"%s\\resourcepacks\\" PACK_NAME, gameDir);
    wsprintfW(fontDir, L"%s\\assets\\minecraft\\font", packDir);
    wsprintfW(mcmeta,  L"%s\\pack.mcmeta", packDir);
    wsprintfW(defJson, L"%s\\assets\\minecraft\\font\\default.json", packDir);
    wsprintfW(uniJson, L"%s\\assets\\minecraft\\font\\uniform.json", packDir);
    wsprintfW(fontTtf, L"%s\\assets\\minecraft\\font\\myfont.ttf", packDir);

    EnsureDir(fontDir);

    char mcmetaBuf[1024];
    if (fmt >= 65) {

        sprintf(mcmetaBuf,
                "{\"pack\":{\"description\":{\"text\":\"Fonthook Custom TTF Font\"},\"min_format\":65,\"max_format\":999}}");
    } else {

        sprintf(mcmetaBuf,
                "{\"pack\":{\"description\":{\"text\":\"Fonthook Custom TTF Font\"},\"pack_format\":%d,\"supported_formats\":{\"min_inclusive\":%d,\"max_inclusive\":999}}}",
                fmt, fmt);
    }
    WriteUtf8(mcmeta, mcmetaBuf);

    WriteUtf8(defJson,
              "{\"providers\":[{\"type\":\"ttf\",\"file\":\"minecraft:myfont.ttf\",\"size\":" FONT_SIZE_STR ",\"oversample\":2.0}]}");

    WriteUtf8(uniJson,
              "{\"providers\":[{\"type\":\"ttf\",\"file\":\"minecraft:myfont.ttf\",\"size\":" FONT_SIZE_STR ",\"oversample\":2.0}]}");

    WCHAR dllDir[MAX_PATH];
    GetDllDirW(dllDir, MAX_PATH);
    if (!CopyFont(dllDir, fontTtf)) {
        PLog("[fonthook] 未找到 DLL 旁的 myfont.ttf（在 %ls 目录）", dllDir);
    }

    PLog("[fonthook] 已写入资源包 %ls (pack_format=%d)", packDir, fmt);

    RewriteOptions(gameDir, "file/" PACK_NAME);
    PLog("[fonthook] options.txt 已更新，加入 file/" PACK_NAME);
}
