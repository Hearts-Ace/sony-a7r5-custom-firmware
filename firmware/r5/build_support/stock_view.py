"""Optional space-saving reader for the R5 4.00 archive.

The sparse TAR retains the original offsets, headers, padding and non-partition
files. Fill its partition ranges with the original read-only inputs. Both the
TAR and the full FDAT must match inputs.lock.json before any use.
"""
import hashlib
import tarfile
from pathlib import Path
from lib.overlay import Overlay


def open_stock_view(paths, locked):
    meta = paths['stock_tar_metadata']
    prefix = paths['stock_fdat_prefix']
    part_root = paths['stock_partition_dir']
    size = locked['original_tar']['bytes']
    if meta.stat().st_size != size or prefix.stat().st_size + size != locked['original_fdat']['bytes']:
        raise ValueError('Wrong stock view lengths')
    parts = {'nflasha3', 'nflasha5', 'nflasha7', 'nflasha8', 'nflasha15'}
    rows = []
    with tarfile.open(meta, 'r:') as archive:
        for m in archive:
            if not m.isfile() or not m.name.startswith('0700_part_image/dev/nflasha'):
                continue
            name = Path(m.name).name
            if name not in parts or m.name != '0700_part_image/dev/' + name:
                raise ValueError('Unexpected partition entry')
            parts.remove(name)
            part = part_root / name
            if not part.is_file() or part.stat().st_size != m.size:
                raise ValueError('Invalid stock partition size: ' + name)
            rows.append((m.offset_data, m.offset_data + m.size, part))
    if parts:
        raise ValueError('Missing stock partitions')
    view = Overlay(meta, rows)
    tar_sha = hashlib.sha256()
    full_sha = hashlib.sha256(prefix.read_bytes())
    with view.open('rb') as stream:
        for data in iter(lambda: stream.read(4 << 20), b''):
            tar_sha.update(data)
            full_sha.update(data)
    for key, digest in [('original_tar', tar_sha), ('original_fdat', full_sha)]:
        if digest.hexdigest() != locked[key]['sha256']:
            raise ValueError('Reassembled stock content mismatch: ' + key)
    return view
