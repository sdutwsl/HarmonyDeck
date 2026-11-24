#include <stdio.h>
#include <dlfcn.h>
#include <vulkan/vulkan.h>

int main() {
    printf("VK_SMOKE: Loading libvulkan.so.1...\n");
    void *h = dlopen("libvulkan.so.1", RTLD_NOW);
    if (!h) {
        printf("VK_SMOKE: dlopen failed: %s\n", dlerror());
        return 1;
    }
    printf("VK_SMOKE: libvulkan.so.1 loaded\n");

    PFN_vkGetInstanceProcAddr pGetInstanceProcAddr =
        (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    if (!pGetInstanceProcAddr) {
        printf("VK_SMOKE: dlsym vkGetInstanceProcAddr failed\n");
        return 2;
    }

    PFN_vkCreateInstance pCreateInstance =
        (PFN_vkCreateInstance)pGetInstanceProcAddr(NULL, "vkCreateInstance");
    if (!pCreateInstance) {
        printf("VK_SMOKE: vkCreateInstance not found\n");
        return 3;
    }

    VkApplicationInfo appInfo = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "vk_smoke",
        .applicationVersion = 1,
        .apiVersion = VK_API_VERSION_1_2,
    };
    VkInstanceCreateInfo createInfo = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &appInfo,
    };

    printf("VK_SMOKE: Calling vkCreateInstance...\n");
    fflush(stdout);
    VkInstance instance = VK_NULL_HANDLE;
    VkResult res = pCreateInstance(&createInfo, NULL, &instance);
    printf("VK_SMOKE: vkCreateInstance returned %d, instance=%p\n", res, instance);
    fflush(stdout);

    if (res == VK_SUCCESS && instance) {
        PFN_vkEnumeratePhysicalDevices pEnumeratePhysicalDevices =
            (PFN_vkEnumeratePhysicalDevices)pGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
        PFN_vkGetPhysicalDeviceProperties pGetPhysicalDeviceProperties =
            (PFN_vkGetPhysicalDeviceProperties)pGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties");
        uint32_t count = 0;
        pEnumeratePhysicalDevices(instance, &count, NULL);
        printf("VK_SMOKE: Found %u physical devices\n", count);
        if (count > 0) {
            VkPhysicalDevice gpus[4];
            pEnumeratePhysicalDevices(instance, &count, gpus);
            for (uint32_t i = 0; i < count; i++) {
                VkPhysicalDeviceProperties props;
                pGetPhysicalDeviceProperties(gpus[i], &props);
                printf("VK_SMOKE_GPU [%u]: %s (Vendor: 0x%x, Device: 0x%x, Driver: 0x%x)\n",
                       i, props.deviceName, props.vendorID, props.deviceID, props.driverVersion);
            }
        }
    }

    printf("VK_SMOKE: Done!\n");
    return 0;
}
