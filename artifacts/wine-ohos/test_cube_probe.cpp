#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <math.h>

struct CBData {
    float angle_x;
    float angle_y;
    float aspect;
    float pad;
};

static const char g_shaderSource[] = 
    "cbuffer CBuf : register(b0) {\n"
    "    float angle_x;\n"
    "    float angle_y;\n"
    "    float aspect;\n"
    "    float pad;\n"
    "};\n"
    "struct PS_INPUT {\n"
    "    float4 pos : SV_POSITION;\n"
    "    float4 col : COLOR0;\n"
    "};\n"
    "PS_INPUT VSMain(uint id : SV_VertexID) {\n"
    "    PS_INPUT output;\n"
    "    float3 cube_pos[8] = {\n"
    "        float3(-0.5f, -0.5f, -0.5f),\n"
    "        float3( 0.5f, -0.5f, -0.5f),\n"
    "        float3( 0.5f,  0.5f, -0.5f),\n"
    "        float3(-0.5f,  0.5f, -0.5f),\n"
    "        float3(-0.5f, -0.5f,  0.5f),\n"
    "        float3( 0.5f, -0.5f,  0.5f),\n"
    "        float3( 0.5f,  0.5f,  0.5f),\n"
    "        float3(-0.5f,  0.5f,  0.5f)\n"
    "    };\n"
    "    float4 face_col[6] = {\n"
    "        float4(0.95f, 0.25f, 0.25f, 1.0f),\n" // Front: Red
    "        float4(0.25f, 0.95f, 0.25f, 1.0f),\n" // Back: Green
    "        float4(0.25f, 0.45f, 0.95f, 1.0f),\n" // Bottom: Blue
    "        float4(0.95f, 0.95f, 0.25f, 1.0f),\n" // Top: Yellow
    "        float4(0.95f, 0.25f, 0.95f, 1.0f),\n" // Right: Magenta
    "        float4(0.25f, 0.95f, 0.95f, 1.0f)\n"  // Left: Cyan
    "    };\n"
    "    uint indices[36] = {\n"
    "        0, 1, 2,  0, 2, 3,\n" // Front
    "        5, 4, 7,  5, 7, 6,\n" // Back
    "        4, 5, 1,  4, 1, 0,\n" // Bottom
    "        3, 2, 6,  3, 6, 7,\n" // Top
    "        1, 5, 6,  1, 6, 2,\n" // Right
    "        4, 0, 3,  4, 3, 7\n"  // Left
    "    };\n"
    "    uint idx = indices[id % 36];\n"
    "    uint face = (id % 36) / 6;\n"
    "    float3 p = cube_pos[idx];\n"
    "    // Dynamic 3D rotation from CBuf\n"
    "    float cx = cos(angle_x); float sx = sin(angle_x);\n"
    "    float3 rx = float3(p.x, p.y * cx - p.z * sx, p.y * sx + p.z * cx);\n"
    "    float cy = cos(angle_y); float sy = sin(angle_y);\n"
    "    float3 r = float3(rx.x * cy + rx.z * sy, rx.y, -rx.x * sy + rx.z * cy);\n"
    "    // Perspective projection\n"
    "    float z_dist = r.z + 2.5f;\n"
    "    float safe_aspect = (aspect > 0.1f) ? aspect : 1.333f;\n"
    "    float x_ndc = (r.x * 1.732f / safe_aspect) / z_dist;\n"
    "    float y_ndc = (r.y * 1.732f) / z_dist;\n"
    "    output.pos = float4(x_ndc, y_ndc, 0.0f, 1.0f);\n"
    "    float shade = 0.85f + 0.15f * float(id % 3);\n"
    "    output.col = float4(face_col[face].rgb * shade, 1.0f);\n"
    "    return output;\n"
    "}\n"
    "float4 PSMain(PS_INPUT input) : SV_TARGET {\n"
    "    return input.col;\n"
    "}\n";

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int main(int argc, char **argv) {
    printf("PE_PROBE: Testing Dynamic Rotation via ConstantBuffer (no DSV)...\n");
    fflush(stdout);

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(WNDCLASSEXA);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "HDCubeDynamicClass";
    RegisterClassExA(&wc);

    const int width = 640;
    const int height = 480;
    HWND hwnd = CreateWindowExA(
        0, "HDCubeDynamicClass", "HarmonyDeck D3D11 Dynamic 3D Cube Probe",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100, width, height,
        nullptr, nullptr, GetModuleHandleA(nullptr), nullptr
    );
    UpdateWindow(hwnd);

    // Pump initial messages
    MSG msg = {};
    for (int i = 0; i < 10; i++) {
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        Sleep(10);
    }

    HMODULE hCompiler = LoadLibraryA("d3dcompiler_47.dll");
    pD3DCompile pfnCompile = (pD3DCompile)GetProcAddress(hCompiler, "D3DCompile");

    HMODULE hD3D11 = LoadLibraryA("d3d11.dll");
    PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN pfnCreateDeviceAndSwapChain =
        (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain");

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
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL featureLevels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL featureLevelOut;
    ID3D11Device *pDevice = nullptr;
    ID3D11DeviceContext *pContext = nullptr;
    IDXGISwapChain *pSwapChain = nullptr;

    HRESULT hr = pfnCreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        featureLevels, 2, D3D11_SDK_VERSION, &scd,
        &pSwapChain, &pDevice, &featureLevelOut, &pContext
    );
    if (FAILED(hr)) return 1;

    ID3D11Texture2D *pBackBuffer = nullptr;
    pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBackBuffer);
    D3D11_TEXTURE2D_DESC bbDesc = {};
    pBackBuffer->GetDesc(&bbDesc);

    ID3D11RenderTargetView *pRTV = nullptr;
    pDevice->CreateRenderTargetView(pBackBuffer, nullptr, &pRTV);
    pBackBuffer->Release();

    D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)bbDesc.Width, (float)bbDesc.Height, 0.0f, 1.0f };

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    ID3D11RasterizerState *pRasterState = nullptr;
    pDevice->CreateRasterizerState(&rd, &pRasterState);

    // Compile Shaders
    ID3DBlob *pVSBlob = nullptr, *pPSBlob = nullptr, *pErr = nullptr;
    pfnCompile(g_shaderSource, sizeof(g_shaderSource) - 1, "CubeVS", nullptr, nullptr, "VSMain", "vs_4_0", 0, 0, &pVSBlob, &pErr);
    pfnCompile(g_shaderSource, sizeof(g_shaderSource) - 1, "CubePS", nullptr, nullptr, "PSMain", "ps_4_0", 0, 0, &pPSBlob, &pErr);

    ID3D11VertexShader *pVS = nullptr;
    ID3D11PixelShader *pPS = nullptr;
    pDevice->CreateVertexShader(pVSBlob->GetBufferPointer(), pVSBlob->GetBufferSize(), nullptr, &pVS);
    pDevice->CreatePixelShader(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), nullptr, &pPS);

    // Constant Buffer for angles
    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = sizeof(CBData);
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ID3D11Buffer *pCB = nullptr;
    pDevice->CreateBuffer(&cbd, nullptr, &pCB);

    printf("PE_PROBE: Entering render loop (20 frames)...\n");
    fflush(stdout);

    const float bgClear[4] = { 0.07f, 0.09f, 0.14f, 1.0f };
    for (int frame = 0; frame < 20; frame++) {
        CBData cbData;
        cbData.angle_x = 0.5f + (float)frame * 0.04f;
        cbData.angle_y = 0.6f + (float)frame * 0.06f;
        cbData.aspect = (float)bbDesc.Width / (float)bbDesc.Height;
        cbData.pad = 0.0f;
        pContext->UpdateSubresource(pCB, 0, nullptr, &cbData, 0, 0);

        pContext->OMSetRenderTargets(1, &pRTV, nullptr);
        pContext->RSSetViewports(1, &vp);
        pContext->RSSetState(pRasterState);

        pContext->ClearRenderTargetView(pRTV, bgClear);

        pContext->IASetInputLayout(nullptr);
        pContext->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
        pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        pContext->VSSetShader(pVS, nullptr, 0);
        pContext->VSSetConstantBuffers(0, 1, &pCB);
        pContext->PSSetShader(pPS, nullptr, 0);

        pContext->Draw(36, 0);
        pSwapChain->Present(1, 0);
        Sleep(16);
    }

    printf("PE_PROBE: Dynamic render finished successfully. Exiting code 42.\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 42);
    return 42;
}
