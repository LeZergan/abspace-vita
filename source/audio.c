#include "audio.h"
#include "fusion.h"
#include "utils/logger.h"

#include <falso_jni/FalsoJNI.h>
#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <math.h>
#include <pthread.h>
#include <string.h>

// AudioTrack replacement: a thread pulls PCM from the game's mixer through
// nativeMixData() and plays it on the MAIN port.  MAIN runs at the DAC's native
// 48 kHz; the game mixes at 16 kHz mono (as its MP3s are), so the signal is
// upsampled here with a windowed-sinc polyphase filter.  Opening a 16 kHz port
// instead made a full-volume click at boot in Vita3K.
#define OUT_RATE  48000
#define OUT_GRAIN 768                   // 16 ms; a multiple of 64
#define TAPS      16                    // input samples per output sample
#define MAX_UP    6                     // 8 kHz -> 48 kHz

static struct {
    int64_t mixer;
    int rate, channels, bits;
    int up;                             // OUT_RATE / rate
    int port;
    volatile bool running;
    bool started;
    pthread_t thread;
} g_audio = { .port = -1 };

static int16_t g_pcm[2][OUT_GRAIN * 2] __attribute__((aligned(64)));
static float g_fir[MAX_UP][TAPS];
static float g_in[2][TAPS - 1 + OUT_GRAIN];     // history followed by new samples

static void fir_init(int up) {
    const int n = up * TAPS;
    const float pi = 3.14159265f;
    for (int p = 0; p < up; p++) {
        float sum = 0.f;
        for (int t = 0; t < TAPS; t++) {
            float x = ((float) (t * up + p) - (float) (n - 1) * 0.5f) / (float) up;
            float w = 0.42f - 0.5f * cosf(2.f * pi * (float) (t * up + p) / (float) (n - 1))
                    + 0.08f * cosf(4.f * pi * (float) (t * up + p) / (float) (n - 1));
            float c = fabsf(x) < 1e-5f ? 1.f : sinf(pi * x) / (pi * x);
            g_fir[p][TAPS - 1 - t] = c * w;     // reversed: applied oldest first
            sum += c * w;
        }
        for (int t = 0; t < TAPS; t++) g_fir[p][t] /= sum;
    }
}

static void upsample(int ch, int in_count, int16_t *out) {
    float *in = g_in[ch];
    for (int i = 0; i < in_count; i++) {
        for (int p = 0; p < g_audio.up; p++) {
            const float *h = g_fir[p];
            float acc = 0.f;
            for (int t = 0; t < TAPS; t++) acc += in[i + t] * h[t];
            if (acc > 32767.f) acc = 32767.f;
            if (acc < -32768.f) acc = -32768.f;
            out[(i * g_audio.up + p) * 2 + ch] = (int16_t) acc;
        }
    }
    memmove(in, in + in_count, (TAPS - 1) * sizeof(float));
}

void audio_configure(int64_t mixer, int sample_rate, int channels, int bits) {
    audio_stop();
    g_audio.mixer = mixer;
    g_audio.rate = sample_rate;
    g_audio.channels = channels;
    g_audio.bits = bits;
    l_info("audio: AudioOutput(rate=%d, channels=%d, bits=%d)", sample_rate, channels, bits);
}

static void *audio_thread(void *arg) {
    (void) arg;
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 64);
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_2);
    const int ch = g_audio.channels;
    const int frames = OUT_GRAIN / g_audio.up;
    const int bytes = frames * ch * (g_audio.bits / 8);
    jbyteArray array = jni->NewByteArray(&jni, bytes);
    jbyte *pcm = array ? jni->GetByteArrayElements(&jni, array, NULL) : NULL;
    if (pcm) memset(pcm, 0, bytes);             // Java arrays start zeroed
    memset(g_in, 0, sizeof(g_in));
    fir_init(g_audio.up);
    int flip = 0;
    bool heard = false;
    while (pcm && g_audio.running) {
        int16_t *out = g_pcm[flip];
        flip ^= 1;
        fusion_mix_audio(g_audio.mixer, array, bytes);
        for (int c = 0; c < ch; c++) {
            float *in = g_in[c] + TAPS - 1;
            if (g_audio.bits == 16) for (int i = 0; i < frames; i++) in[i] = ((const int16_t *) pcm)[i * ch + c];
            else for (int i = 0; i < frames; i++) in[i] = (float) ((((const uint8_t *) pcm)[i * ch + c] - 128) * 256);
            upsample(c, frames, out);
        }
        if (ch == 1) for (int i = 0; i < OUT_GRAIN; i++) out[i * 2 + 1] = out[i * 2];
        for (int i = 0; !heard && i < OUT_GRAIN; i++) {
            if (out[i * 2] > 256 || out[i * 2] < -256) {
                heard = true;
                l_info("audio: mixer is producing sound");
            }
        }
#ifdef ABSPACE_AUDIO_DUMP
        {   // test builds: stereo s16 48 kHz PCM exactly as sent to the hardware
            static SceUID fd = -1;
            static int left = 1500;
            if (fd < 0 && left) fd = sceIoOpen(DATA_PATH "audio.raw", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
            if (left) { sceIoWrite(fd, out, sizeof(g_pcm[0])); if (--left == 0) sceIoClose(fd); }
        }
#endif
        // Blocks, which paces this thread.  If the port ever errors, do not spin:
        // at this priority that would starve everything else on the core.
        if (sceAudioOutOutput(g_audio.port, out) < 0) sceKernelDelayThread(16000);
    }
    sceAudioOutOutput(g_audio.port, NULL);      // drain before the port is closed
    if (pcm) jni->ReleaseByteArrayElements(&jni, array, pcm, 0);
    if (array) jni->DeleteLocalRef(&jni, array);
    return NULL;
}

bool audio_start(void) {
    if (g_audio.started) return true;
    if ((g_audio.channels != 1 && g_audio.channels != 2) ||
        (g_audio.bits != 8 && g_audio.bits != 16) ||
        g_audio.rate <= 0 || OUT_RATE % g_audio.rate || OUT_RATE / g_audio.rate > MAX_UP) {
        l_error("audio: unsupported format");
        return false;
    }
    g_audio.up = OUT_RATE / g_audio.rate;
    g_audio.port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, OUT_GRAIN, OUT_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (g_audio.port < 0) {
        l_error("audio: sceAudioOutOpenPort(rate=%d) failed: 0x%x", g_audio.rate, g_audio.port);
        return false;
    }
    int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
    sceAudioOutSetVolume(g_audio.port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    g_audio.running = true;
    int ret = pthread_create(&g_audio.thread, &attr, audio_thread, NULL);
    pthread_attr_destroy(&attr);
    if (ret != 0) {
        l_error("audio: could not start thread: %d", ret);
        g_audio.running = false;
        sceAudioOutReleasePort(g_audio.port);
        g_audio.port = -1;
        return false;
    }
    g_audio.started = true;
    l_info("audio: started");
    return true;
}

void audio_stop(void) {
    if (!g_audio.started) return;
    g_audio.running = false;
    pthread_join(g_audio.thread, NULL);
    sceAudioOutReleasePort(g_audio.port);
    g_audio.port = -1;
    g_audio.started = false;
    l_info("audio: stopped");
}
