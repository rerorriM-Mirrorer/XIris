#pragma once
// NVIDIA's NGX in the look helper: one context for the process, used by DLSS Super Resolution (look_sr.hpp). Our own D3D12 calls,
// written from NVIDIA's public DLSS SDK (outside the repository); NVIDIA's DLLs are found in the folders given, then
// beside the helper.
#include <d3d12.h>
#include <cstdio>

namespace xi12::look {
FILE *ngx_log();   // the helper's log while NGX is up (null otherwise); NGX's own lines go there too

class Ngx {
  public:
    // NGX on `dev` with our project identity; feature DLLs searched in `folders` (`count` of them, then NGX's own
    // default, the helper's folder); its log lines to `log`. False: why().
    bool init(ID3D12Device *dev, const wchar_t *const *folders, unsigned count, FILE *log);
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
