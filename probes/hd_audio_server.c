#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <signal.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <sys/time.h>
#include <errno.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <ohaudio/native_audiorenderer.h>

#define DEFAULT_SOCKET_PATH "/tmp/ohaudio.sock"
#define SAMPLE_RATE 48000
#define CHANNELS 2
#define BYTES_PER_SAMPLE 2 // 16-bit
#define FRAME_SIZE (CHANNELS * BYTES_PER_SAMPLE) // 4 bytes

#define RING_BUFFER_SIZE (256 * 1024) // 256KB ~ 682 ms

typedef struct {
    uint8_t buffer[RING_BUFFER_SIZE];
    size_t head; // write index
    size_t tail; // read index
    size_t size; // current stored bytes
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
} AudioRing;

static AudioRing g_ring;
static volatile sig_atomic_t g_running = 1;
static uint64_t g_total_bytes_received = 0;
static uint64_t g_total_bytes_rendered = 0;

static void ring_init(AudioRing *ring) {
    ring->head = 0;
    ring->tail = 0;
    ring->size = 0;
    pthread_mutex_init(&ring->mutex, NULL);
    pthread_cond_init(&ring->not_empty, NULL);
    pthread_cond_init(&ring->not_full, NULL);
}

static size_t ring_write(AudioRing *ring, const uint8_t *data, size_t count) {
    pthread_mutex_lock(&ring->mutex);
    size_t written = 0;
    while (written < count && g_running) {
        size_t space = RING_BUFFER_SIZE - ring->size;
        if (space == 0) {
            // Wait up to 50ms for space
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 50000000;
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000;
            }
            if (pthread_cond_timedwait(&ring->not_full, &ring->mutex, &ts) == ETIMEDOUT) {
                // Drop if still no space to avoid stalling
                break;
            }
            continue;
        }
        size_t to_copy = (count - written < space) ? (count - written) : space;
        size_t first_part = RING_BUFFER_SIZE - ring->head;
        if (first_part > to_copy) first_part = to_copy;
        memcpy(ring->buffer + ring->head, data + written, first_part);
        if (to_copy > first_part) {
            memcpy(ring->buffer, data + written + first_part, to_copy - first_part);
        }
        ring->head = (ring->head + to_copy) % RING_BUFFER_SIZE;
        ring->size += to_copy;
        written += to_copy;
        pthread_cond_signal(&ring->not_empty);
    }
    pthread_mutex_unlock(&ring->mutex);
    return written;
}

static size_t ring_read(AudioRing *ring, uint8_t *out, size_t count) {
    pthread_mutex_lock(&ring->mutex);
    size_t to_read = (count < ring->size) ? count : ring->size;
    if (to_read > 0) {
        size_t first_part = RING_BUFFER_SIZE - ring->tail;
        if (first_part > to_read) first_part = to_read;
        memcpy(out, ring->buffer + ring->tail, first_part);
        if (to_read > first_part) {
            memcpy(out + first_part, ring->buffer, to_read - first_part);
        }
        ring->tail = (ring->tail + to_read) % RING_BUFFER_SIZE;
        ring->size -= to_read;
        pthread_cond_signal(&ring->not_full);
    }
    pthread_mutex_unlock(&ring->mutex);
    return to_read;
}

static int32_t OnWriteData(OH_AudioRenderer* renderer, void* userData, void* audioData, int32_t audioDataSize) {
    uint8_t *out = (uint8_t *)audioData;
    size_t read_bytes = ring_read(&g_ring, out, (size_t)audioDataSize);
    if (read_bytes < (size_t)audioDataSize) {
        // Fill remaining with silence
        memset(out + read_bytes, 0, (size_t)audioDataSize - read_bytes);
    }
    g_total_bytes_rendered += read_bytes;
    return 0; // AUDIO_DATA_CALLBACK_RESULT_VALID
}

static void sig_handler(int sig) {
    (void)sig;
    g_running = 0;
}

int main(int argc, char **argv) {
    const char *socket_path = DEFAULT_SOCKET_PATH;
    int auto_exit_on_close = 0;
    int timeout_sec = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (strcmp(argv[i], "--auto-exit") == 0) {
            auto_exit_on_close = 1;
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            timeout_sec = atoi(argv[++i]);
        }
    }

    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGPIPE, SIG_IGN);

    ring_init(&g_ring);

    printf("HD_AUDIO_SERVER: Initializing OHAudio (48kHz stereo S16LE)...\n");
    fflush(stdout);

    OH_AudioStreamBuilder* builder = NULL;
    OH_AudioStream_Result res = OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER);
    if (res != AUDIOSTREAM_SUCCESS || !builder) {
        fprintf(stderr, "HD_AUDIO_SERVER: OH_AudioStreamBuilder_Create failed, res=%d\n", res);
        return 1;
    }

    OH_AudioStreamBuilder_SetSamplingRate(builder, SAMPLE_RATE);
    OH_AudioStreamBuilder_SetChannelCount(builder, CHANNELS);
    OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetLatencyMode(builder, AUDIOSTREAM_LATENCY_MODE_NORMAL);
    OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_GAME);
    OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, OnWriteData, NULL);

    OH_AudioRenderer* renderer = NULL;
    res = OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer);
    OH_AudioStreamBuilder_Destroy(builder);

    if (res != AUDIOSTREAM_SUCCESS || !renderer) {
        fprintf(stderr, "HD_AUDIO_SERVER: OH_AudioStreamBuilder_GenerateRenderer failed, res=%d\n", res);
        return 2;
    }

    res = OH_AudioRenderer_Start(renderer);
    if (res != AUDIOSTREAM_SUCCESS) {
        fprintf(stderr, "HD_AUDIO_SERVER: OH_AudioRenderer_Start failed, res=%d\n", res);
        OH_AudioRenderer_Release(renderer);
        return 3;
    }

    printf("HD_AUDIO_SERVER: Renderer started successfully! Creating socket at %s\n", socket_path);
    fflush(stdout);

    unlink(socket_path);

    int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sfd < 0) {
        perror("HD_AUDIO_SERVER: socket");
        OH_AudioRenderer_Stop(renderer);
        OH_AudioRenderer_Release(renderer);
        return 4;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, socket_path, sizeof(addr.sun_path) - 1);

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("HD_AUDIO_SERVER: bind");
        close(sfd);
        OH_AudioRenderer_Stop(renderer);
        OH_AudioRenderer_Release(renderer);
        return 5;
    }
    chmod(socket_path, 0777);

    if (listen(sfd, 5) < 0) {
        perror("HD_AUDIO_SERVER: listen");
        close(sfd);
        unlink(socket_path);
        OH_AudioRenderer_Stop(renderer);
        OH_AudioRenderer_Release(renderer);
        return 6;
    }

    printf("HD_AUDIO_SERVER: Listening for Wine audio clients on %s...\n", socket_path);
    fflush(stdout);

#define MAX_CLIENTS 32
    int client_fds[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) client_fds[i] = -1;

    uint8_t chunk[4096];
    while (g_running) {
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000; // 100 ms
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sfd, &readfds);
        int max_fd = sfd;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (client_fds[i] >= 0) {
                FD_SET(client_fds[i], &readfds);
                if (client_fds[i] > max_fd) max_fd = client_fds[i];
            }
        }

        int sel = select(max_fd + 1, &readfds, NULL, NULL, &tv);
        if (sel < 0) {
            if (errno == EINTR) continue;
            break;
        }

        // Check new connections
        if (FD_ISSET(sfd, &readfds)) {
            int client_fd = accept(sfd, NULL, NULL);
            if (client_fd >= 0) {
                int slot = -1;
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (client_fds[i] < 0) {
                        slot = i;
                        break;
                    }
                }
                if (slot >= 0) {
                    client_fds[slot] = client_fd;
                    printf("HD_AUDIO_SERVER: Client connected (slot=%d, fd=%d)!\n", slot, client_fd);
                    fflush(stdout);
                } else {
                    fprintf(stderr, "HD_AUDIO_SERVER: Max clients reached, rejecting fd %d\n", client_fd);
                    close(client_fd);
                }
            }
        }

        // Check existing clients for data
        for (int i = 0; i < MAX_CLIENTS; i++) {
            int cfd = client_fds[i];
            if (cfd >= 0 && FD_ISSET(cfd, &readfds)) {
                ssize_t n = read(cfd, chunk, sizeof(chunk));
                if (n <= 0) {
                    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                    printf("HD_AUDIO_SERVER: Client disconnected (slot=%d, fd=%d, n=%zd)\n", i, cfd, n);
                    fflush(stdout);
                    close(cfd);
                    client_fds[i] = -1;
                    if (auto_exit_on_close) {
                        printf("HD_AUDIO_SERVER: Auto-exit requested on client close.\n");
                        g_running = 0;
                        break;
                    }
                } else {
                    ring_write(&g_ring, chunk, (size_t)n);
                    uint64_t prev = g_total_bytes_received;
                    g_total_bytes_received += (uint64_t)n;
                    if (prev == 0 || (g_total_bytes_received / 48000 != prev / 48000)) {
                        printf("HD_AUDIO_SERVER: Streamed %llu bytes to OHAudio\n", (unsigned long long)g_total_bytes_received);
                        fflush(stdout);
                    }
                }
            }
        }
    }

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (client_fds[i] >= 0) {
            close(client_fds[i]);
            client_fds[i] = -1;
        }
    }

    // Wait 500ms to let remaining audio in ring drain
    usleep(500000);

    printf("HD_AUDIO_SERVER: Shutting down. Total bytes received: %llu, rendered: %llu\n",
           (unsigned long long)g_total_bytes_received,
           (unsigned long long)g_total_bytes_rendered);
    fflush(stdout);

    close(sfd);
    unlink(socket_path);

    OH_AudioRenderer_Stop(renderer);
    OH_AudioRenderer_Release(renderer);
    printf("HD_AUDIO_SERVER: Exited cleanly.\n");
    return 0;
}
