#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

int main(int argc, char **argv) {
    printf("PE_AUDIO: Starting Win32 waveOut Audio Probe...\n");
    fflush(stdout);

    WAVEFORMATEX wfx = {};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = 48000;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = (wfx.nChannels * wfx.wBitsPerSample) / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    HWAVEOUT hWaveOut = NULL;
    MMRESULT res = waveOutOpen(&hWaveOut, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (res != MMSYSERR_NOERROR) {
        printf("PE_AUDIO: waveOutOpen failed, err=%u\n", res);
        fflush(stdout);
        return 1;
    }
    printf("PE_AUDIO: waveOutOpen SUCCESS, handle=%p\n", hWaveOut);
    fflush(stdout);

    printf("PE_AUDIO: STEP 1 - before malloc\n"); fflush(stdout);
    int duration_sec = 2;
    int num_samples = wfx.nSamplesPerSec * duration_sec;
    int buffer_size = num_samples * wfx.nBlockAlign;
    printf("PE_AUDIO: STEP 2 - num_samples=%d, buffer_size=%d\n", num_samples, buffer_size); fflush(stdout);
    short *buffer = (short *)malloc(buffer_size);
    if (!buffer) {
        printf("PE_AUDIO: malloc failed\n");
        return 2;
    }
    printf("PE_AUDIO: STEP 3 - malloc success, buffer=%p\n", buffer); fflush(stdout);

    for (int i = 0; i < num_samples; i++) {
        // 48000 / 100 = 480 Hz square wave tone
        short val = ((i % 100) < 50) ? 12000 : -12000;
        buffer[i * 2 + 0] = val;
        buffer[i * 2 + 1] = val;
    }
    printf("PE_AUDIO: STEP 4 - buffer filled with 480Hz tone\n"); fflush(stdout);

    WAVEHDR hdr = {};
    hdr.lpData = (LPSTR)buffer;
    hdr.dwBufferLength = buffer_size;

    printf("PE_AUDIO: Calling waveOutPrepareHeader...\n");
    fflush(stdout);
    res = waveOutPrepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
    if (res != MMSYSERR_NOERROR) {
        printf("PE_AUDIO: waveOutPrepareHeader failed, err=%u\n", res);
        return 3;
    }
    printf("PE_AUDIO: waveOutPrepareHeader SUCCESS\n");
    fflush(stdout);

    printf("PE_AUDIO: Calling waveOutWrite...\n");
    fflush(stdout);
    res = waveOutWrite(hWaveOut, &hdr, sizeof(WAVEHDR));
    if (res != MMSYSERR_NOERROR) {
        printf("PE_AUDIO: waveOutWrite failed, err=%u\n", res);
        return 4;
    }

    printf("PE_AUDIO: Playing audio for %d seconds...\n", duration_sec);
    fflush(stdout);

    int elapsed = 0;
    while (!(hdr.dwFlags & WHDR_DONE) && elapsed < 3000) {
        printf("PE_AUDIO: tick %d ms, dwFlags=0x%lx\n", elapsed, (unsigned long)hdr.dwFlags);
        fflush(stdout);
        Sleep(50);
        elapsed += 50;
    }

    printf("PE_AUDIO: Playback finished (elapsed=%d ms, done_flag=%d)!\n", elapsed, (hdr.dwFlags & WHDR_DONE) != 0);
    fflush(stdout);

    waveOutUnprepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
    waveOutClose(hWaveOut);
    free(buffer);

    printf("PE_AUDIO: Done! Returning 42.\n");
    fflush(stdout);
    return 42;
}
