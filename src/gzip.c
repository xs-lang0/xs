#include "gzip.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* deflate (RFC 1951): hash-chain LZ77 with one step of lazy matching,
   one dynamic Huffman block per 64k symbols. Inflate is the plain
   canonical-code decoder. */

typedef struct { unsigned char *d; size_t n, cap; } GBuf;

static void gb_grow(GBuf *b, size_t n) {
    if (b->n + n <= b->cap) return;
    size_t c = b->cap ? b->cap : 65536;
    while (c < b->n + n) c *= 2;
    b->d = realloc(b->d, c);
    b->cap = c;
}
static void gb_byte(GBuf *b, unsigned char c) { gb_grow(b, 1); b->d[b->n++] = c; }
static void gb_add(GBuf *b, const void *p, size_t n) { gb_grow(b, n); memcpy(b->d + b->n, p, n); b->n += n; }
static void gb_u32(GBuf *b, uint32_t v) {
    unsigned char q[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) };
    gb_add(b, q, 4);
}

static uint32_t crc32_of(const unsigned char *d, size_t n) {
    static uint32_t t[256];
    static int ready = 0;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        ready = 1;
    }
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) c = t[(c ^ d[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

static const uint16_t LBASE[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint8_t  LEXT[29]  = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t DBASE[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
                                    1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t  DEXT[30]  = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
static const uint8_t  CLORDER[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

/* ---- writing ---------------------------------------------------------- */

typedef struct { GBuf *o; uint32_t bits; int n; } BitW;

static void put(BitW *w, uint32_t v, int nb) {
    w->bits |= v << w->n;
    w->n += nb;
    while (w->n >= 8) { gb_byte(w->o, (unsigned char)w->bits); w->bits >>= 8; w->n -= 8; }
}

static int len_code(int len) {
    int c = 0;
    while (c < 28 && LBASE[c + 1] <= len) c++;
    return c;
}
static int dist_code(int d) {
    int c = 0;
    while (c < 29 && DBASE[c + 1] <= d) c++;
    return c;
}

/* every tree gets at least two codes, which keeps decoders happy */
static void two_codes(uint32_t *f, int n) {
    int used = 0, at = 0;
    for (int i = 0; i < n; i++) if (f[i]) { used++; at = i; }
    if (used == 0) { f[0] = f[1] = 1; }
    else if (used == 1) f[at == 0 ? 1 : 0] = 1;
}

/* code lengths for the given frequencies, none longer than maxbits */
static void huff_lengths(const uint32_t *f, int n, int maxbits, uint8_t *len) {
    int sym[288], ns = 0;
    memset(len, 0, (size_t)n);
    for (int i = 0; i < n; i++) if (f[i]) sym[ns++] = i;
    if (ns == 1) { len[sym[0]] = 1; return; }

    uint64_t w[576];
    int par[576];
    char alive[576];
    for (int i = 0; i < ns; i++) { w[i] = f[sym[i]]; alive[i] = 1; }
    int nn = ns;
    for (int k = 0; k < ns - 1; k++) {
        int a = -1, b = -1;
        for (int j = 0; j < nn; j++) {
            if (!alive[j]) continue;
            if (a < 0 || w[j] < w[a]) { b = a; a = j; }
            else if (b < 0 || w[j] < w[b]) b = j;
        }
        w[nn] = w[a] + w[b];
        par[a] = par[b] = nn;
        alive[a] = alive[b] = 0;
        alive[nn++] = 1;
    }
    int root = nn - 1;
    int cnt[64] = {0};
    for (int i = 0; i < ns; i++) {
        int d = 0;
        for (int x = i; x != root; x = par[x]) d++;
        cnt[d < 63 ? d : 63]++;
    }
    /* too-deep codes move up to maxbits, then the tree is evened out */
    for (int i = maxbits + 1; i < 64; i++) { cnt[maxbits] += cnt[i]; cnt[i] = 0; }
    uint32_t total = 0;
    for (int i = 1; i <= maxbits; i++) total += (uint32_t)cnt[i] << (maxbits - i);
    while (total != (1u << maxbits)) {
        cnt[maxbits]--;
        for (int i = maxbits - 1; i > 0; i--)
            if (cnt[i]) { cnt[i]--; cnt[i + 1] += 2; break; }
        total--;
    }
    /* most frequent symbols get the shortest codes */
    for (int i = 1; i < ns; i++) {
        int s = sym[i], j = i;
        while (j > 0 && f[sym[j - 1]] < f[s]) { sym[j] = sym[j - 1]; j--; }
        sym[j] = s;
    }
    int at = 0;
    for (int l = 1; l <= maxbits; l++)
        for (int k = 0; k < cnt[l]; k++) len[sym[at++]] = (uint8_t)l;
}

static void huff_codes(const uint8_t *len, int n, uint16_t *code) {
    int bl[16] = {0};
    for (int i = 0; i < n; i++) bl[len[i]]++;
    bl[0] = 0;
    uint16_t next[16];
    int c = 0;
    for (int b = 1; b < 16; b++) { c = (c + bl[b - 1]) << 1; next[b] = (uint16_t)c; }
    for (int i = 0; i < n; i++) {
        if (!len[i]) continue;
        uint16_t v = next[len[i]]++, r = 0;
        for (int k = 0; k < len[i]; k++) r = (uint16_t)((r << 1) | ((v >> k) & 1));
        code[i] = r;   /* deflate sends Huffman codes from the top bit down */
    }
}

typedef struct { uint16_t a, d; } Sym;   /* d == 0: literal a; else length a, distance d */

static void write_block(BitW *w, const Sym *s, size_t ns, int final) {
    uint32_t lf[286] = {0}, df[30] = {0};
    for (size_t i = 0; i < ns; i++) {
        if (!s[i].d) lf[s[i].a]++;
        else { lf[257 + len_code(s[i].a)]++; df[dist_code(s[i].d)]++; }
    }
    lf[256]++;
    two_codes(lf, 286);
    two_codes(df, 30);
    uint8_t ll[286], dl[30];
    huff_lengths(lf, 286, 15, ll);
    huff_lengths(df, 30, 15, dl);
    int hlit = 286, hdist = 30;
    while (hlit > 257 && !ll[hlit - 1]) hlit--;
    while (hdist > 1 && !dl[hdist - 1]) hdist--;

    /* the two length tables, run-length coded with 16 / 17 / 18 */
    uint8_t all[316], rs[316], rx[316];
    int total = hlit + hdist, nr = 0;
    memcpy(all, ll, (size_t)hlit);
    memcpy(all + hlit, dl, (size_t)hdist);
    for (int i = 0; i < total;) {
        int v = all[i], run = 1;
        while (i + run < total && all[i + run] == v) run++;
        if (v == 0 && run >= 3) {
            int r = run > 138 ? 138 : run;
            if (r >= 11) { rs[nr] = 18; rx[nr++] = (uint8_t)(r - 11); }
            else { rs[nr] = 17; rx[nr++] = (uint8_t)(r - 3); }
            i += r;
        } else if (v != 0 && run >= 4) {
            int r = run - 1 > 6 ? 6 : run - 1;
            rs[nr] = (uint8_t)v; rx[nr++] = 0;
            rs[nr] = 16; rx[nr++] = (uint8_t)(r - 3);
            i += 1 + r;
        } else {
            rs[nr] = (uint8_t)v; rx[nr++] = 0;
            i++;
        }
    }
    uint32_t cf[19] = {0};
    for (int k = 0; k < nr; k++) cf[rs[k]]++;
    two_codes(cf, 19);
    uint8_t cl[19];
    huff_lengths(cf, 19, 7, cl);
    int hclen = 19;
    while (hclen > 4 && !cl[CLORDER[hclen - 1]]) hclen--;

    uint16_t lc[286], dc[30], cc[19];
    huff_codes(ll, 286, lc);
    huff_codes(dl, 30, dc);
    huff_codes(cl, 19, cc);

    put(w, (uint32_t)final, 1);
    put(w, 2, 2);
    put(w, (uint32_t)(hlit - 257), 5);
    put(w, (uint32_t)(hdist - 1), 5);
    put(w, (uint32_t)(hclen - 4), 4);
    for (int k = 0; k < hclen; k++) put(w, cl[CLORDER[k]], 3);
    for (int k = 0; k < nr; k++) {
        put(w, cc[rs[k]], cl[rs[k]]);
        if (rs[k] == 16) put(w, rx[k], 2);
        else if (rs[k] == 17) put(w, rx[k], 3);
        else if (rs[k] == 18) put(w, rx[k], 7);
    }
    for (size_t i = 0; i < ns; i++) {
        if (!s[i].d) { put(w, lc[s[i].a], ll[s[i].a]); continue; }
        int c = len_code(s[i].a);
        put(w, lc[257 + c], ll[257 + c]);
        if (LEXT[c]) put(w, (uint32_t)(s[i].a - LBASE[c]), LEXT[c]);
        int d = dist_code(s[i].d);
        put(w, dc[d], dl[d]);
        if (DEXT[d]) put(w, (uint32_t)(s[i].d - DBASE[d]), DEXT[d]);
    }
    put(w, lc[256], ll[256]);
}

#define WBITS     15
#define WSIZE     (1 << WBITS)
#define HBITS     16
#define MAX_CHAIN 256
#define NICE      128     /* stop looking once a match is this long */
#define LAZY      64      /* take a match this long without trying the next byte */
#define BLOCK     65536

typedef struct {
    const unsigned char *d;
    size_t n;
    int32_t *head, *prev;
    Sym *syms;
    size_t ns;
    BitW *w;
} LZ;

static uint32_t hash3(const unsigned char *p) {
    return ((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]) * 2654435761u >> (32 - HBITS);
}

static void lz_insert(LZ *z, size_t p) {
    if (p + 2 >= z->n) return;
    uint32_t h = hash3(z->d + p);
    z->prev[p & (WSIZE - 1)] = z->head[h];
    z->head[h] = (int32_t)p;
}

static int lz_match(LZ *z, size_t p, int *dist) {
    if (p + 2 >= z->n) return 0;
    size_t maxlen = z->n - p < 258 ? z->n - p : 258;
    int best = 0;
    int32_t cand = z->head[hash3(z->d + p)];
    for (int chain = MAX_CHAIN; cand >= 0 && chain > 0; chain--) {
        size_t c = (size_t)cand;
        if (c >= p || p - c > WSIZE) break;
        if (z->d[c + best] == z->d[p + best]) {
            size_t l = 0;
            while (l < maxlen && z->d[c + l] == z->d[p + l]) l++;
            if ((int)l > best) {
                best = (int)l;
                *dist = (int)(p - c);
                if (l >= NICE || l == maxlen) break;
            }
        }
        int32_t nx = z->prev[c & (WSIZE - 1)];
        if (nx >= cand) break;
        cand = nx;
    }
    return best >= 3 ? best : 0;
}

static void lz_emit(LZ *z, int a, int d) {
    z->syms[z->ns].a = (uint16_t)a;
    z->syms[z->ns].d = (uint16_t)d;
    if (++z->ns == BLOCK) { write_block(z->w, z->syms, z->ns, 0); z->ns = 0; }
}

/* a raw deflate stream for d, appended to o; 0 on success */
static int deflate_into(GBuf *o, const unsigned char *d, size_t n) {
    BitW w = { o, 0, 0 };
    LZ z = { d, n, malloc(sizeof(int32_t) << HBITS), malloc(sizeof(int32_t) * WSIZE),
             malloc(sizeof(Sym) * BLOCK), 0, &w };
    if (!z.head || !z.prev || !z.syms) { free(z.head); free(z.prev); free(z.syms); return -1; }
    for (size_t i = 0; i < ((size_t)1 << HBITS); i++) z.head[i] = -1;

    size_t p = 0;
    int have = 0, plen = 0, pdist = 0;
    while (p < n) {
        int dist = 0, len = lz_match(&z, p, &dist);
        if (have) {
            if (len > plen) {
                /* the next byte starts a longer match: send the last one as a literal */
                lz_emit(&z, d[p - 1], 0);
                plen = len; pdist = dist;
                lz_insert(&z, p);
                p++;
                continue;
            }
            lz_emit(&z, plen, pdist);
            for (size_t q = p; q < p - 1 + (size_t)plen; q++) lz_insert(&z, q);
            p = p - 1 + (size_t)plen;
            have = 0;
            continue;
        }
        if (len >= LAZY) {
            lz_emit(&z, len, dist);
            for (size_t q = p; q < p + (size_t)len; q++) lz_insert(&z, q);
            p += (size_t)len;
        } else if (len) {
            have = 1; plen = len; pdist = dist;
            lz_insert(&z, p);
            p++;
        } else {
            lz_emit(&z, d[p], 0);
            lz_insert(&z, p);
            p++;
        }
    }
    if (have) lz_emit(&z, plen, pdist);
    write_block(&w, z.syms, z.ns, 1);
    if (w.n) gb_byte(o, (unsigned char)w.bits);
    free(z.head); free(z.prev); free(z.syms);
    return 0;
}

unsigned char *xs_gzip(const unsigned char *d, size_t n, size_t *out_len) {
    GBuf o = {0};
    static const unsigned char hdr[10] = { 0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255 };
    gb_add(&o, hdr, 10);
    if (deflate_into(&o, d, n) != 0) { free(o.d); return NULL; }
    gb_u32(&o, crc32_of(d, n));
    gb_u32(&o, (uint32_t)n);
    *out_len = o.n;
    return o.d;
}

unsigned char *xs_deflate(const unsigned char *d, size_t n, size_t *out_len) {
    GBuf o = {0};
    gb_grow(&o, 1);
    if (deflate_into(&o, d, n) != 0) { free(o.d); return NULL; }
    *out_len = o.n;
    return o.d;
}

uint32_t xs_crc32(const unsigned char *d, size_t n) { return crc32_of(d, n); }

/* ---- reading ---------------------------------------------------------- */

typedef struct { const unsigned char *in; size_t n, pos; uint32_t bb; int bc; GBuf *out; } In;
typedef struct { short count[16]; short symbol[288]; } Huff;

static int bits(In *s, int need, int *v) {
    uint32_t val = s->bb;
    while (s->bc < need) {
        if (s->pos >= s->n) return -1;
        val |= (uint32_t)s->in[s->pos++] << s->bc;
        s->bc += 8;
    }
    s->bb = need ? val >> need : val;
    s->bc -= need;
    *v = (int)(val & ((1u << need) - 1));
    return 0;
}

static void build(Huff *h, const uint8_t *len, int n) {
    short offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = (short)(offs[l] + h->count[l]);
    for (int i = 0; i < n; i++) if (len[i]) h->symbol[offs[len[i]]++] = (short)i;
}

static int decode(In *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        int b;
        if (bits(s, 1, &b)) return -1;
        code |= b;
        int c = h->count[l];
        if (code - c < first) return h->symbol[index + (code - first)];
        index += c;
        first = (first + c) << 1;
        code <<= 1;
    }
    return -1;
}

static int inflate_codes(In *s, const Huff *lc, const Huff *dc) {
    for (;;) {
        int sym = decode(s, lc);
        if (sym < 0) return -1;
        if (sym < 256) { gb_byte(s->out, (unsigned char)sym); continue; }
        if (sym == 256) return 0;
        sym -= 257;
        if (sym >= 29) return -1;
        int e, ds;
        if (bits(s, LEXT[sym], &e)) return -1;
        int len = LBASE[sym] + e;
        if ((ds = decode(s, dc)) < 0 || ds >= 30) return -1;
        if (bits(s, DEXT[ds], &e)) return -1;
        size_t dist = (size_t)(DBASE[ds] + e);
        if (dist > s->out->n) return -1;
        while (len--) {
            unsigned char c = s->out->d[s->out->n - dist];
            gb_byte(s->out, c);
        }
    }
}

static int inflate_all(In *s) {
    int final;
    do {
        int type;
        if (bits(s, 1, &final) || bits(s, 2, &type)) return -1;
        if (type == 0) {
            s->bb = 0;
            s->bc = 0;
            if (s->pos + 4 > s->n) return -1;
            unsigned len = s->in[s->pos] | s->in[s->pos + 1] << 8;
            unsigned nlen = s->in[s->pos + 2] | s->in[s->pos + 3] << 8;
            s->pos += 4;
            if (len != (~nlen & 0xffff) || s->pos + len > s->n) return -1;
            gb_add(s->out, s->in + s->pos, len);
            s->pos += len;
        } else if (type == 1) {
            uint8_t l[288];
            Huff lc, dc;
            for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            build(&lc, l, 288);
            for (int i = 0; i < 30; i++) l[i] = 5;
            build(&dc, l, 30);
            if (inflate_codes(s, &lc, &dc)) return -1;
        } else if (type == 2) {
            int hlit, hdist, hclen, v;
            if (bits(s, 5, &hlit) || bits(s, 5, &hdist) || bits(s, 4, &hclen)) return -1;
            hlit += 257; hdist += 1; hclen += 4;
            if (hlit > 286 || hdist > 30) return -1;
            uint8_t cl[19] = {0}, l[316];
            for (int i = 0; i < hclen; i++) {
                if (bits(s, 3, &v)) return -1;
                cl[CLORDER[i]] = (uint8_t)v;
            }
            Huff ch, lc, dc;
            build(&ch, cl, 19);
            for (int i = 0; i < hlit + hdist;) {
                int sym = decode(s, &ch), rep, val = 0;
                if (sym < 0) return -1;
                if (sym < 16) { l[i++] = (uint8_t)sym; continue; }
                if (sym == 16) {
                    if (i == 0 || bits(s, 2, &rep)) return -1;
                    val = l[i - 1];
                    rep += 3;
                } else if (sym == 17) {
                    if (bits(s, 3, &rep)) return -1;
                    rep += 3;
                } else {
                    if (bits(s, 7, &rep)) return -1;
                    rep += 11;
                }
                if (i + rep > hlit + hdist) return -1;
                while (rep--) l[i++] = (uint8_t)val;
            }
            build(&lc, l, hlit);
            build(&dc, l + hlit, hdist);
            if (inflate_codes(s, &lc, &dc)) return -1;
        } else {
            return -1;
        }
    } while (!final);
    return 0;
}

unsigned char *xs_inflate(const unsigned char *d, size_t n, size_t *out_len) {
    GBuf o = {0};
    gb_grow(&o, 1);
    In s = { d, n, 0, 0, 0, &o };
    if (inflate_all(&s) != 0) { free(o.d); return NULL; }
    *out_len = o.n;
    return o.d;
}

unsigned char *xs_gunzip(const unsigned char *d, size_t n, size_t *out_len) {
    if (n < 18 || d[0] != 0x1f || d[1] != 0x8b || d[2] != 8) return NULL;
    int flg = d[3];
    size_t p = 10;
    if (flg & 4) { if (p + 2 > n) return NULL; p += 2 + (size_t)(d[p] | d[p + 1] << 8); }
    if (flg & 8) { while (p < n && d[p]) p++; p++; }
    if (flg & 16) { while (p < n && d[p]) p++; p++; }
    if (flg & 2) p += 2;
    if (p + 8 > n) return NULL;
    GBuf o = {0};
    gb_grow(&o, 1);
    In s = { d, n - 8, p, 0, 0, &o };
    if (inflate_all(&s) != 0) { free(o.d); return NULL; }
    const unsigned char *t = d + n - 8;
    uint32_t crc = (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
    uint32_t len = (uint32_t)t[4] | (uint32_t)t[5] << 8 | (uint32_t)t[6] << 16 | (uint32_t)t[7] << 24;
    if (len != (uint32_t)o.n || crc != crc32_of(o.d, o.n)) { free(o.d); return NULL; }
    *out_len = o.n;
    return o.d;
}
