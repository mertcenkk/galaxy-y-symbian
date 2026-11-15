/*
 * Audio stub: I2S playback of a PCM buffer, no DSP RIP.
 * Facts: I2S 0x088C0000, vocoder IRQ 87 (AUDVOC), headset button GPIO 42.
 */

#ifndef DRIVER_AUDIO_H
#define DRIVER_AUDIO_H

#include <stddef.h>
#include <stdint.h>

void audio_init(void);
/* Queue a PCM buffer for I2S playback. Returns 0 on success. */
int audio_play(const int16_t *pcm, size_t frames);

#endif
