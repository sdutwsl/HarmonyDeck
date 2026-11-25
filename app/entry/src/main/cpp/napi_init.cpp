#include "napi/native_api.h"
#include <string>
#include <cstdint>
#include <cstdlib>
#include <hilog/log.h>
#include <native_window/external_window.h>
#include "hd_compositor.h"

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_NAPI"

extern "C" const char *hd_run_probes(const char *files_dir, const char *lib_dir);
extern "C" const char *hd_run_probes2(const char *files_dir, const char *lib_dir);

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
    const char *out = which == 2 ? hd_run_probes2(files.c_str(), libs.c_str()) : hd_run_probes(files.c_str(), libs.c_str());
    napi_value result;
    napi_create_string_utf8(env, out, NAPI_AUTO_LENGTH, &result);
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
    size_t argc = 3;
    napi_value args[3] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

    std::string filesDir = (argc > 0) ? GetString(env, args[0]) : "";
    std::string socketName = (argc > 1) ? GetString(env, args[1]) : "wayland-0";
    std::string abstractName = (argc > 2) ? GetString(env, args[2]) : "harmonydeck-wayland";

    OH_LOG_INFO(LOG_APP, "StartCompositor: filesDir=%{public}s, socket=%{public}s, abstract=%{public}s",
                filesDir.c_str(), socketName.c_str(), abstractName.c_str());

    int ret = hd_compositor_start(
        filesDir.empty() ? nullptr : filesDir.c_str(),
        socketName.empty() ? nullptr : socketName.c_str(),
        abstractName.empty() ? nullptr : abstractName.c_str()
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

    napi_value runningVal, frameCountVal, widthVal, heightVal, clientCountVal, socketPathVal, abstractNameVal;
    napi_get_boolean(env, stats.running != 0, &runningVal);
    napi_create_uint32(env, stats.frame_count, &frameCountVal);
    napi_create_int32(env, stats.last_width, &widthVal);
    napi_create_int32(env, stats.last_height, &heightVal);
    napi_create_int32(env, stats.client_count, &clientCountVal);
    napi_create_string_utf8(env, stats.socket_path, NAPI_AUTO_LENGTH, &socketPathVal);
    napi_create_string_utf8(env, stats.abstract_name, NAPI_AUTO_LENGTH, &abstractNameVal);

    napi_set_named_property(env, obj, "running", runningVal);
    napi_set_named_property(env, obj, "frameCount", frameCountVal);
    napi_set_named_property(env, obj, "lastWidth", widthVal);
    napi_set_named_property(env, obj, "lastHeight", heightVal);
    napi_set_named_property(env, obj, "clientCount", clientCountVal);
    napi_set_named_property(env, obj, "socketPath", socketPathVal);
    napi_set_named_property(env, obj, "abstractName", abstractNameVal);

    return obj;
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
        {"createRenderer", nullptr, CreateRenderer, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"destroyRenderer", nullptr, DestroyRenderer, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startCompositor", nullptr, StartCompositor, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopCompositor", nullptr, StopCompositor, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getCompositorStats", nullptr, GetCompositorStats, nullptr, nullptr, nullptr, napi_default, nullptr},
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
