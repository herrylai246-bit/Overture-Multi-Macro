"""Offline smoke test for the Windows single-file build. Only the test window is closed."""
from pathlib import Path
from tempfile import TemporaryDirectory
from ctypes import WINFUNCTYPE, WinDLL, POINTER, byref, create_unicode_buffer
from ctypes.wintypes import BOOL, HWND, DWORD, UINT, WPARAM, LPARAM, LPWSTR
import hashlib
import os
import shutil
import subprocess
import sys
import time

user = WinDLL("user32", use_last_error=True)
callback = WINFUNCTYPE(BOOL, HWND, LPARAM)
user.EnumWindows.argtypes = (callback, LPARAM)
user.GetWindowThreadProcessId.argtypes = (HWND, POINTER(DWORD))
user.GetClassNameW.argtypes = (HWND, LPWSTR, UINT)
user.GetWindowTextW.argtypes = (HWND, LPWSTR, UINT)
user.PostMessageW.argtypes = (HWND, UINT, WPARAM, LPARAM)
root = Path(__file__).resolve().parents[1]

def verify(path, original):
    digest = lambda file: hashlib.sha256(file.read_bytes()).digest()
    if digest(path) != digest(original):
        raise RuntimeError(f"Unexpected file contents: {path.name}")

def start(exe, env):
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    proc = subprocess.Popen([str(exe)], cwd=exe.parent, env=env, startupinfo=startup)
    windows = {}
    @callback
    def inspect(hwnd, _):
        pid = DWORD()
        user.GetWindowThreadProcessId(hwnd, byref(pid))
        if pid.value == proc.pid:
            cls, title = create_unicode_buffer(128), create_unicode_buffer(256)
            user.GetClassNameW(hwnd, cls, 128)
            user.GetWindowTextW(hwnd, title, 256)
            windows[cls.value] = (hwnd, title.value)
        return True
    try:
        deadline = time.monotonic() + 18
        while time.monotonic() < deadline and proc.poll() is None:
            user.EnumWindows(inspect, 0)
            if "OvertureModernGui" in windows and "#32770" not in windows:
                time.sleep(.45)
                title = windows["OvertureModernGui"][1]
                if "v1.1.0" not in title:
                    raise RuntimeError("Unexpected window title")
                print("Window ready", ascii(title), flush=True)
                break
            time.sleep(.15)
        else:
            raise RuntimeError(f"Startup failed {proc.poll()} {ascii(windows)}")
    finally:
        if proc.poll() is None:
            for hwnd, _ in windows.values():
                pid = DWORD()
                user.GetWindowThreadProcessId(hwnd, byref(pid))
                if pid.value == proc.pid:
                    user.PostMessageW(hwnd, 0x10, 0, 0)
            try:
                proc.wait(timeout=12)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait(timeout=5)
                raise
    if proc.returncode:
        raise RuntimeError(f"Exit {proc.returncode}")

def run():
    with TemporaryDirectory(prefix="OvertureTest-") as session:
        app = Path(session) / "測試 Macro [A]"
        app.mkdir()
        exe = app / "Overture-Multi-Macro.exe"
        shutil.copyfile(root / "build/single-file" / exe.name, exe)
        env = os.environ.copy()
        for key in ("APPDATA","LOCALAPPDATA","TEMP","TMP"):
            directory = Path(session) / key
            directory.mkdir()
            env[key] = str(directory)
        cache = Path(env["LOCALAPPDATA"]) / "OvertureMultiMacro/Runtime"
        start(exe, env)
        folder, = list(cache.iterdir())
        expected = {"WebView2Loader.dll":"third_party/webview2/WebView2Loader.dll",
                    "Update.ps1":"Update.ps1", "NotoSansHK-VF.ttf":"fonts/NotoSansHK-VF.ttf",
                    "OFL.txt":"fonts/OFL.txt", "LICENSE":"LICENSE",
                    "THIRD-PARTY-NOTICES.md":"THIRD-PARTY-NOTICES.md",
                    "third_party/webview2/LICENSE.txt":"third_party/webview2/LICENSE.txt",
                    "third_party/webview2/NOTICE.txt":"third_party/webview2/NOTICE.txt"}
        if (root / "build/OvertureCaptureHelper.exe").exists():
            expected["OvertureCaptureHelper.exe"] = "build/OvertureCaptureHelper.exe"
        if (root / "test-assets/eden-reference.png").exists():
            expected["test-assets/eden-reference.png"] = "test-assets/eden-reference.png"
        for name, source in expected.items():
            verify(folder / name, root / source)
        print("PASS first run", len(expected), "verified files")
        stamps = {name: (folder/name).stat().st_mtime_ns for name in expected}
        start(exe, env)
        if any((folder/name).stat().st_mtime_ns != stamp for name,stamp in stamps.items()):
            raise RuntimeError("Unnecessary overwrite")
        print("PASS reuses existing cache")
        loader = folder / "WebView2Loader.dll"
        loader.write_bytes(bytes(loader.stat().st_size))
        (folder / "Update.ps1").unlink()
        start(exe, env)
        for name, source in expected.items():
            verify(folder / name, root / source)
        if list(app.iterdir()) != [exe]:
            raise RuntimeError("Extra files in EXE folder")
        print("PASS repaired same-size damage and missing file, EXE folder clean")

if __name__ == "__main__":
    run()
