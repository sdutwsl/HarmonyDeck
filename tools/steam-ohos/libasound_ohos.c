/*
 * aarch64 glibc libasound.so.2 shim forwarding ALSA PCM playback to the
 * HarmonyDeck in-HAP OHAudio server over a Unix domain socket
 * (HD_AUDIO_SOCKET / OHAUDIO_SOCKET, 48kHz stereo S16LE).
 *
 * Exports versioned ALSA_0.9 / ALSA_0.9.0rc4 symbols required by CEF/Chromium,
 * SDL2/SDL3, Wine, and standard Linux ALSA clients.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <alsa/asoundlib.h>

#define HD_OUT_RATE 48000u
#define HD_OUT_CHANNELS 2u
#define HD_DEFAULT_BUFFER_FRAMES 4800u /* 100ms @ 48kHz */
#define HD_DEFAULT_PERIOD_FRAMES 960u  /*  20ms @ 48kHz */

struct _snd_pcm {
    int fd;
    char *name;
    snd_pcm_stream_t stream;
    snd_pcm_state_t state;
    int nonblock;
    unsigned int rate;
    unsigned int channels;
    snd_pcm_format_t format;
    snd_pcm_access_t access;
    snd_pcm_uframes_t buffer_size;
    snd_pcm_uframes_t period_size;
    snd_pcm_uframes_t avail_min;
    uint64_t written_frames;
    uint64_t buffer_frames;
    struct timespec last_time;
    int started;
    size_t frame_bytes;
};

struct _snd_ctl {
    int card;
};

struct _snd_mixer {
    int dummy;
};

struct _snd_mixer_elem {
    void *cb_priv;
    long vol;
    int sw;
};

struct _snd_mixer_selem_id {
    char name[64];
    unsigned int index;
};

typedef struct {
    unsigned int rate;
    unsigned int channels;
    snd_pcm_format_t format;
    snd_pcm_access_t access;
    snd_pcm_uframes_t buffer_size;
    snd_pcm_uframes_t period_size;
    unsigned int periods;
} hd_hw_params_t;

static int audio_dbg_enabled(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("HD_AUDIO_DEBUG");
        v = (e && e[0] == '1') ? 1 : 0;
    }
    return v;
}

static void dbg_log(const char *fmt, ...) {
    if (!audio_dbg_enabled()) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static size_t format_sample_bytes(snd_pcm_format_t fmt) {
    switch (fmt) {
        case SND_PCM_FORMAT_U8:
        case SND_PCM_FORMAT_S8:
            return 1;
        case SND_PCM_FORMAT_S16_LE:
        case SND_PCM_FORMAT_S16_BE:
        case SND_PCM_FORMAT_U16_LE:
        case SND_PCM_FORMAT_U16_BE:
            return 2;
        case SND_PCM_FORMAT_S24_3LE:
            return 3;
        case SND_PCM_FORMAT_S24_LE:
        case SND_PCM_FORMAT_S32_LE:
        case SND_PCM_FORMAT_FLOAT_LE:
            return 4;
        case SND_PCM_FORMAT_FLOAT64_LE:
            return 8;
        default:
            return 2;
    }
}

static void pcm_update_held(snd_pcm_t *pcm) {
    if (!pcm || !pcm->started || pcm->state != SND_PCM_STATE_RUNNING) return;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t sec = (int64_t)now.tv_sec - (int64_t)pcm->last_time.tv_sec;
    int64_t nsec = (int64_t)now.tv_nsec - (int64_t)pcm->last_time.tv_nsec;
    int64_t elapsed_ns = sec * 1000000000LL + nsec;
    if (elapsed_ns <= 0) return;

    unsigned int rate = pcm->rate ? pcm->rate : HD_OUT_RATE;
    uint64_t consumed = ((uint64_t)elapsed_ns * rate) / 1000000000ULL;
    if (consumed >= pcm->buffer_frames) {
        pcm->buffer_frames = 0;
        pcm->last_time = now;
    } else if (consumed > 0) {
        pcm->buffer_frames -= consumed;
        uint64_t consumed_ns = (consumed * 1000000000ULL) / rate;
        pcm->last_time.tv_sec += (time_t)(consumed_ns / 1000000000ULL);
        pcm->last_time.tv_nsec += (long)(consumed_ns % 1000000000ULL);
        if (pcm->last_time.tv_nsec >= 1000000000L) {
            pcm->last_time.tv_sec++;
            pcm->last_time.tv_nsec -= 1000000000L;
        }
    }
}

static int write_all_fd(int fd, const uint8_t *ptr, size_t bytes) {
    size_t off = 0;
    while (off < bytes) {
        ssize_t n = send(fd, ptr + off, bytes - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (n == 0) return -EPIPE;
        off += (size_t)n;
    }
    return 0;
}

static int16_t read_sample_s16(const uint8_t *buf, size_t idx, snd_pcm_format_t fmt) {
    switch (fmt) {
        case SND_PCM_FORMAT_S16_LE: {
            int16_t v;
            memcpy(&v, buf + idx * 2, 2);
            return v;
        }
        case SND_PCM_FORMAT_FLOAT_LE: {
            float f;
            memcpy(&f, buf + idx * 4, 4);
            if (f > 1.0f) f = 1.0f;
            else if (f < -1.0f) f = -1.0f;
            return (int16_t)(f * 32767.0f);
        }
        case SND_PCM_FORMAT_S32_LE: {
            int32_t v;
            memcpy(&v, buf + idx * 4, 4);
            return (int16_t)(v >> 16);
        }
        case SND_PCM_FORMAT_U8:
            return (int16_t)(((int)buf[idx] - 128) << 8);
        case SND_PCM_FORMAT_S8:
            return (int16_t)((int8_t)buf[idx] << 8);
        default: {
            int16_t v;
            memcpy(&v, buf + idx * 2, 2);
            return v;
        }
    }
}

/* === Misc === */

const char *snd_asoundlib_version(void) { return "1.2.11-ohos"; }

const char *snd_strerror(int errnum) {
    if (errnum == 0) return "Success";
    int e = errnum < 0 ? -errnum : errnum;
    return strerror(e);
}

int snd_lib_error_set_handler(snd_lib_error_handler_t handler) {
    (void)handler;
    return 0;
}

int snd_config_update_free_global(void) { return 0; }

/* === Device Name Hints === */

static const char *g_hint_default = "default";

int snd_device_name_hint(int card, const char *iface, void ***hints) {
    (void)card;
    if (!hints) return -EINVAL;
    if (iface && strcmp(iface, "pcm") != 0) {
        void **empty = (void **)calloc(1, sizeof(void *));
        if (!empty) return -ENOMEM;
        *hints = empty;
        return 0;
    }
    void **arr = (void **)calloc(2, sizeof(void *));
    if (!arr) return -ENOMEM;
    arr[0] = (void *)g_hint_default;
    arr[1] = NULL;
    *hints = arr;
    return 0;
}

char *snd_device_name_get_hint(const void *hint, const char *id) {
    if (!hint || !id) return NULL;
    if (strcmp(id, "NAME") == 0) return strdup("default");
    if (strcmp(id, "DESC") == 0) return strdup("OpenHarmony OHAudio Speaker");
    if (strcmp(id, "IOID") == 0) return strdup("Output");
    return NULL;
}

int snd_device_name_free_hint(void **hints) {
    free(hints);
    return 0;
}

/* === Card & Control === */

int snd_card_next(int *card) {
    if (!card) return -EINVAL;
    *card = (*card < 0) ? 0 : -1;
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

int snd_card_get_longname(int card, char **name) {
    return snd_card_get_name(card, name);
}

int snd_ctl_open(snd_ctl_t **ctl, const char *name, int mode) {
    (void)name; (void)mode;
    if (!ctl) return -EINVAL;
    snd_ctl_t *c = (snd_ctl_t *)calloc(1, sizeof(*c));
    if (!c) return -ENOMEM;
    c->card = 0;
    *ctl = c;
    return 0;
}

int snd_ctl_close(snd_ctl_t *ctl) {
    free(ctl);
    return 0;
}

size_t snd_ctl_card_info_sizeof(void) { return 512; }
int snd_ctl_card_info_malloc(snd_ctl_card_info_t **ptr) {
    if (!ptr) return -EINVAL;
    *ptr = (snd_ctl_card_info_t *)calloc(1, snd_ctl_card_info_sizeof());
    return *ptr ? 0 : -ENOMEM;
}
void snd_ctl_card_info_free(snd_ctl_card_info_t *obj) { free(obj); }
void snd_ctl_card_info_clear(snd_ctl_card_info_t *obj) {
    if (obj) memset(obj, 0, snd_ctl_card_info_sizeof());
}
int snd_ctl_card_info(snd_ctl_t *ctl, snd_ctl_card_info_t *info) {
    (void)ctl;
    if (info) memset(info, 0, snd_ctl_card_info_sizeof());
    return 0;
}
int snd_ctl_card_info_get_card(const snd_ctl_card_info_t *obj) { (void)obj; return 0; }
const char *snd_ctl_card_info_get_id(const snd_ctl_card_info_t *obj) { (void)obj; return "OHAudio"; }
const char *snd_ctl_card_info_get_name(const snd_ctl_card_info_t *obj) { (void)obj; return "OpenHarmony Audio"; }
const char *snd_ctl_card_info_get_longname(const snd_ctl_card_info_t *obj) { (void)obj; return "OpenHarmony OHAudio Speaker"; }
const char *snd_ctl_card_info_get_driver(const snd_ctl_card_info_t *obj) { (void)obj; return "ohaudio"; }
const char *snd_ctl_card_info_get_mixername(const snd_ctl_card_info_t *obj) { (void)obj; return "OHAudio Mixer"; }
const char *snd_ctl_card_info_get_components(const snd_ctl_card_info_t *obj) { (void)obj; return ""; }

int snd_ctl_pcm_next_device(snd_ctl_t *ctl, int *device) {
    (void)ctl;
    if (!device) return -EINVAL;
    *device = (*device < 0) ? 0 : -1;
    return 0;
}

int snd_ctl_pcm_info(snd_ctl_t *ctl, snd_pcm_info_t *info) {
    (void)ctl; (void)info;
    return 0;
}

int snd_ctl_hwdep_next_device(snd_ctl_t *ctl, int *device) {
    (void)ctl;
    if (!device) return -EINVAL;
    *device = -1;
    return 0;
}

int snd_ctl_hwdep_info(snd_ctl_t *ctl, snd_hwdep_info_t *info) {
    (void)ctl; (void)info;
    return -ENOENT;
}

int snd_ctl_rawmidi_next_device(snd_ctl_t *ctl, int *device) {
    (void)ctl;
    if (!device) return -EINVAL;
    *device = -1;
    return 0;
}

size_t snd_hwdep_info_sizeof(void) { return 256; }
snd_hwdep_iface_t snd_hwdep_info_get_iface(const snd_hwdep_info_t *obj) { (void)obj; return 0; }

size_t snd_pcm_info_sizeof(void) { return 1024; }
int snd_pcm_info_malloc(snd_pcm_info_t **ptr) {
    if (!ptr) return -EINVAL;
    *ptr = (snd_pcm_info_t *)calloc(1, snd_pcm_info_sizeof());
    return *ptr ? 0 : -ENOMEM;
}
void snd_pcm_info_free(snd_pcm_info_t *obj) { free(obj); }
void snd_pcm_info_set_device(snd_pcm_info_t *obj, unsigned int val) { (void)obj; (void)val; }
void snd_pcm_info_set_subdevice(snd_pcm_info_t *obj, unsigned int val) { (void)obj; (void)val; }
void snd_pcm_info_set_stream(snd_pcm_info_t *obj, snd_pcm_stream_t val) { (void)obj; (void)val; }
const char *snd_pcm_info_get_name(const snd_pcm_info_t *obj) { (void)obj; return "OHAudio Speaker"; }
const char *snd_pcm_info_get_subdevice_name(const snd_pcm_info_t *obj) { (void)obj; return "subdevice #0"; }
unsigned int snd_pcm_info_get_subdevices_count(const snd_pcm_info_t *obj) { (void)obj; return 1; }

/* === PCM Core === */

static const char *resolve_audio_socket(void) {
    const char *p = getenv("HD_AUDIO_SOCKET");
    if (p && p[0]) return p;
    p = getenv("OHAUDIO_SOCKET");
    if (p && p[0]) return p;
    return "/tmp/ohaudio.sock";
}

int snd_pcm_open(snd_pcm_t **pcmp, const char *name, snd_pcm_stream_t stream, int mode) {
    if (!pcmp) return -EINVAL;
    snd_pcm_t *pcm = (snd_pcm_t *)calloc(1, sizeof(*pcm));
    if (!pcm) return -ENOMEM;

    pcm->fd = -1;
    pcm->name = strdup(name ? name : "default");
    pcm->stream = stream;
    pcm->state = SND_PCM_STATE_OPEN;
    pcm->nonblock = (mode & SND_PCM_NONBLOCK) ? 1 : 0;
    pcm->rate = HD_OUT_RATE;
    pcm->channels = HD_OUT_CHANNELS;
    pcm->format = SND_PCM_FORMAT_S16_LE;
    pcm->access = SND_PCM_ACCESS_RW_INTERLEAVED;
    pcm->frame_bytes = 4;
    pcm->buffer_size = HD_DEFAULT_BUFFER_FRAMES;
    pcm->period_size = HD_DEFAULT_PERIOD_FRAMES;
    pcm->avail_min = HD_DEFAULT_PERIOD_FRAMES;

    if (stream == SND_PCM_STREAM_PLAYBACK) {
        const char *sock_path = resolve_audio_socket();
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            struct sockaddr_un addr;
            memset(&addr, 0, sizeof(addr));
            addr.sun_family = AF_UNIX;
            if (strlen(sock_path) < sizeof(addr.sun_path)) {
                strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
                if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                    pcm->fd = fd;
                    dbg_log("ALSA_SHIM: connected to %s (fd=%d, name=%s)\n", sock_path, fd, pcm->name);
                } else {
                    dbg_log("ALSA_SHIM: connect %s failed: %s\n", sock_path, strerror(errno));
                    close(fd);
                }
            } else {
                close(fd);
            }
        }
    }

    *pcmp = pcm;
    return 0;
}

int snd_pcm_close(snd_pcm_t *pcm) {
    if (!pcm) return 0;
    dbg_log("ALSA_SHIM: snd_pcm_close written_frames=%llu\n", (unsigned long long)pcm->written_frames);
    if (pcm->fd >= 0) close(pcm->fd);
    free(pcm->name);
    free(pcm);
    return 0;
}

const char *snd_pcm_name(snd_pcm_t *pcm) {
    return (pcm && pcm->name) ? pcm->name : "default";
}

int snd_pcm_nonblock(snd_pcm_t *pcm, int nonblock) {
    if (!pcm) return -EINVAL;
    pcm->nonblock = nonblock ? 1 : 0;
    return 0;
}

/* === HW Params === */

size_t snd_pcm_hw_params_sizeof(void) { return 1024; }

int snd_pcm_hw_params_malloc(snd_pcm_hw_params_t **ptr) {
    if (!ptr) return -EINVAL;
    *ptr = (snd_pcm_hw_params_t *)calloc(1, snd_pcm_hw_params_sizeof());
    return *ptr ? 0 : -ENOMEM;
}

void snd_pcm_hw_params_free(snd_pcm_hw_params_t *obj) { free(obj); }

void snd_pcm_hw_params_copy(snd_pcm_hw_params_t *dst, const snd_pcm_hw_params_t *src) {
    if (dst && src) memcpy(dst, src, snd_pcm_hw_params_sizeof());
}

static void hw_init_defaults(hd_hw_params_t *hp, const snd_pcm_t *pcm) {
    hp->rate = pcm ? pcm->rate : HD_OUT_RATE;
    hp->channels = pcm ? pcm->channels : HD_OUT_CHANNELS;
    hp->format = pcm ? pcm->format : SND_PCM_FORMAT_S16_LE;
    hp->access = SND_PCM_ACCESS_RW_INTERLEAVED;
    hp->buffer_size = pcm ? pcm->buffer_size : HD_DEFAULT_BUFFER_FRAMES;
    hp->period_size = pcm ? pcm->period_size : HD_DEFAULT_PERIOD_FRAMES;
    hp->periods = (unsigned int)(hp->buffer_size / (hp->period_size ? hp->period_size : 1));
    if (hp->periods < 2) hp->periods = 4;
}

int snd_pcm_hw_params_any(snd_pcm_t *pcm, snd_pcm_hw_params_t *params) {
    if (!params) return -EINVAL;
    memset(params, 0, snd_pcm_hw_params_sizeof());
    hw_init_defaults((hd_hw_params_t *)params, pcm);
    return 0;
}

int snd_pcm_hw_params_current(snd_pcm_t *pcm, snd_pcm_hw_params_t *params) {
    return snd_pcm_hw_params_any(pcm, params);
}

int snd_pcm_hw_params_set_period_size_integer(snd_pcm_t *pcm, snd_pcm_hw_params_t *params) {
    (void)pcm; (void)params;
    return 0;
}

int snd_pcm_hw_params_set_periods_integer(snd_pcm_t *pcm, snd_pcm_hw_params_t *params) {
    (void)pcm; (void)params;
    return 0;
}

int snd_pcm_hw_params_set_access(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_access_t access) {
    if (params) ((hd_hw_params_t *)params)->access = access;
    if (pcm) pcm->access = access;
    return 0;
}

int snd_pcm_hw_params_test_access(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_access_t access) {
    (void)pcm; (void)params;
    return (access == SND_PCM_ACCESS_RW_INTERLEAVED) ? 0 : -EINVAL;
}

int snd_pcm_hw_params_get_access(const snd_pcm_hw_params_t *params, snd_pcm_access_t *val) {
    if (val) *val = params ? ((const hd_hw_params_t *)params)->access : SND_PCM_ACCESS_RW_INTERLEAVED;
    return 0;
}

static int format_supported(snd_pcm_format_t fmt) {
    return fmt == SND_PCM_FORMAT_S16_LE ||
           fmt == SND_PCM_FORMAT_FLOAT_LE ||
           fmt == SND_PCM_FORMAT_S32_LE ||
           fmt == SND_PCM_FORMAT_U8 ||
           fmt == SND_PCM_FORMAT_S8;
}

int snd_pcm_hw_params_test_format(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_format_t format) {
    (void)pcm; (void)params;
    return format_supported(format) ? 0 : -EINVAL;
}

int snd_pcm_hw_params_set_format(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_format_t format) {
    if (!format_supported(format)) return -EINVAL;
    if (params) ((hd_hw_params_t *)params)->format = format;
    if (pcm) {
        pcm->format = format;
        pcm->frame_bytes = pcm->channels * format_sample_bytes(format);
    }
    return 0;
}

int snd_pcm_hw_params_get_format(const snd_pcm_hw_params_t *params, snd_pcm_format_t *val) {
    if (val) *val = params ? ((const hd_hw_params_t *)params)->format : SND_PCM_FORMAT_S16_LE;
    return 0;
}

int snd_pcm_hw_params_test_channels(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int val) {
    (void)pcm; (void)params;
    return (val >= 1 && val <= 2) ? 0 : -EINVAL;
}

int snd_pcm_hw_params_set_channels(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int val) {
    if (val < 1 || val > 2) return -EINVAL;
    if (params) ((hd_hw_params_t *)params)->channels = val;
    if (pcm) {
        pcm->channels = val;
        pcm->frame_bytes = val * format_sample_bytes(pcm->format);
    }
    return 0;
}

int snd_pcm_hw_params_set_channels_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val) {
    if (!val) return -EINVAL;
    if (*val < 1) *val = 1;
    if (*val > 2) *val = 2;
    return snd_pcm_hw_params_set_channels(pcm, params, *val);
}

int snd_pcm_hw_params_set_channels_first(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val) {
    if (val) *val = 2;
    return snd_pcm_hw_params_set_channels(pcm, params, 2);
}

int snd_pcm_hw_params_set_channels_last(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val) {
    if (val) *val = 2;
    return snd_pcm_hw_params_set_channels(pcm, params, 2);
}

int snd_pcm_hw_params_get_channels(const snd_pcm_hw_params_t *params, unsigned int *val) {
    if (val) *val = (params && ((const hd_hw_params_t *)params)->channels) ? ((const hd_hw_params_t *)params)->channels : HD_OUT_CHANNELS;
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

int snd_pcm_hw_params_set_rate_resample(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int val) {
    (void)pcm; (void)params; (void)val;
    return 0;
}

int snd_pcm_hw_params_test_rate(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int val, int dir) {
    (void)pcm; (void)params; (void)dir;
    return (val >= 8000 && val <= 192000) ? 0 : -EINVAL;
}

int snd_pcm_hw_params_set_rate(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int val, int dir) {
    (void)dir;
    if (val < 8000 || val > 192000) return -EINVAL;
    if (params) ((hd_hw_params_t *)params)->rate = val;
    if (pcm) pcm->rate = val;
    return 0;
}

int snd_pcm_hw_params_set_rate_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    unsigned int rate = HD_OUT_RATE;
    if (val) {
        /* Prefer 48000Hz so clients match OHAudio directly without resampling. */
        *val = rate;
    }
    if (params) ((hd_hw_params_t *)params)->rate = rate;
    if (pcm) pcm->rate = rate;
    return 0;
}

int snd_pcm_hw_params_set_rate_first(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    return snd_pcm_hw_params_set_rate_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_set_rate_last(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    return snd_pcm_hw_params_set_rate_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_get_rate(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    if (val) *val = (params && ((const hd_hw_params_t *)params)->rate) ? ((const hd_hw_params_t *)params)->rate : HD_OUT_RATE;
    return 0;
}

int snd_pcm_hw_params_get_rate_min(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 8000;
    return 0;
}

int snd_pcm_hw_params_get_rate_max(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 192000;
    return 0;
}

int snd_pcm_hw_params_set_buffer_size(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t val) {
    if (val < 256) val = 256;
    if (val > 48000) val = 48000;
    if (params) ((hd_hw_params_t *)params)->buffer_size = val;
    if (pcm) pcm->buffer_size = val;
    return 0;
}

int snd_pcm_hw_params_set_buffer_size_min(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    if (!val) return -EINVAL;
    if (*val < 256) *val = 256;
    return snd_pcm_hw_params_set_buffer_size(pcm, params, *val);
}

int snd_pcm_hw_params_set_buffer_size_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    if (!val) return -EINVAL;
    if (*val == 0) *val = HD_DEFAULT_BUFFER_FRAMES;
    if (*val < 256) *val = 256;
    if (*val > 48000) *val = 48000;
    return snd_pcm_hw_params_set_buffer_size(pcm, params, *val);
}

int snd_pcm_hw_params_set_buffer_size_first(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    if (val) *val = HD_DEFAULT_BUFFER_FRAMES;
    return snd_pcm_hw_params_set_buffer_size(pcm, params, HD_DEFAULT_BUFFER_FRAMES);
}

int snd_pcm_hw_params_set_buffer_size_last(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    if (val) *val = HD_DEFAULT_BUFFER_FRAMES;
    return snd_pcm_hw_params_set_buffer_size(pcm, params, HD_DEFAULT_BUFFER_FRAMES);
}

int snd_pcm_hw_params_get_buffer_size(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    if (val) *val = (params && ((const hd_hw_params_t *)params)->buffer_size) ? ((const hd_hw_params_t *)params)->buffer_size : HD_DEFAULT_BUFFER_FRAMES;
    return 0;
}

int snd_pcm_hw_params_get_buffer_size_min(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    (void)params;
    if (val) *val = 256;
    return 0;
}

int snd_pcm_hw_params_get_buffer_size_max(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val) {
    (void)params;
    if (val) *val = 48000;
    return 0;
}

int snd_pcm_hw_params_set_buffer_time_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    unsigned int us = (val && *val > 0) ? *val : 100000u;
    if (us < 10000u) us = 10000u;
    if (us > 1000000u) us = 1000000u;
    if (val) *val = us;
    unsigned int rate = pcm ? pcm->rate : HD_OUT_RATE;
    snd_pcm_uframes_t frames = (snd_pcm_uframes_t)(((uint64_t)us * rate) / 1000000ULL);
    return snd_pcm_hw_params_set_buffer_size(pcm, params, frames);
}

int snd_pcm_hw_params_set_buffer_time_first(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    return snd_pcm_hw_params_set_buffer_time_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_set_buffer_time_last(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    return snd_pcm_hw_params_set_buffer_time_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_get_buffer_time(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    const hd_hw_params_t *hp = (const hd_hw_params_t *)params;
    unsigned int rate = (hp && hp->rate) ? hp->rate : HD_OUT_RATE;
    snd_pcm_uframes_t bs = (hp && hp->buffer_size) ? hp->buffer_size : HD_DEFAULT_BUFFER_FRAMES;
    if (val) *val = (unsigned int)(((uint64_t)bs * 1000000ULL) / rate);
    return 0;
}

int snd_pcm_hw_params_get_buffer_time_min(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 10000;
    return 0;
}

int snd_pcm_hw_params_get_buffer_time_max(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 1000000;
    return 0;
}

int snd_pcm_hw_params_set_period_size(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t val, int dir) {
    (void)dir;
    if (val < 64) val = 64;
    if (val > 16384) val = 16384;
    if (params) ((hd_hw_params_t *)params)->period_size = val;
    if (pcm) pcm->period_size = val;
    return 0;
}

int snd_pcm_hw_params_set_period_size_min(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    if (dir) *dir = 0;
    if (!val) return -EINVAL;
    if (*val < 64) *val = 64;
    return snd_pcm_hw_params_set_period_size(pcm, params, *val, 0);
}

int snd_pcm_hw_params_set_period_size_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    if (dir) *dir = 0;
    if (!val) return -EINVAL;
    if (*val == 0) *val = HD_DEFAULT_PERIOD_FRAMES;
    if (*val < 64) *val = 64;
    if (*val > 16384) *val = 16384;
    return snd_pcm_hw_params_set_period_size(pcm, params, *val, 0);
}

int snd_pcm_hw_params_set_period_size_first(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    if (val) *val = HD_DEFAULT_PERIOD_FRAMES;
    return snd_pcm_hw_params_set_period_size_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_set_period_size_last(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    if (val) *val = HD_DEFAULT_PERIOD_FRAMES;
    return snd_pcm_hw_params_set_period_size_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_get_period_size(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    if (dir) *dir = 0;
    if (val) *val = (params && ((const hd_hw_params_t *)params)->period_size) ? ((const hd_hw_params_t *)params)->period_size : HD_DEFAULT_PERIOD_FRAMES;
    return 0;
}

int snd_pcm_hw_params_get_period_size_min(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 64;
    return 0;
}

int snd_pcm_hw_params_get_period_size_max(const snd_pcm_hw_params_t *params, snd_pcm_uframes_t *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 16384;
    return 0;
}

int snd_pcm_hw_params_set_period_time_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    unsigned int us = (val && *val > 0) ? *val : 20000u;
    if (us < 2000u) us = 2000u;
    if (us > 250000u) us = 250000u;
    if (val) *val = us;
    unsigned int rate = pcm ? pcm->rate : HD_OUT_RATE;
    snd_pcm_uframes_t frames = (snd_pcm_uframes_t)(((uint64_t)us * rate) / 1000000ULL);
    return snd_pcm_hw_params_set_period_size(pcm, params, frames, 0);
}

int snd_pcm_hw_params_set_period_time_first(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    return snd_pcm_hw_params_set_period_time_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_set_period_time_last(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    return snd_pcm_hw_params_set_period_time_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_get_period_time(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    const hd_hw_params_t *hp = (const hd_hw_params_t *)params;
    unsigned int rate = (hp && hp->rate) ? hp->rate : HD_OUT_RATE;
    snd_pcm_uframes_t ps = (hp && hp->period_size) ? hp->period_size : HD_DEFAULT_PERIOD_FRAMES;
    if (val) *val = (unsigned int)(((uint64_t)ps * 1000000ULL) / rate);
    return 0;
}

int snd_pcm_hw_params_get_period_time_min(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 2000;
    return 0;
}

int snd_pcm_hw_params_get_period_time_max(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 250000;
    return 0;
}

int snd_pcm_hw_params_set_periods(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int val, int dir) {
    (void)dir;
    if (val < 2) val = 2;
    if (val > 16) val = 16;
    if (params) {
        hd_hw_params_t *hp = (hd_hw_params_t *)params;
        hp->periods = val;
        if (hp->period_size > 0) {
            hp->buffer_size = hp->period_size * val;
            if (pcm) pcm->buffer_size = hp->buffer_size;
        }
    }
    return 0;
}

int snd_pcm_hw_params_set_periods_min(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    if (!val) return -EINVAL;
    if (*val < 2) *val = 2;
    return snd_pcm_hw_params_set_periods(pcm, params, *val, 0);
}

int snd_pcm_hw_params_set_periods_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    if (!val) return -EINVAL;
    if (*val < 2) *val = 2;
    if (*val > 16) *val = 16;
    return snd_pcm_hw_params_set_periods(pcm, params, *val, 0);
}

int snd_pcm_hw_params_set_periods_first(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (val) *val = 4;
    return snd_pcm_hw_params_set_periods_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_set_periods_last(snd_pcm_t *pcm, snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (val) *val = 4;
    return snd_pcm_hw_params_set_periods_near(pcm, params, val, dir);
}

int snd_pcm_hw_params_get_periods(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    if (dir) *dir = 0;
    if (val) *val = (params && ((const hd_hw_params_t *)params)->periods) ? ((const hd_hw_params_t *)params)->periods : 4;
    return 0;
}

int snd_pcm_hw_params_get_periods_min(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 2;
    return 0;
}

int snd_pcm_hw_params_get_periods_max(const snd_pcm_hw_params_t *params, unsigned int *val, int *dir) {
    (void)params;
    if (dir) *dir = 0;
    if (val) *val = 16;
    return 0;
}

int snd_pcm_hw_params_can_pause(const snd_pcm_hw_params_t *params) { (void)params; return 1; }
int snd_pcm_hw_params_can_resume(const snd_pcm_hw_params_t *params) { (void)params; return 1; }

size_t snd_pcm_format_mask_sizeof(void) { return 64; }

void snd_pcm_hw_params_get_format_mask(snd_pcm_hw_params_t *params, snd_pcm_format_mask_t *mask) {
    (void)params;
    if (!mask) return;
    memset(mask, 0, snd_pcm_format_mask_sizeof());
    unsigned char *b = (unsigned char *)mask;
    const snd_pcm_format_t fmts[] = {
        SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_FLOAT_LE,
        SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_U8, SND_PCM_FORMAT_S8
    };
    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
        b[fmts[i] / 8] |= (unsigned char)(1u << (fmts[i] % 8));
    }
}

int snd_pcm_format_mask_test(const snd_pcm_format_mask_t *mask, snd_pcm_format_t val) {
    (void)mask;
    return format_supported(val);
}

int snd_pcm_hw_params(snd_pcm_t *pcm, snd_pcm_hw_params_t *params) {
    if (!pcm) return -EINVAL;
    if (params) {
        const hd_hw_params_t *hp = (const hd_hw_params_t *)params;
        if (hp->rate) pcm->rate = hp->rate;
        if (hp->channels) pcm->channels = hp->channels;
        pcm->format = hp->format;
        pcm->access = hp->access;
        if (hp->buffer_size) pcm->buffer_size = hp->buffer_size;
        if (hp->period_size) pcm->period_size = hp->period_size;
        pcm->frame_bytes = pcm->channels * format_sample_bytes(pcm->format);
    }
    pcm->state = SND_PCM_STATE_PREPARED;
    pcm->started = 0;
    pcm->buffer_frames = 0;
    dbg_log("ALSA_SHIM: hw_params rate=%u ch=%u fmt=%d buf=%lu per=%lu\n",
            pcm->rate, pcm->channels, pcm->format,
            (unsigned long)pcm->buffer_size, (unsigned long)pcm->period_size);
    return 0;
}

int snd_pcm_hw_free(snd_pcm_t *pcm) {
    if (pcm) {
        pcm->state = SND_PCM_STATE_OPEN;
        pcm->started = 0;
        pcm->buffer_frames = 0;
    }
    return 0;
}

int snd_pcm_set_params(snd_pcm_t *pcm, snd_pcm_format_t format, snd_pcm_access_t access,
                       unsigned int channels, unsigned int rate, int soft_resample, unsigned int latency) {
    (void)soft_resample;
    if (!pcm) return -EINVAL;
    if (!format_supported(format)) return -EINVAL;
    if (channels < 1 || channels > 2) return -EINVAL;
    pcm->format = format;
    pcm->access = access;
    pcm->channels = channels;
    pcm->rate = rate ? rate : HD_OUT_RATE;
    pcm->frame_bytes = channels * format_sample_bytes(format);
    if (latency > 0) {
        pcm->buffer_size = (snd_pcm_uframes_t)(((uint64_t)latency * pcm->rate) / 1000000ULL);
        if (pcm->buffer_size < 512) pcm->buffer_size = 512;
        pcm->period_size = pcm->buffer_size / 4;
        if (pcm->period_size < 128) pcm->period_size = 128;
    }
    pcm->state = SND_PCM_STATE_PREPARED;
    pcm->started = 0;
    pcm->buffer_frames = 0;
    return 0;
}

int snd_pcm_get_params(snd_pcm_t *pcm, snd_pcm_uframes_t *buffer_size, snd_pcm_uframes_t *period_size) {
    if (!pcm) return -EINVAL;
    if (buffer_size) *buffer_size = pcm->buffer_size;
    if (period_size) *period_size = pcm->period_size;
    return 0;
}

/* === SW Params === */

size_t snd_pcm_sw_params_sizeof(void) { return 512; }

int snd_pcm_sw_params_malloc(snd_pcm_sw_params_t **ptr) {
    if (!ptr) return -EINVAL;
    *ptr = (snd_pcm_sw_params_t *)calloc(1, snd_pcm_sw_params_sizeof());
    return *ptr ? 0 : -ENOMEM;
}

void snd_pcm_sw_params_free(snd_pcm_sw_params_t *obj) { free(obj); }

int snd_pcm_sw_params_current(snd_pcm_t *pcm, snd_pcm_sw_params_t *params) {
    (void)pcm;
    if (params) memset(params, 0, snd_pcm_sw_params_sizeof());
    return 0;
}

int snd_pcm_sw_params_set_start_threshold(snd_pcm_t *pcm, snd_pcm_sw_params_t *params, snd_pcm_uframes_t val) {
    (void)pcm; (void)params; (void)val;
    return 0;
}

int snd_pcm_sw_params_set_stop_threshold(snd_pcm_t *pcm, snd_pcm_sw_params_t *params, snd_pcm_uframes_t val) {
    (void)pcm; (void)params; (void)val;
    return 0;
}

int snd_pcm_sw_params_set_avail_min(snd_pcm_t *pcm, snd_pcm_sw_params_t *params, snd_pcm_uframes_t val) {
    (void)params;
    if (pcm && val > 0) pcm->avail_min = val;
    return 0;
}

int snd_pcm_sw_params_set_period_event(snd_pcm_t *pcm, snd_pcm_sw_params_t *params, int val) {
    (void)pcm; (void)params; (void)val;
    return 0;
}

int snd_pcm_sw_params_get_avail_min(const snd_pcm_sw_params_t *params, snd_pcm_uframes_t *val) {
    (void)params;
    if (val) *val = HD_DEFAULT_PERIOD_FRAMES;
    return 0;
}

int snd_pcm_sw_params(snd_pcm_t *pcm, snd_pcm_sw_params_t *params) {
    (void)pcm; (void)params;
    return 0;
}

/* === PCM State & I/O === */

int snd_pcm_prepare(snd_pcm_t *pcm) {
    if (!pcm) return -EINVAL;
    pcm->state = SND_PCM_STATE_PREPARED;
    pcm->started = 0;
    pcm->buffer_frames = 0;
    return 0;
}

int snd_pcm_start(snd_pcm_t *pcm) {
    if (!pcm) return -EINVAL;
    if (!pcm->started) {
        clock_gettime(CLOCK_MONOTONIC, &pcm->last_time);
        pcm->started = 1;
    }
    pcm->state = SND_PCM_STATE_RUNNING;
    return 0;
}

int snd_pcm_pause(snd_pcm_t *pcm, int enable) {
    if (!pcm) return -EINVAL;
    pcm->state = enable ? SND_PCM_STATE_PAUSED : SND_PCM_STATE_RUNNING;
    if (!enable) clock_gettime(CLOCK_MONOTONIC, &pcm->last_time);
    return 0;
}

int snd_pcm_resume(snd_pcm_t *pcm) {
    if (!pcm) return -EINVAL;
    pcm->state = SND_PCM_STATE_RUNNING;
    clock_gettime(CLOCK_MONOTONIC, &pcm->last_time);
    return 0;
}

int snd_pcm_drop(snd_pcm_t *pcm) {
    if (!pcm) return -EINVAL;
    pcm->state = SND_PCM_STATE_SETUP;
    pcm->started = 0;
    pcm->buffer_frames = 0;
    return 0;
}

int snd_pcm_drain(snd_pcm_t *pcm) {
    if (!pcm) return -EINVAL;
    pcm_update_held(pcm);
    if (pcm->buffer_frames > 0 && pcm->rate > 0) {
        uint64_t wait_us = (pcm->buffer_frames * 1000000ULL) / pcm->rate;
        if (wait_us > 1500000ULL) wait_us = 1500000ULL;
        usleep((useconds_t)wait_us);
    }
    pcm->buffer_frames = 0;
    pcm->started = 0;
    pcm->state = SND_PCM_STATE_SETUP;
    return 0;
}

int snd_pcm_recover(snd_pcm_t *pcm, int err, int silent) {
    (void)silent;
    if (!pcm) return -EINVAL;
    if (err == -EPIPE || err == -ESTRPIPE || err == -EINTR) {
        return snd_pcm_prepare(pcm);
    }
    return err;
}

int snd_pcm_reset(snd_pcm_t *pcm) {
    if (!pcm) return -EINVAL;
    pcm->started = 0;
    pcm->buffer_frames = 0;
    return 0;
}

snd_pcm_sframes_t snd_pcm_rewind(snd_pcm_t *pcm, snd_pcm_uframes_t frames) {
    (void)pcm;
    return (snd_pcm_sframes_t)frames;
}

snd_pcm_state_t snd_pcm_state(snd_pcm_t *pcm) {
    return pcm ? pcm->state : SND_PCM_STATE_DISCONNECTED;
}

snd_pcm_sframes_t snd_pcm_avail_update(snd_pcm_t *pcm) {
    if (!pcm) return -EINVAL;
    pcm_update_held(pcm);
    snd_pcm_uframes_t held = pcm->buffer_frames > pcm->buffer_size ? pcm->buffer_size : (snd_pcm_uframes_t)pcm->buffer_frames;
    return (snd_pcm_sframes_t)(pcm->buffer_size - held);
}

snd_pcm_sframes_t snd_pcm_avail(snd_pcm_t *pcm) {
    return snd_pcm_avail_update(pcm);
}

int snd_pcm_delay(snd_pcm_t *pcm, snd_pcm_sframes_t *delayp) {
    if (!pcm || !delayp) return -EINVAL;
    pcm_update_held(pcm);
    *delayp = (snd_pcm_sframes_t)pcm->buffer_frames;
    return 0;
}

int snd_pcm_wait(snd_pcm_t *pcm, int timeout) {
    if (!pcm) return -EINVAL;
    pcm_update_held(pcm);
    snd_pcm_uframes_t need = pcm->avail_min ? pcm->avail_min : pcm->period_size;
    if (need > pcm->buffer_size) need = pcm->buffer_size;
    if (pcm->buffer_size - (pcm->buffer_frames > pcm->buffer_size ? pcm->buffer_size : pcm->buffer_frames) >= need) {
        return 1;
    }
    uint64_t excess = pcm->buffer_frames + need - pcm->buffer_size;
    uint64_t wait_us = (excess * 1000000ULL) / (pcm->rate ? pcm->rate : HD_OUT_RATE);
    if (timeout >= 0 && wait_us > (uint64_t)timeout * 1000ULL) {
        wait_us = (uint64_t)timeout * 1000ULL;
    }
    if (wait_us > 100000ULL) wait_us = 100000ULL;
    if (wait_us > 0) usleep((useconds_t)wait_us);
    pcm_update_held(pcm);
    return 1;
}

snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *pcm, const void *buffer, snd_pcm_uframes_t size) {
    if (!pcm || !buffer) return -EINVAL;
    if (size == 0) return 0;

    pcm_update_held(pcm);

    /* Pace blocking writers so the server's ring buffer never overflows. */
    if (!pcm->nonblock && pcm->started && pcm->buffer_frames >= pcm->buffer_size) {
        uint64_t excess = pcm->buffer_frames - (pcm->buffer_size / 2);
        uint64_t wait_us = (excess * 1000000ULL) / (pcm->rate ? pcm->rate : HD_OUT_RATE);
        if (wait_us > 200000ULL) wait_us = 200000ULL;
        if (wait_us > 0) usleep((useconds_t)wait_us);
        pcm_update_held(pcm);
    }

    if (!pcm->started) {
        clock_gettime(CLOCK_MONOTONIC, &pcm->last_time);
        pcm->started = 1;
    }
    pcm->state = SND_PCM_STATE_RUNNING;

    if (pcm->fd >= 0) {
        const uint8_t *src = (const uint8_t *)buffer;
        if (pcm->format == SND_PCM_FORMAT_S16_LE && pcm->channels == HD_OUT_CHANNELS && pcm->rate == HD_OUT_RATE) {
            /* Fast path: native 48kHz stereo S16LE. */
            if (write_all_fd(pcm->fd, src, (size_t)size * 4u) < 0) {
                close(pcm->fd);
                pcm->fd = -1;
            }
        } else {
            /* Convert sample format, mono->stereo, and linear resample if rate != 48kHz. */
            unsigned int in_rate = pcm->rate ? pcm->rate : HD_OUT_RATE;
            unsigned int in_ch = pcm->channels ? pcm->channels : 2;
            size_t out_frames = (in_rate == HD_OUT_RATE)
                                    ? (size_t)size
                                    : (size_t)(((uint64_t)size * HD_OUT_RATE + in_rate / 2) / in_rate);
            int16_t tmp[1024]; /* 512 stereo frames */
            size_t done = 0;
            while (done < out_frames) {
                size_t chunk = out_frames - done;
                if (chunk > 512) chunk = 512;
                for (size_t i = 0; i < chunk; i++) {
                    size_t in_idx = (in_rate == HD_OUT_RATE)
                                        ? (done + i)
                                        : (size_t)(((uint64_t)(done + i) * in_rate) / HD_OUT_RATE);
                    if (in_idx >= (size_t)size) in_idx = (size_t)size - 1;
                    int16_t l = read_sample_s16(src, in_idx * in_ch, pcm->format);
                    int16_t r = (in_ch >= 2) ? read_sample_s16(src, in_idx * in_ch + 1, pcm->format) : l;
                    tmp[i * 2] = l;
                    tmp[i * 2 + 1] = r;
                }
                if (write_all_fd(pcm->fd, (const uint8_t *)tmp, chunk * 4u) < 0) {
                    close(pcm->fd);
                    pcm->fd = -1;
                    break;
                }
                done += chunk;
            }
        }
    }

    pcm->written_frames += size;
    pcm->buffer_frames += size;
    return (snd_pcm_sframes_t)size;
}

snd_pcm_sframes_t snd_pcm_readi(snd_pcm_t *pcm, void *buffer, snd_pcm_uframes_t size) {
    if (!pcm || !buffer) return -EINVAL;
    memset(buffer, 0, (size_t)size * (pcm->frame_bytes ? pcm->frame_bytes : 4u));
    return (snd_pcm_sframes_t)size;
}

ssize_t snd_pcm_format_size(snd_pcm_format_t format, size_t samples) {
    return (ssize_t)(samples * format_sample_bytes(format));
}

int snd_pcm_format_width(snd_pcm_format_t format) {
    return (int)(format_sample_bytes(format) * 8);
}

int snd_pcm_format_physical_width(snd_pcm_format_t format) {
    return (int)(format_sample_bytes(format) * 8);
}

ssize_t snd_pcm_frames_to_bytes(snd_pcm_t *pcm, snd_pcm_sframes_t frames) {
    return (ssize_t)(frames * (snd_pcm_sframes_t)(pcm && pcm->frame_bytes ? pcm->frame_bytes : 4u));
}

snd_pcm_sframes_t snd_pcm_bytes_to_frames(snd_pcm_t *pcm, ssize_t bytes) {
    size_t fb = (pcm && pcm->frame_bytes) ? pcm->frame_bytes : 4u;
    return (snd_pcm_sframes_t)(bytes / (ssize_t)fb);
}

int snd_pcm_format_set_silence(snd_pcm_format_t format, void *buf, unsigned int samples) {
    if (!buf) return 0;
    if (format == SND_PCM_FORMAT_U8) {
        memset(buf, 0x80, samples);
    } else {
        memset(buf, 0, (size_t)samples * format_sample_bytes(format));
    }
    return 0;
}

/* === Channel Maps === */

snd_pcm_chmap_query_t **snd_pcm_query_chmaps(snd_pcm_t *pcm) { (void)pcm; return NULL; }
void snd_pcm_free_chmaps(snd_pcm_chmap_query_t **maps) { free(maps); }
snd_pcm_chmap_t *snd_pcm_get_chmap(snd_pcm_t *pcm) { (void)pcm; return NULL; }
int snd_pcm_set_chmap(snd_pcm_t *pcm, const snd_pcm_chmap_t *map) { (void)pcm; (void)map; return 0; }
int snd_pcm_chmap_print(const snd_pcm_chmap_t *map, size_t maxlen, char *buf) {
    (void)map;
    if (!buf || maxlen == 0) return 0;
    return snprintf(buf, maxlen, "FL FR");
}

/* === Mixer Stubs (CEF/Chromium AudioManagerAlsa) === */

static struct _snd_mixer_elem g_master_elem = { NULL, 100, 1 };

int snd_mixer_open(snd_mixer_t **mixer, int mode) {
    (void)mode;
    if (!mixer) return -EINVAL;
    *mixer = (snd_mixer_t *)calloc(1, sizeof(struct _snd_mixer));
    return *mixer ? 0 : -ENOMEM;
}
int snd_mixer_close(snd_mixer_t *mixer) { free(mixer); return 0; }
void snd_mixer_free(snd_mixer_t *mixer) { (void)mixer; }
int snd_mixer_attach(snd_mixer_t *mixer, const char *name) { (void)mixer; (void)name; return 0; }
int snd_mixer_detach(snd_mixer_t *mixer, const char *name) { (void)mixer; (void)name; return 0; }
int snd_mixer_load(snd_mixer_t *mixer) { (void)mixer; return 0; }
int snd_mixer_handle_events(snd_mixer_t *mixer) { (void)mixer; return 0; }
int snd_mixer_poll_descriptors_count(snd_mixer_t *mixer) { (void)mixer; return 0; }
int snd_mixer_poll_descriptors(snd_mixer_t *mixer, struct pollfd *pfds, unsigned int space) {
    (void)mixer; (void)pfds; (void)space;
    return 0;
}
snd_mixer_elem_t *snd_mixer_first_elem(snd_mixer_t *mixer) { (void)mixer; return &g_master_elem; }
snd_mixer_elem_t *snd_mixer_elem_next(snd_mixer_elem_t *elem) { (void)elem; return NULL; }
snd_mixer_elem_t *snd_mixer_find_selem(snd_mixer_t *mixer, const snd_mixer_selem_id_t *id) {
    (void)mixer; (void)id;
    return &g_master_elem;
}
void snd_mixer_elem_set_callback(snd_mixer_elem_t *obj, snd_mixer_elem_callback_t val) { (void)obj; (void)val; }
void snd_mixer_elem_set_callback_private(snd_mixer_elem_t *obj, void *val) { if (obj) obj->cb_priv = val; }
void *snd_mixer_elem_get_callback_private(const snd_mixer_elem_t *obj) { return obj ? obj->cb_priv : NULL; }

int snd_mixer_selem_register(snd_mixer_t *mixer, struct snd_mixer_selem_regopt *options, snd_mixer_class_t **classp) {
    (void)mixer; (void)options;
    if (classp) *classp = NULL;
    return 0;
}
int snd_mixer_selem_id_malloc(snd_mixer_selem_id_t **ptr) {
    if (!ptr) return -EINVAL;
    *ptr = (snd_mixer_selem_id_t *)calloc(1, sizeof(struct _snd_mixer_selem_id));
    return *ptr ? 0 : -ENOMEM;
}
void snd_mixer_selem_id_free(snd_mixer_selem_id_t *obj) { free(obj); }
void snd_mixer_selem_id_set_index(snd_mixer_selem_id_t *obj, unsigned int val) { if (obj) obj->index = val; }
void snd_mixer_selem_id_set_name(snd_mixer_selem_id_t *obj, const char *val) {
    if (obj && val) snprintf(obj->name, sizeof(obj->name), "%s", val);
}
int snd_mixer_selem_is_active(snd_mixer_elem_t *elem) { (void)elem; return 1; }
const char *snd_mixer_selem_get_name(snd_mixer_elem_t *elem) { (void)elem; return "Master"; }
int snd_mixer_selem_has_playback_volume(snd_mixer_elem_t *elem) { (void)elem; return 1; }
int snd_mixer_selem_has_playback_switch(snd_mixer_elem_t *elem) { (void)elem; return 1; }
int snd_mixer_selem_has_capture_volume(snd_mixer_elem_t *elem) { (void)elem; return 0; }
int snd_mixer_selem_get_playback_volume_range(snd_mixer_elem_t *elem, long *min, long *max) {
    (void)elem;
    if (min) *min = 0;
    if (max) *max = 100;
    return 0;
}
int snd_mixer_selem_get_playback_volume(snd_mixer_elem_t *elem, snd_mixer_selem_channel_id_t ch, long *value) {
    (void)ch;
    if (value) *value = elem ? elem->vol : 100;
    return 0;
}
int snd_mixer_selem_set_playback_volume_all(snd_mixer_elem_t *elem, long value) {
    if (elem) elem->vol = value;
    return 0;
}
int snd_mixer_selem_get_playback_switch(snd_mixer_elem_t *elem, snd_mixer_selem_channel_id_t ch, int *value) {
    (void)ch;
    if (value) *value = elem ? elem->sw : 1;
    return 0;
}
int snd_mixer_selem_set_playback_switch(snd_mixer_elem_t *elem, snd_mixer_selem_channel_id_t ch, int value) {
    (void)ch;
    if (elem) elem->sw = value;
    return 0;
}
int snd_mixer_selem_set_playback_switch_all(snd_mixer_elem_t *elem, int value) {
    if (elem) elem->sw = value;
    return 0;
}
int snd_mixer_selem_ask_playback_vol_dB(snd_mixer_elem_t *elem, long value, long *dBvalue) {
    (void)elem; (void)value;
    if (dBvalue) *dBvalue = 0;
    return 0;
}
int snd_mixer_selem_ask_playback_dB_vol(snd_mixer_elem_t *elem, long dBvalue, int dir, long *value) {
    (void)elem; (void)dBvalue; (void)dir;
    if (value) *value = 100;
    return 0;
}
int snd_mixer_selem_get_capture_volume_range(snd_mixer_elem_t *elem, long *min, long *max) {
    (void)elem;
    if (min) *min = 0;
    if (max) *max = 100;
    return 0;
}
int snd_mixer_selem_get_capture_volume(snd_mixer_elem_t *elem, snd_mixer_selem_channel_id_t ch, long *value) {
    (void)elem; (void)ch;
    if (value) *value = 0;
    return 0;
}
int snd_mixer_selem_set_capture_volume_all(snd_mixer_elem_t *elem, long value) {
    (void)elem; (void)value;
    return 0;
}

/* === MIDI / Sequencer Stubs === */

int snd_seq_open(snd_seq_t **seq, const char *name, int streams, int mode) {
    (void)seq; (void)name; (void)streams; (void)mode;
    return -ENOENT;
}
int snd_seq_close(snd_seq_t *seq) { (void)seq; return 0; }
int snd_seq_client_id(snd_seq_t *seq) { (void)seq; return 0; }
int snd_seq_set_client_name(snd_seq_t *seq, const char *name) { (void)seq; (void)name; return 0; }
size_t snd_seq_client_info_sizeof(void) { return 256; }
int snd_seq_client_info_get_client(const snd_seq_client_info_t *info) { (void)info; return 0; }
const char *snd_seq_client_info_get_name(snd_seq_client_info_t *info) { (void)info; return "None"; }
snd_seq_client_type_t snd_seq_client_info_get_type(const snd_seq_client_info_t *info) { (void)info; return 0; }
void snd_seq_client_info_set_client(snd_seq_client_info_t *info, int client) { (void)info; (void)client; }
int snd_seq_get_any_client_info(snd_seq_t *seq, int client, snd_seq_client_info_t *info) {
    (void)seq; (void)client; (void)info;
    return -ENOENT;
}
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
int snd_seq_get_any_port_info(snd_seq_t *seq, int client, int port, snd_seq_port_info_t *info) {
    (void)seq; (void)client; (void)port; (void)info;
    return -ENOENT;
}
int snd_seq_query_next_port(snd_seq_t *seq, snd_seq_port_info_t *info) {
    (void)seq; (void)info;
    return -ENOENT;
}
int snd_seq_create_simple_port(snd_seq_t *seq, const char *name, unsigned int caps, unsigned int type) {
    (void)seq; (void)name; (void)caps; (void)type;
    return -1;
}
int snd_seq_delete_simple_port(snd_seq_t *seq, int port) { (void)seq; (void)port; return 0; }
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
size_t snd_seq_port_subscribe_sizeof(void) { return 128; }
void snd_seq_port_subscribe_set_sender(snd_seq_port_subscribe_t *info, const snd_seq_addr_t *addr) {
    (void)info; (void)addr;
}
void snd_seq_port_subscribe_set_dest(snd_seq_port_subscribe_t *info, const snd_seq_addr_t *addr) {
    (void)info; (void)addr;
}
int snd_seq_subscribe_port(snd_seq_t *seq, snd_seq_port_subscribe_t *sub) {
    (void)seq; (void)sub;
    return -1;
}
int snd_seq_poll_descriptors_count(snd_seq_t *seq, short events) { (void)seq; (void)events; return 0; }
int snd_seq_poll_descriptors(snd_seq_t *seq, struct pollfd *pfds, unsigned int space, short events) {
    (void)seq; (void)pfds; (void)space; (void)events;
    return 0;
}
int snd_seq_event_input_pending(snd_seq_t *seq, int fetch_sequencer) { (void)seq; (void)fetch_sequencer; return 0; }
int snd_seq_event_input(snd_seq_t *seq, snd_seq_event_t **ev) { (void)seq; (void)ev; return -EAGAIN; }
int snd_seq_free_event(snd_seq_event_t *ev) { (void)ev; return 0; }
int snd_seq_event_output_direct(snd_seq_t *seq, snd_seq_event_t *ev) { (void)seq; (void)ev; return 0; }
int snd_midi_event_new(size_t bufsize, snd_midi_event_t **rdev) { (void)bufsize; (void)rdev; return -ENOMEM; }
void snd_midi_event_free(snd_midi_event_t *dev) { (void)dev; }
void snd_midi_event_init(snd_midi_event_t *dev) { (void)dev; }
void snd_midi_event_no_status(snd_midi_event_t *dev, int on) { (void)dev; (void)on; }
int snd_midi_event_encode_byte(snd_midi_event_t *dev, int c, snd_seq_event_t *ev) {
    (void)dev; (void)c; (void)ev;
    return -1;
}
long snd_midi_event_decode(snd_midi_event_t *dev, unsigned char *buf, long count, const snd_seq_event_t *ev) {
    (void)dev; (void)buf; (void)count; (void)ev;
    return -1;
}

/* === Additional PCM / Output / RawMIDI Stubs (libsndio, libopenal) === */

int snd_output_stdio_attach(snd_output_t **outputp, FILE *fp, int _close) {
    (void)fp; (void)_close;
    if (outputp) *outputp = (snd_output_t *)calloc(1, 16);
    return 0;
}
int snd_output_close(snd_output_t *output) { free(output); return 0; }
int snd_pcm_dump(snd_pcm_t *pcm, snd_output_t *out) { (void)pcm; (void)out; return 0; }
int snd_pcm_link(snd_pcm_t *pcm1, snd_pcm_t *pcm2) { (void)pcm1; (void)pcm2; return 0; }
int snd_pcm_unlink(snd_pcm_t *pcm) { (void)pcm; return 0; }
int snd_pcm_poll_descriptors_count(snd_pcm_t *pcm) { (void)pcm; return 0; }
int snd_pcm_poll_descriptors(snd_pcm_t *pcm, struct pollfd *pfds, unsigned int space) {
    (void)pcm; (void)pfds; (void)space;
    return 0;
}
int snd_pcm_poll_descriptors_revents(snd_pcm_t *pcm, struct pollfd *pfds, unsigned int nfds, unsigned short *revents) {
    (void)pcm; (void)pfds; (void)nfds;
    if (revents) *revents = POLLOUT;
    return 0;
}
int snd_pcm_mmap_begin(snd_pcm_t *pcm, const snd_pcm_channel_area_t **areas,
                       snd_pcm_uframes_t *offset, snd_pcm_uframes_t *frames) {
    (void)pcm; (void)areas; (void)offset; (void)frames;
    return -ENOSYS;
}
snd_pcm_sframes_t snd_pcm_mmap_commit(snd_pcm_t *pcm, snd_pcm_uframes_t offset, snd_pcm_uframes_t frames) {
    (void)pcm; (void)offset; (void)frames;
    return -ENOSYS;
}

int snd_rawmidi_open(snd_rawmidi_t **in_rmidi, snd_rawmidi_t **out_rmidi, const char *name, int mode) {
    (void)in_rmidi; (void)out_rmidi; (void)name; (void)mode;
    return -ENOENT;
}
int snd_rawmidi_close(snd_rawmidi_t *rmidi) { (void)rmidi; return 0; }
int snd_rawmidi_drain(snd_rawmidi_t *rmidi) { (void)rmidi; return 0; }
int snd_rawmidi_poll_descriptors_count(snd_rawmidi_t *rmidi) { (void)rmidi; return 0; }
int snd_rawmidi_poll_descriptors(snd_rawmidi_t *rmidi, struct pollfd *pfds, unsigned int space) {
    (void)rmidi; (void)pfds; (void)space;
    return 0;
}
int snd_rawmidi_poll_descriptors_revents(snd_rawmidi_t *rmidi, struct pollfd *pfds, unsigned int nfds, unsigned short *revents) {
    (void)rmidi; (void)pfds; (void)nfds;
    if (revents) *revents = 0;
    return 0;
}
ssize_t snd_rawmidi_read(snd_rawmidi_t *rmidi, void *buffer, size_t size) {
    (void)rmidi; (void)buffer; (void)size;
    return -EAGAIN;
}
ssize_t snd_rawmidi_write(snd_rawmidi_t *rmidi, const void *buffer, size_t size) {
    (void)rmidi; (void)buffer; (void)size;
    return (ssize_t)size;
}
