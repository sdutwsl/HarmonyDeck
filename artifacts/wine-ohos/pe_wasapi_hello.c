#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static const CLSID CLSID_MMDeviceEnumerator_local = {
    0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}
};
static const IID IID_IMMDeviceEnumerator_local = {
    0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}
};
static const IID IID_IAudioClient_local = {
    0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2}
};
static const IID IID_IAudioRenderClient_local = {
    0xf294acfc, 0x3146, 0x4483, {0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2}
};

int main(void) {
    printf("PE_WASAPI: Initializing COM...\n"); fflush(stdout);
    HRESULT hr = CoInitialize(NULL);
    if (FAILED(hr)) {
        printf("PE_WASAPI: CoInitialize failed (0x%08lx)\n", hr);
        return 1;
    }

    printf("PE_WASAPI: Creating MMDeviceEnumerator...\n"); fflush(stdout);
    IMMDeviceEnumerator *enumerator = NULL;
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator_local, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IMMDeviceEnumerator_local, (void **)&enumerator);
    if (FAILED(hr)) {
        printf("PE_WASAPI: CoCreateInstance failed (0x%08lx)\n", hr);
        return 2;
    }

    printf("PE_WASAPI: Getting default audio endpoint...\n"); fflush(stdout);
    IMMDevice *device = NULL;
    hr = enumerator->lpVtbl->GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device);
    if (FAILED(hr)) {
        printf("PE_WASAPI: GetDefaultAudioEndpoint failed (0x%08lx)\n", hr);
        return 3;
    }

    printf("PE_WASAPI: Activating IAudioClient...\n"); fflush(stdout);
    IAudioClient *client = NULL;
    hr = device->lpVtbl->Activate(device, &IID_IAudioClient_local, CLSCTX_INPROC_SERVER, NULL, (void **)&client);
    if (FAILED(hr)) {
        printf("PE_WASAPI: Activate IAudioClient failed (0x%08lx)\n", hr);
        return 4;
    }

    printf("PE_WASAPI: Getting mix format...\n"); fflush(stdout);
    WAVEFORMATEX *pwfx = NULL;
    hr = client->lpVtbl->GetMixFormat(client, &pwfx);
    if (FAILED(hr)) {
        printf("PE_WASAPI: GetMixFormat failed (0x%08lx)\n", hr);
        return 5;
    }
    printf("PE_WASAPI: Mix format: rate=%lu, channels=%u, bits=%u, tag=0x%x\n",
           pwfx->nSamplesPerSec, pwfx->nChannels, pwfx->wBitsPerSample, pwfx->wFormatTag);
    fflush(stdout);

    // Initialize 100ms buffer (1000000 100ns units = 100ms)
    REFERENCE_TIME duration = 10000000; // 1 second
    printf("PE_WASAPI: Initializing audio client (duration=%lld)...\n", (long long)duration); fflush(stdout);
    hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0, duration, 0, pwfx, NULL);
    if (FAILED(hr)) {
        printf("PE_WASAPI: Initialize failed (0x%08lx)\n", hr);
        return 6;
    }

    UINT32 buffer_size = 0;
    hr = client->lpVtbl->GetBufferSize(client, &buffer_size);
    if (FAILED(hr)) {
        printf("PE_WASAPI: GetBufferSize failed (0x%08lx)\n", hr);
        return 7;
    }
    printf("PE_WASAPI: Buffer size: %u frames\n", buffer_size); fflush(stdout);

    printf("PE_WASAPI: Getting IAudioRenderClient...\n"); fflush(stdout);
    IAudioRenderClient *render = NULL;
    hr = client->lpVtbl->GetService(client, &IID_IAudioRenderClient_local, (void **)&render);
    if (FAILED(hr)) {
        printf("PE_WASAPI: GetService IAudioRenderClient failed (0x%08lx)\n", hr);
        return 8;
    }

    printf("PE_WASAPI: Getting buffer for %u frames...\n", buffer_size); fflush(stdout);
    BYTE *data = NULL;
    hr = render->lpVtbl->GetBuffer(render, buffer_size, &data);
    if (FAILED(hr)) {
        printf("PE_WASAPI: GetBuffer failed (0x%08lx)\n", hr);
        return 9;
    }
    printf("PE_WASAPI: Got buffer pointer %p\n", data); fflush(stdout);

    // Fill buffer with 480Hz tone
    if (pwfx->wBitsPerSample == 16) {
        short *samples = (short *)data;
        for (UINT32 i = 0; i < buffer_size; i++) {
            short val = ((i % 100) < 50) ? 12000 : -12000;
            for (WORD ch = 0; ch < pwfx->nChannels; ch++) {
                samples[i * pwfx->nChannels + ch] = val;
            }
        }
    } else if (pwfx->wBitsPerSample == 32) {
        float *samples = (float *)data;
        for (UINT32 i = 0; i < buffer_size; i++) {
            float val = sinf(2.0f * 3.14159265f * 480.0f * (float)i / (float)pwfx->nSamplesPerSec) * 0.5f;
            for (WORD ch = 0; ch < pwfx->nChannels; ch++) {
                samples[i * pwfx->nChannels + ch] = val;
            }
        }
    }
    printf("PE_WASAPI: Buffer populated with audio samples\n"); fflush(stdout);

    printf("PE_WASAPI: Releasing buffer...\n"); fflush(stdout);
    hr = render->lpVtbl->ReleaseBuffer(render, buffer_size, 0);
    if (FAILED(hr)) {
        printf("PE_WASAPI: ReleaseBuffer failed (0x%08lx)\n", hr);
        return 10;
    }

    printf("PE_WASAPI: Calling client->Start()...\n"); fflush(stdout);
    hr = client->lpVtbl->Start(client);
    if (FAILED(hr)) {
        printf("PE_WASAPI: client->Start failed (0x%08lx)\n", hr);
        return 11;
    }
    printf("PE_WASAPI: client->Start SUCCESS! Sleeping 2 seconds for audio to play...\n"); fflush(stdout);
    for (int t = 0; t < 20; t++) {
        Sleep(100);
        printf("PE_WASAPI: tick %d ms\n", (t + 1) * 100);
        fflush(stdout);
    }

    printf("PE_WASAPI: Calling client->Stop()...\n"); fflush(stdout);
    client->lpVtbl->Stop(client);

    render->lpVtbl->Release(render);
    client->lpVtbl->Release(client);
    device->lpVtbl->Release(device);
    enumerator->lpVtbl->Release(enumerator);
    CoTaskMemFree(pwfx);
    CoUninitialize();

    printf("PE_WASAPI: Playback complete! Returning 42.\n"); fflush(stdout);
    return 42;
}
