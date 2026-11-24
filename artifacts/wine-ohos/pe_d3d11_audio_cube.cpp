#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// --- Constant Buffer for 3D Transform ---
struct CBData {
    float angle_x;
    float angle_y;
    float aspect;
    float pad;
};

// --- D3D11 & WASAPI App State ---
struct AppState {
    HWND hwnd;
    int width;
    int height;
    int running;
    int automation;
    int max_frames;
    unsigned int frame_count;
    
    // 3D Transform & Dynamics
    float angle_x;
    float angle_y;
    float vel_x;
    float vel_y;
    int mouse_down;
    POINT last_mouse;
    int sound_chime_trigger;
    
    // D3D11 objects
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain *swap_chain;
    ID3D11RenderTargetView *rtv;
    ID3D11RasterizerState *raster_state;
    ID3D11Buffer *cb;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    
    // WASAPI objects
    IMMDeviceEnumerator *enumerator;
    IMMDevice *audio_device;
    IAudioClient *audio_client;
    IAudioRenderClient *render_client;
    UINT32 audio_buffer_frames;
    WAVEFORMATEX *audio_format;
    uint64_t audio_frames_played;
    double audio_phase;
    int chord_step;
};

static AppState g_app;

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE || wParam == 'Q') {
            printf("PE_M3_CUBE: Key ESC/Q pressed - Exiting\n");
            g_app.running = 0;
            PostQuitMessage(0);
        } else if (wParam == VK_LEFT || wParam == 'A') {
            g_app.vel_y -= 0.05f;
            printf("PE_M3_CUBE: Input LEFT -> vel_y=%.3f\n", g_app.vel_y);
        } else if (wParam == VK_RIGHT || wParam == 'D') {
            g_app.vel_y += 0.05f;
            printf("PE_M3_CUBE: Input RIGHT -> vel_y=%.3f\n", g_app.vel_y);
        } else if (wParam == VK_UP || wParam == 'W') {
            g_app.vel_x -= 0.05f;
            printf("PE_M3_CUBE: Input UP -> vel_x=%.3f\n", g_app.vel_x);
        } else if (wParam == VK_DOWN || wParam == 'S') {
            g_app.vel_x += 0.05f;
            printf("PE_M3_CUBE: Input DOWN -> vel_x=%.3f\n", g_app.vel_x);
        } else if (wParam == VK_SPACE) {
            g_app.sound_chime_trigger = 24; // 24-frame chime burst
            g_app.chord_step = (g_app.chord_step + 1) % 4;
            printf("PE_M3_CUBE: Input SPACE -> Triggered audio chime & chord step %d\n", g_app.chord_step);
        }
        return 0;
        
    case WM_LBUTTONDOWN:
        g_app.mouse_down = 1;
        g_app.last_mouse.x = LOWORD(lParam);
        g_app.last_mouse.y = HIWORD(lParam);
        g_app.sound_chime_trigger = 16;
        printf("PE_M3_CUBE: Mouse Click at (%ld, %ld)\n", g_app.last_mouse.x, g_app.last_mouse.y);
        return 0;
        
    case WM_LBUTTONUP:
        g_app.mouse_down = 0;
        return 0;
        
    case WM_MOUSEMOVE:
        if (g_app.mouse_down) {
            int mx = LOWORD(lParam);
            int my = HIWORD(lParam);
            int dx = mx - g_app.last_mouse.x;
            int dy = my - g_app.last_mouse.y;
            g_app.angle_y += (float)dx * 0.01f;
            g_app.angle_x += (float)dy * 0.01f;
            g_app.last_mouse.x = mx;
            g_app.last_mouse.y = my;
        }
        return 0;
        
    case WM_DESTROY:
        g_app.running = 0;
        PostQuitMessage(0);
        return 0;
        
    default:
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }
}

// --- Shader Compilation ---
static HRESULT compile_shaders() {
    static const char shader_src[] = 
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

    HMODULE d3dcompiler = LoadLibraryA("d3dcompiler_47.dll");
    if (!d3dcompiler) {
        d3dcompiler = LoadLibraryA("d3dcompiler_43.dll");
    }
    if (!d3dcompiler) {
        printf("PE_M3_CUBE: ERROR: LoadLibraryA d3dcompiler failed\n");
        return E_FAIL;
    }
    pD3DCompile compile_fn = (pD3DCompile)GetProcAddress(d3dcompiler, "D3DCompile");
    if (!compile_fn) {
        printf("PE_M3_CUBE: ERROR: GetProcAddress D3DCompile failed\n");
        return E_FAIL;
    }

    ID3DBlob *vs_blob = nullptr, *ps_blob = nullptr, *err_blob = nullptr;
    HRESULT hr = compile_fn(shader_src, strlen(shader_src), "cube_shader", nullptr, nullptr,
                            "VSMain", "vs_4_0", 0, 0, &vs_blob, &err_blob);
    if (FAILED(hr)) {
        if (err_blob) {
            printf("PE_M3_CUBE: VS compile error: %s\n", (char *)err_blob->GetBufferPointer());
            err_blob->Release();
        }
        return hr;
    }

    hr = compile_fn(shader_src, strlen(shader_src), "cube_shader", nullptr, nullptr,
                    "PSMain", "ps_4_0", 0, 0, &ps_blob, &err_blob);
    if (FAILED(hr)) {
        if (err_blob) {
            printf("PE_M3_CUBE: PS compile error: %s\n", (char *)err_blob->GetBufferPointer());
            err_blob->Release();
        }
        vs_blob->Release();
        return hr;
    }

    hr = g_app.device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &g_app.vs);
    if (FAILED(hr)) return hr;

    hr = g_app.device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &g_app.ps);
    vs_blob->Release();
    ps_blob->Release();
    return hr;
}

// --- D3D11 Initialization ---
static HRESULT init_d3d11(HWND hwnd, int width, int height) {
    printf("PE_M3_CUBE: Initializing D3D11 (DXVK on Maleoon 916)...\n");
    fflush(stdout);

    HMODULE hD3D11 = LoadLibraryA("d3d11.dll");
    if (!hD3D11) {
        printf("PE_M3_CUBE: ERROR: Failed to load d3d11.dll, err=%lu\n", GetLastError());
        return E_FAIL;
    }
    PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN pfnCreateDeviceAndSwapChain =
        (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain");
    if (!pfnCreateDeviceAndSwapChain) {
        printf("PE_M3_CUBE: ERROR: GetProcAddress D3D11CreateDeviceAndSwapChain failed\n");
        return E_FAIL;
    }

    RECT rcClient = {};
    GetClientRect(hwnd, &rcClient);
    int clientW = rcClient.right - rcClient.left;
    int clientH = rcClient.bottom - rcClient.top;
    if (clientW <= 0) clientW = width;
    if (clientH <= 0) clientH = height;
    g_app.width = clientW;
    g_app.height = clientH;
    printf("PE_M3_CUBE: Client Rect: %dx%d\n", clientW, clientH);

    DXGI_SWAP_CHAIN_DESC scd = {};
    scd.BufferCount = 1;
    scd.BufferDesc.Width = (UINT)clientW;
    scd.BufferDesc.Height = (UINT)clientH;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.SampleDesc.Quality = 0;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL feature_levels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL feature_level;

    HRESULT hr = pfnCreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        feature_levels, ARRAY_SIZE(feature_levels),
        D3D11_SDK_VERSION, &scd, &g_app.swap_chain,
        &g_app.device, &feature_level, &g_app.context
    );
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: ERROR: D3D11CreateDeviceAndSwapChain failed (0x%08lx)\n", hr);
        return hr;
    }
    printf("PE_M3_CUBE: D3D11 device and swap chain created (Feature Level 0x%04x)\n", feature_level);

    // Create RenderTargetView
    ID3D11Texture2D *back_buffer = nullptr;
    hr = g_app.swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&back_buffer);
    if (FAILED(hr)) return hr;

    D3D11_TEXTURE2D_DESC bbDesc = {};
    back_buffer->GetDesc(&bbDesc);
    g_app.width = bbDesc.Width;
    g_app.height = bbDesc.Height;

    hr = g_app.device->CreateRenderTargetView(back_buffer, nullptr, &g_app.rtv);
    back_buffer->Release();
    if (FAILED(hr)) return hr;

    // Rasterizer State
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    hr = g_app.device->CreateRasterizerState(&rd, &g_app.raster_state);
    if (FAILED(hr)) return hr;

    // Compile Shaders
    hr = compile_shaders();
    if (FAILED(hr)) return hr;

    // Constant Buffer for 3D rotation angles & projection aspect
    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = sizeof(CBData);
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = g_app.device->CreateBuffer(&cbd, nullptr, &g_app.cb);
    if (FAILED(hr)) return hr;

    printf("PE_M3_CUBE: D3D11 pipeline resources successfully initialized!\n");
    return S_OK;
}

// --- WASAPI Audio Initialization ---
static HRESULT init_wasapi() {
    printf("PE_M3_CUBE: Initializing WASAPI Audio Pipeline...\n");
    fflush(stdout);

    HRESULT hr = CoInitialize(nullptr);
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: CoInitialize failed (0x%08lx)\n", hr);
        return hr;
    }

    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                          __uuidof(IMMDeviceEnumerator), (void **)&g_app.enumerator);
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: CoCreateInstance MMDeviceEnumerator failed (0x%08lx)\n", hr);
        return hr;
    }

    hr = g_app.enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &g_app.audio_device);
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: GetDefaultAudioEndpoint failed (0x%08lx)\n", hr);
        return hr;
    }

    hr = g_app.audio_device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr, (void **)&g_app.audio_client);
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: Activate IAudioClient failed (0x%08lx)\n", hr);
        return hr;
    }

    hr = g_app.audio_client->GetMixFormat(&g_app.audio_format);
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: GetMixFormat failed (0x%08lx)\n", hr);
        return hr;
    }
    printf("PE_M3_CUBE: Audio Mix Format: %lu Hz, %u channels, %u bits (tag 0x%x)\n",
           g_app.audio_format->nSamplesPerSec, g_app.audio_format->nChannels,
           g_app.audio_format->wBitsPerSample, g_app.audio_format->wFormatTag);

    // Initialize with 1 second shared buffer
    REFERENCE_TIME duration = 10000000;
    hr = g_app.audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, duration, 0, g_app.audio_format, nullptr);
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: AudioClient Initialize failed (0x%08lx)\n", hr);
        return hr;
    }

    hr = g_app.audio_client->GetBufferSize(&g_app.audio_buffer_frames);
    if (FAILED(hr)) return hr;
    printf("PE_M3_CUBE: Audio buffer size: %u frames\n", g_app.audio_buffer_frames);

    hr = g_app.audio_client->GetService(__uuidof(IAudioRenderClient), (void **)&g_app.render_client);
    if (FAILED(hr)) return hr;

    // Initial buffer priming (fill with initial pleasant chord)
    BYTE *pdata = nullptr;
    hr = g_app.render_client->GetBuffer(g_app.audio_buffer_frames, &pdata);
    if (SUCCEEDED(hr) && pdata) {
        float *flt = (float *)pdata;
        float sample_rate = (float)g_app.audio_format->nSamplesPerSec;
        for (UINT32 i = 0; i < g_app.audio_buffer_frames; ++i) {
            float t = (float)i / sample_rate;
            float s = 0.15f * sinf(2.0f * (float)M_PI * 440.0f * t);
            flt[i * 2 + 0] = s;
            flt[i * 2 + 1] = s;
        }
        g_app.render_client->ReleaseBuffer(g_app.audio_buffer_frames, 0);
        g_app.audio_frames_played = g_app.audio_buffer_frames;
    }

    hr = g_app.audio_client->Start();
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: AudioClient Start failed (0x%08lx)\n", hr);
        return hr;
    }

    printf("PE_M3_CUBE: WASAPI audio engine active and streaming!\n");
    return S_OK;
}

// --- Audio Streaming Tick ---
static void audio_stream_tick() {
    if (!g_app.audio_client || !g_app.render_client) return;

    UINT32 padding = 0;
    HRESULT hr = g_app.audio_client->GetCurrentPadding(&padding);
    if (FAILED(hr)) return;

    if (padding >= g_app.audio_buffer_frames) return;
    UINT32 frames_to_write = g_app.audio_buffer_frames - padding;
    if (frames_to_write < 480) return; // Wait for at least 10ms worth of frames

    BYTE *pdata = nullptr;
    hr = g_app.render_client->GetBuffer(frames_to_write, &pdata);
    if (FAILED(hr) || !pdata) return;

    static const float chord_table[4][3] = {
        {261.63f, 329.63f, 392.00f}, // C Maj
        {392.00f, 493.88f, 587.33f}, // G Maj
        {220.00f, 261.63f, 329.63f}, // A Min
        {349.23f, 440.00f, 523.25f}  // F Maj
    };
    int chord = g_app.chord_step % 4;
    float f1 = chord_table[chord][0];
    float f2 = chord_table[chord][1];
    float f3 = chord_table[chord][2];
    
    // Pitch mod from cube rotation
    float pitch_mod = 1.0f + 0.1f * sinf(g_app.angle_y);
    f1 *= pitch_mod;
    f2 *= pitch_mod;
    f3 *= pitch_mod;

    float sample_rate = (float)g_app.audio_format->nSamplesPerSec;
    float *flt = (float *)pdata;

    for (UINT32 i = 0; i < frames_to_write; ++i) {
        double t = (double)(g_app.audio_frames_played + i) / (double)sample_rate;
        // Triad harmony
        float val = 0.08f * sinf((float)(2.0 * M_PI * f1 * t)) +
                    0.06f * sinf((float)(2.0 * M_PI * f2 * t)) +
                    0.05f * sinf((float)(2.0 * M_PI * f3 * t));

        // Interactive chime sparkle if triggered
        if (g_app.sound_chime_trigger > 0) {
            float chime_f = 880.0f * (1.0f + (float)(g_app.sound_chime_trigger % 8) * 0.25f);
            val += 0.12f * sinf((float)(2.0 * M_PI * chime_f * t));
        }

        flt[i * 2 + 0] = val; // Left
        flt[i * 2 + 1] = val; // Right
    }

    if (g_app.sound_chime_trigger > 0) {
        g_app.sound_chime_trigger--;
    }

    g_app.render_client->ReleaseBuffer(frames_to_write, 0);
    g_app.audio_frames_played += frames_to_write;
}

// --- Render 3D Frame ---
static void render_frame() {
    // 1. Update constant buffer with dynamic rotation angles
    CBData cbData;
    cbData.angle_x = g_app.angle_x;
    cbData.angle_y = g_app.angle_y;
    cbData.aspect = (float)g_app.width / (float)g_app.height;
    cbData.pad = 0.0f;
    g_app.context->UpdateSubresource(g_app.cb, 0, nullptr, &cbData, 0, 0);

    // 2. Set viewport & rasterizer state
    D3D11_VIEWPORT vp = {0.0f, 0.0f, (float)g_app.width, (float)g_app.height, 0.0f, 1.0f};
    g_app.context->RSSetViewports(1, &vp);
    g_app.context->RSSetState(g_app.raster_state);

    // 3. Clear render target
    float clear_col[4] = {0.07f, 0.09f, 0.14f, 1.0f};
    g_app.context->ClearRenderTargetView(g_app.rtv, clear_col);
    g_app.context->OMSetRenderTargets(1, &g_app.rtv, nullptr);

    // 4. Draw indexed cube (36 vertices = 12 triangles) via SV_VertexID
    g_app.context->IASetInputLayout(nullptr);
    g_app.context->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    g_app.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    g_app.context->VSSetShader(g_app.vs, nullptr, 0);
    g_app.context->VSSetConstantBuffers(0, 1, &g_app.cb);
    g_app.context->PSSetShader(g_app.ps, nullptr, 0);

    g_app.context->Draw(36, 0);

    // 5. Present to Wayland swapchain
    g_app.swap_chain->Present(1, 0);
}

// --- Cleanup ---
static void cleanup() {
    printf("PE_M3_CUBE: Stopping audio client and releasing audio resources...\n");
    fflush(stdout);
    if (g_app.audio_client) {
        g_app.audio_client->Stop();
    }
    if (g_app.render_client) g_app.render_client->Release();
    if (g_app.audio_client) g_app.audio_client->Release();
    if (g_app.audio_device) g_app.audio_device->Release();
    if (g_app.enumerator) g_app.enumerator->Release();
    printf("PE_M3_CUBE: Audio resources cleaned up successfully.\n");
    fflush(stdout);
}

int main(int argc, char **argv) {
    printf("PE_M3_CUBE: ====================================================\n");
    printf("PE_M3_CUBE: HarmonyDeck M3 Stage 4: Integrated 3D Audio Cube Demo\n");
    printf("PE_M3_CUBE: ====================================================\n");

    memset(&g_app, 0, sizeof(g_app));
    g_app.width = 640;
    g_app.height = 480;
    g_app.running = 1;
    g_app.angle_x = 0.5f;
    g_app.angle_y = 0.6f;
    g_app.vel_x = 0.015f;
    g_app.vel_y = 0.025f;
    g_app.max_frames = 20;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--automation")) {
            g_app.automation = 1;
        } else if (!strcmp(argv[i], "--frames") && i + 1 < argc) {
            g_app.max_frames = atoi(argv[++i]);
        }
    }
    printf("PE_M3_CUBE: Running mode: %s, max_frames: %d\n",
           g_app.automation ? "AUTOMATION" : "INTERACTIVE", g_app.max_frames);
    fflush(stdout);

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(WNDCLASSEXA);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursorA(nullptr, (const char *)32512);
    wc.lpszClassName = "HD3DAudioCubeWindow";
    if (!RegisterClassExA(&wc)) {
        printf("PE_M3_CUBE: ERROR: RegisterClassExA failed (%lu)\n", GetLastError());
        return 1;
    }

    g_app.hwnd = CreateWindowExA(
        0, "HD3DAudioCubeWindow", "HarmonyDeck 3D Audio Cube Demo",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100, g_app.width, g_app.height,
        nullptr, nullptr, GetModuleHandleA(nullptr), nullptr
    );
    if (!g_app.hwnd) {
        printf("PE_M3_CUBE: ERROR: CreateWindowExA failed (%lu)\n", GetLastError());
        return 2;
    }
    UpdateWindow(g_app.hwnd);

    // Initial message dispatch for Wayland surface negotiation
    MSG initMsg = {};
    for (int i = 0; i < 15; i++) {
        while (PeekMessageA(&initMsg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&initMsg);
            DispatchMessageA(&initMsg);
        }
        Sleep(10);
    }

    // Initialize D3D11 graphics
    HRESULT hr = init_d3d11(g_app.hwnd, g_app.width, g_app.height);
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: D3D11 initialization failed (0x%08lx)\n", hr);
        return 3;
    }

    // Initialize WASAPI audio
    hr = init_wasapi();
    if (FAILED(hr)) {
        printf("PE_M3_CUBE: WASAPI initialization failed (0x%08lx)\n", hr);
        return 4;
    }

    printf("PE_M3_CUBE: Entering main render & message pump loop...\n");
    fflush(stdout);

    LARGE_INTEGER freq, t_start;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t_start);

    MSG msg;
    while (g_app.running) {
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                g_app.running = 0;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!g_app.running) break;

        // Simulated user inputs during automation run
        if (g_app.automation) {
            if (g_app.frame_count == 5) {
                printf("PE_M3_CUBE: [AUTO-INPUT] Simulating KEY_RIGHT (spin right)\n");
                SendMessageA(g_app.hwnd, WM_KEYDOWN, VK_RIGHT, 0);
            } else if (g_app.frame_count == 10) {
                printf("PE_M3_CUBE: [AUTO-INPUT] Simulating KEY_UP (spin up)\n");
                SendMessageA(g_app.hwnd, WM_KEYDOWN, VK_UP, 0);
            } else if (g_app.frame_count == 15) {
                printf("PE_M3_CUBE: [AUTO-INPUT] Simulating KEY_SPACE (chime & chord progression)\n");
                SendMessageA(g_app.hwnd, WM_KEYDOWN, VK_SPACE, 0);
            } else if (g_app.frame_count == 18) {
                printf("PE_M3_CUBE: [AUTO-INPUT] Simulating MOUSE_CLICK at (320, 240)\n");
                SendMessageA(g_app.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(320, 240));
            }
        }

        // Update cube physics & angles
        g_app.angle_x += g_app.vel_x;
        g_app.angle_y += g_app.vel_y;
        
        // Gentle damping on rotational velocity
        g_app.vel_x *= 0.995f;
        g_app.vel_y *= 0.995f;

        // Render 3D Frame
        render_frame();
        g_app.frame_count++;

        // Stream audio tick
        audio_stream_tick();

        // Status log every 20 frames
        if (g_app.frame_count % 20 == 0 || g_app.frame_count == 1) {
            LARGE_INTEGER t_now;
            QueryPerformanceCounter(&t_now);
            double elapsed = (double)(t_now.QuadPart - t_start.QuadPart) / (double)freq.QuadPart;
            double fps = (elapsed > 0.0) ? (double)g_app.frame_count / elapsed : 0.0;
            printf("PE_M3_CUBE: Frame %3u | FPS: %5.1f | Angle: (%.2f, %.2f) | Audio Frames: %llu\n",
                   g_app.frame_count, fps, g_app.angle_x, g_app.angle_y,
                   (unsigned long long)g_app.audio_frames_played);
            fflush(stdout);
        }

        if (g_app.max_frames > 0 && (int)g_app.frame_count >= g_app.max_frames) {
            printf("PE_M3_CUBE: Reached max frame target (%u). Finishing successfully.\n", g_app.max_frames);
            break;
        }

        // 16ms frame pacing (~60 FPS target)
        Sleep(16);
    }

    cleanup();
    printf("PE_M3_CUBE: Verification COMPLETE! All subsystems OK. Terminating with code 42.\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 42);
    return 42;
}
