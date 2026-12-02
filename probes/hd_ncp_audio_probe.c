/*
 * Standalone aarch64 glibc probe run inside HarmonyDeck's NCP sandbox.
 * 1. Verifies /system/fonts/HarmonyOS_Sans_SC.ttf is readable from glibc_child.
 * 2. Plays a gentle 2.5-second 440Hz test tone via libasound.so.2 -> OHAudio socket.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <alsa/asoundlib.h>

#define SAMPLE_RATE 48000u
#define CHANNELS 2u
#define PERIOD_FRAMES 960u /* 20ms */
#define TOTAL_PERIODS 125u /* 2.5s = 120,000 frames = 480,000 bytes */

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);

    const char *font = "/system/fonts/HarmonyOS_Sans_SC.ttf";
    int font_ok = (access(font, R_OK) == 0);
    printf("HD_AUDIO_PROBE: font %s readable=%s (errno=%d)\n",
           font, font_ok ? "OK" : "FAIL", font_ok ? 0 : errno);

    printf("HD_AUDIO_PROBE: HD_AUDIO_SOCKET=%s OHAUDIO_SOCKET=%s\n",
           getenv("HD_AUDIO_SOCKET") ? getenv("HD_AUDIO_SOCKET") : "(null)",
           getenv("OHAUDIO_SOCKET") ? getenv("OHAUDIO_SOCKET") : "(null)");

    snd_pcm_t *pcm = NULL;
    int rc = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0 || !pcm) {
        fprintf(stderr, "HD_AUDIO_PROBE: snd_pcm_open failed: %d (%s)\n", rc, snd_strerror(rc));
        return 1;
    }

    snd_pcm_hw_params_t *hw = NULL;
    snd_pcm_hw_params_malloc(&hw);
    snd_pcm_hw_params_any(pcm, hw);
    snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE);
    snd_pcm_hw_params_set_channels(pcm, hw, CHANNELS);
    unsigned int rate = SAMPLE_RATE;
    snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, NULL);
    snd_pcm_uframes_t buf_frames = PERIOD_FRAMES * 5;
    snd_pcm_uframes_t per_frames = PERIOD_FRAMES;
    snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buf_frames);
    snd_pcm_hw_params_set_period_size_near(pcm, hw, &per_frames, NULL);
    rc = snd_pcm_hw_params(pcm, hw);
    snd_pcm_hw_params_free(hw);
    if (rc < 0) {
        fprintf(stderr, "HD_AUDIO_PROBE: snd_pcm_hw_params failed: %d (%s)\n", rc, snd_strerror(rc));
        snd_pcm_close(pcm);
        return 2;
    }
    snd_pcm_prepare(pcm);
    printf("HD_AUDIO_PROBE: ALSA opened rate=%u ch=%u buf=%lu per=%lu, playing %.1fs gentle 440Hz tone...\n",
           rate, CHANNELS, (unsigned long)buf_frames, (unsigned long)per_frames,
           (double)(PERIOD_FRAMES * TOTAL_PERIODS) / (double)rate);

    int16_t buf[PERIOD_FRAMES * CHANNELS];
    const double two_pi_f = 2.0 * 3.14159265358979323846 * 440.0 / (double)rate;
    const double amp = 32767.0 * 0.12; /* soft, comfortable volume */
    uint64_t sample_index = 0;
    uint64_t total_frames = 0;

    for (unsigned int p = 0; p < TOTAL_PERIODS; p++) {
        for (unsigned int i = 0; i < PERIOD_FRAMES; i++) {
            double env = 1.0;
            if (sample_index < 2400) env = (double)sample_index / 2400.0;
            uint64_t total_samples = (uint64_t)PERIOD_FRAMES * TOTAL_PERIODS;
            if (sample_index + 2400 > total_samples) {
                env = (double)(total_samples - sample_index) / 2400.0;
            }
            int16_t s = (int16_t)(sin(two_pi_f * (double)sample_index) * amp * env);
            buf[i * 2] = s;
            buf[i * 2 + 1] = s;
            sample_index++;
        }
        snd_pcm_sframes_t wrote = snd_pcm_writei(pcm, buf, PERIOD_FRAMES);
        if (wrote < 0) {
            wrote = snd_pcm_recover(pcm, (int)wrote, 1);
            if (wrote < 0) {
                fprintf(stderr, "HD_AUDIO_PROBE: snd_pcm_writei failed: %ld\n", (long)wrote);
                snd_pcm_close(pcm);
                return 3;
            }
        } else {
            total_frames += (uint64_t)wrote;
        }
    }

    snd_pcm_drain(pcm);
    snd_pcm_close(pcm);
    printf("HD_AUDIO_PROBE: DONE frames=%llu bytes=%llu\n",
           (unsigned long long)total_frames, (unsigned long long)(total_frames * 4u));
    return 0;
}
