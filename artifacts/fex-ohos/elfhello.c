#include <stdio.h>

int main(void) {
    return puts("FEX-GLIBC-OK: x86_64 dynamic ELF on HarmonyOS") == EOF ? 1 : 42;
}
