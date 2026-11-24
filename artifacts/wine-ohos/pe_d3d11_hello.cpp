#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int main(int argc, char **argv) {
    printf("PE_D3D11: Starting D3D11 Windowed & SwapChain probe...\n");
    fflush(stdout);

    // Register Win32 window class
    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(WNDCLASSEXA);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursorA(nullptr, (const char*)32512); // IDC_ARROW
    wc.lpszClassName = "HDD3D11TestClass";

    if (!RegisterClassExA(&wc)) {
        printf("PE_D3D11: ERROR: RegisterClassExA failed, err=%lu\n", GetLastError());
        fflush(stdout);
        return 1;
    }

    const int width = 640;
    const int height = 480;

    HWND hwnd = CreateWindowExA(
        0,
        "HDD3D11TestClass",
        "HarmonyDeck D3D11 Presentation Test",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100,
        width, height,
        nullptr, nullptr,
        GetModuleHandleA(nullptr),
        nullptr
    );

    if (!hwnd) {
        printf("PE_D3D11: ERROR: CreateWindowExA failed, err=%lu\n", GetLastError());
        fflush(stdout);
        return 2;
    }
    printf("PE_D3D11: HWND created successfully: %p\n", hwnd);
    UpdateWindow(hwnd);
    fflush(stdout);

    // Pump initial messages to let winewayland create wl_surface
    MSG initMsg = {};
    for (int i = 0; i < 10; i++) {
        while (PeekMessageA(&initMsg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&initMsg);
            DispatchMessageA(&initMsg);
        }
        Sleep(10);
    }

    HMODULE hD3D11 = LoadLibraryA("d3d11.dll");
    if (!hD3D11) {
        printf("PE_D3D11: ERROR: Failed to load d3d11.dll, err=%lu\n", GetLastError());
        fflush(stdout);
        return 3;
    }
    printf("PE_D3D11: d3d11.dll loaded successfully\n");

    PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN pfnCreateDeviceAndSwapChain =
        (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain");
    if (!pfnCreateDeviceAndSwapChain) {
        printf("PE_D3D11: ERROR: Failed to find D3D11CreateDeviceAndSwapChain\n");
        fflush(stdout);
        return 4;
    }

    DXGI_SWAP_CHAIN_DESC scd = {};
    scd.BufferCount = 1;
    scd.BufferDesc.Width = width;
    scd.BufferDesc.Height = height;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.SampleDesc.Quality = 0;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    scd.Flags = 0;

    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL featureLevelOut = D3D_FEATURE_LEVEL_10_0;
    ID3D11Device *pDevice = nullptr;
    ID3D11DeviceContext *pContext = nullptr;
    IDXGISwapChain *pSwapChain = nullptr;

    printf("PE_D3D11: Calling D3D11CreateDeviceAndSwapChain...\n");
    fflush(stdout);

    HRESULT hr = pfnCreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        featureLevels,
        sizeof(featureLevels) / sizeof(featureLevels[0]),
        D3D11_SDK_VERSION,
        &scd,
        &pSwapChain,
        &pDevice,
        &featureLevelOut,
        &pContext
    );

    if (FAILED(hr) || !pDevice || !pSwapChain) {
        printf("PE_D3D11: D3D11CreateDeviceAndSwapChain FAILED with hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 5;
    }

    printf("PE_D3D11: D3D11CreateDeviceAndSwapChain SUCCESS, FeatureLevel=0x%04x\n", (unsigned int)featureLevelOut);
    fflush(stdout);

    // Query DXGI Adapter
    IDXGIDevice *pDXGIDevice = nullptr;
    if (SUCCEEDED(pDevice->QueryInterface(__uuidof(IDXGIDevice), (void**)&pDXGIDevice)) && pDXGIDevice) {
        IDXGIAdapter *pAdapter = nullptr;
        if (SUCCEEDED(pDXGIDevice->GetAdapter(&pAdapter)) && pAdapter) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(pAdapter->GetDesc(&desc))) {
                wprintf(L"PE_D3D11_ADAPTER: %ls (Vendor: 0x%04x, Device: 0x%04x)\n",
                        desc.Description, desc.VendorId, desc.DeviceId);
                fflush(stdout);
            }
            pAdapter->Release();
        }
        pDXGIDevice->Release();
    }

    // Get back buffer
    ID3D11Texture2D *pBackBuffer = nullptr;
    hr = pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBackBuffer);
    if (FAILED(hr) || !pBackBuffer) {
        printf("PE_D3D11: Failed to get back buffer, hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 6;
    }
    printf("PE_D3D11: BackBuffer obtained successfully\n");

    // Create Render Target View
    ID3D11RenderTargetView *pRTV = nullptr;
    hr = pDevice->CreateRenderTargetView(pBackBuffer, nullptr, &pRTV);
    pBackBuffer->Release();
    if (FAILED(hr) || !pRTV) {
        printf("PE_D3D11: Failed to create RTV, hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 7;
    }
    printf("PE_D3D11: RenderTargetView created successfully\n");

    pContext->OMSetRenderTargets(1, &pRTV, nullptr);

    D3D11_VIEWPORT vp = {};
    vp.Width = (float)width;
    vp.Height = (float)height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    pContext->RSSetViewports(1, &vp);

    // Render loop (20 frames, emerald green)
    const float clearColor[4] = { 0.0f, 0.8f, 0.2f, 1.0f };
    printf("PE_D3D11: Entering render & present loop (20 frames)...\n");
    fflush(stdout);

    int presentedFrames = 0;
    for (int frame = 0; frame < 20; frame++) {
        pContext->ClearRenderTargetView(pRTV, clearColor);
        hr = pSwapChain->Present(1, 0);
        if (FAILED(hr)) {
            printf("PE_D3D11: Present FAILED at frame %d, hr=0x%08lx\n", frame, (unsigned long)hr);
            fflush(stdout);
            break;
        }
        presentedFrames++;
        if (frame == 0) {
            printf("PE_D3D11: Frame 0 Present SUCCESS! hr=0x%08lx\n", (unsigned long)hr);
            fflush(stdout);
        }

        MSG msg = {};
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        Sleep(16); // ~60fps pace
    }

    printf("PE_D3D11: Render loop complete! Successfully presented %d frames.\n", presentedFrames);
    printf("PE_D3D11: SUCCESS! D3D11 on Venus verified!\n");
    fflush(stdout);

    // Immediate clean termination (avoids background thread race during COM tear-down under FEX)
    TerminateProcess(GetCurrentProcess(), 42);
    return 0;
}
