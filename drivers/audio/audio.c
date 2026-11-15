/* Audio stub implementation (strategy: pcm-i2s-first-no-dsp). */

#include "audio.h"

void audio_init(void)
{
    /* TODO: enable I2S clocks, configure I2S at 0x088C0000. */
}

int audio_play(const int16_t *pcm, size_t frames)
{
    (void)pcm;
    (void)frames;
    /* TODO: DMA the PCM buffer to the I2S FIFO; no DSP RIP yet. */
    return 0;
}
