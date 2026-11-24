#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

/* The Ubuntu Wine package frees the TMPDIR value in its server path code. */
char *secure_getenv(const char *name) {
    char *(*original)(const char *) = dlsym(RTLD_NEXT, "secure_getenv");
    char *value = original(name);
    if (!value || strcmp(name, "TMPDIR"))
        return value;

    Dl_info caller;
    if (!dladdr(__builtin_return_address(0), &caller) || !caller.dli_fname)
        return value;
    const char *base = strrchr(caller.dli_fname, '/');
    base = base ? base + 1 : caller.dli_fname;
    if (!strcmp(base, "ntdll.so") || !strncmp(base, "wineserver", 10))
        return strdup(value);
    return value;
}
