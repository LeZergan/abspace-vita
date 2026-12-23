/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2022      Rinnegatamante
 * Copyright (C) 2022-2024 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include <stdint.h>
#include <sys/time.h>
#include <psp2/kernel/threadmgr.h>
#include "reimpl/net_offline.h"
#include <stdarg.h>
#include "reimpl/io.h"
#include "reimpl/saves.h"

#include <string.h>
#include <sys/stat.h>
#include <sys/unistd.h>
#include <stdlib.h>
#include <dirent.h>
#include <stdarg.h>
#include <errno.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

#ifdef USE_SCELIBC_IO
#include <libc_bridge/libc_bridge.h>
#endif

#include "utils/logger.h"
#include "utils/stats.h"
#include "utils/utils.h"

// The engine writes the drive as "Ux0:"; only the emulator takes that for "ux0:".
static const char *fix_drive(const char *path, char *buf, size_t size) {
    if (!path || path[0] != 'U' || strncmp(path + 1, "x0:", 3) != 0 || strlen(path) >= size) return path;
    strcpy(buf, path);
    buf[0] = 'u';
    return buf;
}
#define FIX_DRIVE(p) fix_drive(p, (char[512]) { 0 }, 512)

static SceKernelLwMutexWork io_mutex;
static volatile short int io_mutex_inited = 0;

void soloader_io_lock(void) {
    if (!io_mutex_inited) {
        sceKernelCreateLwMutex(&io_mutex, "soloader_io", 0, 0, NULL);
        io_mutex_inited = 1;
    }
    sceKernelLockLwMutex(&io_mutex, 1, NULL);
}

void soloader_io_unlock(void) {
    if (io_mutex_inited)
        sceKernelUnlockLwMutex(&io_mutex, 1);
}

// Includes the following inline utilities:
// int oflags_musl_to_newlib(int flags);
// dirent64_bionic * dirent_newlib_to_bionic(struct dirent* dirent_newlib);
// void stat_newlib_to_bionic(struct stat * src, stat64_bionic * dst);
#include "reimpl/bits/_struct_converters.c"

FILE * fopen_soloader(const char * filename, const char * mode) {
    filename = FIX_DRIVE(filename);
    if (strcmp(filename, "/proc/cpuinfo") == 0) {
        return fopen_soloader("app0:/cpuinfo", mode);
    } else if (strcmp(filename, "/proc/meminfo") == 0) {
        return fopen_soloader("app0:/meminfo", mode);
    } else if (strcmp(filename, "/dev/urandom") == 0 || strcmp(filename, "/dev/random") == 0) {
        return fopen_soloader("app0:/urandom", mode);
    }
    FILE *kept = saves_open(filename, mode);
    if (kept) return kept;

#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    STAT(file, 1);
    if (STAT_ON_MAIN()) STAT(file_main, 1);
    FILE* ret = sceLibcBridge_fopen(filename, mode);
    soloader_io_unlock();
#else
    FILE* ret = fopen(filename, mode);
#endif

    if (ret)
        l_debug("fopen(%s, %s): %p", filename, mode, ret);
    else
        l_warn("fopen(%s, %s): %p", filename, mode, ret);

    return ret;
}

int open_soloader(const char * path, int oflag, ...) {
    path = FIX_DRIVE(path);
    if (strcmp(path, "/proc/cpuinfo") == 0) {
        return open_soloader("app0:/cpuinfo", oflag);
    } else if (strcmp(path, "/proc/meminfo") == 0) {
        return open_soloader("app0:/meminfo", oflag);
    } else if (strcmp(path, "/dev/urandom") == 0) {
        return open_soloader("app0:/urandom", oflag);
    }

    mode_t mode = 0666;
    if (((oflag & BIONIC_O_CREAT) == BIONIC_O_CREAT) ||
        ((oflag & BIONIC_O_TMPFILE) == BIONIC_O_TMPFILE)) {
        va_list args;
        va_start(args, oflag);
        mode = (mode_t)(va_arg(args, int));
        va_end(args);
    }

    saves_settle(path);
    oflag = oflags_bionic_to_newlib(oflag);
    soloader_io_lock();
    int ret = open(path, oflag, mode);
    soloader_io_unlock();
    if (ret >= 0)
        l_debug("open(%s, %x): %i", path, oflag, ret);
    else
        l_warn("open(%s, %x): %i", path, oflag, ret);
    return ret;
}

int fstat_soloader(int fd, stat64_bionic * buf) {
    struct stat st;
    if (saves_is_fd(fd)) {
        memset(&st, 0, sizeof(st));
        st.st_mode = S_IFREG | 0666;
        st.st_size = saves_fd_size(fd);
        stat_newlib_to_bionic(&st, buf);
        return 0;
    }
    soloader_io_lock();
    int res = fstat(fd, &st);
    soloader_io_unlock();

    if (res == 0)
        stat_newlib_to_bionic(&st, buf);

    l_debug("fstat(%i): %i", fd, res);
    return res;
}

int stat_soloader(const char * path, stat64_bionic * buf) {
    path = FIX_DRIVE(path);
    if (strcmp(path, "/system/lib/libOpenSLES.so") == 0) {
        l_debug("stat(%s): returning 0 in case this is a check for OpenSLES support", path);
        return 0;
    }

    const long kept = saves_size(path);
    struct stat st;
    soloader_io_lock();
    int res = stat(path, &st);
    soloader_io_unlock();
    if (kept >= 0) {
        if (res != 0) {                         // the first of its name, or just being replaced
            saves_settle(path);
            res = stat(path, &st);
        } else st.st_size = kept;
    }

    if (res == 0)
        stat_newlib_to_bionic(&st, buf);

    l_debug("stat(%s): %i", path, res);
    return res;
}

int fclose_soloader(FILE * f) {
    if (saves_is(f)) return saves_close(f);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceLibcBridge_fclose(f);
    soloader_io_unlock();
#else
    int ret = fclose(f);
#endif

    l_debug("fclose(%p): %i", f, ret);
    return ret;
}

size_t fread_soloader(void *ptr, size_t size, size_t count, FILE *stream) {
    if (saves_is(stream)) return saves_read(ptr, size, count, stream);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    size_t ret = sceLibcBridge_fread(ptr, size, count, stream);
    soloader_io_unlock();
    return ret;
#else
    return fread(ptr, size, count, stream);
#endif
}

size_t fwrite_soloader(const void *ptr, size_t size, size_t count, FILE *stream) {
    if (saves_is(stream)) return saves_write(ptr, size, count, stream);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    size_t ret = sceLibcBridge_fwrite(ptr, size, count, stream);
    soloader_io_unlock();
    return ret;
#else
    return fwrite(ptr, size, count, stream);
#endif
}

int fseek_soloader(FILE *stream, long offset, int whence) {
    if (saves_is(stream)) return saves_seek(stream, offset, whence);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceLibcBridge_fseek(stream, offset, whence);
    soloader_io_unlock();
    return ret;
#else
    return fseek(stream, offset, whence);
#endif
}

long ftell_soloader(FILE *stream) {
    if (saves_is(stream)) return saves_tell(stream);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    long ret = sceLibcBridge_ftell(stream);
    soloader_io_unlock();
    return ret;
#else
    return ftell(stream);
#endif
}

int fflush_soloader(FILE *stream) {
    if (saves_is(stream)) return 0;
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceLibcBridge_fflush(stream);
    soloader_io_unlock();
    return ret;
#else
    return fflush(stream);
#endif
}

int feof_soloader(FILE *stream) {
    if (saves_is(stream)) return saves_eof(stream);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceLibcBridge_feof(stream);
    soloader_io_unlock();
    return ret;
#else
    return feof(stream);
#endif
}

char *fgets_soloader(char *str, int n, FILE *stream) {
    if (saves_is(stream)) return saves_gets(str, n, stream);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    char *ret = sceLibcBridge_fgets(str, n, stream);
    soloader_io_unlock();
    return ret;
#else
    return fgets(str, n, stream);
#endif
}

int fputs_soloader(const char *str, FILE *stream) {
    if (saves_is(stream)) return saves_write(str, 1, strlen(str), stream) == strlen(str) ? 0 : EOF;
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceLibcBridge_fputs(str, stream);
    soloader_io_unlock();
    return ret;
#else
    return fputs(str, stream);
#endif
}

#ifdef USE_SCELIBC_IO
#define BRIDGE(call) sceLibcBridge_##call
#else
#define BRIDGE(call) call
#endif
// None of these is known to be used on a save; they are here in case one is.
int ferror_soloader(FILE *f) { return saves_is(f) ? 0 : BRIDGE(ferror(f)); }
int fileno_soloader(FILE *f) { return saves_is(f) ? saves_fileno(f) : BRIDGE(fileno(f)); }
int fgetc_soloader(FILE *f) { return saves_is(f) ? saves_getc(f) : BRIDGE(fgetc(f)); }
int fputc_soloader(int c, FILE *f) {
    if (!saves_is(f)) return BRIDGE(fputc(c, f));
    const unsigned char b = c;
    return saves_write(&b, 1, 1, f) ? b : EOF;
}
int ungetc_soloader(int c, FILE *f) {
    if (!saves_is(f)) return BRIDGE(ungetc(c, f));
    return c != EOF && saves_seek(f, -1, SEEK_CUR) == 0 ? c : EOF;
}
int setvbuf_soloader(FILE *f, char *buf, int mode, size_t size) { return saves_is(f) ? 0 : BRIDGE(setvbuf(f, buf, mode, size)); }
int vfprintf_soloader(FILE *f, const char *format, va_list args) {
    if (!saves_is(f)) return BRIDGE(vfprintf(f, format, args));
    char *text = NULL;
    const int n = vasprintf(&text, format, args);
    if (n >= 0) saves_write(text, 1, n, f);
    free(text);
    return n;
}
int fprintf_soloader(FILE *f, const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int n = vfprintf_soloader(f, format, args);
    va_end(args);
    return n;
}

int close_soloader(int fd) {
    if (offline_is_pipe(fd)) return offline_pipe_close(fd);
    soloader_io_lock();
    int ret = close(fd);
    soloader_io_unlock();
    l_debug("close(%i): %i", fd, ret);
    return ret;
}

DIR* opendir_soloader(char* _pathname) {
    saves_folder(FIX_DRIVE(_pathname));
    soloader_io_lock();
    DIR* ret = opendir(FIX_DRIVE(_pathname));
    soloader_io_unlock();
    l_debug("opendir(\"%s\"): %p", _pathname, ret);
    return ret;
}

struct dirent64_bionic * readdir_soloader(DIR * dir) {
    static struct dirent64_bionic dirent_tmp;

    soloader_io_lock();
    struct dirent* ret = readdir(dir);
    soloader_io_unlock();
    l_debug("readdir(%p): %p", dir, ret);

    if (ret) {
        dirent64_bionic* entry_tmp = dirent_newlib_to_bionic(ret);
        memcpy(&dirent_tmp, entry_tmp, sizeof(dirent64_bionic));
        free(entry_tmp);
        return &dirent_tmp;
    }

    return NULL;
}

int readdir_r_soloader(DIR * dirp, dirent64_bionic * entry,
                       dirent64_bionic ** result) {
    struct dirent dirent_tmp;
    struct dirent * pdirent_tmp;

    soloader_io_lock();
    int ret = readdir_r(dirp, &dirent_tmp, &pdirent_tmp);
    soloader_io_unlock();

    if (ret == 0) {
        dirent64_bionic* entry_tmp = dirent_newlib_to_bionic(&dirent_tmp);
        memcpy(entry, entry_tmp, sizeof(dirent64_bionic));
        *result = (pdirent_tmp != NULL) ? entry : NULL;
        free(entry_tmp);
    }

    l_debug("readdir_r(%p, %p, %p): %i", dirp, entry, result, ret);
    return ret;
}

int closedir_soloader(DIR * dir) {
    soloader_io_lock();
    int ret = closedir(dir);
    soloader_io_unlock();
    l_debug("closedir(%p): %i", dir, ret);
    return ret;
}

int fcntl_soloader(int fd, int cmd, ...) {
    if (offline_is_pipe(fd)) {
        va_list ap;
        va_start(ap, cmd);
        int arg = va_arg(ap, int);
        va_end(ap);
        return offline_pipe_fcntl(fd, cmd, arg);
    }
    l_warn("fcntl(%i, %i, ...): not implemented", fd, cmd);
    return 0;
}

// ANDROID_ALARM_GET_TIME(type) on /dev/alarm: _IOW('a', 4 | (type << 4), timespec).
// Fusion takes its frame clock from this and does not check the open() result,
// so it must be answered whatever the fd: otherwise game time stands still.
#define ALARM_GET_TIME_MASK 0xffffff0fu
#define ALARM_GET_TIME      0x40086104u

int ioctl_soloader(int fd, int request, ...) {
    if (((uint32_t) request & ALARM_GET_TIME_MASK) == ALARM_GET_TIME) {
        va_list ap;
        va_start(ap, request);
        int32_t *ts = va_arg(ap, int32_t *);    // bionic timespec: 2 x 32 bit
        va_end(ap);
        int type = ((uint32_t) request >> 4) & 0xf;
        if (type <= 1) {                        // RTC: wall clock
            struct timeval tv;
            gettimeofday(&tv, NULL);
            ts[0] = (int32_t) tv.tv_sec;
            ts[1] = (int32_t) tv.tv_usec * 1000;
        } else {                                // elapsed since boot
            uint64_t us = sceKernelGetSystemTimeWide();
            ts[0] = (int32_t) (us / 1000000u);
            ts[1] = (int32_t) (us % 1000000u) * 1000;
        }
        return 0;
    }
    l_warn("ioctl(%i, %i, ...): not implemented", fd, request);
    return 0;
}

int fsync_soloader(int fd) {
    if (saves_is_fd(fd)) return 0;              // the thread does it
#ifdef USE_SCELIBC_IO
    // Guest stdio is backed by SceLibcBridge; fileno() therefore returns a
    // SceUID (negative), not a newlib fd.  newlib fsync() rejects it, which
    // made Fusion discard every completed save as "unsynchronized".
    // No io lock here: a card can take over 100 ms to flush, and the render
    // thread would wait for that in its next file call.
    if (STAT_ON_MAIN()) STAT(sync_main, 1);
    int ret = sceIoSyncByFd((SceUID)fd, 0);
    if (ret < 0) {
        // Device-level flush fallback for filesystems that do not implement
        // per-fd sync. Treat an unavailable sync primitive as success only
        // after the file has already been flushed by its stdio layer.
        int dev_ret = sceIoSync("ux0:", 0);
        if (dev_ret >= 0) ret = 0;
    }
    l_debug("fsync(%i): %i (SceIoSyncByFd)", fd, ret);
    return ret;
#else
    int ret = fsync(fd);
    l_debug("fsync(%i): %i", fd, ret);
    return ret;
#endif
}

int rename_soloader(const char *oldpath, const char *newpath) {
    oldpath = FIX_DRIVE(oldpath);
    newpath = FIX_DRIVE(newpath);
    if (saves_rename(oldpath, newpath)) return 0;
#ifdef USE_SCELIBC_IO
    // Guest files were created through SceLibcBridge.  Routing rename through
    // the native newlib POSIX wrapper does not understand the Sce device path
    // ("Ux0:"/"ux0:") and left completed *.tmp saves behind forever.
    soloader_io_lock();
    int ret = sceIoRename(oldpath, newpath);
    SceIoStat st;
    if (ret < 0 && sceIoGetstat(oldpath, &st) >= 0 && sceIoGetstat(newpath, &st) >= 0) {
        sceIoRemove(newpath);           // a Vita does not replace files, unlike Android
        ret = sceIoRename(oldpath, newpath);
    }
    soloader_io_unlock();
    if (ret < 0) {
        l_error("rename(%s -> %s): sceIoRename returned 0x%x", oldpath, newpath, ret);
        errno = EIO;
        return -1;
    }
    l_debug("rename(%s -> %s): ok", oldpath, newpath);
    return 0;
#else
    return rename(oldpath, newpath);
#endif
}

int remove_soloader(const char *path) {
    path = FIX_DRIVE(path);
    saves_settle(path);
#ifdef USE_SCELIBC_IO
    soloader_io_lock();
    int ret = sceIoRemove(path);
    soloader_io_unlock();
    if (ret < 0) {
        errno = ENOENT;
        return -1;
    }
    return 0;
#else
    return remove(path);
#endif
}

int access_soloader(const char *path, int mode) { path = FIX_DRIVE(path); saves_settle(path); return access(path, mode); }
int mkdir_soloader(const char *path, mode_t mode) { return mkdir(FIX_DRIVE(path), mode); }
int rmdir_soloader(const char *path) { return rmdir(FIX_DRIVE(path)); }
int truncate_soloader(const char *path, off_t size) { path = FIX_DRIVE(path); saves_settle(path); return truncate(path, size); }
int utime_soloader(const char *path, const struct utimbuf *t) { return utime(FIX_DRIVE(path), t); }
int chmod_soloader(const char *path, mode_t mode) { return chmod(FIX_DRIVE(path), mode); }
char *realpath_soloader(const char *path, char *out) { return realpath(FIX_DRIVE(path), out); }
