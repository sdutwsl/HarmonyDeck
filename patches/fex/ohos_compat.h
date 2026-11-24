// HarmonyDeck: force-included compat shims for building FEX against OHOS musl.
// OHOS's musl <signal.h>/<sys/mman.h>/<sys/utsname.h> omit a few kernel
// constants that glibc exposes. Values match the Linux UAPI headers.
#pragma once
#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif
#ifndef UNAME26
#define UNAME26 0x0020000
#endif
#ifndef SIGEV_THREAD_ID
#define SIGEV_THREAD_ID 4
#endif
