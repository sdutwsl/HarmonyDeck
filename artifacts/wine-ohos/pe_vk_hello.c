#include <stdint.h>

typedef void *HANDLE;
typedef void *HMODULE;
typedef unsigned int DWORD;

__declspec(dllimport) HMODULE LoadLibraryA(const char *);
__declspec(dllimport) void *GetProcAddress(HMODULE, const char *);
__declspec(dllimport) HANDLE GetStdHandle(DWORD);
__declspec(dllimport) int WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) void *GetCurrentProcess(void);
__declspec(dllimport) int TerminateProcess(void *, unsigned int);

int _fltused = 0;

static void log_str(const char *s) {
    HANDLE h = GetStdHandle((DWORD)-11);
    DWORD written = 0;
    DWORD len = 0;
    while (s[len]) len++;
    WriteFile(h, s, len, &written, 0);
}

typedef int VkResult;
typedef void *VkInstance;
typedef void *VkPhysicalDevice;

typedef struct VkApplicationInfo {
    int sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} VkApplicationInfo;

typedef struct VkInstanceCreateInfo {
    int sType;
    const void *pNext;
    uint32_t flags;
    const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char * const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char * const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct VkPhysicalDeviceProperties {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    uint32_t limits[128];
    uint32_t sparseProperties[5];
} VkPhysicalDeviceProperties;

typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (*PFN_vkGetInstanceProcAddr)(VkInstance instance, const char *pName);
typedef VkResult (*PFN_vkCreateInstance)(const VkInstanceCreateInfo *pCreateInfo, const void *pAllocator, VkInstance *pInstance);
typedef void (*PFN_vkDestroyInstance)(VkInstance instance, const void *pAllocator);
typedef VkResult (*PFN_vkEnumeratePhysicalDevices)(VkInstance instance, uint32_t *pPhysicalDeviceCount, VkPhysicalDevice *pPhysicalDevices);
typedef void (*PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice physicalDevice, VkPhysicalDeviceProperties *pProperties);

void start(void) {
    log_str("PE_VK: Starting Vulkan probe\n");

    HMODULE mod = LoadLibraryA("vulkan-1.dll");
    if (!mod) {
        log_str("PE_VK: LoadLibraryA(vulkan-1.dll) FAILED\n");
        TerminateProcess(GetCurrentProcess(), 10);
    }
    log_str("PE_VK: vulkan-1.dll loaded successfully\n");

    PFN_vkGetInstanceProcAddr pfnGetInstanceProcAddr =
        (PFN_vkGetInstanceProcAddr)GetProcAddress(mod, "vkGetInstanceProcAddr");
    if (!pfnGetInstanceProcAddr) {
        log_str("PE_VK: vkGetInstanceProcAddr not found\n");
        TerminateProcess(GetCurrentProcess(), 11);
    }

    PFN_vkCreateInstance pfnCreateInstance =
        (PFN_vkCreateInstance)pfnGetInstanceProcAddr(0, "vkCreateInstance");
    if (!pfnCreateInstance) {
        log_str("PE_VK: vkCreateInstance not found\n");
        TerminateProcess(GetCurrentProcess(), 12);
    }

    VkApplicationInfo appInfo = {
        .sType = 1, // VK_STRUCTURE_TYPE_APPLICATION_INFO
        .pApplicationName = "HarmonyDeckVK",
        .applicationVersion = 1,
        .pEngineName = "HarmonyDeck",
        .engineVersion = 1,
        .apiVersion = (1 << 22) | (2 << 12), // Vulkan 1.2
    };

    VkInstanceCreateInfo createInfo = {
        .sType = 10, // VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO
        .pApplicationInfo = &appInfo,
    };

    VkInstance instance = 0;
    VkResult res = pfnCreateInstance(&createInfo, 0, &instance);
    if (res != 0 || !instance) {
        log_str("PE_VK: vkCreateInstance returned error\n");
        TerminateProcess(GetCurrentProcess(), 13);
    }
    log_str("PE_VK: vkCreateInstance SUCCESS\n");

    PFN_vkEnumeratePhysicalDevices pfnEnumeratePhysicalDevices =
        (PFN_vkEnumeratePhysicalDevices)pfnGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties pfnGetPhysicalDeviceProperties =
        (PFN_vkGetPhysicalDeviceProperties)pfnGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties");
    PFN_vkDestroyInstance pfnDestroyInstance =
        (PFN_vkDestroyInstance)pfnGetInstanceProcAddr(instance, "vkDestroyInstance");

    typedef struct VkPhysicalDeviceFeatures {
        uint32_t robustBufferAccess;
        uint32_t fullDrawIndexUint32;
        uint32_t imageCubeArray;
        uint32_t independentBlend;
        uint32_t geometryShader;
        uint32_t tessellationShader;
        uint32_t sampleRateShading;
        uint32_t dualSrcBlend;
        uint32_t logicOp;
        uint32_t multiDrawIndirect;
        uint32_t drawIndirectFirstInstance;
        uint32_t depthClamp;
        uint32_t depthBiasClamp;
        uint32_t fillModeNonSolid;
        uint32_t depthBounds;
        uint32_t wideLines;
        uint32_t largePoints;
        uint32_t alphaToOne;
        uint32_t multiViewport;
        uint32_t samplerAnisotropy;
        uint32_t textureCompressionETC2;
        uint32_t textureCompressionASTC_LDR;
        uint32_t textureCompressionBC;
        uint32_t occlusionQueryPrecise;
        uint32_t pipelineStatisticsQuery;
        uint32_t vertexPipelineStoresAndAtomics;
        uint32_t fragmentStoresAndAtomics;
        uint32_t shaderTessellationAndGeometryPointSize;
        uint32_t shaderImageGatherExtended;
        uint32_t shaderStorageImageExtendedFormats;
        uint32_t shaderStorageImageMultisample;
        uint32_t shaderStorageImageReadWithoutFormat;
        uint32_t shaderStorageImageWriteWithoutFormat;
        uint32_t shaderUniformBufferArrayDynamicIndexing;
        uint32_t shaderSampledImageArrayDynamicIndexing;
        uint32_t shaderStorageBufferArrayDynamicIndexing;
        uint32_t shaderStorageImageArrayDynamicIndexing;
        uint32_t shaderClipDistance;
        uint32_t shaderCullDistance;
        uint32_t shaderFloat64;
        uint32_t shaderInt64;
        uint32_t shaderInt16;
        uint32_t shaderResourceResidency;
        uint32_t shaderResourceMinLod;
        uint32_t sparseBinding;
        uint32_t sparseResidencyBuffer;
        uint32_t sparseResidencyImage2D;
        uint32_t sparseResidencyImage3D;
        uint32_t sparseResidency2Samples;
        uint32_t sparseResidency4Samples;
        uint32_t sparseResidency8Samples;
        uint32_t sparseResidency16Samples;
        uint32_t sparseResidencyAliased;
        uint32_t variableMultisampleRate;
        uint32_t inheritedQueries;
    } VkPhysicalDeviceFeatures;

    typedef struct VkDeviceQueueCreateInfo {
        int sType;
        const void *pNext;
        uint32_t flags;
        uint32_t queueFamilyIndex;
        uint32_t queueCount;
        const float *pQueuePriorities;
    } VkDeviceQueueCreateInfo;

    typedef struct VkDeviceCreateInfo {
        int sType;
        const void *pNext;
        uint32_t flags;
        uint32_t queueCreateInfoCount;
        const VkDeviceQueueCreateInfo *pQueueCreateInfos;
        uint32_t enabledLayerCount;
        const char * const *ppEnabledLayerNames;
        uint32_t enabledExtensionCount;
        const char * const *ppEnabledExtensionNames;
        const VkPhysicalDeviceFeatures *pEnabledFeatures;
    } VkDeviceCreateInfo;

    typedef void (*PFN_vkGetPhysicalDeviceFeatures)(VkPhysicalDevice, VkPhysicalDeviceFeatures *);
    typedef VkResult (*PFN_vkCreateDevice)(VkPhysicalDevice, const VkDeviceCreateInfo *, const void *, void **);
    typedef void (*PFN_vkDestroyDevice)(void *, const void *);

    PFN_vkGetPhysicalDeviceFeatures pfnGetPhysicalDeviceFeatures =
        (PFN_vkGetPhysicalDeviceFeatures)pfnGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures");
    PFN_vkCreateDevice pfnCreateDevice =
        (PFN_vkCreateDevice)pfnGetInstanceProcAddr(instance, "vkCreateDevice");
    PFN_vkDestroyDevice pfnDestroyDevice =
        (PFN_vkDestroyDevice)pfnGetInstanceProcAddr(instance, "vkDestroyDevice");

    uint32_t gpuCount = 0;
    if (pfnEnumeratePhysicalDevices) {
        pfnEnumeratePhysicalDevices(instance, &gpuCount, 0);
    }

    if (gpuCount > 0 && pfnEnumeratePhysicalDevices && pfnGetPhysicalDeviceProperties) {
        VkPhysicalDevice gpus[4];
        if (gpuCount > 4) gpuCount = 4;
        pfnEnumeratePhysicalDevices(instance, &gpuCount, gpus);
        for (uint32_t i = 0; i < gpuCount; i++) {
            VkPhysicalDeviceProperties props;
            pfnGetPhysicalDeviceProperties(gpus[i], &props);
            log_str("PE_VK_GPU: ");
            log_str(props.deviceName);
            log_str("\n");

            if (pfnGetPhysicalDeviceFeatures) {
                VkPhysicalDeviceFeatures feats;
                pfnGetPhysicalDeviceFeatures(gpus[i], &feats);
                log_str("  dualSrcBlend: "); log_str(feats.dualSrcBlend ? "1\n" : "0\n");
                log_str("  multiViewport: "); log_str(feats.multiViewport ? "1\n" : "0\n");
                log_str("  textureCompressionBC: "); log_str(feats.textureCompressionBC ? "1\n" : "0\n");
                log_str("  geometryShader: "); log_str(feats.geometryShader ? "1\n" : "0\n");

                float priority = 1.0f;
                VkDeviceQueueCreateInfo qinfo = {
                    .sType = 2, // VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO
                    .queueFamilyIndex = 0,
                    .queueCount = 1,
                    .pQueuePriorities = &priority,
                };
                VkDeviceCreateInfo devInfo = {
                    .sType = 3, // VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO
                    .queueCreateInfoCount = 1,
                    .pQueueCreateInfos = &qinfo,
                    .pEnabledFeatures = &feats,
                };
                void *device = 0;
                log_str("PE_VK: Calling vkCreateDevice with supported features...\n");
                VkResult dres = pfnCreateDevice(gpus[i], &devInfo, 0, &device);
                if (dres == 0 && device) {
                    log_str("PE_VK: vkCreateDevice SUCCESS!\n");
                    if (pfnDestroyDevice) pfnDestroyDevice(device, 0);
                } else {
                    log_str("PE_VK: vkCreateDevice FAILED\n");
                }
            }
        }
    } else {
        log_str("PE_VK: No physical devices found\n");
    }

    if (pfnDestroyInstance) {
        pfnDestroyInstance(instance, 0);
    }

    log_str("PE_VK: Probe completed, exiting with 42\n");
    TerminateProcess(GetCurrentProcess(), 42);
}
