#ifndef HD_AUDIO_H
#define HD_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the in-process OHAudio playback server listening on a Unix domain socket.
 * Accepts raw 48kHz stereo S16LE PCM streams from glibc child processes (via libasound shim).
 * @param socket_path Absolute path for the Unix domain socket (e.g. <filesDir>/hd-steam/tmp/ohaudio.sock).
 * @return 0 on success, negative errno/status on failure.
 */
int hd_audio_start(const char *socket_path);

/**
 * Stop the OHAudio server thread, release the renderer, and unlink the socket.
 */
void hd_audio_stop(void);

/**
 * Return true if the OHAudio server thread is running and listening.
 */
bool hd_audio_running(void);

#ifdef __cplusplus
}
#endif

#endif /* HD_AUDIO_H */
