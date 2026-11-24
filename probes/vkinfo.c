#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
int main(void) {
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    VkExtensionProperties *ie = calloc(n, sizeof *ie);
    vkEnumerateInstanceExtensionProperties(NULL, &n, ie);
    printf("instance extensions (%u):\n", n);
    for (uint32_t i = 0; i < n; i++) printf("  %s v%u\n", ie[i].extensionName, ie[i].specVersion);
    uint32_t ver = 0; vkEnumerateInstanceVersion(&ver);
    printf("instance version %u.%u.%u\n", VK_VERSION_MAJOR(ver), VK_VERSION_MINOR(ver), VK_VERSION_PATCH(ver));
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    VkInstance inst; VkResult r = vkCreateInstance(&ci, NULL, &inst);
    if (r) { printf("vkCreateInstance failed %d\n", r); return 1; }
    uint32_t pc = 0; vkEnumeratePhysicalDevices(inst, &pc, NULL);
    VkPhysicalDevice pd[4]; vkEnumeratePhysicalDevices(inst, &pc, pd);
    for (uint32_t d = 0; d < pc; d++) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pd[d], &p);
        printf("device %s api %u.%u.%u driver 0x%x vendor 0x%x id 0x%x type %d\n", p.deviceName, VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.driverVersion, p.vendorID, p.deviceID, p.deviceType);
        VkPhysicalDeviceFeatures f; vkGetPhysicalDeviceFeatures(pd[d], &f);
        printf("  geometryShader=%d tessellation=%d textureCompressionBC=%d multiDrawIndirect=%d depthClamp=%d fillModeNonSolid=%d shaderFloat64=%d sparseBinding=%d robustBufferAccess=%d independentBlend=%d logicOp=%d dualSrcBlend=%d samplerAnisotropy=%d occlusionQueryPrecise=%d pipelineStatisticsQuery=%d shaderClipDistance=%d shaderCullDistance=%d imageCubeArray=%d\n",
            f.geometryShader, f.tessellationShader, f.textureCompressionBC, f.multiDrawIndirect, f.depthClamp, f.fillModeNonSolid, f.shaderFloat64, f.sparseBinding, f.robustBufferAccess, f.independentBlend, f.logicOp, f.dualSrcBlend, f.samplerAnisotropy, f.occlusionQueryPrecise, f.pipelineStatisticsQuery, f.shaderClipDistance, f.shaderCullDistance, f.imageCubeArray);
        printf("  maxImageDimension2D=%u maxBoundDescriptorSets=%u maxPerStageDescriptorSamplers=%u maxPushConstantsSize=%u maxColorAttachments=%u\n", p.limits.maxImageDimension2D, p.limits.maxBoundDescriptorSets, p.limits.maxPerStageDescriptorSamplers, p.limits.maxPushConstantsSize, p.limits.maxColorAttachments);
        VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd[d], &mp);
        for (uint32_t h = 0; h < mp.memoryHeapCount; h++) printf("  heap %u size %llu MB flags %x\n", h, (unsigned long long)mp.memoryHeaps[h].size >> 20, mp.memoryHeaps[h].flags);
        uint32_t en = 0; vkEnumerateDeviceExtensionProperties(pd[d], NULL, &en, NULL);
        VkExtensionProperties *de = calloc(en, sizeof *de);
        vkEnumerateDeviceExtensionProperties(pd[d], NULL, &en, de);
        printf("  device extensions (%u):\n", en);
        for (uint32_t i = 0; i < en; i++) printf("    %s v%u\n", de[i].extensionName, de[i].specVersion);
        VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(pd[d], VK_FORMAT_BC1_RGBA_UNORM_BLOCK, &fp);
        printf("  BC1 optimal features 0x%x\n", fp.optimalTilingFeatures);
        vkGetPhysicalDeviceFormatProperties(pd[d], VK_FORMAT_BC7_UNORM_BLOCK, &fp);
        printf("  BC7 optimal features 0x%x\n", fp.optimalTilingFeatures);
        vkGetPhysicalDeviceFormatProperties(pd[d], VK_FORMAT_D24_UNORM_S8_UINT, &fp);
        printf("  D24S8 optimal features 0x%x\n", fp.optimalTilingFeatures);
    }
    return 0;
}
