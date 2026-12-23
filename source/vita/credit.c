#include "vita/credit.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>
#include <zlib.h>
#include <psp2/io/fcntl.h>

#include "utils/logger.h"
#include "vita/livearea.h"          // generated from extras/livearea by the build
#include "vita/overlay.h"

// Reads up to max bytes; -1 if the file cannot be opened.
static int read_file(const char *path, uint8_t *buf, int max) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return -1;
    int size = 0, n;
    while (size < max && (n = sceIoRead(fd, buf + size, max - size)) > 0) size += n;
    sceIoClose(fd);
    return size;
}

// A file that cannot be read says nothing, so it does not count as replaced.
static bool livearea_replaced(void) {
    enum { MAX = 256 * 1024 };
    uint8_t *buf = malloc(MAX);
    if (!buf) return false;
    bool replaced = false;
    for (unsigned i = 0; i < sizeof(livearea_files) / sizeof(*livearea_files) && !replaced; i++) {
        int n = read_file(livearea_files[i].path, buf, MAX);
        if (n < 0) l_warn("LiveArea: cannot read %s (0x%x)", livearea_files[i].path, n);
        else replaced = (unsigned) n != livearea_files[i].size || crc32(0, buf, n) != livearea_files[i].crc;
        if (replaced) l_info("LiveArea: %s was replaced", livearea_files[i].path);
    }
    int n = replaced ? 0 : read_file("app0:sce_sys/param.sfo", buf, MAX);
    if (n > 0) {                                // the title, a whole string in the file
        static const char title[] = LIVEAREA_TITLE;
        bool found = false;
        for (int i = 1; i + (int) sizeof(title) <= n && !found; i++)
            found = !buf[i - 1] && !memcmp(buf + i, title, sizeof(title));
        if (!found) { replaced = true; l_info("LiveArea: the title was replaced"); }
    }
    free(buf);
    return replaced;
}

void credit_check_livearea(void) {
    if (!livearea_replaced()) return;
    overlay_icons_init();
    glViewport(0, 0, 960, 544);
    for (int i = 0; i < 126; i++) {             // vsync: two seconds; the last frames are black
        float in = (float) i / 20.f, out = (float) (120 - i) / 20.f, a = in < out ? in : out;
        if (a < 0.f) a = 0.f;
        glClear(GL_COLOR_BUFFER_BIT);
        overlay_credit_screen(a < 1.f ? a : 1.f);
        vglSwapBuffers(GL_FALSE);
    }
}
