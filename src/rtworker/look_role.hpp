#pragma once
#include <cstddef>
#include <cstdio>

namespace xi12::look {
// The helper's own log (xiris-helper.log beside xiris.log), opened once for the process at its first use; null if it
// cannot be opened.
FILE *helper_log();
// A start-up step in that log ("start: ..."), written through at once: the last such line names the step a process that
// ended without a word stopped in (under Wine an abort() inside its DLLs exits with code 3, as a failed map does).
void start_line(const char *format, ...);

// The look helper's role: serves the renderer's hand-offs until it is asked to stop or its owner ends. The mapping's
// magic has been checked; the version and size are checked here. `nvidia_folder`: where NVIDIA's DLLs are
// (nvngx_dlss.dll; null: beside the helper). Returns the process exit code.
int look_role(const wchar_t *mapping, void *view, size_t size, const wchar_t *nvidia_folder);
}
