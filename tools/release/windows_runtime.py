"""Inspect DLL paths mapped by a Windows renderer process owned by the smoke test."""

import ctypes
from ctypes import wintypes
import os
from pathlib import Path


# The D3D12 super-resolution paths run with frame generation disabled.
VENDOR_SR_RUNTIMES = {
    "DLSS": ("nvngx_dlss.dll",),
    "FSR": ("amd_fidelityfx_loader_dx12.dll", "amd_fidelityfx_upscaler_dx12.dll"),
    "XeSS": ("libxess.dll",),
}
STREAMLINE_RUNTIMES = {
    "sl.common.dll", "sl.interposer.dll", "sl.deepdvc.dll", "sl.dlss_g.dll", "sl.reflex.dll", "sl.pcl.dll",
    "nvngx_deepdvc.dll", "nvngx_dlssg.dll",
}
TRACKED_MODULES = {
    *(name for names in VENDOR_SR_RUNTIMES.values() for name in names),
    *STREAMLINE_RUNTIMES,
    "nvngx_dlssd.dll",
    "amd_fidelityfx_framegeneration_dx12.dll", "libxess_dx11.dll", "libxess_fg.dll", "libxell.dll",
    "d3d12core.dll", "d3d12sdklayers.dll", "dbghelp.dll", "gfsdk_aftermath_lib.x64.dll",
}


def mapped_runtime_modules(pid, bundle):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    psapi = ctypes.WinDLL("psapi", use_last_error=True)
    kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    psapi.EnumProcessModulesEx.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.HMODULE), wintypes.DWORD,
                                        ctypes.POINTER(wintypes.DWORD), wintypes.DWORD)
    psapi.GetModuleFileNameExW.argtypes = (wintypes.HANDLE, wintypes.HMODULE, wintypes.LPWSTR, wintypes.DWORD)
    psapi.GetModuleFileNameExW.restype = wintypes.DWORD
    read_and_query = 0x0010 | 0x0400
    process = kernel.OpenProcess(read_and_query, False, pid)
    if not process:
        raise ctypes.WinError(ctypes.get_last_error())
    system_root = Path(os.environ["SystemRoot"]).resolve()
    records = {}
    try:
        capacity = 256
        for _ in range(4):
            handles = (wintypes.HMODULE * capacity)()
            needed = wintypes.DWORD()
            if not psapi.EnumProcessModulesEx(process, handles, ctypes.sizeof(handles), ctypes.byref(needed), 3):
                raise ctypes.WinError(ctypes.get_last_error())
            count = needed.value // ctypes.sizeof(wintypes.HMODULE)
            if count <= capacity:
                break
            capacity = count + 64
        else:
            raise RuntimeError("The Shipping DLL inventory changed repeatedly")

        filename = ctypes.create_unicode_buffer(32_768)
        for handle in handles[:count]:
            length = psapi.GetModuleFileNameExW(process, handle, filename, len(filename))
            if not 0 < length < len(filename):
                continue
            path = Path(filename.value)
            name = path.name.lower()
            if name not in TRACKED_MODULES:
                continue
            path = path.resolve()
            if path.is_relative_to(bundle):
                origin, evidence_path = "bundle", path.relative_to(bundle).as_posix()
            elif path.is_relative_to(system_root):
                origin, evidence_path = "system", path.relative_to(system_root).as_posix()
            else:
                origin, evidence_path = "other", path.name
            records.setdefault(name, []).append({"origin": origin, "path": evidence_path})
        return records
    finally:
        kernel.CloseHandle(process)


def missing_bundle_runtimes(modules, names):
    return [name for name in names if not modules.get(name) or
            any(record["origin"] != "bundle" for record in modules[name])]
