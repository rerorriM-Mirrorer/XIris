#pragma once
// Opening a shared object the renderer made, by its name. Wine's D3D12 (vkd3d-proton) has no OpenSharedHandleByName: it
// answers E_NOTIMPL, so the helper could not start on Linux. It does give the name to Wine's own D3DKMT object, which
// gdi32's D3DKMT calls open (Wine 10.20 and newer). Windows has the same calls, so the test program checks that way there.
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <d3d12.h>
#include <cstdio>
#include <cwchar>

namespace xi12::look {
// `name`'s NT handle through gdi32's D3DKMT calls, as a sync object (a fence's) or a resource. E_NOTIMPL without them.
inline HRESULT open_kmt_name(const wchar_t *name, bool fence, HANDLE *handle) {
    static const HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    static const auto open_sync = reinterpret_cast<decltype(&D3DKMTOpenSyncObjectNtHandleFromName)>(
        GetProcAddress(gdi, "D3DKMTOpenSyncObjectNtHandleFromName"));
    static const auto open_resource =
        reinterpret_cast<decltype(&D3DKMTOpenNtHandleFromName)>(GetProcAddress(gdi, "D3DKMTOpenNtHandleFromName"));
    wchar_t path[192];
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    swprintf_s(path, L"\\Sessions\\%lu\\BaseNamedObjects\\%ls", session, name);   // where a named shared handle lives
    UNICODE_STRING text{USHORT(wcslen(path) * sizeof *path), USHORT(sizeof path), path};
    OBJECT_ATTRIBUTES attributes{sizeof attributes, nullptr, &text, OBJ_CASE_INSENSITIVE};
    NTSTATUS status;
    if (fence) {
        if (!open_sync)
            return E_NOTIMPL;
        D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME p{};
        p.dwDesiredAccess = GENERIC_ALL;
        p.pObjAttrib = &attributes;
        status = open_sync(&p);
        *handle = p.hNtHandle;
    } else {
        if (!open_resource)
            return E_NOTIMPL;
        D3DKMT_OPENNTHANDLEFROMNAME p{};
        p.dwDesiredAccess = GENERIC_ALL;
        p.pObjAttrib = &attributes;
        status = open_resource(&p);
        *handle = p.hNtHandle;
    }
    return status ? HRESULT_FROM_NT(status) : S_OK;
}

// `name`'s shared object opened on `device` as `iid` (ID3D12Fence or a resource): by name, or the D3DKMT way where the
// device cannot (Wine). `log`: each way taken gets a start-up line there, before it is tried.
inline HRESULT open_shared_name(ID3D12Device *device, const wchar_t *name, REFIID iid, void **out, FILE *log = nullptr) {
    HANDLE handle = nullptr;
    HRESULT hr = device->OpenSharedHandleByName(name, GENERIC_ALL, &handle);
    if (hr == E_NOTIMPL) {
        if (log)
            fputs("start:   not by name (E_NOTIMPL): through gdi32's D3DKMT\n", log), fflush(log);
        hr = open_kmt_name(name, iid == __uuidof(ID3D12Fence), &handle);
    }
    if (SUCCEEDED(hr)) {
        if (log)
            fputs("start:   its handle on our device\n", log), fflush(log);
        hr = device->OpenSharedHandle(handle, iid, out);
        CloseHandle(handle);
    }
    return hr;
}
}
