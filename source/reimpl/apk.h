#ifndef SOLOADER_APK_H
#define SOLOADER_APK_H

// Read-only access to the original Android APK (a ZIP file) so the port can
// stream libAngryBirdsSpace.so and assets/ directly from it, without an
// extraction step.  Thread-safe: all reads are positional (sceIoPread) on one
// shared descriptor, and the index is immutable after apk_open().

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct apk_entry {
    const char *name;      // full path inside the zip, NUL-terminated
    uint32_t name_len;
    uint32_t lho;          // local header offset
    uint32_t data_off;     // resolved lazily (0 = not yet)
    uint32_t csize;
    uint32_t usize;
    uint32_t crc32;
    uint16_t method;       // 0 = stored, 8 = deflate
} apk_entry;

// Opens and indexes the APK.  Returns false if the file is missing/invalid.
bool apk_open(const char *path);
bool apk_is_open(void);
void apk_close(void);

// Looks up an exact zip path (e.g. "assets/data/foo.lua").
const apk_entry *apk_find(const char *name);
// All of them, one by one; NULL after the last.
const apk_entry *apk_entry_at(uint32_t i);

// Absolute file offset of the entry's data (reads the local header once).
// Returns 0 on error.
uint32_t apk_data_offset(const apk_entry *e);

// Reads `len` raw bytes of a *stored* entry starting at `pos`.  Returns bytes
// read or -1.
int apk_read_stored(const apk_entry *e, uint64_t pos, void *dst, size_t len);

// Decompresses (or copies) the whole entry into dst (capacity >= usize).
// Returns true on success.  `verify` also checks the CRC32, which costs about as
// much as a third of the inflating; Android does not do that for assets either.
bool apk_extract(const apk_entry *e, void *dst, bool verify);

// Directory iteration: calls cb for each *direct* child file of dir
// (dir without trailing slash, e.g. "assets/data").  Returns count.
typedef void (*apk_dir_cb)(const char *child_name, void *user);
int apk_list_dir(const char *dir, apk_dir_cb cb, void *user);

#ifdef __cplusplus
}
#endif

#endif
