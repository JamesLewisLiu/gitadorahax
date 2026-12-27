"""Run on Windows: python tests/test_customs_loader.py PROBE GAME_DIRECTORY ORIGINAL_SONG_ID"""

import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from _winapi import CreateJunction


def check_loader(probe, game, song_id):
    if not 20000 <= song_id <= 32767:
        raise ValueError("expected an original song with loose SQ3 and packed archives")
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        CreateJunction(str(game / "data"), str(root / "data"))
        customs = root / "customs"
        package = customs / str(song_id)
        shutil.copytree(game / "customs" / str(song_id), package)

        def run():
            log = subprocess.check_output(
                [probe, "product/xml/mdb_gw_delta.xml"], cwd=root, encoding="utf-8", errors="replace"
            )
            assert "Customs active: 1 package(s)" in log, log
            match = re.search(r"^product/xml/mdb_gw_delta.xml = (.+)$", log, re.MULTILINE)
            assert match and (root / match[1]).is_file(), log
            return log, (root / match[1]).read_bytes()

        _, catalog = run()
        export = customs / "mdb.xml"
        expected_export = export.read_bytes()
        timestamp = export.stat().st_mtime_ns
        (customs / "omnimix").touch()
        log, current = run()
        assert current == catalog and "could not finish scanning" in log
        assert export.stat().st_mtime_ns == timestamp

        export.write_bytes(b"stale export")
        with export.open("rb") as locked:
            log, current = run()
            assert "MDB export unavailable" in log and current == catalog
            assert locked.read() == b"stale export"
        archive_name = f"m{song_id}_bgm.ifs"
        cached, = (customs / "_cache").glob(f"*-{archive_name}")
        with cached.open("r+b") as archive:
            archive.seek(-1, 2)
            changed = archive.read(1)[0] ^ 1
            archive.seek(-1, 2)
            archive.write(bytes([changed]))
        assert run()[1] == catalog
        assert export.read_bytes() == expected_export
        assert cached.read_bytes() == (package / archive_name).read_bytes()


if __name__ == "__main__":
    check_loader(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), int(sys.argv[3]))
