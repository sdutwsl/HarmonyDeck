#define _GNU_SOURCE
#include "hd_audio.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <hilog/log.h>
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_AUDIO"
#define LOGI(...) OH_LOG_INFO(LOG_APP, __VA_ARGS__)
#define LOGW(...) OH_LOG_WARN(LOG_APP, __VA_ARGS__)
#define LOGE(...) OH_LOG_ERROR(LOG_APP, __VA_ARGS__)

#define HD_AUDIO_SAMPLE_RATE 48000
#define HD_AUDIO_CHANNELS 2
#define HD_AUDIO_RING_BYTES (256 * 1024) /* ~1.36s of 48kHz stereo S16LE (192 KB/s) */
#define HD_AUDIO_MAX_CLIENTS 16

typedef struct {
    uint8_t buf[HD_AUDIO_RING_BYTES];
    size_t head;
    size_t tail;
    size_t size;
    pthread_mutex_t mtx;
    pthread_cond_t not_full;
} hd_audio_ring_t;

static pthread_mutex_t g_ctrl_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_thread;
static bool g_thread_started = false;
static atomic_bool g_running = false;
static int g_listen_fd = -1;
static int g_wake_fds[2] = {-1, -1};
static char g_socket_path[PATH_MAX];
static OH_AudioRenderer *g_renderer = NULL;
static hd_audio_ring_t g_ring;
static atomic_ullong g_bytes_received = 0;
static atomic_ullong g_bytes_rendered = 0;
static atomic_ullong g_callbacks = 0;

static void ring_reset(hd_audio_ring_t *r) {
    r->head = 0;
    r->tail = 0;
    r->size = 0;
}

static size_t ring_write(hd_audio_ring_t *r, const uint8_t *data, size_t count) {
    pthread_mutex_lock(&r->mtx);
    size_t written = 0;
    while (written < count && atomic_load_explicit(&g_running, memory_order_relaxed)) {
        size_t space = HD_AUDIO_RING_BYTES - r->size;
        if (space == 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 40000000L; /* 40ms */
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            if (pthread_cond_timedwait(&r->not_full, &r->mtx, &ts) == ETIMEDOUT) {
                /* Drop newest tail to avoid stalling audio socket loop if renderer is paused. */
                break;
            }
            continue;
        }
        size_t chunk = count - written;
        if (chunk > space) chunk = space;
        size_t first = HD_AUDIO_RING_BYTES - r->head;
        if (first > chunk) first = chunk;
        memcpy(r->buf + r->head, data + written, first);
        if (chunk > first) {
            memcpy(r->buf, data + written + first, chunk - first);
        }
        r->head = (r->head + chunk) % HD_AUDIO_RING_BYTES;
        r->size += chunk;
        written += chunk;
    }
    pthread_mutex_unlock(&r->mtx);
    return written;
}

static size_t ring_read(hd_audio_ring_t *r, uint8_t *out, size_t count) {
    pthread_mutex_lock(&r->mtx);
    size_t to_read = count < r->size ? count : r->size;
    if (to_read > 0) {
        size_t first = HD_AUDIO_RING_BYTES - r->tail;
        if (first > to_read) first = to_read;
        memcpy(out, r->buf + r->tail, first);
        if (to_read > first) {
            memcpy(out + first, r->buf, to_read - first);
        }
        r->tail = (r->tail + to_read) % HD_AUDIO_RING_BYTES;
        r->size -= to_read;
        pthread_cond_signal(&r->not_full);
    }
    pthread_mutex_unlock(&r->mtx);
    return to_read;
}

static OH_AudioData_Callback_Result on_write_data(OH_AudioRenderer *renderer, void *user_data,
                                                  void *audio_data, int32_t audio_data_size) {
    (void)renderer;
    (void)user_data;
    if (!audio_data || audio_data_size <= 0) {
        return AUDIO_DATA_CALLBACK_RESULT_VALID;
    }
    uint8_t *out = (uint8_t *)audio_data;
    size_t n = ring_read(&g_ring, out, (size_t)audio_data_size);
    if (n < (size_t)audio_data_size) {
        memset(out + n, 0, (size_t)audio_data_size - n);
    }
    atomic_fetch_add_explicit(&g_callbacks, 1, memory_order_relaxed);
    if (n > 0) {
        unsigned long long prev = atomic_fetch_add_explicit(&g_bytes_rendered, n, memory_order_relaxed);
        unsigned long long cur = prev + n;
        if (prev == 0 || (cur / 192000ull != prev / 192000ull)) {
            LOGI("OHAudio rendered=%{public}llu bytes (received=%{public}llu bytes, cb=%{public}llu)",
                 cur,
                 (unsigned long long)atomic_load_explicit(&g_bytes_received, memory_order_relaxed),
                 (unsigned long long)atomic_load_explicit(&g_callbacks, memory_order_relaxed));
        }
    }
    return AUDIO_DATA_CALLBACK_RESULT_VALID;
}

static void *audio_server_thread(void *arg) {
    (void)arg;
    int client_fds[HD_AUDIO_MAX_CLIENTS];
    for (int i = 0; i < HD_AUDIO_MAX_CLIENTS; i++) client_fds[i] = -1;

    uint8_t chunk[8192];
    LOGI("Audio server thread listening on %{public}s", g_socket_path);

    while (atomic_load_explicit(&g_running, memory_order_relaxed)) {
        struct pollfd pfds[2 + HD_AUDIO_MAX_CLIENTS];
        int map_slot[2 + HD_AUDIO_MAX_CLIENTS];
        nfds_t nfds = 0;

        pfds[nfds].fd = g_wake_fds[0];
        pfds[nfds].events = POLLIN;
        map_slot[nfds] = -2;
        nfds++;

        pfds[nfds].fd = g_listen_fd;
        pfds[nfds].events = POLLIN;
        map_slot[nfds] = -1;
        nfds++;

        for (int i = 0; i < HD_AUDIO_MAX_CLIENTS; i++) {
            if (client_fds[i] >= 0) {
                pfds[nfds].fd = client_fds[i];
                pfds[nfds].events = POLLIN;
                map_slot[nfds] = i;
                nfds++;
            }
        }

        int ready = poll(pfds, nfds, 200);
        if (ready < 0) {
            if (errno == EINTR) continue;
            LOGE("poll failed: %{public}s", strerror(errno));
            break;
        }
        if (ready == 0) continue;

        if (pfds[0].revents & POLLIN) {
            char drain[16];
            while (read(g_wake_fds[0], drain, sizeof(drain)) > 0) {}
            if (!atomic_load_explicit(&g_running, memory_order_relaxed)) break;
        }

        if (pfds[1].revents & POLLIN) {
            int cfd = accept4(g_listen_fd, NULL, NULL, SOCK_CLOEXEC);
            if (cfd >= 0) {
                int slot = -1;
                for (int i = 0; i < HD_AUDIO_MAX_CLIENTS; i++) {
                    if (client_fds[i] < 0) {
                        slot = i;
                        break;
                    }
                }
                if (slot >= 0) {
                    client_fds[slot] = cfd;
                    LOGI("Audio client connected slot=%{public}d fd=%{public}d", slot, cfd);
                } else {
                    LOGW("Audio max clients reached, rejecting fd=%{public}d", cfd);
                    close(cfd);
                }
            }
        }

        for (nfds_t k = 2; k < nfds; k++) {
            int slot = map_slot[k];
            if (slot < 0) continue;
            int cfd = client_fds[slot];
            if (cfd < 0) continue;
            if (!(pfds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;

            ssize_t n = read(cfd, chunk, sizeof(chunk));
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                LOGI("Audio client disconnected slot=%{public}d fd=%{public}d total_recv=%{public}llu total_rendered=%{public}llu",
                     slot, cfd,
                     (unsigned long long)atomic_load_explicit(&g_bytes_received, memory_order_relaxed),
                     (unsigned long long)atomic_load_explicit(&g_bytes_rendered, memory_order_relaxed));
                close(cfd);
                client_fds[slot] = -1;
            } else {
                ring_write(&g_ring, chunk, (size_t)n);
                unsigned long long prev = atomic_fetch_add_explicit(&g_bytes_received, (unsigned long long)n, memory_order_relaxed);
                unsigned long long cur = prev + (unsigned long long)n;
                if (prev == 0 || (cur / 192000ull != prev / 192000ull)) {
                    LOGI("Audio client streamed recv=%{public}llu bytes rendered=%{public}llu bytes",
                         cur, (unsigned long long)atomic_load_explicit(&g_bytes_rendered, memory_order_relaxed));
                }
            }
        }
    }

    for (int i = 0; i < HD_AUDIO_MAX_CLIENTS; i++) {
        if (client_fds[i] >= 0) {
            close(client_fds[i]);
            client_fds[i] = -1;
        }
    }
    LOGI("Audio server thread exiting (recv=%{public}llu rendered=%{public}llu)",
         (unsigned long long)atomic_load_explicit(&g_bytes_received, memory_order_relaxed),
         (unsigned long long)atomic_load_explicit(&g_bytes_rendered, memory_order_relaxed));
    return NULL;
}

static void init_ring_once(void) {
    static bool initialized = false;
    if (!initialized) {
        pthread_mutex_init(&g_ring.mtx, NULL);
        pthread_cond_init(&g_ring.not_full, NULL);
        initialized = true;
    }
}

int hd_audio_start(const char *socket_path) {
    if (!socket_path || !socket_path[0]) return -EINVAL;

    pthread_mutex_lock(&g_ctrl_mtx);
    if (atomic_load(&g_running)) {
        pthread_mutex_unlock(&g_ctrl_mtx);
        return 0;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof(addr.sun_path) || strlen(socket_path) >= sizeof(g_socket_path)) {
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -ENAMETOOLONG;
    }
    snprintf(g_socket_path, sizeof(g_socket_path), "%s", socket_path);
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path);

    init_ring_once();
    ring_reset(&g_ring);
    atomic_store(&g_bytes_received, 0);
    atomic_store(&g_bytes_rendered, 0);
    atomic_store(&g_callbacks, 0);

    if (pipe2(g_wake_fds, O_NONBLOCK | O_CLOEXEC) < 0) {
        int err = errno;
        LOGE("pipe2 failed: %{public}s", strerror(err));
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -err;
    }

    unlink(socket_path);
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) {
        int err = errno;
        LOGE("socket failed: %{public}s", strerror(err));
        close(g_wake_fds[0]); close(g_wake_fds[1]);
        g_wake_fds[0] = g_wake_fds[1] = -1;
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -err;
    }

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(sfd, 16) < 0) {
        int err = errno;
        LOGE("bind/listen %{public}s failed: %{public}s", socket_path, strerror(err));
        close(sfd);
        unlink(socket_path);
        close(g_wake_fds[0]); close(g_wake_fds[1]);
        g_wake_fds[0] = g_wake_fds[1] = -1;
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -err;
    }
    chmod(socket_path, 0666);

    OH_AudioStreamBuilder *builder = NULL;
    OH_AudioStream_Result res = OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER);
    if (res != AUDIOSTREAM_SUCCESS || !builder) {
        LOGE("OH_AudioStreamBuilder_Create failed rc=%{public}d", (int)res);
        close(sfd); unlink(socket_path);
        close(g_wake_fds[0]); close(g_wake_fds[1]);
        g_wake_fds[0] = g_wake_fds[1] = -1;
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -EIO;
    }

    OH_AudioStreamBuilder_SetSamplingRate(builder, HD_AUDIO_SAMPLE_RATE);
    OH_AudioStreamBuilder_SetChannelCount(builder, HD_AUDIO_CHANNELS);
    OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetLatencyMode(builder, AUDIOSTREAM_LATENCY_MODE_NORMAL);
    OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_GAME);
    OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, on_write_data, NULL);

    OH_AudioRenderer *renderer = NULL;
    res = OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer);
    OH_AudioStreamBuilder_Destroy(builder);
    if (res != AUDIOSTREAM_SUCCESS || !renderer) {
        LOGE("OH_AudioStreamBuilder_GenerateRenderer failed rc=%{public}d", (int)res);
        close(sfd); unlink(socket_path);
        close(g_wake_fds[0]); close(g_wake_fds[1]);
        g_wake_fds[0] = g_wake_fds[1] = -1;
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -EIO;
    }

    res = OH_AudioRenderer_Start(renderer);
    if (res != AUDIOSTREAM_SUCCESS) {
        LOGE("OH_AudioRenderer_Start failed rc=%{public}d", (int)res);
        OH_AudioRenderer_Release(renderer);
        close(sfd); unlink(socket_path);
        close(g_wake_fds[0]); close(g_wake_fds[1]);
        g_wake_fds[0] = g_wake_fds[1] = -1;
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -EIO;
    }

    g_listen_fd = sfd;
    g_renderer = renderer;
    atomic_store(&g_running, true);

    int rc = pthread_create(&g_thread, NULL, audio_server_thread, NULL);
    if (rc != 0) {
        LOGE("pthread_create failed rc=%{public}d", rc);
        atomic_store(&g_running, false);
        OH_AudioRenderer_Stop(renderer);
        OH_AudioRenderer_Release(renderer);
        g_renderer = NULL;
        close(g_listen_fd); g_listen_fd = -1;
        unlink(socket_path);
        close(g_wake_fds[0]); close(g_wake_fds[1]);
        g_wake_fds[0] = g_wake_fds[1] = -1;
        pthread_mutex_unlock(&g_ctrl_mtx);
        return -rc;
    }
    g_thread_started = true;
    LOGI("OHAudio renderer started (rate=%{public}d ch=%{public}d S16LE) sock=%{public}s",
         HD_AUDIO_SAMPLE_RATE, HD_AUDIO_CHANNELS, g_socket_path);
    pthread_mutex_unlock(&g_ctrl_mtx);
    return 0;
}

void hd_audio_stop(void) {
    pthread_mutex_lock(&g_ctrl_mtx);
    if (!atomic_load(&g_running) && !g_thread_started) {
        pthread_mutex_unlock(&g_ctrl_mtx);
        return;
    }
    atomic_store(&g_running, false);
    if (g_wake_fds[1] >= 0) {
        char b = 1;
        (void)write(g_wake_fds[1], &b, 1);
    }
    pthread_mutex_lock(&g_ring.mtx);
    pthread_cond_broadcast(&g_ring.not_full);
    pthread_mutex_unlock(&g_ring.mtx);

    if (g_thread_started) {
        pthread_join(g_thread, NULL);
        g_thread_started = false;
    }
    if (g_listen_fd >= 0) {
        close(g_listen_fd);
        g_listen_fd = -1;
    }
    if (g_socket_path[0]) {
        unlink(g_socket_path);
        g_socket_path[0] = '\0';
    }
    if (g_wake_fds[0] >= 0) { close(g_wake_fds[0]); g_wake_fds[0] = -1; }
    if (g_wake_fds[1] >= 0) { close(g_wake_fds[1]); g_wake_fds[1] = -1; }
    if (g_renderer) {
        OH_AudioRenderer_Stop(g_renderer);
        OH_AudioRenderer_Release(g_renderer);
        g_renderer = NULL;
    }
    LOGI("OHAudio server stopped");
    pthread_mutex_unlock(&g_ctrl_mtx);
}

bool hd_audio_running(void) {
    return atomic_load(&g_running);
}
