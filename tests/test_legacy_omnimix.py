"""Check native Omnimix routes with copies of installed assets, without starting a game."""
import argparse
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

from kbinxml import KBinXML


def stock_file(base, overlay, relative):
    update = overlay / relative
    return update if update.is_file() else base / relative


def copy(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)


def read_texture(archive, number, kind):
    with archive.open("rb") as stream:
        header = stream.read(36)
        start = 36 if header[5] & 2 else 20
        end = int.from_bytes(header[16:20], "big")
        stream.seek(start)
        table = ET.fromstring(KBinXML(stream.read(end - start)).to_text())
        entry = table.find(f"img__{kind}{number}_Etex")
        offset, length, *_ = map(int, entry.text.split())
        stream.seek(end + offset)
        return stream.read(length)


def verify(probe, base, overlay, catalog, package, work, delta=False):
    def run(*paths):
        output = subprocess.check_output([str(probe), *paths], cwd=work,
                                         encoding="utf-8", errors="replace")
        return dict(line.split(" = ", 1) for line in output.splitlines() if " = " in line)

    number = package.name
    bucket = int(number) // 100
    db = f"product/xml/{catalog}"
    archive = f"ifs_pack/d{int(number)//10:03}/m{number}_seq.ifs"
    for name in (db, "product/xml/notes_info.xml", "product/xml/phrase_address_list.xml"):
        copy(stock_file(base, overlay, "data/" + name), work/"data"/name)
    for dll in (["gdxg.dll"] if delta else ["gdxg.dll", "game.dll"]):
        copy(stock_file(base, overlay, "modules/" + dll), work/"modules"/dll)
    for name in ("00", f"{bucket:02}"):
        item = f"data/product/d3/model/tex_img_jkb{name}.bin"
        source = stock_file(base, overlay, item)
        if source.exists():
            copy(source, work/item)

    wrong = work/("omnimix" if delta else "customs/omnimix")/number
    shutil.copytree(package, wrong, ignore=shutil.ignore_patterns("*.wmv", "*.sq3", "*.json"))
    assert run(archive)[archive] == "<original>", "unexpected package from wrong root"
    correct = work/("customs/omnimix" if delta else "omnimix")/number
    correct.parent.mkdir(parents=True, exist_ok=True)
    wrong.rename(correct)
    result = run(archive, db)
    assert result[archive] != "<original>", result
    if delta:
        assert result[db].startswith("./customs/_cache"), result
        return

    paths = {}
    for kind in ("id", "at"):
        group = f"img_{kind}w{bucket:02}"
        member = f"img_{kind}{number}.tex"
        paths[kind] = [f"product/jacket/{group}.ifs/{member}", f"{group}/{member}"]
        for path, target in run(*paths[kind]).items():
            assert target == "<original>", (path, target)
        art = stock_file(base, overlay, f"data/product/jacket/{group}.ifs")
        (correct/member).write_bytes(read_texture(art, number, kind))
    result = run(*paths["id"], *paths["at"])
    for kind, requests in paths.items():
        for request in requests:
            assert (work/result[request]).resolve() == (correct/f"img_{kind}{number}.tex").resolve()

    source = work/"data"/db
    tree = ET.parse(source)
    original = tree.find(f"mdb_data[music_id='{int(number)}']")
    assert original is not None, "fixture song must exist in stock catalog"
    tree.getroot().remove(original)
    count = tree.find("header/data/record_nr")
    count.text = str(int(count.text) - 1)
    tree.write(source, encoding="utf-8")
    authored = ET.parse(correct/"mdb.xml")
    region = authored.find("disable_area")
    region.text = " ".join("1" for _ in range(int(region.get("__count"))))
    authored.write(correct/"mdb.xml", encoding="utf-8")
    result = run(db, archive)
    assert result[archive] != "<original>"
    for path, flags in ((work/result[db], "0 0 0"), (work/"omnimix/mdb.xml", "1 1 1")):
        merged = ET.parse(path)
        rows = merged.findall("mdb_data")
        assert len(rows) == int(merged.findtext("header/data/record_nr")) == int(count.text) + 1
        matches = [r for r in rows if r.findtext("music_id") == str(int(number))]
        assert len(matches) == 1 and matches[0].findtext("disable_area") == flags
        assert matches[0].find("classics_diff_list") is not None and matches[0].find("artist_name") is None

    # A native format 203 package may omit artist_name; no text conversion is needed.
    native = ET.parse(work/"omnimix/mdb.xml").find(f"mdb_data[music_id='{int(number)}']")
    ET.ElementTree(native).write(correct/"mdb.xml", encoding="utf-8")
    result = run(db, archive)
    assert result[archive] != "<original>" and result[db] != "<original>"

    game = work/"modules/game.dll"
    with game.open("r+b") as stream:
        stream.seek(-1, 2)
        value = stream.read(1)[0]
        stream.seek(-1, 2)
        stream.write(bytes([value ^ 1]))
    assert run(archive)[archive] == "<original>", "modified build unexpectedly accepted"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", required=True, type=Path)
    parser.add_argument("--package", required=True, type=Path,
                        help="complete test package with ID present in all supplied stock catalogs")
    parser.add_argument("--legacy", nargs=3, action="append", required=True,
                        metavar=("CONTENTS", "PATCH_CONTENTS", "MDB_XML"))
    parser.add_argument("--delta", required=True, type=Path)
    args = parser.parse_args()
    probe = args.probe.resolve()
    package = args.package.resolve()
    with tempfile.TemporaryDirectory() as temporary:
        for index, (base, overlay, db) in enumerate(args.legacy):
            work = Path(temporary)/str(index)
            verify(probe, Path(base), Path(overlay), db, package, work)
            print(f"PASS {overlay}: isolated root, native artwork, missing row, region export, build identity")
        verify(probe, args.delta, args.delta, "mdb_gw_delta.xml", package, Path(temporary)/"delta", True)
        print("PASS DELTA: existing customs/omnimix root")


if __name__ == "__main__":
    main()
