typedef void *HWND;
typedef void *HDC;
typedef void *HBRUSH;
typedef void *HINSTANCE;
typedef void *HMENU;
typedef void *HANDLE;
typedef unsigned int UINT;
typedef unsigned int DWORD;
typedef unsigned long long WPARAM;
typedef long long LPARAM;
typedef long long LRESULT;
typedef struct { int left, top, right, bottom; } RECT;
typedef struct { HDC hdc; int fErase; RECT rcPaint; int fRestore; int fIncUpdate; char rgbReserved[32]; } PAINTSTRUCT;
typedef struct { HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam; unsigned int time; struct { int x, y; } pt; } MSG;
typedef struct {
    UINT style;
    LRESULT (*lpfnWndProc)(HWND, UINT, WPARAM, LPARAM);
    int cbClsExtra, cbWndExtra;
    HINSTANCE hInstance;
    void *hIcon, *hCursor;
    HBRUSH hbrBackground;
    const char *lpszMenuName, *lpszClassName;
} WNDCLASSA;

__declspec(dllimport) unsigned short RegisterClassA(const WNDCLASSA *);
__declspec(dllimport) int DestroyWindow(HWND);
__declspec(dllimport) HWND CreateWindowExA(unsigned int, const char *, const char *, unsigned int, int, int, int, int, HWND, HMENU, HINSTANCE, void *);
__declspec(dllimport) LRESULT DefWindowProcA(HWND, UINT, WPARAM, LPARAM);
__declspec(dllimport) void PostQuitMessage(int);
__declspec(dllimport) HDC BeginPaint(HWND, PAINTSTRUCT *);
__declspec(dllimport) int EndPaint(HWND, const PAINTSTRUCT *);
__declspec(dllimport) int FillRect(HDC, const RECT *, HBRUSH);
__declspec(dllimport) int UpdateWindow(HWND);
__declspec(dllimport) int PeekMessageA(MSG *, HWND, UINT, UINT, UINT);
__declspec(dllimport) int TranslateMessage(const MSG *);
__declspec(dllimport) LRESULT DispatchMessageA(const MSG *);
__declspec(dllimport) HBRUSH CreateSolidBrush(unsigned int);
__declspec(dllimport) int DeleteObject(void *);
__declspec(dllimport) int SetBkMode(HDC, int);
__declspec(dllimport) unsigned int SetTextColor(HDC, unsigned int);
__declspec(dllimport) int TextOutA(HDC, int, int, const char *, int);
__declspec(dllimport) void Sleep(unsigned int);
__declspec(dllimport) __declspec(noreturn) void ExitProcess(unsigned int);
__declspec(dllimport) void *GetCurrentProcess(void);
__declspec(dllimport) int TerminateProcess(void *, unsigned int);

__declspec(dllimport) HANDLE GetStdHandle(DWORD);
__declspec(dllimport) int WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);

#define WM_DESTROY 0x0002
#define WM_PAINT 0x000F
#define WS_VISIBLE 0x10000000
#define WS_OVERLAPPEDWINDOW 0x00CF0000
#define PM_REMOVE 0x0001
#define RGB(r,g,b) ((unsigned int)(((unsigned char)(r)|((unsigned short)((unsigned char)(g))<<8))|(((unsigned int)(unsigned char)(b))<<16)))

static void log_str(const char *s) {
    HANDLE h = GetStdHandle((DWORD)-11);
    DWORD written = 0;
    DWORD len = 0;
    while (s[len]) len++;
    WriteFile(h, s, len, &written, 0);
}

static LRESULT MyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY) {
        log_str("PE_GUI: WM_DESTROY\n");
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_PAINT) {
        log_str("PE_GUI: WM_PAINT\n");
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc = { 0, 0, 400, 300 };
        HBRUSH brush = CreateSolidBrush(RGB(30, 144, 255));
        FillRect(hdc, &rc, brush);
        DeleteObject(brush);
        SetBkMode(hdc, 1);
        SetTextColor(hdc, RGB(255, 255, 255));
        TextOutA(hdc, 20, 20, "FEX-WINE-GUI-OK: Windows GUI on HarmonyOS!", 42);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

void start(void) {
    log_str("PE_GUI: Starting\n");
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = MyWndProc;
    wc.lpszClassName = "HDGUI";
    wc.hbrBackground = (HBRUSH)6; // COLOR_WINDOW + 1
    RegisterClassA(&wc);

    log_str("PE_GUI: Creating Window\n");
    HWND hwnd = CreateWindowExA(0, "HDGUI", "HarmonyDeck GUI Window",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                50, 50, 400, 300, 0, 0, 0, 0);
    if (!hwnd) {
        log_str("PE_GUI: CreateWindowExA failed\n");
        ExitProcess(10);
    }

    log_str("PE_GUI: UpdateWindow\n");
    UpdateWindow(hwnd);

    MSG msg;
    for (int i = 0; i < 80; i++) {
        while (PeekMessageA(&msg, 0, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        Sleep(50);
    }
    log_str("PE_GUI: Calling DestroyWindow\n");
    DestroyWindow(hwnd);
    while (PeekMessageA(&msg, 0, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    log_str("PE_GUI: Exiting with 42\n");
    TerminateProcess(GetCurrentProcess(), 42);
}
