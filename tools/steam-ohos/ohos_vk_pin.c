/*
 * ohos_vk_pin.c — LD_PRELOAD shim for virgl_test_server on OpenHarmony Maleoon 916.
 *
 * Huawei's /system/lib64/libvulkan.so unloads the Maleoon ICD .so when the last
 * VkInstance is destroyed or libvulkan.so is dlclosed, leaving worker-thread TLS
 * destructors pointing into unmapped code (SIGSEGV on pthread_exit / exit).
 *
 * Intercepting dlopen/dlclose for libvulkan.so adds RTLD_NODELETE and creates one
 * hidden pin VkInstance per process (post-fork), keeping the ICD mapped cleanly.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

static pthread_mutex_t g_pin_mtx = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_pinned_pid = -1;
static void *g_vk_handle = NULL;
static VkInstance g_pin_inst = NULL;

static int is_vulkan_lib(const char *filename) {
    if (!filename) return 0;
    const char *base = strrchr(filename, '/');
    base = base ? base + 1 : filename;
    return strcmp(base, "libvulkan.so") == 0 || strcmp(base, "libvulkan.so.1") == 0;
}

void *dlopen(const char *filename, int flags) {
    static void *(*real_dlopen)(const char *, int) = NULL;
    if (!real_dlopen) {
        real_dlopen = (void *(*)(const char *, int))dlsym(RTLD_NEXT, "dlopen");
    }
    if (!real_dlopen) return NULL;

    int is_vk = is_vulkan_lib(filename);
    if (is_vk) {
        flags |= RTLD_NODELETE;
    }
    void *h = real_dlopen(filename, flags);
    if (is_vk && h) {
        pthread_mutex_lock(&g_pin_mtx);
        g_vk_handle = h;
        pid_t cur = getpid();
        if (g_pinned_pid != cur) {
            g_pinned_pid = cur;
            g_pin_inst = NULL;
            void *(*gipa)(VkInstance, const char *) =
                (void *(*)(VkInstance, const char *))dlsym(h, "vkGetInstanceProcAddr");
            if (gipa) {
                VkResult (*create_inst)(const VkInstanceCreateInfo *, const void *, VkInstance *) =
                    (VkResult (*)(const VkInstanceCreateInfo *, const void *, VkInstance *))
                    gipa(NULL, "vkCreateInstance");
                if (create_inst) {
                    VkApplicationInfo app = {
                        0, NULL, "hd_vk_pin", 1, "hd_vk_pin", 1, (1u << 22) | (2u << 12)
                    };
                    VkInstanceCreateInfo ci = { 1, NULL, 0, &app, 0, NULL, 0, NULL };
                    VkInstance inst = NULL;
                    if (create_inst(&ci, NULL, &inst) == 0 && inst) {
                        g_pin_inst = inst;
                    }
                }
            }
        }
        pthread_mutex_unlock(&g_pin_mtx);
    }
    return h;
}

int dlclose(void *handle) {
    static int (*real_dlclose)(void *) = NULL;
    if (!real_dlclose) {
        real_dlclose = (int (*)(void *))dlsym(RTLD_NEXT, "dlclose");
    }
    if (handle && handle == g_vk_handle) {
        return 0;
    }
    return real_dlclose ? real_dlclose(handle) : 0;
}
