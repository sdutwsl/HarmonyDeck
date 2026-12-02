#define _GNU_SOURCE
#include <AbilityKit/native_child_process.h>
#include <IPCKit/ipc_kit.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_VIRGL"

enum {
    HD_VIRGL_IPC_CONFIGURE = 1,
    HD_VIRGL_IPC_SHUTDOWN = 2,
};

typedef uint32_t VkFlags;
typedef int32_t VkResult;
typedef void *VkInstance;

typedef struct {
    uint32_t sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} VkApplicationInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef int (*hd_vtest_main_fn)(int argc, char **argv);
typedef void (*hd_vtest_reset_stop_fn)(void);
typedef int (*hd_vtest_request_stop_fn)(void);

static void *g_vk_handle = NULL;
static VkInstance g_pin_inst = NULL;

static pthread_mutex_t g_cfg_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cfg_cv = PTHREAD_COND_INITIALIZER;
static bool g_configured = false;
static bool g_stop_requested = false;
static char g_files_dir[PATH_MAX];
static hd_vtest_request_stop_fn g_request_stop = NULL;
static OHIPCRemoteStub *g_ipc_stub = NULL;

/*
 * Huawei's /system/lib64/libvulkan.so unloads the Maleoon ICD .so when the last
 * VkInstance is destroyed or libvulkan.so is dlclosed, leaving worker-thread TLS
 * destructors pointing into unmapped code (SIGSEGV on pthread_exit / exit).
 * Pin libvulkan.so with RTLD_NODELETE and keep one hidden VkInstance alive.
 */
static void pin_maleoon_vulkan(void)
{
    void *h = dlopen("/system/lib64/libvulkan.so", RTLD_NOW | RTLD_GLOBAL | RTLD_NODELETE);
    if (!h) h = dlopen("libvulkan.so", RTLD_NOW | RTLD_GLOBAL | RTLD_NODELETE);
    if (!h) {
        const char *err = dlerror();
        OH_LOG_WARN(LOG_APP, "vk pin: dlopen(libvulkan.so) failed: %{public}s", err ? err : "(null)");
        fprintf(stderr, "vk pin: dlopen(libvulkan.so) failed: %s\n", err ? err : "(null)");
        return;
    }
    g_vk_handle = h;
    void *(*gipa)(VkInstance, const char *) =
        (void *(*)(VkInstance, const char *))dlsym(h, "vkGetInstanceProcAddr");
    if (!gipa) {
        OH_LOG_WARN(LOG_APP, "vk pin: vkGetInstanceProcAddr missing");
        fprintf(stderr, "vk pin: vkGetInstanceProcAddr missing\n");
        return;
    }
    VkResult (*enum_ver)(uint32_t *) =
        (VkResult (*)(uint32_t *))gipa(NULL, "vkEnumerateInstanceVersion");
    uint32_t api_ver = 0;
    if (enum_ver) {
        VkResult vr = enum_ver(&api_ver);
        fprintf(stderr, "vk pin: vkEnumerateInstanceVersion rc=%d ver=%u.%u.%u\n",
                vr, api_ver >> 22, (api_ver >> 12) & 0x3ff, api_ver & 0xfff);
    }
    VkResult (*enum_ext)(const char *, uint32_t *, void *) =
        (VkResult (*)(const char *, uint32_t *, void *))gipa(NULL, "vkEnumerateInstanceExtensionProperties");
    if (enum_ext) {
        uint32_t ext_n = 0;
        VkResult er = enum_ext(NULL, &ext_n, NULL);
        fprintf(stderr, "vk pin: vkEnumerateInstanceExtensionProperties rc=%d count=%u\n", er, ext_n);
    }
    VkResult (*create_inst)(const VkInstanceCreateInfo *, const void *, VkInstance *) =
        (VkResult (*)(const VkInstanceCreateInfo *, const void *, VkInstance *))
        gipa(NULL, "vkCreateInstance");
    if (!create_inst) {
        OH_LOG_WARN(LOG_APP, "vk pin: vkCreateInstance missing");
        fprintf(stderr, "vk pin: vkCreateInstance missing\n");
        return;
    }
    const char *exts[] = {"VK_KHR_surface", "VK_OHOS_surface"};
    VkApplicationInfo app = {
        0, NULL, "hd_vk_pin", 1, "hd_vk_pin", 1, (1u << 22) | (2u << 12)
    };
    VkInstanceCreateInfo ci = {1, NULL, 0, &app, 0, NULL, 2, exts};
    VkInstance inst = NULL;
    VkResult rc = create_inst(&ci, NULL, &inst);
    if (rc != 0 || !inst) {
        fprintf(stderr, "vk pin: vkCreateInstance(with surface exts) failed rc=%d, retrying plain\n", rc);
        ci.enabledExtensionCount = 0;
        ci.ppEnabledExtensionNames = NULL;
        rc = create_inst(&ci, NULL, &inst);
    }
    if (rc == 0 && inst) {
        g_pin_inst = inst;
        uint32_t pdev_count = 0;
        VkResult (*enum_pdevs)(VkInstance, uint32_t *, void **) =
            (VkResult (*)(VkInstance, uint32_t *, void **))gipa(inst, "vkEnumeratePhysicalDevices");
        VkResult pr = enum_pdevs ? enum_pdevs(inst, &pdev_count, NULL) : -1;
        OH_LOG_INFO(LOG_APP, "vk pin: Maleoon ICD pinned inst=%{public}p pdevs=%{public}u (rc=%{public}d)",
                    inst, pdev_count, pr);
        fprintf(stderr, "vk pin: Maleoon ICD pinned inst=%p pdevs=%u (rc=%d)\n",
                inst, pdev_count, pr);
        if (pr == 0 && pdev_count > 0) {
            void *pdev = NULL;
            uint32_t one = 1;
            if (enum_pdevs(inst, &one, &pdev) == 0 && pdev) {
                typedef struct { uint32_t linear, optimal, buffer; } hd_vk_fmt_props_t;
                typedef struct {
                    struct { uint32_t w, h, d; } maxExtent;
                    uint32_t maxMipLevels, maxArrayLayers, sampleCounts;
                    uint64_t maxResourceSize;
                } hd_vk_img_fmt_props_t;
                typedef struct {
                    uint32_t typeCount;
                    struct { uint32_t propertyFlags, heapIndex; } types[32];
                    uint32_t heapCount;
                    struct { uint64_t size; uint32_t flags, pad; } heaps[16];
                } hd_vk_mem_props_t;
                void (*get_fmt)(void *, uint32_t, hd_vk_fmt_props_t *) =
                    (void (*)(void *, uint32_t, hd_vk_fmt_props_t *))gipa(inst, "vkGetPhysicalDeviceFormatProperties");
                VkResult (*get_img_fmt)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, hd_vk_img_fmt_props_t *) =
                    (VkResult (*)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, hd_vk_img_fmt_props_t *))
                    gipa(inst, "vkGetPhysicalDeviceImageFormatProperties");
                void (*get_feat)(void *, uint32_t *) =
                    (void (*)(void *, uint32_t *))gipa(inst, "vkGetPhysicalDeviceFeatures");
                void (*get_mem)(void *, hd_vk_mem_props_t *) =
                    (void (*)(void *, hd_vk_mem_props_t *))gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
                if (get_fmt) {
                    const uint32_t fmts[] = {4, 5, 37, 44};
                    const char *names[] = {"R5G6B5", "B5G6R5", "RGBA8", "BGRA8"};
                    for (int i = 0; i < 4; ++i) {
                        hd_vk_fmt_props_t fp = {0, 0, 0};
                        get_fmt(pdev, fmts[i], &fp);
                        hd_vk_img_fmt_props_t ip = {{0,0,0}, 0, 0, 0, 0};
                        VkResult irc = get_img_fmt ? get_img_fmt(pdev, fmts[i], 1, 0, 0x10 /* COLOR_ATT */, 0, &ip) : -1;
                        fprintf(stderr, "vk fmt %s(%u): lin=0x%x opt=0x%x buf=0x%x img(rc=%d max=%ux%u msaa=0x%x)\n",
                                names[i], fmts[i], fp.linear, fp.optimal, fp.buffer,
                                irc, ip.maxExtent.w, ip.maxExtent.h, ip.sampleCounts);
                    }
                }
                if (get_feat) {
                    uint32_t f[64] = {0};
                    get_feat(pdev, f);
                    /* VkPhysicalDeviceFeatures indices:
                     * 10=logicOp, 15=depthBounds, 25=vertexPipelineStoresAndAtomics,
                     * 26=fragmentStoresAndAtomics, 54=variableMultisampleRate */
                    fprintf(stderr, "vk feat: logicOp=%u depthBounds=%u vtxStore=%u fragStore=%u varMSAA=%u tess=%u geom=%u dualSrc=%u multiVP=%u\n",
                            f[10], f[15], f[25], f[26], f[54], f[7], f[6], f[9], f[18]);
                }
                if (get_mem) {
                    hd_vk_mem_props_t mp = {0};
                    get_mem(pdev, &mp);
                    fprintf(stderr, "vk mem: heaps=%u types=%u\n", mp.heapCount, mp.typeCount);
                    for (uint32_t i = 0; i < mp.heapCount && i < 16; ++i) {
                        fprintf(stderr, "  heap[%u]: size=%llu MB flags=0x%x\n",
                                i, (unsigned long long)(mp.heaps[i].size >> 20), mp.heaps[i].flags);
                    }
                    for (uint32_t i = 0; i < mp.typeCount && i < 32; ++i) {
                        fprintf(stderr, "  type[%u]: heap=%u flags=0x%x\n",
                                i, mp.types[i].heapIndex, mp.types[i].propertyFlags);
                    }
                }
            }
        }
    } else {
        OH_LOG_WARN(LOG_APP, "vk pin: vkCreateInstance failed rc=%{public}d", rc);
        fprintf(stderr, "vk pin: vkCreateInstance failed rc=%d\n", rc);
    }
}

static void redirect_logs(const char *log_path)
{
    int fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    if (fd != STDOUT_FILENO && fd != STDERR_FILENO) close(fd);
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
}

static int run_virgl_server(const char *files_dir)
{
    if (!files_dir || files_dir[0] != '/') {
        OH_LOG_ERROR(LOG_APP, "virgl child requires absolute filesDir");
        return 125;
    }

    char socket_path[PATH_MAX];
    char log_path[PATH_MAX];
    char diag_path[PATH_MAX];
    if (snprintf(socket_path, sizeof(socket_path), "%s/hd-steam/tmp/vtest.sock", files_dir) >= (int)sizeof(socket_path) ||
        snprintf(log_path, sizeof(log_path), "%s/hd-steam/logs/virgl.log", files_dir) >= (int)sizeof(log_path) ||
        snprintf(diag_path, sizeof(diag_path), "%s/hd-steam/logs/virgl_diag.log", files_dir) >= (int)sizeof(diag_path)) {
        OH_LOG_ERROR(LOG_APP, "virgl child path too long");
        return 125;
    }

    prctl(PR_SET_NAME, "hd_virgl_vtest", 0, 0, 0);
    signal(SIGPIPE, SIG_IGN);
    redirect_logs(log_path);
    unlink(diag_path);

    setenv("HD_VKR_NATIVE_BLOB", "1", 1);
    setenv("HD_VKR_MAX_HEAP_MB", "8192", 1);
    setenv("WINEHUA_VIRGL_LOG_PATH", diag_path, 1);

    OH_LOG_INFO(LOG_APP, "virgl child start pid=%{public}d socket=%{public}s", getpid(), socket_path);
    fprintf(stderr, "virgl child start pid=%d socket=%s HD_VKR_NATIVE_BLOB=1\n", getpid(), socket_path);

    pin_maleoon_vulkan();

    if (!dlopen("libepoxy.so.0", RTLD_NOW | RTLD_GLOBAL)) {
        OH_LOG_ERROR(LOG_APP, "dlopen libepoxy.so.0 failed: %{public}s", dlerror());
        fprintf(stderr, "dlopen libepoxy.so.0 failed: %s\n", dlerror());
        return 124;
    }
    if (!dlopen("libvirglrenderer.so.1", RTLD_NOW | RTLD_GLOBAL)) {
        OH_LOG_ERROR(LOG_APP, "dlopen libvirglrenderer.so.1 failed: %{public}s", dlerror());
        fprintf(stderr, "dlopen libvirglrenderer.so.1 failed: %s\n", dlerror());
        return 124;
    }
    void *vtest = dlopen("libwinehua_vtest_server.so", RTLD_NOW | RTLD_LOCAL);
    if (!vtest) {
        OH_LOG_ERROR(LOG_APP, "dlopen libwinehua_vtest_server.so failed: %{public}s", dlerror());
        fprintf(stderr, "dlopen libwinehua_vtest_server.so failed: %s\n", dlerror());
        return 124;
    }

    hd_vtest_main_fn vtest_main = (hd_vtest_main_fn)dlsym(vtest, "winehua_vtest_main");
    hd_vtest_reset_stop_fn reset_stop = (hd_vtest_reset_stop_fn)dlsym(vtest, "winehua_vtest_reset_stop_request");
    hd_vtest_request_stop_fn request_stop = (hd_vtest_request_stop_fn)dlsym(vtest, "winehua_vtest_request_stop");
    if (!vtest_main) {
        OH_LOG_ERROR(LOG_APP, "winehua_vtest_main symbol missing: %{public}s", dlerror());
        fprintf(stderr, "winehua_vtest_main symbol missing: %s\n", dlerror());
        return 124;
    }
    if (reset_stop) reset_stop();

    pthread_mutex_lock(&g_cfg_mtx);
    g_request_stop = request_stop;
    bool already_stopped = g_stop_requested;
    pthread_mutex_unlock(&g_cfg_mtx);
    if (already_stopped) return 0;

    char arg0[] = "virgl_test_server";
    char arg1[] = "--no-fork";
    char arg2[] = "--multi-clients";
    char arg3[] = "--venus";
    char arg4[] = "--no-virgl";
    char arg5[] = "--socket-path";
    char *argv[] = {arg0, arg1, arg2, arg3, arg4, arg5, socket_path, NULL};
    int rc = vtest_main(7, argv);

    pthread_mutex_lock(&g_cfg_mtx);
    g_request_stop = NULL;
    pthread_mutex_unlock(&g_cfg_mtx);

    OH_LOG_WARN(LOG_APP, "virgl vtest_main exited rc=%{public}d", rc);
    fprintf(stderr, "virgl vtest_main exited rc=%d\n", rc);
    return rc;
}

static int on_virgl_ipc_request(uint32_t code, const OHIPCParcel *data, OHIPCParcel *reply, void *user_data)
{
    (void)user_data;
    if (!reply) return OH_IPC_CHECK_PARAM_ERROR;
    if (code == HD_VIRGL_IPC_CONFIGURE) {
        const char *dir = data ? OH_IPCParcel_ReadString(data) : NULL;
        int32_t status = -EINVAL;
        if (dir && dir[0] == '/' && strlen(dir) < sizeof(g_files_dir)) {
            pthread_mutex_lock(&g_cfg_mtx);
            snprintf(g_files_dir, sizeof(g_files_dir), "%s", dir);
            g_configured = true;
            pthread_cond_broadcast(&g_cfg_cv);
            pthread_mutex_unlock(&g_cfg_mtx);
            status = 0;
        }
        OH_IPCParcel_WriteInt32(reply, status);
        OH_IPCParcel_WriteInt32(reply, (int32_t)getpid());
        return OH_IPC_SUCCESS;
    }
    if (code == HD_VIRGL_IPC_SHUTDOWN) {
        pthread_mutex_lock(&g_cfg_mtx);
        g_stop_requested = true;
        hd_vtest_request_stop_fn stop_fn = g_request_stop;
        pthread_cond_broadcast(&g_cfg_cv);
        pthread_mutex_unlock(&g_cfg_mtx);
        if (stop_fn) stop_fn();
        OH_IPCParcel_WriteInt32(reply, 0);
        return OH_IPC_SUCCESS;
    }
    OH_IPCParcel_WriteInt32(reply, -ENOSYS);
    return OH_IPC_SUCCESS;
}

__attribute__((visibility("default")))
OHIPCRemoteStub *NativeChildProcess_OnConnect(void)
{
    g_ipc_stub = OH_IPCRemoteStub_Create("harmonydeck.virgl", on_virgl_ipc_request, NULL, NULL);
    OH_LOG_INFO(LOG_APP, "virgl OnConnect pid=%{public}d stub=%{public}p", getpid(), g_ipc_stub);
    return g_ipc_stub;
}

__attribute__((visibility("default")))
void NativeChildProcess_MainProc(void)
{
    char dir[PATH_MAX];
    bool ready = false;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;

    pthread_mutex_lock(&g_cfg_mtx);
    while (!g_configured && !g_stop_requested) {
        if (pthread_cond_timedwait(&g_cfg_cv, &g_cfg_mtx, &ts) == ETIMEDOUT) break;
    }
    if (g_configured && !g_stop_requested) {
        snprintf(dir, sizeof(dir), "%s", g_files_dir);
        ready = true;
    }
    pthread_mutex_unlock(&g_cfg_mtx);

    if (ready) {
        run_virgl_server(dir);
    } else {
        OH_LOG_ERROR(LOG_APP, "virgl MainProc timed out waiting for configure IPC");
    }
    if (g_ipc_stub) {
        OH_IPCRemoteStub_Destroy(g_ipc_stub);
        g_ipc_stub = NULL;
    }
}

__attribute__((visibility("default")))
void Main(NativeChildProcess_Args args)
{
    _exit(run_virgl_server(args.entryParams));
}
