#include <windows.h>
#include <wchar.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#ifdef PATCH_TEST
#define ZLOG_TARGET stdout_log
static void stdout_log(const char *msg) { printf("%s\n", msg); fflush(stdout); }
#else
extern void RawLogPub(const char *msg);
#define ZLOG_TARGET RawLogPub
#endif
static void ZLog(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ZLOG_TARGET(buf);
}

static unsigned R16(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }

static unsigned R32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static void W16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v & 0xFF); p[1] = (unsigned char)((v >> 8) & 0xFF); }

static void W32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xFF); p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF); p[3] = (unsigned char)((v >> 24) & 0xFF);
}
static unsigned s_crcTable[256];
static int s_crcInit = 0;
static void CrcInit(void)
{
    if (s_crcInit) return;
    for (unsigned i = 0; i < 256; i++) {
        unsigned c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        s_crcTable[i] = c;
    }
    s_crcInit = 1;
}

static unsigned Crc32(const unsigned char *d, size_t n)
{
    CrcInit();
    unsigned c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = s_crcTable[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static unsigned char *ReadAll(const WCHAR *path, size_t *len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 22 || sz.QuadPart > (256 << 20)) {
        CloseHandle(h);
        return NULL;
    }
    size_t size = (size_t)sz.QuadPart;
    unsigned char *buf = (unsigned char *)malloc(size);
    if (!buf) { CloseHandle(h); return NULL; }
    DWORD got = 0, total = 0;
    while (total < size) {
        DWORD want = (DWORD)(size - total > (1 << 20) ? (1 << 20) : size - total);
        if (!ReadFile(h, buf + total, want, &got, NULL) || got == 0) break;
        total += got;
    }
    CloseHandle(h);
    if (total != size) { free(buf); return NULL; }
    *len = size;
    return buf;
}

static int WriteAll(const WCHAR *path, const unsigned char *d, size_t n)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD w = 0, total = 0;
    int ok = 1;
    while (total < n) {
        DWORD want = (DWORD)(n - total > (1 << 20) ? (1 << 20) : n - total);
        if (!WriteFile(h, d + total, want, &w, NULL) || w == 0) { ok = 0; break; }
        total += w;
    }
    CloseHandle(h);
    return ok && total == n;
}

static long FindEocd(const unsigned char *f, size_t size)
{
    if (size < 22) return -1;
    for (long i = (long)size - 22; i >= 0; i--) {
        if (f[i] == 0x50 && f[i + 1] == 0x4B && f[i + 2] == 0x05 && f[i + 3] == 0x06)
            return i;
    }
    return -1;
}

int JarHasEntry(const WCHAR *jarPath, const char *name)
{
    size_t size = 0;
    unsigned char *f = ReadAll(jarPath, &size);
    if (!f) return 0;
    long eocd = FindEocd(f, size);
    if (eocd < 0) { free(f); return 0; }
    unsigned cdOffset = R32(f + eocd + 16);
    unsigned cdCount = R16(f + eocd + 10);
    int found = 0;
    size_t p = cdOffset;
    for (unsigned i = 0; i < cdCount && p + 46 <= size; i++) {
        if (f[p] != 0x50 || f[p + 1] != 0x4B || f[p + 2] != 0x01 || f[p + 3] != 0x02) break;
        unsigned nlen = R16(f + p + 28);
        unsigned elen = R16(f + p + 30);
        unsigned clen = R16(f + p + 32);
        if (nlen == strlen(name) && memcmp(f + p + 46, name, nlen) == 0) { found = 1; break; }
        p += 46 + nlen + elen + clen;
    }
    free(f);
    return found;
}

extern long inflate_raw(const unsigned char *src, size_t srclen,
                        unsigned char *dst, size_t dstcap);

int JarReadEntry(const WCHAR *jarPath, const char *name,
                 unsigned char **outData, size_t *outLen)
{
    size_t size = 0;
    unsigned char *f = ReadAll(jarPath, &size);
    if (!f) return 0;
    long eocd = FindEocd(f, size);
    if (eocd < 0) { free(f); return 0; }
    unsigned cdOffset = R32(f + eocd + 16);
    unsigned cdCount = R16(f + eocd + 10);
    size_t p = cdOffset;
    size_t want = strlen(name);
    unsigned char *buf = NULL;
    size_t buflen = 0;
    for (unsigned i = 0; i < cdCount && p + 46 <= size; i++) {
        if (f[p] != 0x50 || f[p + 1] != 0x4B || f[p + 2] != 0x01 || f[p + 3] != 0x02) break;
        unsigned nlen = R16(f + p + 28);
        unsigned elen = R16(f + p + 30);
        unsigned clen = R16(f + p + 32);
        const char *nm = (const char *)(f + p + 46);
        if (nlen == want && memcmp(nm, name, want) == 0) {
            unsigned method = R16(f + p + 10);
            unsigned csize = R32(f + p + 20);
            unsigned usize = R32(f + p + 24);
            unsigned lho = R32(f + p + 42);
            if (lho + 30 > size) break;
            unsigned lnlen = R16(f + lho + 26);
            unsigned lelen = R16(f + lho + 28);
            size_t dataOff = (size_t)lho + 30 + lnlen + lelen;
            if (dataOff + csize > size) break;
            if (method == 0) {
                buf = (unsigned char *)malloc(usize ? usize : 1);
                if (buf) memcpy(buf, f + dataOff, csize);
                buflen = csize;
            } else if (method == 8) {
                buf = (unsigned char *)malloc(usize ? usize : 1);
                if (buf) buflen = inflate_raw(f + dataOff, csize, buf, usize);
            }
            break;
        }
        p += 46 + nlen + elen + clen;
    }
    free(f);
    if (!buf) return 0;
    *outData = buf;
    *outLen = buflen;
    return 1;
}

int JarEmbeddedJsonMatches(const WCHAR *jarPath, const char *jsonText)
{
    unsigned char *d = NULL;
    size_t dl = 0;
    if (!JarReadEntry(jarPath, "assets/minecraft/font/default.json", &d, &dl)) return 0;
    int eq = (dl == strlen(jsonText)) && memcmp(d, jsonText, dl) == 0;
    free(d);
    return eq;
}

int JarEmbedFont(const WCHAR *jarPath, const WCHAR *fontPath,
                 const char *jsonText, const char *markerEntry)
{
    size_t jarSize = 0;
    unsigned char *f = ReadAll(jarPath, &jarSize);
    if (!f) { ZLog("[fonthook] 读取 jar 失败: %ls", jarPath); return 0; }
    long eocd = FindEocd(f, jarSize);
    if (eocd < 0) { free(f); ZLog("[fonthook] jar 无 EOCD: %ls", jarPath); return 0; }
    unsigned cdCount = R16(f + eocd + 10);
    unsigned cdOffset = R32(f + eocd + 16);
    if (cdCount == 0xFFFF) { free(f); ZLog("[fonthook] zip64 暂不支持: %ls", jarPath); return 0; }
    size_t fontSize = 0;
    unsigned char *font = ReadAll(fontPath, &fontSize);
    if (!font) { free(f); ZLog("[fonthook] 读取字体失败: %ls", fontPath); return 0; }
    size_t p = cdOffset;
    size_t need = 0;
    size_t cdNeed = 0;
    int haveDefault = 0;
    for (unsigned i = 0; i < cdCount && p + 46 <= jarSize; i++) {
        if (f[p] != 0x50 || f[p + 1] != 0x4B || f[p + 2] != 0x01 || f[p + 3] != 0x02) break;
        unsigned usize = R32(f + p + 24);
        unsigned nlen = R16(f + p + 28);
        unsigned elen = R16(f + p + 30);
        unsigned clen = R16(f + p + 32);
        const char *nm = (const char *)(f + p + 46);
        if (nlen == 34 && memcmp(nm, "assets/minecraft/font/default.json", 34) == 0) haveDefault = 1;
        int replace = 0;
        if (nlen == 34 && memcmp(nm, "assets/minecraft/font/default.json", 34) == 0) replace = 1;
        if (nlen == 34 && memcmp(nm, "assets/minecraft/font/uniform.json", 34) == 0) replace = 1;
        if (nlen == strlen(markerEntry) && memcmp(nm, markerEntry, nlen) == 0) replace = 1;
        if (nlen > 13 && memcmp(nm, "META-INF/", 9) == 0) {
            const char *base = nm + 9;
            size_t bl = nlen - 9;
            if (bl > 4 && (_strnicmp(base + bl - 4, ".rsa", 4) == 0 ||
                           _strnicmp(base + bl - 4, ".dsa", 4) == 0)) replace = 1;
            if (bl > 3 && (_strnicmp(base + bl - 3, ".sf", 3) == 0 ||
                           _strnicmp(base + bl - 3, ".ec", 3) == 0)) replace = 1;
        }
        unsigned csize = R32(f + p + 20);
        if (!replace) {
            unsigned lho = R32(f + p + 42);
            if (lho + 30 <= jarSize) {
                unsigned lnlen = R16(f + lho + 26);
                unsigned lelen = R16(f + lho + 28);
                need += 30 + lnlen + lelen + csize;
            }
        }
        cdNeed += 46 + nlen;
        p += 46 + nlen + elen + clen;
    }
    if (!haveDefault) { free(f); free(font); return 0; }
    size_t jsonLen = strlen(jsonText);
    size_t newEntries = 3;
    size_t addNeed = 0;
    addNeed += 30 + 34 + jsonLen;
    addNeed += 30 + 34 + jsonLen;
    addNeed += 30 + strlen(markerEntry) + fontSize;
    addNeed += 3 * (46 + 64);
    size_t outCap = need + addNeed + cdNeed + 22 + 4096;
    unsigned char *out = (unsigned char *)malloc(outCap);
    if (!out) { free(f); free(font); return 0; }
    typedef struct { unsigned nameOff, nameLen; unsigned method, crc, csize, usize, localoff; } CDRec;
    CDRec *cd = (CDRec *)malloc(sizeof(CDRec) * (cdCount + newEntries + 8));
    if (!cd) { free(out); free(f); free(font); return 0; }
    size_t op = 0;
    unsigned nOut = 0;
    int dropped = 0;
    p = cdOffset;
    for (unsigned i = 0; i < cdCount && p + 46 <= jarSize; i++) {
        if (f[p] != 0x50 || f[p + 1] != 0x4B || f[p + 2] != 0x01 || f[p + 3] != 0x02) break;
        unsigned flags  = R16(f + p + 8);
        unsigned method = R16(f + p + 10);
        unsigned mtime  = R16(f + p + 12);
        unsigned mdate  = R16(f + p + 14);
        unsigned crc    = R32(f + p + 16);
        unsigned csize  = R32(f + p + 20);
        unsigned usize  = R32(f + p + 24);
        unsigned nlen   = R16(f + p + 28);
        unsigned elen   = R16(f + p + 30);
        unsigned clen   = R16(f + p + 32);
        unsigned lho    = R32(f + p + 42);
        const char *nm  = (const char *)(f + p + 46);
        int replace = 0;
        if (nlen == 34 && memcmp(nm, "assets/minecraft/font/default.json", 34) == 0) replace = 1;
        if (nlen == 34 && memcmp(nm, "assets/minecraft/font/uniform.json", 34) == 0) replace = 1;
        if (nlen == strlen(markerEntry) && memcmp(nm, markerEntry, nlen) == 0) replace = 1;
        if (nlen > 13 && memcmp(nm, "META-INF/", 9) == 0) {
            const char *base = nm + 9;
            size_t bl = nlen - 9;
            if (bl > 4 && (_strnicmp(base + bl - 4, ".rsa", 4) == 0 ||
                           _strnicmp(base + bl - 4, ".dsa", 4) == 0)) replace = 1;
            if (bl > 3 && (_strnicmp(base + bl - 3, ".sf", 3) == 0 ||
                           _strnicmp(base + bl - 3, ".ec", 3) == 0)) replace = 1;
        }
        if (replace) dropped++;
        if (!replace) {
            if (lho + 30 > jarSize) { p += 46 + nlen + elen + clen; continue; }
            unsigned lnlen = R16(f + lho + 26);
            unsigned lelen = R16(f + lho + 28);
            size_t dataOff = (size_t)lho + 30 + lnlen + lelen;
            if (dataOff + csize > jarSize) { p += 46 + nlen + elen + clen; continue; }
            unsigned char *lh = out + op;
            memcpy(lh, f + lho, 30);
            W16(lh + 6, flags & ~0x0008u);
            W16(lh + 8, method);
            W16(lh + 10, mtime);
            W16(lh + 12, mdate);
            W32(lh + 14, crc);
            W32(lh + 18, csize);
            W32(lh + 22, usize);
            W16(lh + 26, lnlen);
            W16(lh + 28, lelen);
            memcpy(lh + 30, f + lho + 30, lnlen + lelen);
            memcpy(out + op + 30 + lnlen + lelen, f + dataOff, csize);
            cd[nOut].nameOff = (unsigned)(op + 30);
            cd[nOut].nameLen = nlen;
            cd[nOut].method = method;
            cd[nOut].crc = crc;
            cd[nOut].csize = csize;
            cd[nOut].usize = usize;
            cd[nOut].localoff = (unsigned)op;
            nOut++;
            op += 30 + lnlen + lelen + csize;
        }
        p += 46 + nlen + elen + clen;
    }
    struct { const char *name; const unsigned char *data; size_t len; } add[3];
    add[0].name = "assets/minecraft/font/default.json";
    add[0].data = (const unsigned char *)jsonText;
    add[0].len  = jsonLen;
    add[1].name = "assets/minecraft/font/uniform.json";
    add[1].data = (const unsigned char *)jsonText;
    add[1].len  = jsonLen;
    add[2].name = markerEntry;
    add[2].data = font;
    add[2].len  = fontSize;
    for (int k = 0; k < 3; k++) {
        unsigned nlen = (unsigned)strlen(add[k].name);
        unsigned crc = Crc32(add[k].data, add[k].len);
        unsigned off = (unsigned)op;
        unsigned char *lh = out + op;
        memset(lh, 0, 30);
        W32(lh + 0, 0x04034B50u);
        W16(lh + 4, 20);
        W16(lh + 6, 0);
        W16(lh + 8, 0);
        W16(lh + 10, 0x6000);
        W16(lh + 12, 0x5A21);
        W32(lh + 14, crc);
        W32(lh + 18, (unsigned)add[k].len);
        W32(lh + 22, (unsigned)add[k].len);
        W16(lh + 26, nlen);
        W16(lh + 28, 0);
        memcpy(lh + 30, add[k].name, nlen);
        memcpy(out + op + 30 + nlen, add[k].data, add[k].len);
        cd[nOut].nameOff = (unsigned)(op + 30);
        cd[nOut].nameLen = nlen;
        cd[nOut].method = 0;
        cd[nOut].crc = crc;
        cd[nOut].csize = (unsigned)add[k].len;
        cd[nOut].usize = (unsigned)add[k].len;
        cd[nOut].localoff = off;
        nOut++;
        op += 30 + nlen + add[k].len;
    }
    size_t cdStart = op;
    for (unsigned i = 0; i < nOut; i++) {
        unsigned nlen = cd[i].nameLen;
        unsigned char *c = out + op;
        memset(c, 0, 46);
        W32(c + 0, 0x02014B50u);
        W16(c + 4, 20);
        W16(c + 6, 20);
        W16(c + 8, 0);
        W16(c + 10, cd[i].method);
        W16(c + 12, 0x6000);
        W16(c + 14, 0x5A21);
        W32(c + 16, cd[i].crc);
        W32(c + 20, cd[i].csize);
        W32(c + 24, cd[i].usize);
        W16(c + 28, nlen);
        W16(c + 30, 0);
        W16(c + 32, 0);
        W16(c + 34, 0);
        W16(c + 36, 0);
        W32(c + 38, 0);
        W32(c + 42, cd[i].localoff);
        memcpy(c + 46, out + cd[i].nameOff, nlen);
        op += 46 + nlen;
    }
    size_t cdSize = op - cdStart;
    unsigned char *e = out + op;
    memset(e, 0, 22);
    W32(e + 0, 0x06054B50u);
    W16(e + 8, (unsigned)nOut);
    W16(e + 10, (unsigned)nOut);
    W32(e + 12, (unsigned)cdSize);
    W32(e + 16, (unsigned)cdStart);
    op += 22;
    WCHAR tmp[MAX_PATH];
    wsprintfW(tmp, L"%s.fonthook-tmp", jarPath);
    int ok = WriteAll(tmp, out, op);
    free(cd); free(out); free(f); free(font);
    if (!ok) { DeleteFileW(tmp); ZLog("[fonthook] 写入临时 jar 失败"); return 0; }
    if (!MoveFileExW(tmp, jarPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        ZLog("[fonthook] 替换 jar 失败（可能被占用）");
        return 0;
    }
    return 1;
}

int JarBackupOnce(const WCHAR *jarPath)
{
    WCHAR bak[MAX_PATH];
    wsprintfW(bak, L"%s.fonthook-bak", jarPath);
    if (GetFileAttributesW(bak) != INVALID_FILE_ATTRIBUTES) return 1;
    return CopyFileW(jarPath, bak, TRUE) ? 1 : 0;
}
#ifdef PATCH_TEST
int wmain(int argc, wchar_t **argv)
{
    if (argc < 4) {
        printf("用法: patcher <jar> <ttf> <markerEntry>\n");
        return 2;
    }
    char json[512];
    sprintf(json,
            "{\"providers\":[{\"type\":\"ttf\",\"file\":\"minecraft:fonthook.ttf\","
            "\"size\":12.0,\"oversample\":4.0,\"shift\":[0.0,0.0]}]}");
    int ok = JarEmbedFont(argv[1], argv[2], json, "assets/minecraft/font/fonthook.ttf");
    printf("result=%d\n", ok);
    return ok ? 0 : 1;
}
#endif
