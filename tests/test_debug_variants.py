"""Windows x64: python tests/test_debug_variants.py BUILD_DIR PATH_TO_AVS2_CORE_DLL"""

import ctypes as c
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


def load(core, dll, debug):
    # No gdxg.dll: the manual panel must not depend on the M32-007 error hook.
    kernel = c.windll.kernel32
    kernel.LoadLibraryExW.argtypes = [c.c_wchar_p, c.c_void_p, c.c_uint]
    kernel.LoadLibraryExW.restype = c.c_void_p
    assert kernel.LoadLibraryExW(str(core), None, 1)
    hook = c.WinDLL(str(dll))
    assert hook._handle
    ui = c.windll.user32
    ui.FindWindowExW.argtypes = [c.c_void_p, c.c_void_p, c.c_wchar_p, c.c_wchar_p]
    ui.FindWindowExW.restype = c.c_void_p

    def panel():
        hwnd = None
        while True:
            hwnd = ui.FindWindowExW(None, hwnd, 'GitadorahaxDebug', 'gitadorahax Debug')
            if not hwnd:
                return None
            pid = c.c_ulong()
            ui.GetWindowThreadProcessId(c.c_void_p(hwnd), c.byref(pid))
            if pid.value == os.getpid():
                return c.c_void_p(hwnd)

    dumps = Path('gitadorahax-debug')
    if not debug:
        time.sleep(0.3)
        assert not panel() and not dumps.exists()
        assert 'gitadorahax Debug' not in Path('gitadorahax.log').read_text(errors='replace')
        return
    for _ in range(200):
        hwnd = panel()
        if hwnd and ui.GetDlgItem(hwnd, 101):  # WM_CREATE has created the final control
            break
        time.sleep(0.025)
    assert hwnd and not ui.IsWindowVisible(hwnd)
    text = c.create_unicode_buffer(512)
    assert ui.GetDlgItemTextW(hwnd, 103, text, len(text)) > 0
    assert 'snapshot' in text.value and '1699' not in text.value
    ui.SendMessageW(hwnd, 0x111, 101, 0)  # WM_COMMAND, Save minidump
    for _ in range(200):
        files = list(dumps.glob('manual-*.dmp'))
        if files:
            break
        time.sleep(0.025)
    assert len(files) == 1 and files[0].read_bytes().startswith(b'MDMP')


def verify(build, core):
    for debug in (False, True):
        with tempfile.TemporaryDirectory() as work:
            dll = Path(work) / ('gitadorahax-debug.dll' if debug else 'gitadorahax.dll')
            shutil.copyfile(build / dll.name, dll)
            assert (b'MiniDumpWriteDump' in dll.read_bytes()) == debug
            # Try to switch each variant to its opposite with both legacy settings.
            old_flag = str(int(not debug))
            (dll.parent / 'gitadorahax.ini').write_text(
                f'[pf_debug]\nenabled={old_flag}\n[premium_free]\nenabled=0\n')
            subprocess.run([sys.executable, Path(__file__).resolve(), '--child', core, dll, str(int(debug))],
                           cwd=work, check=True, timeout=20,
                           env={**os.environ, 'GITADORAHAX_PF_DEBUG': old_flag})
            print('PASS:', dll.name, 'without the native error hook')


if __name__ == '__main__':
    if sys.argv[1] == '--child':
        load(Path(sys.argv[2]), Path(sys.argv[3]), bool(int(sys.argv[4])))
    else:
        verify(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
