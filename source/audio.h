#ifndef ABSPACE_AUDIO_H
#define ABSPACE_AUDIO_H
#include <stdbool.h>
#include <stdint.h>

// Native side of com.rovio.fusion.AudioOutput.
void audio_configure(int64_t mixer, int sample_rate, int channels, int bits);
bool audio_start(void);
void audio_stop(void);
#endif
