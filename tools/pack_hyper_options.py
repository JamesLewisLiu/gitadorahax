"""Pack just the five custom HYPER captions and their IFS metadata deltas.

Optional maintenance tool, not part of the build. Inputs are directories of
original and two-row 2025122301 option archives respectively. The archive
bodies, stock images and original atlas are not included in the DLL.
"""

import hashlib
from pathlib import Path
import sys


# The three manifests have the same layout; hashes, dates and offsets differ.
LANGUAGES = [
    ('en', 98576, 'a3b5cf797d3f339625b6b9c2acbda816', '40f8815b63636cb01f3e2143b2ddc8c2'),
    ('ja', 103520, 'dad2d4b1426724d64042217404bca973', 'daf54fe4fb65c3cf041f1ae1c14e0182'),
    ('ko', 101568, '5467e92ae570405e366fc0615d051db9', '90bb30f9811946b70d4e8a7afc995326'),
]


def pack(stock, updated):
    common = None
    metadata = bytearray()
    for language, offset, original_md5, target_md5 in LANGUAGES:
        filename = f'afp_custom_10_s_{language}.ifs'
        old, new = (stock / filename).read_bytes(), (updated / filename).read_bytes()
        if hashlib.md5(old).hexdigest() != original_md5 or hashlib.md5(new).hexdigest() != target_md5:
            raise ValueError('unexpected archive: ' + filename)
        header, data = new[:7480], new[7480:]
        original_data = old[7296:]
        atlas = data[len(original_data) + 24032:]
        if data[:len(original_data)] != original_data or atlas[5503:11620] != original_data[offset+5291:offset+11408]:
            raise ValueError('unexpected texture layout')
        metadata += header[14:44] + header[5206:5232] + header[5309:5316] + header[7397:7457]
        labels = data[len(original_data):len(original_data) + 24032]
        shared = header[5043:5181] + labels + atlas[2:8] + atlas[5284:5503] + atlas[11620:11876]
        if common is not None and common != shared:
            raise ValueError('language-specific labels')
        common = shared
    return metadata + common


if __name__ == '__main__':
    _, original, patched, output = sys.argv
    Path(output).write_bytes(pack(Path(original), Path(patched)))
