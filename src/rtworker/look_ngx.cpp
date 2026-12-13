// NVIDIA's NGX context in the look helper (look_ngx.hpp).
#include "look_ngx.hpp"
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_params.h>
#include <cstring>

namespace xi12::look {
namespace {
// Our own NGX project identity (a GUID of our own; custom engine), as the SDK asks of programs without an NVIDIA
// application ID. Fixed for the project.
constexpr char kProject[] = "6c1f3a92-58e4-4b7d-a0c3-9e27d84f1b65";
FILE *g_log = nullptr;

void NVSDK_CONV log_line(const char *message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
    const char *end = message[0] && message[strlen(message) - 1] == '\n' ? "" : "\n";
    if (g_log) {
        fprintf(g_log, "ngx: %s%s", message, end);
        fflush(g_log);
    }
}
}

FILE *ngx_log() { return g_log; }

bool ngx_failed(const char *tag, const char *what, unsigned result, char (&text)[200]) {
    snprintf(text, sizeof text, "%s (0x%08X)", what, result);
    if (g_log) {
        fprintf(g_log, "%s: %s\n", tag, text);
        fflush(g_log);
    }
    return false;
}

bool ngx_params(void *&params, unsigned &result) {
    NVSDK_NGX_Parameter *made = nullptr;
    const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_AllocateParameters(&made);
    result = unsigned(r);
    if (NVSDK_NGX_FAILED(r))
        return false;
    params = made;
    return true;
}

void ngx_params_free(void *&params) {
    if (params)
        NVSDK_NGX_D3D12_DestroyParameters(static_cast<NVSDK_NGX_Parameter *>(params));
    params = nullptr;
}

bool Ngx::init(ID3D12Device *dev, const wchar_t *const *folders, unsigned count, FILE *log, bool verbose) {
    g_log = log;
    wchar_t data[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", data, MAX_PATH))
        wcscpy_s(data, L".");
    wcscat_s(data, L"\\XIris");
    CreateDirectoryW(data, nullptr);
    wcscat_s(data, L"\\ngx");
    CreateDirectoryW(data, nullptr);
    NVSDK_NGX_FeatureCommonInfo info{};
    info.PathListInfo.Path = folders;
    info.PathListInfo.Length = count;
    info.LoggingInfo.LoggingCallback = &log_line;
    info.LoggingInfo.MinimumLoggingLevel = verbose ? NVSDK_NGX_LOGGING_LEVEL_VERBOSE : NVSDK_NGX_LOGGING_LEVEL_ON;   // (verbose: the probe's, where each feature's file says which model it made)
    NVSDK_NGX_Result r = NVSDK_NGX_D3D12_Init_with_ProjectID(kProject, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", data, dev, &info,
                                                             NVSDK_NGX_Version_API);
    result_ = unsigned(r);
    if (NVSDK_NGX_FAILED(r)) {
        why_ = "NGX could not start";
        return false;
    }
    initialised_ = true;
    NVSDK_NGX_Parameter *caps = nullptr;
    r = NVSDK_NGX_D3D12_GetCapabilityParameters(&caps);
    result_ = unsigned(r);
    if (NVSDK_NGX_FAILED(r) || !caps) {
        why_ = "NGX gave no capabilities";
        return false;
    }
    caps_ = caps;
    why_ = "started";
    return true;
}

void Ngx::shutdown(ID3D12Device *dev) {
    if (caps_)
        NVSDK_NGX_D3D12_DestroyParameters(static_cast<NVSDK_NGX_Parameter *>(caps_));
    caps_ = nullptr;
    if (initialised_)
        NVSDK_NGX_D3D12_Shutdown1(dev);
    initialised_ = false;
    why_ = "not started";
    g_log = nullptr;   // NGX's log callback no longer writes to a file its owner may close
}
}
