#include <string.h>
#include <stdlib.h>
#include <stdio.h>

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

typedef struct {
    const u8 *src;
    size_t    len;
    size_t    pos;
    u32       bitbuf;
    int       bitcnt;
    int       err;
} BitIn;

static void bi_init(BitIn *b, const u8 *src, size_t len)
{
    b->src = src; b->len = len; b->pos = 0;
    b->bitbuf = 0; b->bitcnt = 0; b->err = 0;
}

static int bi_need(BitIn *b, int n)
{
    while (b->bitcnt < n) {
        if (b->pos >= b->len) { b->err = 1; return 0; }
        b->bitbuf |= (u32)b->src[b->pos++] << b->bitcnt;
        b->bitcnt += 8;
    }
    return 1;
}

static u32 bi_get(BitIn *b, int n)
{
    if (n == 0) return 0;
    if (!bi_need(b, n)) return 0;
    u32 v = b->bitbuf & ((1u << n) - 1);
    b->bitbuf >>= n;
    b->bitcnt -= n;
    return v;
}

static void bi_align(BitIn *b) { b->bitbuf = 0; b->bitcnt = 0; }

#define MAXBITS 15

typedef struct {
    u16 count[MAXBITS + 1];
    u16 symbol[288];
} Huff;

static int huff_build(Huff *h, const u8 *lengths, int n)
{
    int i, len, left;
    u16 offs[MAXBITS + 1];

    for (i = 0; i <= MAXBITS; i++) h->count[i] = 0;
    for (i = 0; i < n; i++) h->count[lengths[i]]++;

    if (h->count[0] == n) return 0;

    left = 1;
    for (len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return -1;
    }

    offs[1] = 0;
    for (len = 1; len < MAXBITS; len++)
        offs[len + 1] = offs[len] + h->count[len];

    for (i = 0; i < n; i++)
        if (lengths[i] != 0)
            h->symbol[offs[lengths[i]]++] = (u16)i;

    return left;
}

static int huff_decode(BitIn *b, const Huff *h)
{
    int len, code = 0, first = 0, index = 0;

    for (len = 1; len <= MAXBITS; len++) {
        code |= (int)bi_get(b, 1);
        if (b->err) return -1;
        int count = h->count[len];
        if (code - first < count)
            return h->symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

static Huff g_lenfix, g_distfix;
static int  g_fix_ready = 0;

static void build_fixed(void)
{
    u8 l[288];
    int i = 0;
    for (; i < 144; i++) l[i] = 8;
    for (; i < 256; i++) l[i] = 9;
    for (; i < 280; i++) l[i] = 7;
    for (; i < 288; i++) l[i] = 8;
    huff_build(&g_lenfix, l, 288);

    u8 d[30];
    for (i = 0; i < 30; i++) d[i] = 5;
    huff_build(&g_distfix, d, 30);
    g_fix_ready = 1;
}

static const u16 LEN_BASE[29] = {
    3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,
    131,163,195,227,258 };
static const u8 LEN_EXTRA[29] = {
    0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };

static const u16 DIST_BASE[30] = {
    1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,
    2049,3073,4097,6145,8193,12289,16385,24577 };
static const u8 DIST_EXTRA[30] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static const u8 CLORDER[19] = {
    16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

static int read_dynamic(BitIn *b, Huff *lenh, Huff *disth)
{
    u8 cl[19];
    int i, nlen, ndist, ncode;

    nlen  = (int)bi_get(b, 5) + 257;
    ndist = (int)bi_get(b, 5) + 1;
    ncode = (int)bi_get(b, 4) + 4;
    if (b->err) return -1;
    if (nlen > 286 || ndist > 30) return -1;

    memset(cl, 0, sizeof(cl));
    for (i = 0; i < ncode; i++)
        cl[CLORDER[i]] = (u8)bi_get(b, 3);
    if (b->err) return -1;

    Huff clh;
    if (huff_build(&clh, cl, 19) < 0) return -1;

    u8 lengths[288 + 30];
    memset(lengths, 0, sizeof(lengths));
    int total = nlen + ndist;
    int idx = 0;
    while (idx < total) {
        int sym = huff_decode(b, &clh);
        if (sym < 0) return -1;
        if (sym < 16) {
            lengths[idx++] = (u8)sym;
        } else if (sym == 16) {
            if (idx == 0) return -1;
            int rep = 3 + (int)bi_get(b, 2);
            u8 prev = lengths[idx - 1];
            while (rep-- > 0 && idx < total) lengths[idx++] = prev;
        } else if (sym == 17) {
            int rep = 3 + (int)bi_get(b, 3);
            while (rep-- > 0 && idx < total) lengths[idx++] = 0;
        } else {
            int rep = 11 + (int)bi_get(b, 7);
            while (rep-- > 0 && idx < total) lengths[idx++] = 0;
        }
        if (b->err) return -1;
    }

    if (huff_build(lenh, lengths, nlen) < 0) return -1;
    if (huff_build(disth, lengths + nlen, ndist) < 0) return -1;
#ifdef INFLATE_TEST
    {
        FILE *tf = fopen("D:\\inject\\ztest\\c_lengths.txt", "w");
        if (tf) {
            int k;
            for (k = 0; k < total; k++) fprintf(tf, "%d%c", lengths[k], (k + 1) % 40 ? ' ' : '\n');
            fprintf(tf, "\nnlen=%d ndist=%d total=%d\n", nlen, ndist, total);
            fclose(tf);
        }
        fprintf(stderr, "[trace] nlen=%d ndist=%d ncode=%d\n", nlen, ndist, ncode);
    }
#endif
    return 0;
}

long inflate_raw(const u8 *src, size_t srclen, u8 *dst, size_t dstcap)
{
    BitIn b;
    size_t out = 0;

    if (!g_fix_ready) build_fixed();
    bi_init(&b, src, srclen);

    for (;;) {
        int final = (int)bi_get(&b, 1);
        int type  = (int)bi_get(&b, 2);
        if (b.err) return -1;

        if (type == 0) {

            bi_align(&b);
            if (b.pos + 4 > b.len) return -1;
            u16 blen = (u16)(b.src[b.pos] | (b.src[b.pos + 1] << 8));
            u16 nlen = (u16)(b.src[b.pos + 2] | (b.src[b.pos + 3] << 8));
            b.pos += 4;
            if ((blen ^ 0xFFFF) != nlen) return -1;
            if (b.pos + blen > b.len) return -1;
            if (out + blen > dstcap) return -1;
            memcpy(dst + out, b.src + b.pos, blen);
            b.pos += blen; out += blen;
        } else if (type == 1 || type == 2) {
            Huff lenh, disth;
            if (type == 1) {
                lenh = g_lenfix; disth = g_distfix;
            } else {
                if (read_dynamic(&b, &lenh, &disth) != 0) return -1;
            }
            for (;;) {
                int sym = huff_decode(&b, &lenh);
                if (sym < 0) return -1;
#ifdef INFLATE_TEST
                {
                    static FILE *sf = NULL;
                    if (!sf) sf = fopen("D:\\inject\\ztest\\c_syms.txt", "w");
                    if (sf) fprintf(sf, "%d\n", sym);
                }
#endif
                if (sym < 256) {
                    if (out >= dstcap) return -1;
                    dst[out++] = (u8)sym;
                } else if (sym == 256) {
                    break;
                } else {
                    sym -= 257;
                    if (sym >= 29) return -1;
                    int eb = LEN_EXTRA[sym];
                    int length = LEN_BASE[sym] + (int)bi_get(&b, eb);
                    if (b.err) return -1;
                    int dsym = huff_decode(&b, &disth);
                    if (dsym < 0 || dsym >= 30) return -1;
                    int deb = DIST_EXTRA[dsym];
                    int dist = DIST_BASE[dsym] + (int)bi_get(&b, deb);
#ifdef INFLATE_TEST
                    {
                        FILE *mf = fopen("D:\\inject\\ztest\\c_matches.txt", "a");
                        if (mf) {
                            fprintf(mf, "M len=%d (sym=%d eb=%d)  D dist=%d (dsym=%d deb=%d)\n",
                                    length, sym + 257, eb, dist, dsym, deb);
                            fclose(mf);
                        }
                    }
#endif
                    if (b.err) return -1;
                    if ((size_t)dist > out) return -1;
                    if (out + length > dstcap) return -1;
                    while (length-- > 0) {
                        dst[out] = dst[out - dist];
                        out++;
                    }
                }
            }
        } else {
            return -1;
        }

        if (final) break;
    }
    return (long)out;
}

#ifdef INFLATE_TEST
int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: inflate <raw-deflate-file> <output-file>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *buf = (u8 *)malloc(n);
    if (fread(buf, 1, n, f) != (size_t)n) { perror("read"); return 2; }
    fclose(f);

    u8 *out = (u8 *)malloc(1 << 20);
    long got = inflate_raw(buf, n, out, 1 << 20);
    if (got < 0) { fprintf(stderr, "inflate failed (stream %ld bytes)\n", n); return 1; }
    FILE *o = fopen(argv[2], "wb");
    if (!o) { perror("create"); return 2; }
    fwrite(out, 1, got, o);
    fclose(o);
    fprintf(stderr, "[inflate ok: %ld bytes]\n", got);
    return 0;
}
#endif
