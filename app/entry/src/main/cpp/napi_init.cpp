#include "napi/native_api.h"
#include <string>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <unistd.h>
#include <AbilityKit/native_child_process.h>
#include <hilog/log.h>
#include <native_window/external_window.h>
#include "hd_compositor.h"
#include "hd_audio.h"
#include "glibc_broker.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_NAPI"

extern "C" const char *hd_run_probes(const char *files_dir, const char *lib_dir);
extern "C" const char *hd_run_probes2(const char *files_dir, const char *lib_dir);
extern "C" const char *hd_run_m0(void);

static OHNativeWindow *g_nativeWindow = nullptr;

static std::string GetString(napi_env env, napi_value v) {
    size_t len = 0;
    napi_get_value_string_utf8(env, v, nullptr, 0, &len);
    std::string s(len, '\0');
    napi_get_value_string_utf8(env, v, &s[0], len + 1, &len);
    return s;
}

static napi_value RunProbes(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string files = GetString(env, args[0]);
    std::string libs = GetString(env, args[1]);
    int32_t which = 1;
    if (argc > 2) napi_get_value_int32(env, args[2], &which);
    const char *out = which == 3   ? hd_run_m0()
                      : which == 2 ? hd_run_probes2(files.c_str(), libs.c_str())
                                   : hd_run_probes(files.c_str(), libs.c_str());
    napi_value result;
    napi_create_string_utf8(env, out, NAPI_AUTO_LENGTH, &result);
    return result;
}

static std::string GetLaunchPath(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg = nullptr;
    napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
    std::string path = argc == 1 ? GetString(env, arg) : std::string();
    if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos) {
        napi_throw_type_error(env, nullptr, "Expected an absolute path");
        return {};
    }
    return path;
}

static napi_value RunGlibc(napi_env env, napi_callback_info info) {
    std::string specPath = GetLaunchPath(env, info);
    if (specPath.empty()) return nullptr;
    int32_t pid = -1;
    auto rc = hd_start_glibc(specPath, pid);
    napi_value result;
    napi_create_int32(env, rc == NCP_NO_ERROR ? pid : -static_cast<int32_t>(rc), &result);
    return result;
}

static napi_value StartVirgl(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    std::string sockPath = dir + "/hd-steam/tmp/vtest.sock";
    if (unlink(sockPath.c_str()) == 0) {
        OH_LOG_INFO(LOG_APP, "removed stale vtest socket %{public}s", sockPath.c_str());
    }
    int32_t pid = -1;
    auto rc = hd_start_virgl(dir, pid);
    napi_value result;
    napi_create_int32(env, rc == NCP_NO_ERROR ? pid : -static_cast<int32_t>(rc), &result);
    return result;
}

static napi_value VirglReady(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    std::string sockPath = dir + "/hd-steam/tmp/vtest.sock";
    struct stat st{};
    bool ready = lstat(sockPath.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
    napi_value result;
    napi_get_boolean(env, ready, &result);
    return result;
}

static napi_value StartAudio(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    std::string sockPath = dir + "/hd-steam/tmp/ohaudio.sock";
    napi_value result;
    napi_create_int32(env, hd_audio_start(sockPath.c_str()), &result);
    return result;
}

static napi_value StopAudio(napi_env env, napi_callback_info info) {
    (void)env; (void)info;
    hd_audio_stop();
    return nullptr;
}

static napi_value AudioReady(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    std::string sockPath = dir + "/hd-steam/tmp/ohaudio.sock";
    struct stat st{};
    bool ready = hd_audio_running() && lstat(sockPath.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
    napi_value result;
    napi_get_boolean(env, ready, &result);
    return result;
}

static napi_value StartExecBroker(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    napi_value result;
    napi_create_int32(env, hd_start_exec_broker(dir), &result);
    return result;
}

static napi_value StopExecBroker(napi_env env, napi_callback_info info) {
    (void)env; (void)info;
    hd_stop_exec_broker();
    return nullptr;
}

static napi_value GlibcRunning(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg = nullptr;
    napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
    int32_t pid = -1;
    if (arg) napi_get_value_int32(env, arg, &pid);
    napi_value result;
    napi_get_boolean(env, hd_glibc_running(pid), &result);
    return result;
}

static napi_value CaptureSteamPpm(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    napi_value result;
    napi_create_int32(env, hd_compositor_capture_ppm((dir + "/hd-steam/frame.ppm").c_str()), &result);
    return result;
}

static int ConnectSteamDisplay(const std::string &dir) {
    const auto path = dir + "/hd-steam/tmp/.X11-unix/X0";
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) return -ENAMETOOLONG;
    path.copy(addr.sun_path, path.size());
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -errno;
    const int rc = connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 ? 0 : -errno;
    close(fd);
    return rc;
}

static napi_value SteamDisplayReady(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    napi_value result;
    napi_get_boolean(env, ConnectSteamDisplay(dir) == 0, &result);
    return result;
}

static napi_value PrepareSteamDisplay(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    int rc = ConnectSteamDisplay(dir);
    if (rc == 0 || rc == -EAGAIN) {
        rc = -EADDRINUSE;
    } else if (rc == -ENOENT || rc == -ECONNREFUSED) {
        rc = 0;
        dir += "/hd-steam/tmp/";
        for (const char *name : {".X11-unix/X0", ".X0-lock", ".tX0-lock", "wm.ready"}) {
            if (unlink((dir + name).c_str()) == 0) {
                OH_LOG_INFO(LOG_APP, "removed stale Xwayland endpoint %{public}s", name);
            } else if (errno != ENOENT) {
                rc = -errno;
                break;
            }
        }
    }
    napi_value result;
    napi_create_int32(env, rc, &result);
    return result;
}

static bool WriteProbeSpec(const std::string &specPath, const std::string &dir) {
    const std::string program = dir + "/hd-ncp-glibc-probe";
    const std::string fields[] = {
        "HD_GLIBC_EXEC_V1", dir + "/ld-linux-aarch64.so.1", dir, "", dir, dir,
        program, "1", program, "LANG=C", "GLIBC_TUNABLES=glibc.pthread.rseq=0", "HOME=" + dir,
    };
    std::string data;
    for (const auto &field : fields) {
        data += field;
        data.push_back('\0');
    }

    std::string temp = specPath + ".XXXXXX";
    int fd = mkstemp(temp.data());
    if (fd < 0) return false;
    size_t written = 0;
    while (written < data.size()) {
        ssize_t count = write(fd, data.data() + written, data.size() - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        written += count;
    }
    int closed = close(fd);
    if (written == data.size() && closed == 0 && rename(temp.c_str(), specPath.c_str()) == 0)
        return true;
    int error = errno;
    unlink(temp.c_str());
    errno = error;
    return false;
}

static napi_value RunGlibcProbe(napi_env env, napi_callback_info info) {
    std::string dir = GetLaunchPath(env, info);
    if (dir.empty()) return nullptr;
    dir += "/hd-ncp";
    std::string specPath = dir + "/probe.spec";
    auto rc = NCP_ERR_INTERNAL;
    if (WriteProbeSpec(specPath, dir)) {
        int32_t pid = -1;
        rc = hd_start_glibc(specPath, pid);
    } else {
        OH_LOG_ERROR(LOG_APP, "Write probe launch spec errno=%{public}d path=%{public}s", errno, specPath.c_str());
    }
    napi_value result;
    napi_create_int32(env, rc, &result);
    return result;
}

static napi_value RunFexProbe(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 2) return nullptr;
    std::string filesDir = GetString(env, args[0]);
    std::string exePath = GetString(env, args[1]);
    int32_t pid = -1;
    auto rc = hd_start_proton_probe(filesDir, exePath, pid);
    napi_value result;
    napi_create_int32(env, rc == NCP_NO_ERROR ? pid : -static_cast<int32_t>(rc), &result);
    return result;
}

static napi_value CreateRenderer(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 1) {
        OH_LOG_ERROR(LOG_APP, "CreateRenderer: missing surfaceId arg");
        return nullptr;
    }

    uint64_t surfaceId = 0;
    napi_valuetype type;
    napi_typeof(env, args[0], &type);
    if (type == napi_string) {
        std::string s = GetString(env, args[0]);
        surfaceId = std::strtoull(s.c_str(), nullptr, 10);
    } else if (type == napi_bigint) {
        int64_t val = 0;
        bool lossless = true;
        napi_get_value_bigint_int64(env, args[0], &val, &lossless);
        surfaceId = static_cast<uint64_t>(val);
    } else if (type == napi_number) {
        int64_t val = 0;
        napi_get_value_int64(env, args[0], &val);
        surfaceId = static_cast<uint64_t>(val);
    }

    OH_LOG_INFO(LOG_APP, "CreateRenderer surfaceId=%{public}llu", static_cast<unsigned long long>(surfaceId));

    OHNativeWindow *win = nullptr;
    int ret = OH_NativeWindow_CreateNativeWindowFromSurfaceId(surfaceId, &win);
    if (ret != 0 || !win) {
        OH_LOG_ERROR(LOG_APP, "OH_NativeWindow_CreateNativeWindowFromSurfaceId failed: %{public}d", ret);
        return nullptr;
    }

    if (g_nativeWindow) {
        hd_compositor_set_window(nullptr);
        OH_NativeWindow_DestroyNativeWindow(g_nativeWindow);
    }

    g_nativeWindow = win;
    hd_compositor_set_window(win);
    OH_LOG_INFO(LOG_APP, "NativeWindow created successfully: %{public}p", win);
    return nullptr;
}

static napi_value DestroyRenderer(napi_env env, napi_callback_info info) {
    (void)env; (void)info;
    OH_LOG_INFO(LOG_APP, "DestroyRenderer called");
    hd_compositor_set_window(nullptr);
    if (g_nativeWindow) {
        OH_NativeWindow_DestroyNativeWindow(g_nativeWindow);
        g_nativeWindow = nullptr;
    }
    return nullptr;
}

static napi_value StartCompositor(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value args[4] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

    std::string filesDir = (argc > 0) ? GetString(env, args[0]) : "";
    std::string socketName = (argc > 1) ? GetString(env, args[1]) : "wayland-0";
    std::string abstractName = (argc > 2) ? GetString(env, args[2]) : "harmonydeck-wayland";
    bool externalFrames = true;
    if (argc > 3) napi_get_value_bool(env, args[3], &externalFrames);

    OH_LOG_INFO(LOG_APP, "StartCompositor: filesDir=%{public}s, socket=%{public}s, abstract=%{public}s",
                filesDir.c_str(), socketName.c_str(), abstractName.c_str());

    int ret = hd_compositor_start(
        filesDir.empty() ? nullptr : filesDir.c_str(),
        socketName.empty() ? nullptr : socketName.c_str(),
        abstractName.empty() ? nullptr : abstractName.c_str(),
        externalFrames
    );

    napi_value result;
    napi_create_int32(env, ret, &result);
    return result;
}

static napi_value StopCompositor(napi_env env, napi_callback_info info) {
    (void)env; (void)info;
    OH_LOG_INFO(LOG_APP, "StopCompositor called");
    hd_compositor_stop();
    return nullptr;
}

static napi_value GetCompositorStats(napi_env env, napi_callback_info info) {
    (void)info;
    hd_compositor_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    hd_compositor_get_stats(&stats);

    napi_value obj;
    napi_create_object(env, &obj);

    napi_value runningVal, frameCountVal, widthVal, heightVal;
    napi_value vpWidthVal, vpHeightVal, targetWidthVal, targetHeightVal;
    napi_value clientCountVal, socketPathVal, abstractNameVal;
    napi_get_boolean(env, stats.running != 0, &runningVal);
    napi_create_uint32(env, stats.frame_count, &frameCountVal);
    napi_create_int32(env, stats.last_width, &widthVal);
    napi_create_int32(env, stats.last_height, &heightVal);
    napi_create_int32(env, stats.viewport_width, &vpWidthVal);
    napi_create_int32(env, stats.viewport_height, &vpHeightVal);
    napi_create_int32(env, stats.target_width, &targetWidthVal);
    napi_create_int32(env, stats.target_height, &targetHeightVal);
    napi_create_int32(env, stats.client_count, &clientCountVal);
    napi_create_string_utf8(env, stats.socket_path, NAPI_AUTO_LENGTH, &socketPathVal);
    napi_create_string_utf8(env, stats.abstract_name, NAPI_AUTO_LENGTH, &abstractNameVal);

    napi_set_named_property(env, obj, "running", runningVal);
    napi_set_named_property(env, obj, "frameCount", frameCountVal);
    napi_set_named_property(env, obj, "lastWidth", widthVal);
    napi_set_named_property(env, obj, "lastHeight", heightVal);
    napi_set_named_property(env, obj, "viewportWidth", vpWidthVal);
    napi_set_named_property(env, obj, "viewportHeight", vpHeightVal);
    napi_set_named_property(env, obj, "targetWidth", targetWidthVal);
    napi_set_named_property(env, obj, "targetHeight", targetHeightVal);
    napi_set_named_property(env, obj, "clientCount", clientCountVal);
    napi_set_named_property(env, obj, "socketPath", socketPathVal);
    napi_set_named_property(env, obj, "abstractName", abstractNameVal);

    return obj;
}

static napi_value SetViewportSize(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 2) return nullptr;
    int32_t w = 0, h = 0;
    napi_get_value_int32(env, args[0], &w);
    napi_get_value_int32(env, args[1], &h);
    hd_compositor_set_viewport(w, h);
    return nullptr;
}

static napi_value SendPointerMove(napi_env env, napi_callback_info info) {
    size_t argc = 6;
    napi_value args[6] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 2) return nullptr;
    double px = 0, py = 0, rvx = 0, rvy = 0, avw = 0, avh = 0;
    napi_get_value_double(env, args[0], &px);
    napi_get_value_double(env, args[1], &py);
    if (argc > 2) napi_get_value_double(env, args[2], &rvx);
    if (argc > 3) napi_get_value_double(env, args[3], &rvy);
    if (argc > 4) napi_get_value_double(env, args[4], &avw);
    if (argc > 5) napi_get_value_double(env, args[5], &avh);
    hd_compositor_send_pointer_move(px, py, rvx, rvy, avw, avh);
    return nullptr;
}

static napi_value SetInputDebug(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg = nullptr;
    napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
    bool enabled = false;
    if (argc >= 1 && arg) napi_get_value_bool(env, arg, &enabled);
    hd_compositor_set_input_debug(enabled);
    return nullptr;
}

static napi_value SendInputEvent(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 3) return nullptr;
    uint32_t type = 0;
    int32_t a = 0, b = 0;
    napi_get_value_uint32(env, args[0], &type);
    napi_get_value_int32(env, args[1], &a);
    napi_get_value_int32(env, args[2], &b);
    hd_compositor_send_input(type, a, b);
    return nullptr;
}

EXTERN_C_START
static napi_value Init(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        {"runProbes", nullptr, RunProbes, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runGlibc", nullptr, RunGlibc, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startVirgl", nullptr, StartVirgl, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"virglReady", nullptr, VirglReady, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startAudio", nullptr, StartAudio, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopAudio", nullptr, StopAudio, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"audioReady", nullptr, AudioReady, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startExecBroker", nullptr, StartExecBroker, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopExecBroker", nullptr, StopExecBroker, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"glibcRunning", nullptr, GlibcRunning, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"captureSteamPpm", nullptr, CaptureSteamPpm, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"steamDisplayReady", nullptr, SteamDisplayReady, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"prepareSteamDisplay", nullptr, PrepareSteamDisplay, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runGlibcProbe", nullptr, RunGlibcProbe, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runFexProbe", nullptr, RunFexProbe, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"createRenderer", nullptr, CreateRenderer, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"destroyRenderer", nullptr, DestroyRenderer, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startCompositor", nullptr, StartCompositor, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopCompositor", nullptr, StopCompositor, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getCompositorStats", nullptr, GetCompositorStats, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setViewportSize", nullptr, SetViewportSize, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendPointerMove", nullptr, SendPointerMove, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setInputDebug", nullptr, SetInputDebug, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendInputEvent", nullptr, SendInputEvent, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
    return exports;
}
EXTERN_C_END

static napi_module harmonydeckModule = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = Init,
    .nm_modname = "harmonydeck",
    .nm_priv = nullptr,
    .reserved = {0},
};

extern "C" __attribute__((constructor)) void RegisterHarmonydeckModule(void) {
    napi_module_register(&harmonydeckModule);
}
