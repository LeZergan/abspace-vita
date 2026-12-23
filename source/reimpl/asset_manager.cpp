#include "preload.h"
#include "reimpl/asset_manager.h"
#include "reimpl/apk.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <psp2/kernel/processmgr.h>
#include <pthread.h>
#include <malloc.h>
#include <climits>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>
#include <errno.h>
#include <psp2/apputil.h>
#include <psp2/system_param.h>

#ifdef USE_SCELIBC_IO
#include <libc_bridge/libc_bridge.h>
#endif

extern "C" {
#include "vita/overlay.h"
#include "vita/i18n.h"
void soloader_io_lock(void);
void soloader_io_unlock(void);
}

// Assets are streamed from the original APK ("assets/<name>"), opened by init.c.
// Without one they would come from an extracted tree at
//   ux0:data/abspace/game/assets/...
#ifndef ASSET_ROOT
#define ASSET_ROOT DATA_PATH "game/assets/"
#endif

// Per-call asset tracing is far too chatty for normal runs (hundreds of calls
// per level load); enable with -DASSET_TRACE when debugging.
#ifdef ASSET_TRACE
#define a_trace(...) l_debug(__VA_ARGS__)
#else
#define a_trace(...) do {} while (0)
#endif

// Text assets are handed to C string functions, so keep a terminating NUL.
#define ASSET_TAIL_SLACK 1u

typedef struct assetManager {
    pthread_mutex_t lock;
    uint32_t magic;
} assetManager;

typedef struct AssetImpl {
    uint32_t magic;
    pthread_mutex_t lock;
    const apk_entry* entry;   // APK-backed asset, or nullptr for a loose file
    char* filename;           // loose-file path (diagnostics) or zip name
    uint8_t* buffer;          // whole contents once loaded, NUL-terminated
    uint64_t length;
    uint64_t position;
    bool opened;
    bool buffer_loaded;
} AssetImpl;

typedef struct AssetDirImpl {
    uint32_t magic;
    std::vector<std::string> names;
    size_t next;
} AssetDirImpl;

static constexpr uint32_t kAssetManagerMagic = 0x414D4752u;
static constexpr uint32_t kAssetMagic = 0x41535354u;
static constexpr uint32_t kAssetDirMagic = 0x41444952u;

static AAssetManager* g_asset_manager = nullptr;
static bool use_apk() {
    return apk_is_open();
}

static FILE* asset_fopen(const char* path, const char* mode) {
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    FILE* ret = sceLibcBridge_fopen(path, mode);
    soloader_io_unlock();
    return ret;
#else
    return fopen(path, mode);
#endif
}

static int asset_fclose(FILE* f) {
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceLibcBridge_fclose(f);
    soloader_io_unlock();
    return ret;
#else
    return fclose(f);
#endif
}

static size_t asset_fread(void* out, size_t size, FILE* f) {
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    size_t ret = sceLibcBridge_fread(out, 1, size, f);
    soloader_io_unlock();
    return ret;
#else
    return fread(out, 1, size, f);
#endif
}

static int asset_fseek(FILE* f, int64_t offset, int whence) {
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceLibcBridge_fseek(f, (long) offset, whence);
    soloader_io_unlock();
    return ret;
#else
    return fseek(f, (long) offset, whence);
#endif
}

static long asset_ftell(FILE* f) {
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    long ret = sceLibcBridge_ftell(f);
    soloader_io_unlock();
    return ret;
#else
    return ftell(f);
#endif
}

// Normalises an AssetManager path ("data/x", "./data/x", "data//x") and rejects
// absolute paths and "..".
static bool valid_asset_name(const char* filename, char* clean, size_t capacity) {
    if (!filename) return false;
    while (filename[0] == '.' && filename[1] == '/') filename += 2;
    if (!*filename) return false;
    size_t length = strlen(filename);
    if (length >= capacity) return false;
    if (filename[0] == '/' || strchr(filename, '\\') || strchr(filename, ':'))
        return false;
    size_t out = 0, start = 0;
    while (start <= length) {
        size_t end = start;
        while (end < length && filename[end] != '/') ++end;
        size_t part_len = end - start;
        if (part_len == 2 && filename[start] == '.' && filename[start + 1] == '.')
            return false;
        if (part_len > 0 && !(part_len == 1 && filename[start] == '.')) {
            if (out) clean[out++] = '/';
            memcpy(clean + out, filename + start, part_len);
            out += part_len;
        }
        if (end == length) break;
        start = end + 1;
    }
    clean[out] = 0;
    return out > 0;
}

static uint8_t* alloc_contents(uint64_t length) {
    if (length > SIZE_MAX - ASSET_TAIL_SLACK) return nullptr;
    auto* p = static_cast<uint8_t*>(malloc(static_cast<size_t>(length) + ASSET_TAIL_SLACK));
    if (p) p[length] = 0;
    return p;
}

// Loads the whole asset into memory.  Caller holds a->lock.
static bool load_asset_buffer(AssetImpl* a) {
    if (a->buffer_loaded) return true;
    if (!a->entry) return false;    // loose files are loaded eagerly at open
    uint8_t* buf = alloc_contents(a->length);
    if (!buf) {
        l_error("asset: out of memory loading %s (%llu bytes)", a->filename,
                (unsigned long long) a->length);
        return false;
    }
    if (!apk_extract(a->entry, buf, false)) {
        free(buf);
        return false;
    }
    a->buffer = buf;
    a->buffer_loaded = true;
    return true;
}

static AssetImpl* new_asset(const char* name) {
    auto* a = static_cast<AssetImpl*>(calloc(1, sizeof(AssetImpl)));
    if (!a) return nullptr;
    a->filename = strdup(name);
    if (!a->filename) { free(a); return nullptr; }
    pthread_mutex_init(&a->lock, nullptr);
    a->magic = kAssetMagic;
    return a;
}

static void free_asset(AssetImpl* a) {
    free(a->buffer);
    free(a->filename);
    pthread_mutex_destroy(&a->lock);
    free(a);
}

AAssetManager* AAssetManager_create() {
    if (g_asset_manager) return g_asset_manager;
    auto* mgr = static_cast<assetManager*>(calloc(1, sizeof(assetManager)));
    if (!mgr) return nullptr;
    pthread_mutex_init(&mgr->lock, nullptr);
    mgr->magic = kAssetManagerMagic;
    g_asset_manager = reinterpret_cast<AAssetManager*>(mgr);
    use_apk();
    return g_asset_manager;
}

AAssetManager* AAssetManager_fromJava(void* env, void* javaAssetManager) {
    (void) env;
    (void) javaAssetManager;
    return AAssetManager_create();
}

static AAsset* open_from_apk(const char* rel, int mode) {
    char zname[1100];
    if (snprintf(zname, sizeof(zname), "assets/%s", rel) >= (int) sizeof(zname)) return nullptr;
    const apk_entry* e = apk_find(zname);
    if (!e) {
        l_warn("AAssetManager_open: '%s' not in APK", rel);
        return nullptr;
    }
    AssetImpl* a = new_asset(zname);
    if (!a) return nullptr;
    a->entry = e;
    a->length = e->usize;
    a->opened = true;
    // Compressed entries must be inflated before any access; do it now for
    // whole-buffer users (the common case) so errors surface at open time.
    // Stored entries (mp3, lua, png) are streamed with positional reads and
    // only buffered if the game asks for AAsset_getBuffer.
    if (e->method != 0 && mode != AASSET_MODE_STREAMING) {
        if (!load_asset_buffer(a)) { free_asset(a); return nullptr; }
    }
    a_trace("AAssetManager_open(%s) -> %p (%u bytes, %s)", rel, a, e->usize,
            e->method ? "deflate" : "stored");
    return reinterpret_cast<AAsset*>(a);
}

static AAsset* open_loose(const char* rel) {
    char realp[1200];
    if (snprintf(realp, sizeof(realp), "%s%s", ASSET_ROOT, rel) >= (int) sizeof(realp)) {
        l_error("AAssetManager_open: translated path too long for '%s'", rel);
        return nullptr;
    }
    FILE* f = asset_fopen(realp, "rb");
    if (!f) {
        l_warn("AAssetManager_open: missing '%s' -> '%s' caller=%p", rel, realp,
               __builtin_return_address(0));
        return nullptr;
    }
    asset_fseek(f, 0, SEEK_END);
    long end = asset_ftell(f);
    asset_fseek(f, 0, SEEK_SET);
    AssetImpl* a = end >= 0 ? new_asset(realp) : nullptr;
    uint8_t* buf = a ? alloc_contents(static_cast<uint64_t>(end)) : nullptr;
    size_t got = 0, n = static_cast<size_t>(end < 0 ? 0 : end);
    while (buf && got < n) {
        size_t chunk = asset_fread(buf + got, n - got, f);
        if (chunk == 0) break;
        got += chunk;
    }
    asset_fclose(f);
    if (!a || !buf || got != n) {
        l_error("AAssetManager_open: could not read '%s'", realp);
        free(buf);
        if (a) free_asset(a);
        return nullptr;
    }
    a->buffer = buf;
    a->buffer_loaded = true;
    a->length = n;
    a->opened = true;
    a_trace("AAssetManager_open(%s) -> %p (%u bytes, loose)", rel, a, (unsigned) n);
    return reinterpret_cast<AAsset*>(a);
}

static void* read_original(const char* rel, unsigned* size) {
    AAsset* asset = use_apk() ? open_from_apk(rel, AASSET_MODE_BUFFER) : open_loose(rel);
    if (!asset) return nullptr;
    const void* data = AAsset_getBuffer(asset);
    *size = static_cast<unsigned>(AAsset_getLength64(asset));
    void* copy = data ? malloc(*size + 1) : nullptr;
    if (copy) memcpy(copy, data, *size);
    AAsset_close(asset);
    return copy;
}

// Texts and fonts in the console's language, see vita/i18n.h
static void* translated_asset(const char* rel, unsigned* size) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static int state = 0;
    pthread_mutex_lock(&lock);
    if (state == 0) {
        int lang = SCE_SYSTEM_PARAM_LANG_ENGLISH_US;
        sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang);
        state = i18n_init(lang) ? 1 : -1;
    }
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    void* data = state > 0 ? i18n_asset(rel, size, read_original) : nullptr;
    if (data) l_debug("%s made in %u ms", rel, (unsigned) ((sceKernelGetProcessTimeWide() - t0) / 1000));
    pthread_mutex_unlock(&lock);
    return data;
}

void* asset_make(const char* rel, unsigned* size) {
    if (vita_lua_data(rel, size)) return nullptr;       // open_builtin() has it
    if (void* made = translated_asset(rel, size)) {
        if (void* room = realloc(made, *size + ASSET_TAIL_SLACK)) made = room;
        static_cast<uint8_t*>(made)[*size] = 0;
        return made;
    }
    char zname[1100];
    if (!use_apk() || snprintf(zname, sizeof(zname), "assets/%s", rel) >= (int) sizeof(zname)) return nullptr;
    const apk_entry* e = apk_find(zname);
    uint8_t* data = e ? alloc_contents(e->usize) : nullptr;
    if (data && !apk_extract(e, data, false)) { free(data); data = nullptr; }
    if (data) *size = e->usize;
    return data;
}

// The port's own script and translations, compiled into the eboot; the APK
// stays untouched.
static AAsset* open_builtin(const char* rel) {
    unsigned size = 0;
    const void* data = nullptr;
    void* made = nullptr;
    data = vita_lua_data(rel, &size);
    if (!data) data = made = translated_asset(rel, &size);
    if (!data) return nullptr;
    struct Release { void* p; ~Release() { free(p); } } release{made};
    AssetImpl* a = new_asset(rel);
    if (!a) return nullptr;
    a->buffer = alloc_contents(size);
    if (!a->buffer) { free_asset(a); return nullptr; }
    memcpy(a->buffer, data, size);
    a->buffer_loaded = true;
    a->length = size;
    a->opened = true;
    l_info("Serving built-in %s (%u bytes)", rel, size);
    return reinterpret_cast<AAsset*>(a);
}

AAsset* AAssetManager_open(AAssetManager* mgr, const char* filename, int mode) {
    (void) mgr;
    char rel[1024];
    if (!valid_asset_name(filename, rel, sizeof(rel))) {
        l_error("AAssetManager_open: rejected unsafe asset path '%s'",
                filename ? filename : "(null)");
        return nullptr;
    }
    STAT(asset_open, 1);
    preload_opened(rel);
    unsigned size = 0;
    if (void* ready = preload_take(rel, &size)) {
        AssetImpl* a = new_asset(rel);
        if (!a) { free(ready); return nullptr; }
        a->buffer = static_cast<uint8_t*>(ready);
        a->buffer_loaded = true;
        a->length = size;
        a->opened = true;
        return reinterpret_cast<AAsset*>(a);
    }
    if (AAsset* own = open_builtin(rel)) return own;
    return use_apk() ? open_from_apk(rel, mode) : open_loose(rel);
}

const void* AAsset_getBuffer(AAsset* asset) {
    auto* a = reinterpret_cast<AssetImpl*>(asset);
    if (!a || a->magic != kAssetMagic || !a->opened) return nullptr;
    pthread_mutex_lock(&a->lock);
    const void* result = load_asset_buffer(a) ? a->buffer : nullptr;
    pthread_mutex_unlock(&a->lock);
    a_trace("AAsset_getBuffer(%p) -> %p len=%llu", asset, result,
            (unsigned long long) a->length);
    return result;
}

long long AAsset_getLength64(AAsset* asset) {
    auto* a = reinterpret_cast<AssetImpl*>(asset);
    if (!a || a->magic != kAssetMagic) return -1;
    return static_cast<long long>(a->length);
}

void AAsset_close(AAsset* asset) {
    auto* a = reinterpret_cast<AssetImpl*>(asset);
    if (!a || a->magic != kAssetMagic) return;
    a_trace("AAsset_close(%p)", asset);
    pthread_mutex_lock(&a->lock);
    a->opened = false;
    a->magic = 0;
    pthread_mutex_unlock(&a->lock);
    free_asset(a);
}

int AAsset_read(AAsset* asset, void* buf, size_t count) {
    auto* a = reinterpret_cast<AssetImpl*>(asset);
    if (!a || a->magic != kAssetMagic || !a->opened) return -1;
    if (!buf && count) return -1;
    if (count > static_cast<size_t>(INT_MAX)) count = INT_MAX;
    pthread_mutex_lock(&a->lock);
    if (a->position >= a->length) {
        pthread_mutex_unlock(&a->lock);
        return 0;
    }
    if (count > a->length - a->position) count = static_cast<size_t>(a->length - a->position);
    STAT(asset_read, 1);
    STAT(asset_bytes, count);
    if (STAT_ON_MAIN()) STAT(asset_main, 1);
    int total;
    if (a->buffer_loaded) {
        memcpy(buf, a->buffer + a->position, count);
        total = static_cast<int>(count);
    } else if (a->entry && a->entry->method == 0) {
        total = apk_read_stored(a->entry, a->position, buf, count);
    } else if (load_asset_buffer(a)) {
        memcpy(buf, a->buffer + a->position, count);
        total = static_cast<int>(count);
    } else {
        total = -1;
    }
    if (total > 0) a->position += static_cast<uint64_t>(total);
    pthread_mutex_unlock(&a->lock);
    return total;
}

off_t AAsset_seek(AAsset* asset, off_t offset, int whence) {
    auto* a = reinterpret_cast<AssetImpl*>(asset);
    if (!a || a->magic != kAssetMagic || !a->opened) return static_cast<off_t>(-1);
    pthread_mutex_lock(&a->lock);
    int64_t base = 0;
    if (whence == SEEK_CUR) base = static_cast<int64_t>(a->position);
    else if (whence == SEEK_END) base = static_cast<int64_t>(a->length);
    else if (whence != SEEK_SET) {
        pthread_mutex_unlock(&a->lock);
        return static_cast<off_t>(-1);
    }
    int64_t target = base + static_cast<int64_t>(offset);
    if (target < 0 || static_cast<uint64_t>(target) > a->length) {
        pthread_mutex_unlock(&a->lock);
        return static_cast<off_t>(-1);
    }
    a->position = static_cast<uint64_t>(target);
    pthread_mutex_unlock(&a->lock);
    return static_cast<off_t>(target);
}

off_t AAsset_getRemainingLength(AAsset* asset) {
    auto* a = reinterpret_cast<AssetImpl*>(asset);
    if (!a || a->magic != kAssetMagic || !a->opened) return static_cast<off_t>(-1);
    return static_cast<off_t>(a->length - a->position);
}

off_t AAsset_getLength(AAsset* asset) {
    auto* a = reinterpret_cast<AssetImpl*>(asset);
    if (!a || a->magic != kAssetMagic) return static_cast<off_t>(-1);
    return static_cast<off_t>(a->length);
}

static void dir_collect(const char* child, void* user) {
    static_cast<AssetDirImpl*>(user)->names.emplace_back(child);
}

AAssetDir* AAssetManager_openDir(AAssetManager* mgr, const char* dirName) {
    (void) mgr;
    auto* d = new (std::nothrow) AssetDirImpl();
    if (!d) return nullptr;
    d->magic = kAssetDirMagic;
    d->next = 0;
    char rel[1024];
    if (use_apk()) {
        std::string zdir = "assets";
        if (dirName && *dirName && valid_asset_name(dirName, rel, sizeof(rel)))
            zdir += std::string("/") + rel;
        apk_list_dir(zdir.c_str(), dir_collect, d);
    }
    // Android returns an empty (non-NULL) directory for missing paths.
    return reinterpret_cast<AAssetDir*>(d);
}

const char* AAssetDir_getNextFileName(AAssetDir* assetDir) {
    auto* d = reinterpret_cast<AssetDirImpl*>(assetDir);
    if (!d || d->magic != kAssetDirMagic || d->next >= d->names.size()) return nullptr;
    return d->names[d->next++].c_str();
}

void AAssetDir_close(AAssetDir* assetDir) {
    auto* d = reinterpret_cast<AssetDirImpl*>(assetDir);
    if (!d || d->magic != kAssetDirMagic) return;
    d->magic = 0;
    delete d;
}

int AAsset_openFileDescriptor(AAsset* asset, off_t* outStart, off_t* outLength) {
    (void) asset;
    if (outStart) *outStart = 0;
    if (outLength) *outLength = 0;
    errno = ENOSYS;
    return -1;
}
