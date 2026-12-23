#include "draw.h"
#include "fusion.h"

#include <falso_jni/FalsoJNI.h>
#include <so_util/so_util.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "audio.h"
#include "utils/glutil.h"
#include "utils/logger.h"
#include "utils/stats.h"

#define FUSION_API __attribute__((noinline))

typedef JNIEnv *EnvArg;

extern void java_init_runtime_fields(void);

typedef jint (*fn_JNI_OnLoad)(JavaVM *, void *);
typedef void (*fn_config)(EnvArg, jobject, jstring);
typedef jint (*fn_orientations)(EnvArg, jobject);
typedef jboolean (*fn_render_thread)(EnvArg, jobject);
typedef void (*fn_init)(EnvArg, jobject, jint, jint);
typedef jboolean (*fn_resize)(EnvArg, jobject, jint, jint);
typedef jboolean (*fn_bool)(EnvArg, jobject);
typedef void (*fn_void)(EnvArg, jobject);
typedef void (*fn_touch)(EnvArg, jobject, jint, jfloat, jfloat, jint);
typedef void (*fn_axis)(EnvArg, jobject, jint, jfloat, jint);
typedef void (*fn_key)(EnvArg, jobject, jint, jint, jint, jint);
typedef void (*fn_mix)(EnvArg, jobject, jlong, jbyteArray, jint);

static char g_native_application_object[64];
static char g_input_handler_object[64];
static char g_audio_output_object[64];

typedef struct {
    bool resolved;
    bool jni_loaded;
    bool render_thread;
    bool initialized;
    bool resumed;
    bool exiting;
    bool ready;
    int width;
    int height;
    int frame_count;
    jint orientations;

    fn_JNI_OnLoad JNI_OnLoad;
    fn_config config;
    fn_orientations get_possible_orientations;
    fn_render_thread render_thread_query;
    fn_init init;
    fn_resize resize;
    fn_bool update;
    fn_bool render;
    fn_void pause;
    fn_void resume;
    fn_void deinit;
    fn_void frame_clear;
    fn_void interrupt_render;
    fn_touch input;
    fn_axis axis;
    fn_key key;
    fn_mix mix;
} FusionBridge;

static FusionBridge g_bridge;

void *fusion_app_object(void) { return g_native_application_object; }
void *fusion_input_object(void) { return g_input_handler_object; }
void *fusion_audio_object(void) { return g_audio_output_object; }

static void *sym_required(so_module *mod, const char *name) {
    void *address = (void *) so_symbol(mod, name);
    if (!address) {
        l_fatal("Fusion native export missing: %s", name);
    }
    return address;
}

static int resolve_bridge(so_module *mod) {
    memset(&g_bridge, 0, sizeof(g_bridge));
    g_bridge.JNI_OnLoad = (fn_JNI_OnLoad) sym_required(mod, "JNI_OnLoad");
    g_bridge.config = (fn_config) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeConfig");
    g_bridge.get_possible_orientations = (fn_orientations) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeGetPossibleOrientations");
    g_bridge.render_thread_query = (fn_render_thread) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeRenderThread");
    g_bridge.init = (fn_init) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeInit");
    g_bridge.resize = (fn_resize) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeResize");
    g_bridge.update = (fn_bool) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeUpdate");
    g_bridge.render = (fn_bool) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeRender");
    g_bridge.pause = (fn_void) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativePause");
    g_bridge.resume = (fn_void) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeResume");
    g_bridge.deinit = (fn_void) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeDeinit");
    g_bridge.frame_clear = (fn_void) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeFrameClear");
    g_bridge.interrupt_render = (fn_void) sym_required(mod, "Java_com_rovio_fusion_NativeApplication_nativeInterruptRender");
    g_bridge.input = (fn_touch) sym_required(mod, "Java_com_rovio_fusion_MyInputHandler_nativeInput");
    g_bridge.axis = (fn_axis) sym_required(mod, "Java_com_rovio_fusion_MyInputHandler_nativeInputAxis");
    g_bridge.key = (fn_key) sym_required(mod, "Java_com_rovio_fusion_MyInputHandler_nativeKeyInput");
    g_bridge.mix = (fn_mix) sym_required(mod, "Java_com_rovio_fusion_AudioOutput_nativeMixData");
    g_bridge.resolved = g_bridge.JNI_OnLoad && g_bridge.init && g_bridge.update && g_bridge.render;
    return g_bridge.resolved ? 0 : -1;
}

int fusion_start(so_module *mod, int width, int height) {
    if (resolve_bridge(mod) < 0) return -1;
    EnvArg env = &jni;

    java_init_runtime_fields();
    l_info("Fusion: calling JNI_OnLoad");
    jint version = g_bridge.JNI_OnLoad(&jvm, NULL);
    g_bridge.jni_loaded = true;
    l_info("Fusion: JNI_OnLoad returned 0x%08x (JNI 1.6 = 0x00010006)", (unsigned) version);
    if (version != JNI_VERSION_1_6) {
        l_warn("Fusion: unexpected JNI version 0x%08x", (unsigned) version);
    }

    const char *files_dir = DATA_PATH "save";
    jstring jfiles = jni->NewStringUTF(env, files_dir);
    l_info("Fusion: nativeConfig(filesDir=%s)", files_dir);
    g_bridge.config(env, g_native_application_object, jfiles);

    g_bridge.orientations = g_bridge.get_possible_orientations(env, g_native_application_object);
    l_info("Fusion: orientation mask=0x%x, landscape-supported bits(0xA)=0x%x",
           (unsigned) g_bridge.orientations, (unsigned) (g_bridge.orientations & 0xA));
    if ((g_bridge.orientations & 0xA) == 0) {
        l_error("Fusion: build reports no landscape orientation (mask=0x%x)", (unsigned) g_bridge.orientations);
        return -2;
    }

    g_bridge.render_thread = g_bridge.render_thread_query(env, g_native_application_object) != 0;
    l_info("Fusion: nativeRenderThread()=%d", g_bridge.render_thread ? 1 : 0);
    if (g_bridge.render_thread) {
        l_error("Fusion: multi-thread wrapper requested; single-thread bootstrap probe cannot continue yet");
        return -3;
    }

    g_bridge.width = width;
    g_bridge.height = height;
    l_info("Fusion: nativeInit(%d, %d)", width, height);
    g_bridge.init(env, g_native_application_object, width, height);
    g_bridge.initialized = true;

    // Typical Android order is resume-before-surface: doInit sees the pending
    // pause flag cleared and calls nativeResume once, then onResize is called.
    l_info("Fusion: nativeResume() [initial, resume-before-surface]");
    g_bridge.resume(env, g_native_application_object);
    g_bridge.resumed = true;

    jboolean resize_result = g_bridge.resize(env, g_native_application_object, width, height);
    l_info("Fusion: nativeResize(%d, %d) returned %d (Java ignores this boolean)",
           width, height, (int) resize_result);

    g_bridge.ready = g_bridge.resumed && g_bridge.initialized && !g_bridge.exiting;
    l_info("Fusion: startup sequence complete, ready=%d", g_bridge.ready ? 1 : 0);
    return g_bridge.ready ? 0 : -4;
}

bool fusion_update_frame(void) {
    if (!g_bridge.resumed || g_bridge.exiting || !g_bridge.update) return false;
    EnvArg env = &jni;
    unsigned t0 = STAT_NOW();
    jboolean keep_going = g_bridge.update(env, g_native_application_object);
    STAT(update_us, STAT_NOW() - t0);
    (void) t0;
    g_bridge.frame_count++;
    if (!keep_going) {
        l_info("Fusion: nativeUpdate returned false after %d frames; marking EXITING",
               g_bridge.frame_count);
        g_bridge.exiting = true;
        g_bridge.resumed = false;
        return false;
    }
    return true;
}

void fusion_background_foreground(void) {
    if (!g_bridge.resumed || g_bridge.exiting) return;
    draw_sync();
    l_info("Fusion: back from suspend, nativePause + nativeResume");
    g_bridge.pause(&jni, g_native_application_object);
    g_bridge.resume(&jni, g_native_application_object);
}

void fusion_shutdown(void) {
    draw_sync();
    if (!g_bridge.resolved) return;
    EnvArg env = &jni;
    if (g_bridge.initialized) {
        if (g_bridge.resumed) {
            l_info("Fusion: nativePause for shutdown");
            g_bridge.pause(env, g_native_application_object);
            g_bridge.resumed = false;
        }
        l_info("Fusion: nativeDeinit");
        audio_stop();   // never let the mixer run into a destroyed engine
        g_bridge.deinit(env, g_native_application_object);
        g_bridge.initialized = false;
    }
    l_info("Fusion: shutdown called nativeDeinit once");
}

bool fusion_is_ready(void) { return g_bridge.ready; }
bool fusion_should_exit(void) { return g_bridge.exiting || !g_bridge.resolved; }
int fusion_frame_count(void) { return g_bridge.frame_count; }

void fusion_input_touch(int event, float x, float y, int id) {
    draw_sync();
    if (g_bridge.input) g_bridge.input(&jni, g_input_handler_object, event, x, y, id);
}

void fusion_input_axis(int axis, float value, int id) {
    draw_sync();
    if (g_bridge.axis) g_bridge.axis(&jni, g_input_handler_object, axis, value, id);
}

void fusion_input_key(int keycode, int unicode, int event, int id) {
    draw_sync();
    if (g_bridge.key) g_bridge.key(&jni, g_input_handler_object, keycode, event, unicode, id);
}

void fusion_mix_audio(long long mixer, void *byte_array, int bytes) {
    unsigned t0 = STAT_NOW();
    if (g_bridge.mix) g_bridge.mix(&jni, g_audio_output_object, (jlong) mixer, (jbyteArray) byte_array, bytes);
    STAT(mix_us, STAT_NOW() - t0);
    (void) t0;
}
