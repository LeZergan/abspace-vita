/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2021      Rinnegatamante
 * Copyright (C) 2022-2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include <math.h>
#include <stdbool.h>
#include "reimpl/controls.h"
#include "utils/glutil.h"
#include "vita/overlay.h"

#include "utils/utils.h"
#include "utils/dialog.h"
#include "utils/logger.h"
#include "utils/stats.h"
#include "utils/glqueue.h"

#include <stdio.h>
#include <malloc.h>
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/stat.h>

// Helpers for our handling of shaders
GLboolean skip_next_compile = GL_FALSE;
char next_shader_fname[256];
void load_shader(GLuint shader, const char * string, size_t length);

void gl_preload() {
    if (!file_exists("ur0:/data/libshacccg.suprx")
        && !file_exists("ur0:/data/external/libshacccg.suprx")) {
        // Keep the probe usable under HLE emulators, which provide the shader
        // compiler as an import without exposing this file.  Real hardware
        // initialization will fail visibly if no compiler is available.
        l_warn("libshacccg.suprx not found at the usual ur0 paths; continuing to GL init");
    }

#ifdef USE_GLSL_SHADERS
    vglSetSemanticBindingMode(VGL_MODE_POSTPONED);
#endif
}

// Main RAM that vitaGL must leave free: guest thread stacks (512 KiB each),
// the libshacccg.suprx module and audio.
#define VGL_RAM_RESERVE (24 * 1024 * 1024)

// What vitaGL gets besides the 112 MiB of video memory, where the game's textures
// (67 MiB at most) already fit.  It would take everything that is free, and the
// Vita needs two seconds to clear that much.
#define VGL_RAM  (48 * 1024 * 1024)
#define VGL_SLOW (8 * 1024 * 1024)

static void gl_init_now(void) {
    // vitaGL returns GL_TRUE only when it had to clamp the requested
    // resolution; GL_FALSE is the normal success/full-size result.
    // Its clean-up thread may otherwise land on core 0, next to the game.
    vglSetupGarbageCollector(0x10000100, SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2);
    SceKernelFreeMemorySizeInfo left = { .size = sizeof(left) };
    sceKernelGetFreeMemorySize(&left);
    const int spare = left.size_user - VGL_RAM, slow = left.size_phycont - VGL_SLOW;
    GLboolean resized_fallback = vglInitWithCustomThreshold(0, 960, 544, spare > VGL_RAM_RESERVE ? spare : VGL_RAM_RESERVE,
        0, slow > 0 ? slow : 0, 0x7fffffff, SCE_GXM_MULTISAMPLE_NONE);
    vglWaitVblankStart(GL_FALSE);       // see gl_swap()
    l_info("vitaGL init completed (resolution fallback=%d)", (int) resized_fallback);
}

// Setting up vitaGL takes 1.6 seconds, mostly the Vita clearing memory.  That happens on
// another core while the main thread unpacks the game's library.
static SceUID init_thread = -1;
static bool ready;

static int init_entry(SceSize size, void *arg) {
    (void) size; (void) arg;
    gl_init_now();
    return 0;
}

void gl_init_begin(void) {
    init_thread = sceKernelCreateThread("gl_init", init_entry, 0x10000100, 256 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (init_thread >= 0 && sceKernelStartThread(init_thread, 0, NULL) < 0) {
        sceKernelDeleteThread(init_thread);
        init_thread = -1;
    }
}

bool gl_init_wait(void) {
    if (init_thread < 0) return ready;
    sceKernelWaitThreadEnd(init_thread, NULL, NULL);
    sceKernelDeleteThread(init_thread);
    init_thread = -1;
    ready = true;
    return true;
}

void gl_init() {
    if (!gl_init_wait()) gl_init_now();
    ready = true;
}

// ---- Frame pacing / performance statistics ---------------------------------
// The game must hit 60 fps at 960x544.  Every 5 seconds a one-line summary is
// appended to DATA_PATH "logs/perf.log" (not in the players' build) so that
// hardware runs can be judged objectively: frames, average fps, worst frame,
// and how many frames missed the 16.7 ms vblank budget.
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>

#ifdef ABSPACE_LOGS
static SceUInt64 perf_window_start, perf_last;
static unsigned perf_frames, perf_missed;
static SceUInt64 perf_worst;
static SceUInt64 perf_swap;             // time in vglSwapBuffers, mostly waiting for the GPU or vblank

// Memory card writes can take tens of milliseconds, so a low-priority thread does
// them; the render thread only hands over the finished lines.  Release builds write
// just twice a minute, so that the card can sleep in between.
#ifdef DEBUG_SOLOADER
#define PERF_BATCH 1
#else
#define PERF_BATCH 6
#endif
static char perf_line[2048];
static SceUID perf_sema = -1;

static int perf_writer(SceSize args, void *argp) {
    (void) args; (void) argp;
    SceIoStat st;                               // months of play must not fill the card
    if (sceIoGetstat(DATA_PATH "logs/perf.log", &st) >= 0 && st.st_size > 256 * 1024) sceIoRemove(DATA_PATH "logs/perf.log");
    while (sceKernelWaitSema(perf_sema, 1, NULL) >= 0) {
        SceUID fd = sceIoOpen(DATA_PATH "logs/perf.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
        if (fd < 0) continue;
        sceIoWrite(fd, perf_line, strlen(perf_line));
        sceIoClose(fd);
    }
    return sceKernelExitDeleteThread(0);
}

static void perf_flush(SceUInt64 now) {
    SceUInt64 span = now - perf_window_start;
    if (!span || !perf_frames) return;
    if (perf_sema < 0) {
        perf_sema = sceKernelCreateSema("perf_log", 0, 0, 1, NULL);
        SceUID th = sceKernelCreateThread("perf_log", perf_writer, 0x10000100 + 20, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (th >= 0) sceKernelStartThread(th, 0, NULL);
    }
    // Processor time this thread really used, waiting not included
    static SceUInt64 ran_before;
    SceKernelThreadInfo self = { .size = sizeof(self) };
    SceUInt64 ran = sceKernelGetThreadInfo(sceKernelGetThreadId(), &self) >= 0 ? self.runClocks : 0;
    static char lines[sizeof(perf_line)];
    static int used, count = PERF_BATCH - 1;        // the first line goes out at once
    used += snprintf(lines + used, sizeof(lines) - used,
             "t=%llus frames=%u avg_fps=%.2f worst_ms=%.2f over_budget=%u cpu_ms=%.2f swap_ms=%.2f clocks=%d/%d/%d\n",
             (unsigned long long)(now / 1000000ull), perf_frames,
             perf_frames * 1000000.0 / (double) span,
             perf_worst / 1000.0, perf_missed,
             (ran - ran_before) / 1000.0 / perf_frames, perf_swap / 1000.0 / perf_frames,
             scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency());
    ran_before = ran;
    if (++count < PERF_BATCH) return;
    memcpy(perf_line, lines, used + 1);
    used = count = 0;
    sceKernelSignalSema(perf_sema, 1);
}

static void perf_frame(void) {
    SceUInt64 now = sceKernelGetProcessTimeWide();
    if (!perf_window_start) {
        perf_window_start = perf_last = now;
        return;
    }
    SceUInt64 dt = now - perf_last;
    perf_last = now;
    perf_frames++;
    if (dt > perf_worst) perf_worst = dt;
    if (dt > 25000) perf_missed++;          // a skipped 60 Hz vblank shows up as ~33 ms
    if (now - perf_window_start >= 5000000ull) {
        perf_flush(now);
        perf_window_start = now;
        perf_frames = perf_missed = 0;
        perf_worst = perf_swap = 0;
    }
}
#endif

// ---- On-screen pointer for button controls ----------------------------------
// Drawn on top of the finished frame.  Fusion caches GL state, so everything
// changed here is put back; its vertex pointers are set again for every draw.
#define PTR_SEG 24
static GLuint pointer_program;
static float pointer_pos[PTR_SEG * 18][2];
static uint8_t pointer_col[PTR_SEG * 18][4];

static GLuint pointer_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    return sh;
}

static void pointer_init(void) {
    pointer_program = glCreateProgram();
    glAttachShader(pointer_program, pointer_shader(GL_VERTEX_SHADER,
        "attribute vec2 aPos; attribute vec4 aCol; varying vec4 vCol;\n"
        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); vCol = aCol; }\n"));
    glAttachShader(pointer_program, pointer_shader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec4 vCol;\n"
        "void main() { gl_FragColor = vCol; }\n"));
    glBindAttribLocation(pointer_program, 0, "aPos");
    glBindAttribLocation(pointer_program, 1, "aCol");
    glLinkProgram(pointer_program);
    GLint ok = 0;
    glGetProgramiv(pointer_program, GL_LINK_STATUS, &ok);
    if (!ok) l_error("pointer shader did not link");
}

static int pointer_ring(int n, float cx, float cy, float r0, float r1, const uint8_t c0[4], const uint8_t c1[4]) {
    for (int i = 0; i < PTR_SEG; i++) {
        float a = 6.2831853f * (float) i / PTR_SEG, z = 6.2831853f * (float) (i + 1) / PTR_SEG;
        const float ang[6] = { a, a, z, z, a, z };
        const float rad[6] = { r0, r1, r1, r1, r0, r0 };
        for (int k = 0; k < 6; k++, n++) {
            pointer_pos[n][0] = (cx + rad[k] * cosf(ang[k])) / 480.f - 1.f;
            pointer_pos[n][1] = 1.f - (cy + rad[k] * sinf(ang[k])) / 272.f;
            memcpy(pointer_col[n], rad[k] == r0 ? c0 : c1, 4);
        }
    }
    return n;
}

static void pointer_draw(void) {
    float x, y;
    bool pressed;
    if (!pointer_program) {                     // during loading, not mid-game
        pointer_init();
        overlay_icons_init();
    }
    bool pointer = controls_pointer(&x, &y, &pressed);
    if (!pointer && !controls_icons_visible() && ui_state()->credit_y <= 0.f) return;

    static const uint8_t white[4] = { 255, 255, 255, 235 }, gold[4] = { 255, 205, 40, 245 };
    static const uint8_t dark[4] = { 20, 24, 40, 200 }, clear[4] = { 20, 24, 40, 0 };
    const uint8_t *c = pressed ? gold : white;
    float r = pressed ? 11.f : 15.f;
    int n = 0;
    if (pointer) {
        n = pointer_ring(0, x, y, 0.f, 3.5f, c, c);
        n = pointer_ring(n, x, y, r - 3.f, r, c, c);
        n = pointer_ring(n, x, y, r, r + 4.f, dark, clear);
    }

    GLint program = 0, buffer = 0, src = GL_ONE, dst = GL_ZERO, asrc = GL_ONE, adst = GL_ZERO;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
    glGetIntegerv(GL_BLEND_SRC_RGB, &src);
    glGetIntegerv(GL_BLEND_DST_RGB, &dst);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &asrc);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &adst);
    static const GLenum caps[4] = { GL_BLEND, GL_CULL_FACE, GL_DEPTH_TEST, GL_SCISSOR_TEST };
    GLboolean was[4];
    for (int i = 0; i < 4; i++) was[i] = glIsEnabled(caps[i]);

    glEnable(GL_BLEND);
    for (int i = 1; i < 4; i++) if (was[i]) glDisable(caps[i]);
    if (buffer) glBindBuffer(GL_ARRAY_BUFFER, 0);
    overlay_icons_draw();
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(pointer_program);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pointer_pos);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, pointer_col);
    if (n) glDrawArrays(GL_TRIANGLES, 0, n);

    if (buffer) glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glUseProgram(program);
    glBlendFuncSeparate(src, dst, asrc, adst);
    if (!was[0]) glDisable(GL_BLEND);
    for (int i = 1; i < 4; i++) if (was[i]) glEnable(caps[i]);
}

#ifdef ABSPACE_TOUCH_SCRIPT
extern int gl_trace_request, gl_trace_on;
#endif

// On the render thread: what the port draws on top, then the picture goes to the display.
void gl_present(void) {
    unsigned t0 = STAT_NOW();
    pointer_draw();
    STAT(overlay_us, STAT_NOW() - t0);
    (void) t0;
    // The game loads one piece in each frame of its splash screens.  Waiting for the display
    // there only makes that longer; from the first menu on every frame waits for the 60 Hz
    // vertical blank: steady pace, no tearing.
    static bool paced;
    if (!paced && (overlay_seen_menu() || sceKernelGetProcessTimeWide() > 25 * 1000 * 1000)) {
        paced = true;
        vglWaitVblankStart(GL_TRUE);
    }
    vglSwapBuffers(GL_FALSE);
}

void gl_swap() {
    stats_frame();
#ifdef ABSPACE_TOUCH_SCRIPT
    gl_trace_on = gl_trace_request;
    gl_trace_request = 0;
#endif
    SceUInt64 before = sceKernelGetProcessTimeWide();
#ifdef ABSPACE_SAMPLER
    extern unsigned sampler_frame;
    sampler_frame++;
#endif
#ifdef ABSPACE_GL_THREAD
    glqueue_swap();
#else
    gl_present();
#endif
#ifdef ABSPACE_LOGS
    perf_swap += sceKernelGetProcessTimeWide() - before;
    perf_frame();
#else
    (void) before;
#endif
}

// vitaGL's glFinish blocks the CPU until the GPU drains, destroying CPU/GPU
// overlap (Fusion calls it at frame end on some paths).  vitaGL already
// synchronises internally wherever results are read back (glReadPixels, etc.).
void glFinish_soloader(void) {}

void glShaderSource_soloader(GLuint shader, GLsizei count,
                             const GLchar **string, const GLint *_length) {
    l_info("glShaderSource shader=%u count=%d", shader, count);
#ifdef DEBUG_OPENGL
    sceClibPrintf("[gl_dbg] glShaderSource<%p>(shader: %i, count: %i, string: %p, length: %p)\n", __builtin_return_address(0), shader, count, string, _length);
#endif
    if (!string) {
        l_error("<%p> Shader source string is NULL, count: %i",
                   __builtin_return_address(0), count);
        skip_next_compile = GL_TRUE;
        return;
    } else if (!*string) {
        l_error("<%p> Shader source *string is NULL, count: %i",
                   __builtin_return_address(0), count);
        skip_next_compile = GL_TRUE;
        return;
    }

    size_t total_length = 0;

    for (int i = 0; i < count; ++i) {
        if (!_length) {
            total_length += strlen(string[i]);
        } else {
            total_length += _length[i];
        }
    }

    char * str = malloc(total_length+1);
    size_t l = 0;

    for (int i = 0; i < count; ++i) {
        if (!_length) {
            memcpy(str + l, string[i], strlen(string[i]));
            l += strlen(string[i]);
        } else {
            memcpy(str + l, string[i], _length[i]);
            l += _length[i];
        }
    }
    str[total_length] = '\0';
#ifdef ABSPACE_CHECKS
    {
        char fn[96];
        snprintf(fn, sizeof(fn), DATA_PATH "logs/shader_%u.txt", shader);
        SceUID fd = sceIoOpen(fn, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (fd >= 0) { sceIoWrite(fd, str, total_length); sceIoClose(fd); }
    }
#endif

    load_shader(shader, str, total_length);

    free(str);
}

void glCompileShader_soloader(GLuint shader) {
    l_info("glCompileShader shader=%u skip=%d", shader, (int) skip_next_compile);
#ifdef DEBUG_OPENGL
    sceClibPrintf("[gl_dbg] glCompileShader<%p>(shader: %i)\n", __builtin_return_address(0), shader);
#endif

#ifndef USE_GXP_SHADERS
    if (!skip_next_compile) {
        glCompileShader(shader);
#if defined(DUMP_COMPILED_SHADERS) && !defined(USE_GLSL_SHADERS)
        void *bin = vglMalloc(32 * 1024);
        GLsizei len = 0;
        vglGetShaderBinary(shader, 32 * 1024, &len, bin);
        if (len > 0 && len <= 32 * 1024)
            file_save(next_shader_fname, bin, len);
        vglFree(bin);
#endif
    }
    skip_next_compile = GL_FALSE;
#endif
}

// GLSL is translated and compiled by vitaGL in glLinkProgram (postponed mode), so
// no binary exists yet at glCompileShader time.  Caching here used to write 1-2
// byte junk files that crashed the next launch in glShaderBinary.  vitaGL's own
// cache (HAVE_SHADER_CACHE, ux0:data/shader_cache/<title id>) does it correctly.
#if defined(USE_GLSL_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    glShaderSource(shader, 1, &string, &length);
}
#elif defined(USE_CG_SHADERS) && defined(DUMP_COMPILED_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char gxp_path[256];
    char cg_path[256];
    snprintf(gxp_path, sizeof(gxp_path), DATA_PATH"gxp/%s.gxp", sha_name);
    snprintf(cg_path, sizeof(cg_path), DATA_PATH"cg/%s.cg", sha_name);

    if (file_exists(gxp_path)) {
        uint8_t *buffer;
        size_t size;

        file_load(gxp_path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
        skip_next_compile = GL_TRUE;
    } else if (file_exists(cg_path)) {
        char *buffer;
        size_t size;

        file_load(cg_path, (uint8_t **) &buffer, &size);

        glShaderSource(shader, 1, &string, &size);
        strcpy(next_shader_fname, gxp_path);

        free(buffer);
        skip_next_compile = GL_FALSE;
    } else {
        l_warn("Encountered an untranslated shader %s, saving GLSL "
               "and using a dummy shader.", sha_name);

        char glsl_path[256];
        snprintf(glsl_path, sizeof(glsl_path), DATA_PATH"glsl/%s.glsl", sha_name);
        file_mkpath(glsl_path, 0777);
        file_save(glsl_path, (const uint8_t *) string, length);

        if (strstr(string, "gl_FragColor")) {
            const char *dummy_shader = "float4 main() { return float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        } else {
            const char *dummy_shader = "void main(float4 out gl_Position : POSITION ) { gl_Position = float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        }

        skip_next_compile = GL_FALSE;
    }

    free(sha_name);
}
#elif defined(USE_CG_SHADERS) || defined(USE_GXP_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char path[256];
#ifdef USE_CG_SHADERS
    snprintf(path, sizeof(path), DATA_PATH"cg/%s.cg", sha_name);
#else
    snprintf(path, sizeof(path), DATA_PATH"gxp/%s.gxp", sha_name);
#endif

    if (file_exists(path)) {
#ifdef USE_CG_SHADERS
        char *buffer;
        size_t size;

        file_load(path, (uint8_t **) &buffer, &size);

        glShaderSource(shader, 1, &string, &size);

        free(buffer);
#else
        uint8_t *buffer;
        size_t size;

        file_load(path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
#endif
    } else {
        l_warn("Encountered an untranslated shader %s, saving GLSL "
               "and using a dummy shader.", sha_name);

        char glsl_path[256];
        snprintf(glsl_path, sizeof(glsl_path), DATA_PATH"glsl/%s.glsl", sha_name);
        file_mkpath(glsl_path, 0777);
        file_save(glsl_path, (const uint8_t *) string, length);

        if (strstr(string, "gl_FragColor")) {
            const char *dummy_shader = "float4 main() { return float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        } else {
            const char *dummy_shader = "void main(float4 out gl_Position : POSITION ) { gl_Position = float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        }
    }

    free(sha_name);
}
#else
#error "Define one of (USE_GLSL_SHADERS, USE_CG_SHADERS, USE_GXP_SHADERS)"
#endif

#ifdef ABSPACE_TOUCH_SCRIPT
int gl_trace_request, gl_trace_on;
#endif
#ifdef ABSPACE_CHECKS
// Test builds only: logs every GL call of one frame (touch.txt event 5).
#define T(...) do { if (gl_trace_on) l_info("GL " __VA_ARGS__); } while (0)
void t_DrawElements(GLenum m, GLsizei n, GLenum t, const void *i) { T("DrawElements mode=%x n=%d", m, n); STAT(draw, 1); STAT(vertices, n); glDrawElements(m, n, t, i); }
void t_DrawArrays(GLenum m, GLint f, GLsizei n) { T("DrawArrays mode=%x n=%d", m, n); STAT(draw, 1); STAT(vertices, n); glDrawArrays(m, f, n); }
void t_UseProgram(GLuint p) { T("UseProgram %u", p); STAT(program, 1); glUseProgram(p); }
void t_BindTexture(GLenum t, GLuint x) { T("BindTexture %u", x); glBindTexture(t, x); }
void t_BindFramebuffer(GLenum t, GLuint x) { T("BindFramebuffer %u", x); STAT(target, 1); glBindFramebuffer(t, x); }
void t_Uniform1f(GLint l, GLfloat a) { T("Uniform1f %d = %f", l, a); glUniform1f(l, a); }
void t_Uniform4f(GLint l, GLfloat a, GLfloat c, GLfloat d, GLfloat e) { T("Uniform4f %d = %f %f %f %f", l, a, c, d, e); glUniform4f(l, a, c, d, e); }
void t_VertexAttribPointer(GLuint i, GLint n, GLenum t, GLboolean nm, GLsizei st, const void *p) {
    GLint buf = 0; glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buf);
    T("VertexAttribPointer %u size=%d type=%x norm=%d stride=%d ptr=%p buf=%d", i, n, t, nm, st, p, buf);
    if (gl_trace_on && !buf && p) { const float *f = p; const uint8_t *u = p;
        if (t == GL_UNSIGNED_BYTE) l_info("GL   colours %u,%u,%u,%u | %u,%u,%u,%u | %u,%u,%u,%u", u[0],u[1],u[2],u[3],u[4],u[5],u[6],u[7],u[8],u[9],u[10],u[11]);
        else l_info("GL   floats %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f", f[0],f[1],f[2],f[3],f[4],f[5],f[6],f[7],f[8]); }
    glVertexAttribPointer(i, n, t, nm, st, p); }
void t_BufferData(GLenum t, GLsizeiptr n, const void *d, GLenum u) {
    if (gl_trace_on && d && n <= 256) { char l[600]; int k = 0; for (int i = 0; i < n / 4 && k < 560; i++) k += snprintf(l + k, sizeof(l) - k, "%.3g/%08x ", ((const float *) d)[i], ((const unsigned *) d)[i]); l_info("GL BufferData %d: %s", (int) n, l); }
    else T("BufferData %d", (int) n);
    STAT(buffer, 1); STAT(buffer_bytes, n);
    glBufferData(t, n, d, u); }
void t_UniformMatrix4fv(GLint l, GLsizei n, GLboolean tr, const GLfloat *v) { T("UniformMatrix4fv %d", l); STAT(uniform, 1); glUniformMatrix4fv(l, n, tr, v); }
void t_BlendFunc(GLenum a, GLenum c) { T("BlendFunc %x %x", a, c); glBlendFunc(a, c); }
void t_Enable(GLenum a) { T("Enable %x", a); glEnable(a); }
void t_Disable(GLenum a) { T("Disable %x", a); glDisable(a); }
void t_Clear(GLbitfield a) { T("Clear %x", a); glClear(a); }
void t_Scissor(GLint x, GLint y, GLsizei w, GLsizei h) { T("Scissor %d %d %d %d", x, y, w, h); glScissor(x, y, w, h); }
void t_Viewport(GLint x, GLint y, GLsizei w, GLsizei h) { T("Viewport %d %d %d %d", x, y, w, h); glViewport(x, y, w, h); }
unsigned stat_tex_live, stat_tex_count;
static unsigned tex_size[4096];
static void tex_live(GLint level, GLsizei w, GLsizei h, unsigned bpp) {
    GLint id = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
    if (id <= 0 || id >= 4096 || level) return;
    if (!tex_size[id]) stat_tex_count++;
    stat_tex_live += w * h * bpp - tex_size[id];
    tex_size[id] = w * h * bpp;
}
void t_DeleteTextures(GLsizei n, const GLuint *ids) {
    for (int i = 0; i < n; i++) if (ids[i] < 4096 && tex_size[ids[i]]) { stat_tex_live -= tex_size[ids[i]]; stat_tex_count--; tex_size[ids[i]] = 0; }
    glDeleteTextures(n, ids);
}
void t_TexImage2D(GLenum t, GLint lv, GLint in, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const void *d) {
    l_info("GL TexImage2D level=%d %dx%d in=%x f=%x type=%x", lv, w, h, in, f, ty); STAT(texture, 1); STAT(texture_bytes, w * h); tex_live(lv, w, h, ty != GL_UNSIGNED_BYTE ? 2 : f == GL_ALPHA || f == GL_LUMINANCE ? 1 : f == GL_LUMINANCE_ALPHA ? 2 : 4); glTexImage2D(t, lv, in, w, h, b, f, ty, d); }
void t_TexSubImage2D(GLenum t, GLint lv, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, const void *d) {
    STAT(texture, 1); T("TexSubImage2D"); glTexSubImage2D(t, lv, x, y, w, h, f, ty, d); }
void t_CompressedTexImage2D(GLenum t, GLint lv, GLenum in, GLsizei w, GLsizei h, GLint b, GLsizei n, const void *d) {
    l_info("GL CompressedTexImage2D level=%d %dx%d in=%x bytes=%d", lv, w, h, in, n); glCompressedTexImage2D(t, lv, in, w, h, b, n, d); }
void t_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *d) { l_info("GL ReadPixels %d %d %d %d f=%x t=%x", x, y, w, h, f, t); glReadPixels(x, y, w, h, f, t, d); }
#endif
