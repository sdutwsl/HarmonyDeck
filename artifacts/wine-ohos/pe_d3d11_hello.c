// pe_d3d11_hello.c - D3D11 Probe Executable under Wine+DXVK
typedef void *HANDLE;
typedef void *HMODULE;
typedef void *HWND;
typedef unsigned int DWORD;
typedef unsigned int UINT;
typedef long HRESULT;
typedef unsigned short WCHAR;
typedef unsigned long long size_t;

#define S_OK ((HRESULT)0L)
#define D3D_DRIVER_TYPE_HARDWARE 1
#define D3D11_SDK_VERSION 7

typedef struct {
    unsigned long Data1;
    unsigned short Data2;
    unsigned short Data3;
    unsigned char Data4[8];
} GUID;

// IID_IDXGIDevice: 54ec77fa-1377-44e6-8c32-88fd5f44c84c
static const GUID IID_IDXGIDevice = {
    0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}
};

typedef struct DXGI_ADAPTER_DESC {
    WCHAR Description[128];
    UINT VendorId;
    UINT DeviceId;
    UINT SubSysId;
    UINT Revision;
    size_t DedicatedVideoMemory;
    size_t DedicatedSystemMemory;
    size_t SharedSystemMemory;
    struct { unsigned int LowPart; long HighPart; } AdapterLuid;
} DXGI_ADAPTER_DESC;

typedef struct IUnknown IUnknown;
typedef struct IUnknownVtbl {
    HRESULT (*QueryInterface)(IUnknown*, const GUID*, void**);
    unsigned long (*AddRef)(IUnknown*);
    unsigned long (*Release)(IUnknown*);
} IUnknownVtbl;
struct IUnknown { IUnknownVtbl *lpVtbl; };

typedef struct IDXGIAdapter IDXGIAdapter;
typedef struct IDXGIAdapterVtbl {
    HRESULT (*QueryInterface)(IDXGIAdapter*, const GUID*, void**);
    unsigned long (*AddRef)(IDXGIAdapter*);
    unsigned long (*Release)(IDXGIAdapter*);
    void *SetPrivateData;
    void *SetPrivateDataInterface;
    void *GetPrivateData;
    void *GetParent;
    HRESULT (*EnumOutputs)(IDXGIAdapter*, UINT, void**);
    HRESULT (*GetDesc)(IDXGIAdapter*, DXGI_ADAPTER_DESC*);
} IDXGIAdapterVtbl;
struct IDXGIAdapter { IDXGIAdapterVtbl *lpVtbl; };

typedef struct IDXGIDevice IDXGIDevice;
typedef struct IDXGIDeviceVtbl {
    HRESULT (*QueryInterface)(IDXGIDevice*, const GUID*, void**);
    unsigned long (*AddRef)(IDXGIDevice*);
    unsigned long (*Release)(IDXGIDevice*);
    void *SetPrivateData;
    void *SetPrivateDataInterface;
    void *GetPrivateData;
    void *GetParent;
    HRESULT (*GetAdapter)(IDXGIDevice*, IDXGIAdapter**);
} IDXGIDeviceVtbl;
struct IDXGIDevice { IDXGIDeviceVtbl *lpVtbl; };

typedef HRESULT (__stdcall *PFN_D3D11CreateDevice)(
    void *pAdapter,
    int DriverType,
    HMODULE Software,
    UINT Flags,
    const int *pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    IUnknown **ppDevice,
    int *pFeatureLevel,
    IUnknown **ppImmediateContext
);

__declspec(dllimport) HANDLE GetStdHandle(DWORD);
__declspec(dllimport) int WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) HMODULE LoadLibraryA(const char *);
__declspec(dllimport) void *GetProcAddress(HMODULE, const char *);
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) __declspec(noreturn) void ExitProcess(UINT);

static void print_str(const char *s) {
    HANDLE h = GetStdHandle((DWORD)-11);
    DWORD written = 0;
    DWORD len = 0;
    while (s[len]) len++;
    WriteFile(h, s, len, &written, 0);
}

static void print_hex(unsigned int val) {
    char buf[16];
    buf[0] = '0'; buf[1] = 'x';
    const char hex[] = "0123456789abcdef";
    for (int i = 7; i >= 0; i--) {
        buf[2 + (7 - i)] = hex[(val >> (i * 4)) & 0xf];
    }
    buf[10] = '\0';
    print_str(buf);
}

static void print_wstr_as_ascii(const WCHAR *ws) {
    char buf[129];
    int i = 0;
    while (ws[i] && i < 128) {
        buf[i] = (char)ws[i];
        i++;
    }
    buf[i] = '\0';
    print_str(buf);
}

void start(void) {
    print_str("PE_D3D11: Starting D3D11 probe...\n");

    HMODULE hD3D11 = LoadLibraryA("d3d11.dll");
    if (!hD3D11) {
        print_str("PE_D3D11: ERROR: Failed to load d3d11.dll\n");
        ExitProcess(1);
    }
    print_str("PE_D3D11: d3d11.dll loaded successfully\n");

    PFN_D3D11CreateDevice pfnCreateDevice = (PFN_D3D11CreateDevice)GetProcAddress(hD3D11, "D3D11CreateDevice");
    if (!pfnCreateDevice) {
        print_str("PE_D3D11: ERROR: Failed to find D3D11CreateDevice\n");
        ExitProcess(2);
    }

    IUnknown *pDevice = 0;
    IUnknown *pContext = 0;
    int featureLevel = 0;
    print_str("PE_D3D11: Calling D3D11CreateDevice (HARDWARE)...\n");

    HRESULT hr = pfnCreateDevice(
        0, // default adapter
        D3D_DRIVER_TYPE_HARDWARE,
        0, // software
        0, // flags
        0, // feature levels
        0, // feature level count
        D3D11_SDK_VERSION,
        &pDevice,
        &featureLevel,
        &pContext
    );

    if (hr != S_OK || !pDevice) {
        print_str("PE_D3D11: D3D11CreateDevice FAILED with hr=");
        print_hex((unsigned int)hr);
        print_str("\n");
        ExitProcess(3);
    }

    print_str("PE_D3D11: D3D11CreateDevice SUCCESS, FeatureLevel=");
    print_hex((unsigned int)featureLevel);
    print_str("\n");

    // Query IDXGIDevice
    IDXGIDevice *pDXGIDevice = 0;
    hr = pDevice->lpVtbl->QueryInterface(pDevice, &IID_IDXGIDevice, (void**)&pDXGIDevice);
    if (hr == S_OK && pDXGIDevice) {
        IDXGIAdapter *pAdapter = 0;
        hr = pDXGIDevice->lpVtbl->GetAdapter(pDXGIDevice, &pAdapter);
        if (hr == S_OK && pAdapter) {
            DXGI_ADAPTER_DESC desc;
            hr = pAdapter->lpVtbl->GetDesc(pAdapter, &desc);
            if (hr == S_OK) {
                print_str("PE_D3D11_ADAPTER: ");
                print_wstr_as_ascii(desc.Description);
                print_str(" (Vendor: ");
                print_hex(desc.VendorId);
                print_str(", Device: ");
                print_hex(desc.DeviceId);
                print_str(")\n");
            }
            pAdapter->lpVtbl->Release(pAdapter);
        }
        pDXGIDevice->lpVtbl->Release(pDXGIDevice);
    }

    print_str("PE_D3D11: SUCCESS! D3D11 on Venus verified!\n");
    ExitProcess(0);
}
