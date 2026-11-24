#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <unistd.h>
#include <stdint.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <ohaudio/native_audiorenderer.h>

static int g_sample_idx = 0;
static const int kSampleRate = 48000;
static const float kFreq = 440.0f; // 440 Hz (A4)
static const int kDurationSec = 2;

static int32_t OnWriteData(OH_AudioRenderer* renderer, void* userData, void* audioData, int32_t audioDataSize) {
    int16_t *samples = (int16_t *)audioData;
    int num_samples = audioDataSize / (int)sizeof(int16_t); // 2 channels
    int num_frames = num_samples / 2;

    for (int i = 0; i < num_frames; i++) {
        float t = (float)g_sample_idx / (float)kSampleRate;
        float total_t = (float)g_sample_idx / (float)kSampleRate;
        float env = 1.0f;
        if (total_t < 0.1f) env = total_t / 0.1f;
        else if (total_t > (kDurationSec - 0.2f)) env = (float)(kDurationSec - total_t) / 0.2f;
        if (env < 0.0f) env = 0.0f;

        int16_t val = (int16_t)(sinf(2.0f * (float)M_PI * kFreq * t) * 16000.0f * env);
        samples[i * 2 + 0] = val; // Left channel
        samples[i * 2 + 1] = val; // Right channel
        g_sample_idx++;
    }
    return 0; // AUDIO_DATA_CALLBACK_RESULT_VALID
}

int main(int argc, char **argv) {
    printf("OHAUDIO_BEEP: Starting OpenHarmony Native OHAudio Probe...\n");
    fflush(stdout);

    OH_AudioStreamBuilder* builder = NULL;
    OH_AudioStream_Result res = OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER);
    if (res != AUDIOSTREAM_SUCCESS || !builder) {
        printf("OHAUDIO_BEEP: ERROR: OH_AudioStreamBuilder_Create failed, res=%d\n", res);
        return 1;
    }

    OH_AudioStreamBuilder_SetSamplingRate(builder, kSampleRate);
    OH_AudioStreamBuilder_SetChannelCount(builder, 2);
    OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetLatencyMode(builder, AUDIOSTREAM_LATENCY_MODE_NORMAL);
    OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_GAME);
    OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, OnWriteData, NULL);

    OH_AudioRenderer* renderer = NULL;
    res = OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer);
    OH_AudioStreamBuilder_Destroy(builder);

    if (res != AUDIOSTREAM_SUCCESS || !renderer) {
        printf("OHAUDIO_BEEP: ERROR: OH_AudioStreamBuilder_GenerateRenderer failed, res=%d\n", res);
        return 2;
    }
    printf("OHAUDIO_BEEP: Renderer generated successfully, ptr=%p\n", renderer);

    res = OH_AudioRenderer_Start(renderer);
    if (res != AUDIOSTREAM_SUCCESS) {
        printf("OHAUDIO_BEEP: ERROR: OH_AudioRenderer_Start failed, res=%d\n", res);
        OH_AudioRenderer_Release(renderer);
        return 3;
    }
    printf("OHAUDIO_BEEP: Playing 440 Hz test tone for %d seconds...\n", kDurationSec);
    fflush(stdout);

    sleep(kDurationSec);

    OH_AudioRenderer_Stop(renderer);
    OH_AudioRenderer_Release(renderer);
    printf("OHAUDIO_BEEP: Audio test completed successfully!\n");
    return 42;
}
