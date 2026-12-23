#ifndef ABSPACE_FUSION_H
#define ABSPACE_FUSION_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct so_module so_module;

void *fusion_app_object(void);
void *fusion_input_object(void);
void *fusion_audio_object(void);

int fusion_start(so_module *mod, int width, int height);
bool fusion_update_frame(void);
void fusion_background_foreground(void);
void fusion_shutdown(void);

bool fusion_is_ready(void);
bool fusion_should_exit(void);
int fusion_frame_count(void);

void fusion_input_touch(int event, float x, float y, int id);
void fusion_input_axis(int axis, float value, int id);
void fusion_input_key(int keycode, int unicode, int event, int id);

#ifdef __cplusplus
}
#endif

// Fills a Java byte[] with PCM from the game mixer (AudioOutput.nativeMixData).
void fusion_mix_audio(long long mixer, void *byte_array, int bytes);

#endif
