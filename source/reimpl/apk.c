#include "reimpl/apk.h"
#include "utils/logger.h"

#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

// The game, the preloader's threads and the music read at the same time.  Each takes a
// handle of its own: positional reads on a shared one get mixed up in the emulator.
#define HANDLES 4
static SceUID g_fd = -1, g_fds[HANDLES] = { -1, -1, -1, -1 };
static char g_busy[HANDLES];
static uint32_t g_file_size;
static apk_entry *g_entries;
static uint32_t g_count;
static char *g_names;            // packed name storage
static uint32_t *g_table;        // open-addressing hash: index+1, 0 = empty
static uint32_t g_table_mask;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t hash_name(const char *s, size_t n) {
    uint32_t h = 2166136261u;                       // FNV-1a
    for (size_t i = 0; i < n; i++) { h ^= (uint8_t)s[i]; h *= 16777619u; }
    return h;
}

static int pread_full(void *dst, size_t len, uint32_t off) {
    uint8_t *p = (uint8_t *)dst;
    size_t got = 0;
    int h = 0;
    while (g_fds[h] < 0 || __atomic_test_and_set(&g_busy[h], __ATOMIC_ACQUIRE))
        if (++h == HANDLES) { h = 0; sceKernelDelayThread(200); }
    while (got < len) {
        int r = sceIoPread(g_fds[h], p + got, len - got, (SceOff)(off + got));
        if (r <= 0) break;
        got += (size_t)r;
    }
    __atomic_clear(&g_busy[h], __ATOMIC_RELEASE);
    return got < len ? -1 : 0;
}

bool apk_is_open(void) { return g_fd >= 0 && g_entries; }

void apk_close(void) {
    for (int i = 0; i < HANDLES; i++) {
        if (g_fds[i] >= 0) sceIoClose(g_fds[i]);
        g_fds[i] = -1;
    }
    g_fd = -1;
    free(g_entries); g_entries = NULL;
    free(g_names); g_names = NULL;
    free(g_table); g_table = NULL;
    g_count = 0;
}

bool apk_open(const char *path) {
    if (apk_is_open()) return true;
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    g_fd = g_fds[0] = fd;
    for (int i = 1; i < HANDLES; i++) g_fds[i] = sceIoOpen(path, SCE_O_RDONLY, 0);
    SceOff end = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (end < 22 || end > 0xFFFFFFFFll) goto fail;
    g_file_size = (uint32_t)end;

    // End-of-central-directory record: within the last 64 KiB + 22 bytes.
    uint32_t tail = g_file_size < 65557u ? g_file_size : 65557u;
    uint8_t *buf = malloc(tail);
    if (!buf || pread_full(buf, tail, g_file_size - tail) < 0) { free(buf); goto fail; }
    int eocd = -1;
    for (int i = (int)tail - 22; i >= 0; i--) {
        if (rd32(buf + i) == 0x06054b50u) { eocd = i; break; }
    }
    if (eocd < 0) { free(buf); l_error("apk: no EOCD in %s", path); goto fail; }
    uint32_t total = rd16(buf + eocd + 10);
    uint32_t cd_size = rd32(buf + eocd + 12);
    uint32_t cd_off = rd32(buf + eocd + 16);
    free(buf);
    if (total == 0xFFFF || cd_off == 0xFFFFFFFFu || (uint64_t)cd_off + cd_size > g_file_size) {
        l_error("apk: ZIP64 or corrupt central directory in %s", path);
        goto fail;
    }

    uint8_t *cd = malloc(cd_size);
    if (!cd || pread_full(cd, cd_size, cd_off) < 0) { free(cd); goto fail; }

    g_entries = calloc(total, sizeof(apk_entry));
    g_names = malloc(cd_size);             // names are a subset of the CD bytes
    if (!g_entries || !g_names) { free(cd); goto fail; }
    uint32_t name_used = 0, p = 0;
    for (uint32_t i = 0; i < total; i++) {
        if (p + 46 > cd_size || rd32(cd + p) != 0x02014b50u) { free(cd); l_error("apk: bad CD entry %u", i); goto fail; }
        uint16_t method = rd16(cd + p + 10);
        uint32_t crc = rd32(cd + p + 16), csize = rd32(cd + p + 20), usize = rd32(cd + p + 24);
        uint16_t nlen = rd16(cd + p + 28), xlen = rd16(cd + p + 30), clen = rd16(cd + p + 32);
        uint32_t lho = rd32(cd + p + 42);
        if (p + 46u + nlen > cd_size) { free(cd); goto fail; }
        const char *nm = (const char *)cd + p + 46;
        // Index only what the port can use: assets and the ARMv7 library.
        bool keep = nlen > 0 && nm[nlen - 1] != '/' &&
                    ((nlen > 7 && memcmp(nm, "assets/", 7) == 0) ||
                     (nlen > 16 && memcmp(nm, "lib/armeabi-v7a/", 16) == 0));
        if (keep && (method == 0 || method == 8)) {
            apk_entry *e = &g_entries[g_count++];
            memcpy(g_names + name_used, nm, nlen);
            g_names[name_used + nlen] = 0;
            e->name = g_names + name_used;
            e->name_len = nlen;
            name_used += nlen + 1u;
            e->lho = lho; e->csize = csize; e->usize = usize; e->crc32 = crc; e->method = method;
        }
        p += 46u + nlen + xlen + clen;
    }
    free(cd);

    uint32_t cap = 1;
    while (cap < g_count * 2u) cap <<= 1;
    g_table = calloc(cap, sizeof(uint32_t));
    if (!g_table) goto fail;
    g_table_mask = cap - 1;
    for (uint32_t i = 0; i < g_count; i++) {
        uint32_t h = hash_name(g_entries[i].name, g_entries[i].name_len) & g_table_mask;
        while (g_table[h]) h = (h + 1) & g_table_mask;
        g_table[h] = i + 1;
    }
    l_info("apk: indexed %u entries from %s (%u bytes)", g_count, path, g_file_size);
    return true;

fail:
    apk_close();
    return false;
}

const apk_entry *apk_find(const char *name) {
    if (!g_table || !name) return NULL;
    size_t n = strlen(name);
    uint32_t h = hash_name(name, n) & g_table_mask;
    while (g_table[h]) {
        const apk_entry *e = &g_entries[g_table[h] - 1];
        if (e->name_len == n && memcmp(e->name, name, n) == 0) return e;
        h = (h + 1) & g_table_mask;
    }
    return NULL;
}

const apk_entry *apk_entry_at(uint32_t i) { return i < g_count ? &g_entries[i] : NULL; }

uint32_t apk_data_offset(const apk_entry *ce) {
    apk_entry *e = (apk_entry *)ce;
    uint32_t off = __atomic_load_n(&e->data_off, __ATOMIC_ACQUIRE);
    if (off) return off;
    uint8_t lh[30];
    if (pread_full(lh, sizeof(lh), e->lho) < 0 || rd32(lh) != 0x04034b50u) {
        l_error("apk: bad local header for %s", e->name);
        return 0;
    }
    off = e->lho + 30u + rd16(lh + 26) + rd16(lh + 28);
    if ((uint64_t)off + e->csize > g_file_size) return 0;
    __atomic_store_n(&e->data_off, off, __ATOMIC_RELEASE);   // idempotent race
    return off;
}

int apk_read_stored(const apk_entry *e, uint64_t pos, void *dst, size_t len) {
    if (!e || e->method != 0 || pos > e->usize) return -1;
    if (len > e->usize - pos) len = (size_t)(e->usize - pos);
    if (!len) return 0;
    uint32_t off = apk_data_offset(e);
    if (!off) return -1;
    return pread_full(dst, len, off + (uint32_t)pos) < 0 ? -1 : (int)len;
}

bool apk_extract(const apk_entry *e, void *dst, bool verify) {
    if (!e) return false;
    if (e->usize == 0) return true;
    uint32_t off = apk_data_offset(e);
    if (!off) return false;
    if (e->method == 0) {
        if (pread_full(dst, e->usize, off) < 0) return false;
    } else {
        // Inflate in 256 KiB input chunks; output goes straight to dst.
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
        enum { CHUNK = 256 * 1024 };
        uint8_t *in = malloc(e->csize < CHUNK ? (e->csize ? e->csize : 1) : CHUNK);
        if (!in) { inflateEnd(&zs); return false; }
        zs.next_out = (Bytef *)dst;
        zs.avail_out = e->usize;
        uint32_t done_in = 0;
        int zr = Z_OK;
        while (zr != Z_STREAM_END) {
            if (zs.avail_in == 0) {
                uint32_t n = e->csize - done_in;
                if (n > CHUNK) n = CHUNK;
                if (n == 0 || pread_full(in, n, off + done_in) < 0) break;
                done_in += n;
                zs.next_in = in;
                zs.avail_in = n;
            }
            zr = inflate(&zs, Z_NO_FLUSH);
            if (zr != Z_OK && zr != Z_STREAM_END) break;
        }
        uint32_t produced = (uint32_t)zs.total_out;
        inflateEnd(&zs);
        free(in);
        if (zr != Z_STREAM_END || produced != e->usize) {
            l_error("apk: inflate failed for %s (zr=%d, %u/%u)", e->name, zr, produced, e->usize);
            return false;
        }
    }
    if (verify && crc32(0L, (const Bytef *)dst, e->usize) != e->crc32) {
        l_error("apk: CRC mismatch for %s", e->name);
        return false;
    }
    return true;
}

int apk_list_dir(const char *dir, apk_dir_cb cb, void *user) {
    if (!g_entries || !dir) return 0;
    size_t dl = strlen(dir);
    while (dl && dir[dl - 1] == '/') dl--;
    int n = 0;
    for (uint32_t i = 0; i < g_count; i++) {
        const apk_entry *e = &g_entries[i];
        if (e->name_len <= dl + 1 || memcmp(e->name, dir, dl) != 0 || e->name[dl] != '/') continue;
        const char *child = e->name + dl + 1;
        if (strchr(child, '/')) continue;   // files only, direct children
        if (cb) cb(child, user);
        n++;
    }
    return n;
}
