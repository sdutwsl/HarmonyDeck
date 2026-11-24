#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <alsa/asoundlib.h>

struct _snd_pcm {
    int fd;
    snd_pcm_stream_t stream;
    snd_pcm_state_t state;
    unsigned int rate;
    unsigned int channels;
    snd_pcm_format_t format;
    snd_pcm_uframes_t buffer_size;
    snd_pcm_uframes_t period_size;
    uint64_t written_frames;
    uint64_t buffer_frames;     // frames currently in buffer
    struct timespec last_time;  // timestamp of last buffer update
    int started;
    size_t frame_bytes;
};

struct _snd_ctl {
    int card;
};

// --- Helper to update paced buffer occupancy ---
static void pcm_update_held(snd_pcm_t *pcm) {
    if (!pcm || !pcm->started || pcm->state != SND_PCM_STATE_RUNNING) return;

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);

    uint64_t elapsed_ns = (uint64_t)(now.tv_sec - pcm->last_time.tv_sec) * 1000000000ULL +
                          (uint64_t)(now.tv_nsec - pcm->last_time.tv_nsec);
    uint64_t consumed = (elapsed_ns * pcm->rate) / 1000000000ULL;

    if (consumed >= pcm->buffer_frames) {
        pcm->buffer_frames = 0;
        pcm->last_time = now;
    } else if (consumed > 0) {
        pcm->buffer_frames -= consumed;
        uint64_t consumed_ns = (consumed * 1000000000ULL) / pcm->rate;
        pcm->last_time.tv_nsec += (long)(consumed_ns % 1000000000ULL);
        pcm->last_time.tv_sec += (time_t)(consumed_ns / 1000000000ULL);
        if (pcm->last_time.tv_nsec >= 1000000000L) {
            pcm->last_time.tv_sec++;
            pcm->last_time.tv_nsec -= 1000000000L;
        }
    }
}

// --- Card & Control ---

int snd_card_next(int *card) {
    if (!card) return -EINVAL;
    if (*card < 0) {
        *card = 0;
        return 0;
    }
    *card = -1;
    return 0;
}

int snd_card_get_name(int card, char **name) {
    if (!name) return -EINVAL;
    if (card == 0) {
        *name = strdup("OpenHarmony Audio");
        return 0;
    }
    return -ENODEV;
}

int snd_ctl_open(snd_ctl_t **ctl, const char *name, int mode) {
    (void)name; (void)mode;
    if (!ctl) return -EINVAL;
    snd_ctl_t *c = (snd_ctl_t *)calloc(1, sizeof(snd_ctl_t));
    if (!c) return -ENOMEM;
    c->card = 0;
    *ctl = c;
    return 0;
}

int snd_ctl_close(snd_ctl_t *ctl) {
    if (ctl) free(ctl);
    return 0;
}

int snd_ctl_pcm_next_device(snd_ctl_t *ctl, int *device) {
    (void)ctl;
    if (!device) return -EINVAL;
    if (*device < 0) {
        *device = 0;
        return 0;
    }
    *device = -1;
    return 0;
}

size_t snd_pcm_info_sizeof(void) {
    return 1024;
}

void snd_pcm_info_set_device(snd_pcm_info_t *obj, unsigned int val) {
    (void)obj; (void)val;
}

void snd_pcm_info_set_subdevice(snd_pcm_info_t *obj, unsigned int val) {
    (void)obj; (void)val;
}

void snd_pcm_info_set_stream(snd_pcm_info_t *obj, snd_pcm_stream_t val) {
    (void)obj; (void)val;
}

const char *snd_pcm_info_get_name(const snd_pcm_info_t *obj) {
    (void)obj;
    return "OHAudio Speaker";
}

int snd_ctl_pcm_info(snd_ctl_t *ctl, snd_pcm_info_t *info) {
    (void)ctl; (void)info;
    return 0;
}

// --- PCM Management ---

int snd_pcm_open(snd_pcm_t **pcmp, const char *name, snd_pcm_stream_t stream, int mode) {
    (void)name; (void)mode;
    fprintf(stderr, "ALSA_SHIM: snd_pcm_open stream=%d\n", stream);
    if (!pcmp) return -EINVAL;

    snd_pcm_t *pcm = (snd_pcm_t *)calloc(1, sizeof(snd_pcm_t));
    if (!pcm) return -ENOMEM;

    pcm->stream = stream;
    pcm->state = SND_PCM_STATE_PREPARED;
    pcm->rate = 48000;
    pcm->channels = 2;
    pcm->format = SND_PCM_FORMAT_S16_LE;
    pcm->frame_bytes = 4;
    pcm->buffer_size = 4800; // 100 ms
    pcm->period_size = 960;  // 20 ms
    pcm->fd = -1;
    pcm->started = 0;
    pcm->buffer_frames = 0;

    // Only connect socket for PLAYBACK stream
    if (stream == SND_PCM_STREAM_PLAYBACK) {
        const char *sock_path = getenv("OHAUDIO_SOCKET");
        if (!sock_path || !sock_path[0]) {
            if (access("/tmp/ohaudio.sock", F_OK) == 0) {
                sock_path = "/tmp/ohaudio.sock";
            } else {
                sock_path = "/data/storage/el2/base/files/fex/m2-EQQirf/ohaudio.sock";
            }
        }

        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd >= 0) {
            struct sockaddr_un addr;
            memset(&addr, 0, sizeof(addr));
            addr.sun_family = AF_UNIX;
            strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
            if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                pcm->fd = fd;
                fprintf(stderr, "ALSA_SHIM: connected to %s (fd=%d)\n", sock_path, fd);
            } else {
                fprintf(stderr, "ALSA_SHIM: connect to %s failed: %s\n", sock_path, strerror(errno));
                close(fd);
            }
        }
    }

    *pcmp = pcm;
    return 0;
}

int snd_pcm_close(snd_pcm_t *pcm) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_close\n");
    if (pcm) {
        if (pcm->fd >= 0) close(pcm->fd);
        free(pcm);
    }
    return 0;
}

size_t snd_pcm_hw_params_sizeof(void) {
    return 1024;
}

int snd_pcm_hw_params_any(snd_pcm_t *pcm, snd_pcm_hw_params_t *params) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_any\n");
    (void)pcm;
    if (params) memset(params, 0, snd_pcm_hw_params_sizeof());
    return 0;
}

int snd_pcm_hw_params_set_access(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_access_t access) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_set_access %d\n", access);
    (void)pcm; (void)params; (void)access;
    return 0;
}

int snd_pcm_hw_params_set_format(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_format_t format) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_set_format %d\n", format);
    (void)params;
    if (pcm) {
        pcm->format = format;
        if (format == SND_PCM_FORMAT_S16_LE) pcm->frame_bytes = pcm->channels * 2;
        else if (format == SND_PCM_FORMAT_FLOAT) pcm->frame_bytes = pcm->channels * 4;
        else pcm->frame_bytes = pcm->channels * 2;
    }
    return 0;
}

int snd_pcm_hw_params_set_channels(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int val) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_set_channels %u\n", val);
    (void)params;
    if (pcm) {
        pcm->channels = val;
        pcm->frame_bytes = val * (pcm->format == SND_PCM_FORMAT_FLOAT ? 4 : 2);
    }
    return 0;
}

int snd_pcm_hw_params_set_rate_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_set_rate_near %u\n", val ? *val : 0);
    (void)params; (void)dir;
    if (val) {
        if (*val != 44100 && *val != 48000) *val = 48000;
        if (pcm) pcm->rate = *val;
    }
    return 0;
}

int snd_pcm_hw_params_set_buffer_size_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_set_buffer_size_near %lu\n", val ? *val : 0);
    (void)params;
    if (val && pcm) {
        if (*val == 0) *val = 4800;
        pcm->buffer_size = *val;
    }
    return 0;
}

int snd_pcm_hw_params_set_period_time_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_set_period_time_near (req=%u)\n", val ? *val : 0);
    (void)pcm; (void)params; (void)dir;
    return 0;
}

int snd_pcm_hw_params_set_periods_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_set_periods_near (req=%u)\n", val ? *val : 0);
    (void)pcm; (void)params; (void)dir;
    return 0;
}

int snd_pcm_hw_params(snd_pcm_t *pcm, snd_pcm_hw_params_t *params) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params\n");
    (void)pcm; (void)params;
    return 0;
}

int snd_pcm_hw_params_get_rate_min(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params; (void)dir;
    if (val) *val = 8000;
    return 0;
}

int snd_pcm_hw_params_get_rate_max(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params; (void)dir;
    if (val) *val = 192000;
    return 0;
}

int snd_pcm_hw_params_get_channels_min(const snd_pcm_hw_params_t *params, unsigned int *val) {
    (void)params;
    if (val) *val = 1;
    return 0;
}

int snd_pcm_hw_params_get_channels_max(const snd_pcm_hw_params_t *params, unsigned int *val) {
    (void)params;
    if (val) *val = 2;
    return 0;
}

int snd_pcm_hw_params_get_buffer_size(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    (void)params;
    if (val) *val = 4800;
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_get_buffer_size -> 4800\n");
    return 0;
}

int snd_pcm_hw_params_get_period_size(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    (void)params; (void)dir;
    if (val) *val = 960;
    fprintf(stderr, "ALSA_SHIM: snd_pcm_hw_params_get_period_size -> 960\n");
    return 0;
}

size_t snd_pcm_format_mask_sizeof(void) {
    return 64;
}

void snd_pcm_hw_params_get_format_mask(snd_pcm_hw_params_t *params, snd_pcm_format_mask_t *mask) {
    (void)params;
    if (mask) {
        memset(mask, 0, snd_pcm_format_mask_sizeof());
        unsigned char *b = (unsigned char *)mask;
        b[SND_PCM_FORMAT_S16_LE / 8] |= (1 << (SND_PCM_FORMAT_S16_LE % 8));
        b[SND_PCM_FORMAT_FLOAT / 8] |= (1 << (SND_PCM_FORMAT_FLOAT % 8));
    }
}

int snd_pcm_format_mask_test(const snd_pcm_format_mask_t *mask, snd_pcm_format_t val) {
    (void)mask;
    if (val == SND_PCM_FORMAT_S16_LE || val == SND_PCM_FORMAT_FLOAT) return 1;
    return 0;
}

size_t snd_pcm_sw_params_sizeof(void) {
    return 1024;
}

int snd_pcm_sw_params_current(snd_pcm_t *pcm, snd_pcm_sw_params_t *params) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_sw_params_current\n");
    (void)pcm; (void)params;
    return 0;
}

int snd_pcm_sw_params_set_start_threshold(snd_pcm_t *pcm, snd_pcm_sw_params_t *params, snd_pcm_uframes_t val) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_sw_params_set_start_threshold %lu\n", val);
    (void)pcm; (void)params; (void)val;
    return 0;
}

int snd_pcm_sw_params_set_stop_threshold(snd_pcm_t *pcm, snd_pcm_sw_params_t *params, snd_pcm_uframes_t val) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_sw_params_set_stop_threshold %lu\n", val);
    (void)pcm; (void)params; (void)val;
    return 0;
}

int snd_pcm_sw_params(snd_pcm_t *pcm, snd_pcm_sw_params_t *params) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_sw_params\n");
    (void)pcm; (void)params;
    return 0;
}

int snd_pcm_prepare(snd_pcm_t *pcm) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_prepare\n");
    if (pcm) {
        pcm->state = SND_PCM_STATE_PREPARED;
        pcm->started = 0;
        pcm->buffer_frames = 0;
    }
    return 0;
}

snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *pcm, const void *buffer, snd_pcm_uframes_t size) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_writei size=%lu, buffer=%p\n", size, buffer);
    if (!pcm || !buffer) return -EINVAL;

    pcm_update_held(pcm);

    if (!pcm->started) {
        clock_gettime(CLOCK_MONOTONIC, &pcm->last_time);
        pcm->started = 1;
    }
    pcm->state = SND_PCM_STATE_RUNNING;
    pcm->written_frames += size;
    pcm->buffer_frames += size;

    if (pcm->fd >= 0) {
        if (pcm->format == SND_PCM_FORMAT_FLOAT) {
            const float *flt = (const float *)buffer;
            size_t total_samples = (size_t)size * pcm->channels;
            int16_t s16_buf[512];
            size_t sample_idx = 0;
            while (sample_idx < total_samples) {
                size_t chunk = (total_samples - sample_idx < 512) ? (total_samples - sample_idx) : 512;
                for (size_t i = 0; i < chunk; i++) {
                    float v = flt[sample_idx + i];
                    if (v > 1.0f) v = 1.0f;
                    else if (v < -1.0f) v = -1.0f;
                    s16_buf[i] = (int16_t)(v * 32767.0f);
                }
                size_t bytes = chunk * sizeof(int16_t);
                const uint8_t *ptr = (const uint8_t *)s16_buf;
                size_t written = 0;
                while (written < bytes) {
                    ssize_t n = write(pcm->fd, ptr + written, bytes - written);
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        fprintf(stderr, "ALSA_SHIM: write to socket error: %s\n", strerror(errno));
                        break;
                    }
                    written += (size_t)n;
                }
                sample_idx += chunk;
            }
        } else {
            size_t bytes = (size_t)size * pcm->frame_bytes;
            const uint8_t *ptr = (const uint8_t *)buffer;
            size_t written = 0;
            while (written < bytes) {
                ssize_t n = write(pcm->fd, ptr + written, bytes - written);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    fprintf(stderr, "ALSA_SHIM: write to socket error: %s\n", strerror(errno));
                    break;
                }
                written += (size_t)n;
            }
        }
    }

    fprintf(stderr, "ALSA_SHIM: snd_pcm_writei returning %lu (held=%lu, total=%lu)\n",
            size, pcm->buffer_frames, pcm->written_frames);
    return (snd_pcm_sframes_t)size;
}

snd_pcm_sframes_t snd_pcm_readi(snd_pcm_t *pcm, void *buffer, snd_pcm_uframes_t size) {
    (void)pcm;
    if (buffer) memset(buffer, 0, (size_t)size * 4);
    return (snd_pcm_sframes_t)size;
}

snd_pcm_sframes_t snd_pcm_avail_update(snd_pcm_t *pcm) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_avail_update\n");
    if (!pcm) return -EINVAL;

    pcm_update_held(pcm);

    snd_pcm_uframes_t held = pcm->buffer_frames;
    if (held > pcm->buffer_size) held = pcm->buffer_size;

    snd_pcm_sframes_t avail = (snd_pcm_sframes_t)(pcm->buffer_size - held);
    fprintf(stderr, "ALSA_SHIM: avail=%ld (held=%lu / %lu)\n", avail, held, pcm->buffer_size);
    return avail;
}

snd_pcm_state_t snd_pcm_state(snd_pcm_t *pcm) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_state\n");
    if (!pcm) return SND_PCM_STATE_DISCONNECTED;
    return pcm->state;
}

int snd_pcm_drop(snd_pcm_t *pcm) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_drop\n");
    if (pcm) {
        pcm->state = SND_PCM_STATE_SETUP;
        pcm->started = 0;
        pcm->buffer_frames = 0;
    }
    return 0;
}

int snd_pcm_recover(snd_pcm_t *pcm, int err, int silent) {
    (void)pcm; (void)err; (void)silent;
    return 0;
}

int snd_pcm_reset(snd_pcm_t *pcm) {
    if (pcm) {
        pcm->started = 0;
        pcm->buffer_frames = 0;
    }
    return 0;
}

snd_pcm_sframes_t snd_pcm_rewind(snd_pcm_t *pcm, snd_pcm_uframes_t frames) {
    (void)pcm;
    return (snd_pcm_sframes_t)frames;
}

int snd_pcm_format_set_silence(snd_pcm_format_t format, void *buf, unsigned int samples) {
    fprintf(stderr, "ALSA_SHIM: snd_pcm_format_set_silence fmt=%d, samples=%u\n", format, samples);
    if (!buf) return 0;
    if (format == SND_PCM_FORMAT_U8) {
        memset(buf, 0x80, samples);
    } else if (format == SND_PCM_FORMAT_FLOAT) {
        memset(buf, 0, samples * 4);
    } else {
        // S16_LE: 2 bytes per sample
        memset(buf, 0, samples * 2);
    }
    return 0;
}

const char *snd_strerror(int errnum) {
    (void)errnum;
    return "ALSA Success";
}

// --- MIDI Stubs ---

int snd_seq_open(snd_seq_t **seq, const char *name, int streams, int mode) {
    (void)seq; (void)name; (void)streams; (void)mode;
    return -ENOENT;
}

int snd_seq_close(snd_seq_t *seq) {
    (void)seq;
    return 0;
}

int snd_seq_set_client_name(snd_seq_t *seq, const char *name) {
    (void)seq; (void)name;
    return 0;
}

size_t snd_seq_client_info_sizeof(void) { return 256; }
int snd_seq_client_info_get_client(const snd_seq_client_info_t *info) { (void)info; return 0; }
const char *snd_seq_client_info_get_name(snd_seq_client_info_t *info) { (void)info; return "None"; }
snd_seq_client_type_t snd_seq_client_info_get_type(const snd_seq_client_info_t *info) { (void)info; return 0; }
void snd_seq_client_info_set_client(snd_seq_client_info_t *info, int client) { (void)info; (void)client; }

int snd_seq_query_next_client(snd_seq_t *seq, snd_seq_client_info_t *info) {
    (void)seq; (void)info;
    return -ENOENT;
}

size_t snd_seq_port_info_sizeof(void) { return 256; }
int snd_seq_port_info_get_port(const snd_seq_port_info_t *info) { (void)info; return 0; }
const char *snd_seq_port_info_get_name(const snd_seq_port_info_t *info) { (void)info; return "None"; }
unsigned int snd_seq_port_info_get_capability(const snd_seq_port_info_t *info) { (void)info; return 0; }
unsigned int snd_seq_port_info_get_type(const snd_seq_port_info_t *info) { (void)info; return 0; }
const snd_seq_addr_t *snd_seq_port_info_get_addr(const snd_seq_port_info_t *info) { (void)info; return NULL; }
void snd_seq_port_info_set_client(snd_seq_port_info_t *info, int client) { (void)info; (void)client; }
void snd_seq_port_info_set_port(snd_seq_port_info_t *info, int port) { (void)info; (void)port; }

int snd_seq_query_next_port(snd_seq_t *seq, snd_seq_port_info_t *info) {
    (void)seq; (void)info;
    return -ENOENT;
}

int snd_seq_create_simple_port(snd_seq_t *seq, const char *name, unsigned int caps, unsigned int type) {
    (void)seq; (void)name; (void)caps; (void)type;
    return -1;
}

int snd_seq_delete_simple_port(snd_seq_t *seq, int port) {
    (void)seq; (void)port;
    return 0;
}

int snd_seq_connect_from(snd_seq_t *seq, int my_port, int src_client, int src_port) {
    (void)seq; (void)my_port; (void)src_client; (void)src_port;
    return -1;
}

int snd_seq_connect_to(snd_seq_t *seq, int my_port, int dest_client, int dest_port) {
    (void)seq; (void)my_port; (void)dest_client; (void)dest_port;
    return -1;
}

int snd_seq_disconnect_from(snd_seq_t *seq, int my_port, int src_client, int src_port) {
    (void)seq; (void)my_port; (void)src_client; (void)src_port;
    return -1;
}

int snd_seq_poll_descriptors_count(snd_seq_t *seq, short events) {
    (void)seq; (void)events;
    return 0;
}

int snd_seq_poll_descriptors(snd_seq_t *seq, struct pollfd *pfds, unsigned int space, short events) {
    (void)seq; (void)pfds; (void)space; (void)events;
    return 0;
}

int snd_seq_event_input_pending(snd_seq_t *seq, int fetch_sequencer) {
    (void)seq; (void)fetch_sequencer;
    return 0;
}

int snd_seq_event_input(snd_seq_t *seq, snd_seq_event_t **ev) {
    (void)seq; (void)ev;
    return -EAGAIN;
}

int snd_seq_free_event(snd_seq_event_t *ev) {
    (void)ev;
    return 0;
}

int snd_seq_event_output_direct(snd_seq_t *seq, snd_seq_event_t *ev) {
    (void)seq; (void)ev;
    return 0;
}

int snd_midi_event_new(size_t bufsize, snd_midi_event_t **rdev) {
    (void)bufsize; (void)rdev;
    return -ENOMEM;
}

void snd_midi_event_free(snd_midi_event_t *dev) {
    (void)dev;
}

void snd_midi_event_init(snd_midi_event_t *dev) {
    (void)dev;
}

int snd_midi_event_encode_byte(snd_midi_event_t *dev, int c, snd_seq_event_t *ev) {
    (void)dev; (void)c; (void)ev;
    return -1;
}
