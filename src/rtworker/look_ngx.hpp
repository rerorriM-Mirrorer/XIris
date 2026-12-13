#pragma once
// NVIDIA's NGX in the look helper: one context for the process, used by DLSS Super Resolution (look_sr.hpp). Our own D3D12 calls,
// written from NVIDIA's public DLSS SDK (outside the repository); NVIDIA's DLLs are found in the folders given, then
// beside the helper.
#include <d3d12.h>
#include <cstdio>

namespace xi12::look {
FILE *ngx_log();   // the helper's log while NGX is up (null otherwise); NGX's own lines go there too

// For a feature on NGX (look_sr, look_rr, look_fg): a failure, `what` with NGX's `result`, as its reason in `text` and a
// "<tag>: " line in ngx_log(). False, for the feature to return.
bool ngx_failed(const char *tag, const char *what, unsigned result, char (&text)[200]);
// Its own parameter block into `params` (untouched on a failure: NGX's `result` says why) ...
bool ngx_params(void *&params, unsigned &result);
// ... and given back (null after).
void ngx_params_free(void *&params);

class Ngx {
  public:
    // NGX on `dev` with our project identity; feature DLLs searched in `folders` (`count` of them, then NGX's own
    // default, the helper's folder); its log lines to `log`. False: why().
    bool init(ID3D12Device *dev, const wchar_t *const *folders, unsigned count, FILE *log, bool verbose = false);
    void shutdown(ID3D12Device *dev);   // whatever started (also after a failed init); init may follow again
    bool started() const { return caps_ != nullptr; }
    void *caps() const { return caps_; }   // NVIDIA's capability map (NVSDK_NGX_Parameter *)
    const char *why() const { return why_; }
    unsigned result() const { return result_; }

  private:
    bool initialised_ = false;
    void *caps_ = nullptr;
    const char *why_ = "not started";
    unsigned result_ = 0;
};
}
