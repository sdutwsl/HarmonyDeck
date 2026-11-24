#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <dlfcn.h>
#include <link.h>
#include <vulkan/vulkan.h>

static void crash_handler(int sig, siginfo_t *info, void *ucontext) {
    ucontext_t *uc = (ucontext_t *)ucontext;
    unsigned long rip = (unsigned long)uc->uc_mcontext.gregs[REG_RIP];
    unsigned long rsp = (unsigned long)uc->uc_mcontext.gregs[REG_RSP];
    unsigned long rbp = (unsigned long)uc->uc_mcontext.gregs[REG_RBP];
    unsigned long rax = (unsigned long)uc->uc_mcontext.gregs[REG_RAX];
    unsigned long rbx = (unsigned long)uc->uc_mcontext.gregs[REG_RBX];
    unsigned long rcx = (unsigned long)uc->uc_mcontext.gregs[REG_RCX];
    unsigned long rdx = (unsigned long)uc->uc_mcontext.gregs[REG_RDX];
    unsigned long rsi = (unsigned long)uc->uc_mcontext.gregs[REG_RSI];
    unsigned long rdi = (unsigned long)uc->uc_mcontext.gregs[REG_RDI];

    fprintf(stderr, "\n=== LINUX_VK CRASH HANDLER ===\n");
    fprintf(stderr, "Signal: %d, Code: %d, Fault addr: %p\n", sig, info->si_code, info->si_addr);
    fprintf(stderr, "RIP: 0x%lx, RSP: 0x%lx, RBP: 0x%lx\n", rip, rsp, rbp);
    fprintf(stderr, "RAX: 0x%lx, RBX: 0x%lx, RCX: 0x%lx, RDX: 0x%lx\n", rax, rbx, rcx, rdx);
    fprintf(stderr, "RSI: 0x%lx, RDI: 0x%lx\n", rsi, rdi);

    // Read /proc/self/maps to find which library RIP belongs to
    FILE *f = fopen("/proc/self/maps", "r");
    if (f) {
        char line[512];
        fprintf(stderr, "=== MAPS AROUND RIP ===\n");
        while (fgets(line, sizeof(line), f)) {
            unsigned long start, end;
            if (sscanf(line, "%lx-%lx", &start, &end) == 2) {
                if (rip >= start && rip < end) {
                    fprintf(stderr, "--> %s", line);
                    fprintf(stderr, "Offset in mapping: 0x%lx\n", rip - start);
                }
            }
        }
        fclose(f);
    }
    fflush(stderr);
    _exit(128 + sig);
}

int main(int argc, char **argv) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);

    printf("LINUX_VK: Testing direct call to vn_CreateDevice\n");
    fflush(stdout);

    VkApplicationInfo appInfo = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "LinuxVkTest",
        .applicationVersion = 1,
        .pEngineName = "LinuxVkTest",
        .engineVersion = 1,
        .apiVersion = VK_API_VERSION_1_2,
    };

    VkInstanceCreateInfo instInfo = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &appInfo,
    };

    VkInstance inst = VK_NULL_HANDLE;
    vkCreateInstance(&instInfo, NULL, &inst);

    uint32_t count = 1;
    VkPhysicalDevice pdev = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(inst, &count, &pdev);
    printf("LINUX_VK: Loader pdev = %p\n", (void*)pdev);

    void **pwords = (void**)pdev;
    void *real_phys_dev = pwords[6];
    printf("LINUX_VK: real_phys_dev = %p\n", real_phys_dev);

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qinfo = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = 0,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };

    VkDeviceCreateInfo devInfo = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qinfo,
        .pEnabledFeatures = NULL,
    };

    printf("LINUX_VK: Invoking STANDARD vkCreateDevice(pdev, ...)...\n");
    fflush(stdout);
    VkDevice dev = VK_NULL_HANDLE;
    VkResult res = vkCreateDevice(pdev, &devInfo, NULL, &dev);
    printf("LINUX_VK: STANDARD vkCreateDevice RETURNED %d, dev = %p\n", res, (void*)dev);
    fflush(stdout);

    return 0;
}
