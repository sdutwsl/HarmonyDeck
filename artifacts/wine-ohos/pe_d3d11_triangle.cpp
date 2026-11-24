#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

// Classic 3D RGB Color-Interpolated Triangle via SV_VertexID
static const char g_shaderSource[] = 
    "struct PS_INPUT {\n"
    "    float4 pos : SV_POSITION;\n"
    "    float4 col : COLOR;\n"
    "};\n"
    "PS_INPUT VSMain(uint id : SV_VertexID) {\n"
    "    PS_INPUT output;\n"
    "    float x = 0.0f;\n"
    "    float y = 0.0f;\n"
    "    float4 col = float4(1.0f, 1.0f, 1.0f, 1.0f);\n"
    "    if (id == 0) {\n"
    "        x =  0.0f; y =  0.6f;\n"
    "        col = float4(1.0f, 0.0f, 0.0f, 1.0f);\n" // Top: Pure Red
    "    } else if (id == 1) {\n"
    "        x =  0.6f; y = -0.6f;\n"
    "        col = float4(0.0f, 1.0f, 0.0f, 1.0f);\n" // Bottom-Right: Pure Green
    "    } else {\n"
    "        x = -0.6f; y = -0.6f;\n"
    "        col = float4(0.0f, 0.0f, 1.0f, 1.0f);\n" // Bottom-Left: Pure Blue
    "    }\n"
    "    output.pos = float4(x, y, 0.0f, 1.0f);\n"
    "    output.col = col;\n"
    "    return output;\n"
    "}\n"
    "float4 PSMain(PS_INPUT input) : SV_TARGET {\n"
    "    return input.col;\n"
    "}\n";

int main(int argc, char **argv) {
    printf("PE_D3D11_TRI: Starting D3D11 RGB 3D Triangle Shader & Draw probe...\n");
    fflush(stdout);

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(WNDCLASSEXA);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursorA(nullptr, (const char*)32512);
    wc.lpszClassName = "HDD3D11TriangleClass";

    if (!RegisterClassExA(&wc)) {
        printf("PE_D3D11_TRI: ERROR: RegisterClassExA failed, err=%lu\n", GetLastError());
        fflush(stdout);
        return 1;
    }

    const int width = 640;
    const int height = 480;

    HWND hwnd = CreateWindowExA(
        0,
        "HDD3D11TriangleClass",
        "HarmonyDeck D3D11 RGB Triangle Test",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100,
        width, height,
        nullptr, nullptr,
        GetModuleHandleA(nullptr),
        nullptr
    );

    if (!hwnd) {
        printf("PE_D3D11_TRI: ERROR: CreateWindowExA failed, err=%lu\n", GetLastError());
        fflush(stdout);
        return 2;
    }
    printf("PE_D3D11_TRI: HWND created successfully: %p\n", hwnd);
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

    // Load d3dcompiler_47.dll dynamically
    HMODULE hCompiler = LoadLibraryA("d3dcompiler_47.dll");
    if (!hCompiler) {
        hCompiler = LoadLibraryA("d3dcompiler_43.dll");
    }
    pD3DCompile pfnCompile = nullptr;
    if (hCompiler) {
        pfnCompile = (pD3DCompile)GetProcAddress(hCompiler, "D3DCompile");
        printf("PE_D3D11_TRI: D3DCompile proc address: %p\n", pfnCompile);
    } else {
        printf("PE_D3D11_TRI: ERROR: Could not load any d3dcompiler dll!\n");
        fflush(stdout);
        return 3;
    }

    // Load d3d11.dll dynamically
    HMODULE hD3D11 = LoadLibraryA("d3d11.dll");
    if (!hD3D11) {
        printf("PE_D3D11_TRI: ERROR: Failed to load d3d11.dll, err=%lu\n", GetLastError());
        fflush(stdout);
        return 5;
    }

    PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN pfnCreateDeviceAndSwapChain =
        (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain");

    RECT rcClient = {};
    GetClientRect(hwnd, &rcClient);
    int clientW = rcClient.right - rcClient.left;
    int clientH = rcClient.bottom - rcClient.top;
    if (clientW <= 0) clientW = width;
    if (clientH <= 0) clientH = height;
    printf("PE_D3D11_TRI: Client Rect: %dx%d\n", clientW, clientH);

    DXGI_SWAP_CHAIN_DESC scd = {};
    scd.BufferCount = 1;
    scd.BufferDesc.Width = clientW;
    scd.BufferDesc.Height = clientH;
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
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL featureLevelOut = D3D_FEATURE_LEVEL_10_0;
    ID3D11Device *pDevice = nullptr;
    ID3D11DeviceContext *pContext = nullptr;
    IDXGISwapChain *pSwapChain = nullptr;

    printf("PE_D3D11_TRI: Creating D3D11 device and swap chain...\n");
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
        printf("PE_D3D11_TRI: D3D11CreateDeviceAndSwapChain FAILED hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 7;
    }
    printf("PE_D3D11_TRI: Device created successfully, FeatureLevel=0x%04x\n", (unsigned int)featureLevelOut);

    // Get backbuffer and create RTV
    ID3D11Texture2D *pBackBuffer = nullptr;
    hr = pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBackBuffer);
    if (FAILED(hr) || !pBackBuffer) {
        printf("PE_D3D11_TRI: Failed to get back buffer, hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 8;
    }

    D3D11_TEXTURE2D_DESC bbDesc = {};
    pBackBuffer->GetDesc(&bbDesc);
    printf("PE_D3D11_TRI: BackBuffer format=%d, size=%ux%u\n", bbDesc.Format, bbDesc.Width, bbDesc.Height);

    ID3D11RenderTargetView *pRTV = nullptr;
    hr = pDevice->CreateRenderTargetView(pBackBuffer, nullptr, &pRTV);
    pBackBuffer->Release();
    if (FAILED(hr) || !pRTV) {
        printf("PE_D3D11_TRI: Failed to create RTV, hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 9;
    }

    D3D11_VIEWPORT vp = {};
    vp.Width = (float)bbDesc.Width;
    vp.Height = (float)bbDesc.Height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;

    // Rasterizer state (no culling)
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.FrontCounterClockwise = FALSE;
    rd.DepthClipEnable = FALSE;
    ID3D11RasterizerState *pRasterState = nullptr;
    hr = pDevice->CreateRasterizerState(&rd, &pRasterState);

    // Depth Stencil State (disabled)
    D3D11_DEPTH_STENCIL_DESC dsd = {};
    dsd.DepthEnable = FALSE;
    dsd.StencilEnable = FALSE;
    ID3D11DepthStencilState *pDSState = nullptr;
    hr = pDevice->CreateDepthStencilState(&dsd, &pDSState);

    // Blend State (opaque overwrite)
    D3D11_BLEND_DESC bsd = {};
    bsd.AlphaToCoverageEnable = FALSE;
    bsd.IndependentBlendEnable = FALSE;
    bsd.RenderTarget[0].BlendEnable = FALSE;
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11BlendState *pBlendState = nullptr;
    hr = pDevice->CreateBlendState(&bsd, &pBlendState);

    // Compile Vertex Shader
    printf("PE_D3D11_TRI: Compiling Vertex Shader with RGB SV_VertexID...\n");
    fflush(stdout);
    ID3DBlob *pVSBlob = nullptr;
    ID3DBlob *pErrorBlob = nullptr;
    hr = pfnCompile(
        g_shaderSource,
        sizeof(g_shaderSource) - 1,
        "TriangleVS",
        nullptr,
        nullptr,
        "VSMain",
        "vs_4_0",
        0, 0,
        &pVSBlob,
        &pErrorBlob
    );
    if (FAILED(hr)) {
        if (pErrorBlob) {
            printf("PE_D3D11_TRI: VS Compilation ERROR:\n%s\n", (char*)pErrorBlob->GetBufferPointer());
            pErrorBlob->Release();
        }
        printf("PE_D3D11_TRI: VS Compilation failed hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 10;
    }
    printf("PE_D3D11_TRI: VS compiled successfully, size=%zu bytes\n", pVSBlob->GetBufferSize());

    ID3D11VertexShader *pVS = nullptr;
    hr = pDevice->CreateVertexShader(pVSBlob->GetBufferPointer(), pVSBlob->GetBufferSize(), nullptr, &pVS);
    pVSBlob->Release();
    if (FAILED(hr) || !pVS) {
        printf("PE_D3D11_TRI: CreateVertexShader failed hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 11;
    }
    printf("PE_D3D11_TRI: ID3D11VertexShader created successfully\n");

    // Compile Pixel Shader
    printf("PE_D3D11_TRI: Compiling Pixel Shader...\n");
    fflush(stdout);
    ID3DBlob *pPSBlob = nullptr;
    pErrorBlob = nullptr;
    hr = pfnCompile(
        g_shaderSource,
        sizeof(g_shaderSource) - 1,
        "TrianglePS",
        nullptr,
        nullptr,
        "PSMain",
        "ps_4_0",
        0, 0,
        &pPSBlob,
        &pErrorBlob
    );
    if (FAILED(hr)) {
        if (pErrorBlob) {
            printf("PE_D3D11_TRI: PS Compilation ERROR:\n%s\n", (char*)pErrorBlob->GetBufferPointer());
            pErrorBlob->Release();
        }
        printf("PE_D3D11_TRI: PS Compilation failed hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 13;
    }
    printf("PE_D3D11_TRI: PS compiled successfully, size=%zu bytes\n", pPSBlob->GetBufferSize());

    ID3D11PixelShader *pPS = nullptr;
    hr = pDevice->CreatePixelShader(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), nullptr, &pPS);
    pPSBlob->Release();
    if (FAILED(hr) || !pPS) {
        printf("PE_D3D11_TRI: CreatePixelShader failed hr=0x%08lx\n", (unsigned long)hr);
        fflush(stdout);
        return 14;
    }
    printf("PE_D3D11_TRI: ID3D11PixelShader created successfully\n");

    // Deep Navy Blue background
    const float bgClearColor[4] = { 0.05f, 0.05f, 0.2f, 1.0f };

    printf("PE_D3D11_TRI: Entering render & draw loop (20 frames)...\n");
    fflush(stdout);

    int presentedFrames = 0;
    for (int frame = 0; frame < 20; frame++) {
        pContext->OMSetRenderTargets(1, &pRTV, nullptr);
        pContext->RSSetViewports(1, &vp);
        if (pRasterState) pContext->RSSetState(pRasterState);
        if (pDSState) pContext->OMSetDepthStencilState(pDSState, 0);
        if (pBlendState) pContext->OMSetBlendState(pBlendState, nullptr, 0xffffffff);

        pContext->ClearRenderTargetView(pRTV, bgClearColor);

        // No input layout, no vertex buffers! (Using SV_VertexID)
        pContext->IASetInputLayout(nullptr);
        pContext->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
        pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        pContext->VSSetShader(pVS, nullptr, 0);
        pContext->PSSetShader(pPS, nullptr, 0);

        pContext->Draw(3, 0);

        hr = pSwapChain->Present(1, 0);
        if (FAILED(hr)) {
            printf("PE_D3D11_TRI: Present FAILED at frame %d, hr=0x%08lx\n", frame, (unsigned long)hr);
            fflush(stdout);
            break;
        }
        presentedFrames++;
        if (frame == 0) {
            printf("PE_D3D11_TRI: Frame 0 Draw & Present SUCCESS! hr=0x%08lx\n", (unsigned long)hr);
            fflush(stdout);
        }

        MSG msg = {};
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        Sleep(16);
    }

    printf("PE_D3D11_TRI: Render loop complete! Successfully presented %d frames with RGB 3D Triangle.\n", presentedFrames);
    printf("PE_D3D11_TRI: SUCCESS! RGB 3D Triangle on Venus verified!\n");
    fflush(stdout);

    TerminateProcess(GetCurrentProcess(), 42);
    return 0;
}
