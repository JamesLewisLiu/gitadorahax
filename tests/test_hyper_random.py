"""Windows x64: python tests/test_hyper_random.py BUILD_DIR DELTA_CONTENTS WAVE_CONTENTS [FUZZ_CONTENTS [FEB_WAVE_CONTENTS]]

Exercise the local x64 menu routines on private mapped images. The game entry
points never run; each case has an empty working directory and no player data.
"""

import ctypes as c
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

I, U, B, P = c.c_int, c.c_uint, c.c_ubyte, c.c_void_p
FUZZ = '99d9130366b09d2640ad7bee9e309a6eb70b8e7dd07c1a7b4c4f94c96c883f12'
FEB = '932c4d8f469efe6f176bd1b9fcd151ba5262cb009e9a998215733d4dc25842d4'
WAVE = '272ea99bdb36669b6bf3f3a75f557eaaf76695a2a8656fac1c9ec796939760a2'
DELTA = '0ed4aabc75f5bd997c237759d5fcf17143aa69073110b5c9235d1515cf0fd32c'
LANG = Path('data/product/afp/language')


def exercise(hook, modules, wave, case):
    kernel = c.windll.kernel32
    kernel.LoadLibraryExW.argtypes = [c.c_wchar_p, P, U]
    kernel.LoadLibraryExW.restype = P
    kernel.VirtualProtect.argtypes = [P, c.c_size_t, U, P]
    game = modules / ('game.dll' if wave else 'gdxg.dll')
    digest = hashlib.sha256(game.read_bytes()).hexdigest()
    assert digest in ((WAVE, FEB, FUZZ) if wave else (DELTA,))
    fuzz = digest == FUZZ
    feb = digest == FEB
    limit = 0xab790 if feb else 0xab660
    avs = c.CDLL(str(modules / ('libavs-win64.dll' if wave else 'avs2-core.dll')))
    if wave:
        assert kernel.LoadLibraryExW(str(modules / 'libshare-pj.dll'), None, 1)
    image = kernel.LoadLibraryExW(str(game), None, 1)
    assert image

    def fn(rva, result, *args):
        return c.WINFUNCTYPE(result, *args)(image + rva)

    def bind(rva, target):
        slot = image + rva
        old = U()
        assert kernel.VirtualProtect(slot, 8, 4, c.byref(old))
        P.from_address(slot).value = c.cast(target, P).value
        assert kernel.VirtualProtect(slot, 8, old.value, c.byref(old))

    if not wave:
        text = fn(0x3d38e0, c.c_char_p, I, I, I, B, I)
        other = [(2, row, 0, 0, line) for row in (1, 2, 3, 16, 22, 43, 48, 51) for line in (0, 1)]
        descriptions = [text(*args) for args in other]
        drums = c.string_at(image + 0x7d9dc0, 320)
        rows = (I * 8).from_address(image + 0x7d9c80)
        if case == 'partial':
            rows[3] = 54
        initial = list(rows)
    if fuzz:
        original = c.string_at(image + 0xb49e0, 8)
    hook_lib = c.WinDLL(str(hook))
    assert hook_lib._handle
    log = Path('gitadorahax.log').read_text(errors='replace')
    if case != 'on':
        assert 'nine-mode menu registered' not in log
        if case != 'off':
            assert 'HYPER RANDOM inactive' in log
        if fuzz:
            assert c.string_at(image + 0xb49e0, 8) == original
        elif wave:
            assert B.from_address(image + limit).value == 4
        else:
            assert list(rows) == initial and fn(0x2ef980, I, I)(54) != 705
        return
    assert ('four-mode menu registered' if fuzz else 'nine-mode menu registered') in log, log
    if fuzz:
        sink = c.WINFUNCTYPE(I, P, P)(lambda *_: 0)
        for addr, target in [(0x16f368, avs[249]), (0x16f370, avs[228]), (0x16f2b8, sink), (0x16f2d8, sink)]:
            bind(addr, target)
        menu = image + 0x60b270
        P.from_address(image + 0x60b268).value = menu
        P.from_address(image + 0x614ae8).value = menu
        rebuild = fn(0xb49e0, c.c_int64, I, I)
        preview = fn(0xb78e0, P, I)
        for n in range(4):
            for seat in (0, 1):
                player = menu + 17072 * seat
                I.from_address(player + 24).value = 1
                I.from_address(player + 15892).value = 1
                I.from_address(player + 3796).value = 9
                field = I.from_address(player + 3356)
                field.value = n
                maximum = I.from_address(player + 4012)
                maximum.value = 2
                I.from_address(menu).value = 0  # DM never acquires an extra option
                rebuild(seat, 0)
                assert maximum.value == 2
                I.from_address(menu).value = 1
                rebuild(seat, 0)
                assert maximum.value == 3
                I.from_address(player + 3348).value = I.from_address(player + 3576).value = 0
                preview(seat)
                assert field.value == n
                assert c.string_at(player + 17064) == b'cus_pht_gfic%04d' % (701 if n == 3 else 700 + n)
            fn(0xb4e40, None)()
            fn(0xb1e20, None)()
            for seat in (0, 1):
                assert I.from_address(image + 0xfa729c + 2888488 * seat + 40).value == n
        for lang in ('en', 'ja', 'ko'):
            output, = Path('omnimix/_cache').glob(f'*-tex_{lang}_custom_9.bin')
            assert b'CUS_IC0703' in output.read_bytes()
    elif not wave:
        assert list(rows) == [0, 1, 2, 54, 4, 5, 6, 8]
        assert list((c.c_uint64 * 7).from_address(image + 0x2f4aea0)) == [0x100000002] * 4 + [0] * 3
        for i in range(5):
            c.c_uint64.from_address(image + 0x2f4a340 + i * 8).value = 0x100000002
        bind(0x584e28, avs[240])
        set_mode, get_mode = (fn(addr, U, I, U) for addr in (0x2f02d0, 0x2f05a0))
        icon, slot = (fn(addr, I, I) for addr in (0x2ef980, 0x2effe0))
        navigate = fn(0x2f20d0, B, P, P, P, P)
        apply = fn(0x1f1e20, P, I, P)
        value = I.from_address(image + 0x2f4d114)
        I.from_address(image + 0x2f4d100 + 144).value = 1
        for n in range(9):
            row, button, length = (2, n, 5) if n < 5 else (54, n - 5, 4)
            assert slot(row) == 5 and icon(row) == (700 if n < 5 else 705)
            set_mode(row, button)
            assert value.value == n and get_mode(row, button) == button
            assert get_mode(54 if row == 2 else 2, 0) >= (4 if row == 2 else 5)
            c.c_uint64.from_address(image + 0x2f4d0e8).value = (button << 32) | (2 if row == 2 else 3)
            flags = (B * 4)()
            navigate(*(c.byref(flags, j) for j in range(4)))
            assert list(flags) == [button > 0, button + 1 < length, 1, 1]
            for seat in (0, 1):
                apply(seat, image + 0x2f4d100)
                assert I.from_address(image + 0x29321a0 + 2322584 * seat + 20).value == n
        for button, name in enumerate(('H.RANDOM', 'H.S.RANDOM', 'H.RANDOM+', 'H.S.RANDOM+')):
            assert text(2, 54, button, 0, 0) == ('[sz:22]' + name).encode()
            assert text(2, 54, button, 0, 1) == b''
        for button in (-1, 4, 99):
            set_mode(54, button)
            assert value.value == 8
        assert descriptions == [text(*args) for args in other]
        assert c.string_at(image + 0x7d9dc0, 320) == drums
        assert I.from_address(image + 0x2f4d118).value == 0
    else:
        assert B.from_address(image + limit).value == 8
        preview = fn(0xb0fc0 if feb else 0xb0e90, P, I)
        menu = image + (0x425b50 if feb else 0x428bc0)
        P.from_address(image + (0x430918 if feb else 0x433988)).value = menu
        P.from_address(image + (0x430910 if feb else 0x433980)).value = menu
        I.from_address(menu).value = 1
        # Keep the real formatting and preview code, with no renderer attached.
        sink = c.WINFUNCTYPE(I, P, P)(lambda *_: 0)
        base = 0x17d000 if feb else 0x17f000
        bind(base + 0x2c0, sink)
        bind(base + 0x2d8, sink)
        bind(base + 0x360, avs[249])
        bind(base + 0x368, avs[228])
        for n in range(9):
            for seat in (0, 1):
                packet = (I * 256)()
                for slot in range(53):
                    packet[132 // 4 + slot] = -1
                packet[132 // 4 + 10] = n
                fn(0x11d5f0 if feb else 0x11d4f0, None, I, P)(seat, packet)
                assert I.from_address(image + (0xf393d8 if feb else 0xf3c448) + 2292240 * seat + 40).value == n
                player = menu + 19768 * seat
                I.from_address(player + 16).value = 1
                I.from_address(player + 18576).value = 1
                I.from_address(player + 3792).value = 9
                field = I.from_address(player + 3336)
                field.value = n
                preview(seat)
                assert field.value == n
                expected = 700 + (n - 4 if n > 4 else n)
                assert c.string_at(player + 19752) == b'cus_pht_gfic%04d' % expected
                assert c.string_at(player + 19720) == b'cus_tex_ic%04d' % expected
            fn(0xae270 if feb else 0xae140, None)()
            fn(0xab110 if feb else 0xaafe0, None)()
            for seat in (0, 1):
                assert I.from_address(image + (0xf393d8 if feb else 0xf3c448) + 2292240 * seat + 40).value == n


def run(build, delta, wave, fuzz=None, feb=None):
    for dll in ('gitadorahax.dll', 'gitadorahax-debug.dll'):
        for kind, root in [('DELTA', delta), ('WAVE', wave), ('FUZZ', fuzz), ('WAVE-Feb', feb)]:
            if root is None:
                continue
            legacy = root != delta
            for case in (('on', 'off') if legacy else ('on', 'off', 'partial', 'invalid')):
                with tempfile.TemporaryDirectory() as work:
                    if root == fuzz:
                        sub = Path('data/product/d3/model')
                        (Path(work) / sub).mkdir(parents=True)
                        for source in (root / sub).glob('tex_*_custom_9.bin'):
                            shutil.copyfile(source, Path(work) / sub / source.name)
                    if not legacy:
                        directory = Path(work) / LANG
                        directory.mkdir(parents=True)
                        for code in ('en', 'ja', 'ko'):
                            name = f'afp_custom_10_s_{code}.ifs'
                            shutil.copyfile(root / LANG / name, directory / name)
                        if case == 'invalid':
                            (directory / name).write_bytes(b'bad archive')
                    args = [sys.executable, Path(__file__).resolve(), '--child', build / dll,
                            root / 'modules', str(int(legacy)), case]
                    if case == 'off':
                        args.append('--gitadora-keep-random-menu')
                    subprocess.run(args, cwd=work, check=True, timeout=20)
                    print('PASS:', dll, kind, case, flush=True)


if __name__ == '__main__':
    if sys.argv[1] == '--child':
        exercise(Path(sys.argv[2]), Path(sys.argv[3]), bool(int(sys.argv[4])), sys.argv[5])
    else:
        run(*(Path(arg).resolve() for arg in sys.argv[1:]))
