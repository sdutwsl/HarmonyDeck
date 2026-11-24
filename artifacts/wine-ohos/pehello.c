__declspec(dllimport) void *GetStdHandle(unsigned int);
__declspec(dllimport) int WriteFile(void *, const void *, unsigned int, unsigned int *, void *);
__declspec(dllimport) __declspec(noreturn) void ExitProcess(unsigned int);

void start(void) {
    static const char message[] = "FEX-WINE-OK: Windows x86_64 on HarmonyOS\r\n";
    unsigned int written;
    if (!WriteFile(GetStdHandle((unsigned int)-11), message, sizeof(message) - 1, &written, 0))
        ExitProcess(1);
    ExitProcess(written == sizeof(message) - 1 ? 42 : 2);
}
