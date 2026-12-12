"""Validate the public C2 and M4 downloads against their R5 source filters."""
import base64
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools/m4-adapter'))
from convert import codec, validate as validate_m4

def load(path):
    return json.loads(path.read_bytes())

def sha(data):
    return hashlib.sha256(data).hexdigest()


def source_version(path, meta):
    """An unchanged model download may intentionally retain an older R5 version."""
    revision = meta.get('source_revision')
    if revision is None:
        return load(path), path.with_suffix('.bin').read_bytes()
    assert isinstance(revision, str) and len(revision) == 40
    assert all(c in '0123456789abcdef' for c in revision)
    exists = subprocess.run(['git', '-C', str(ROOT), 'cat-file', '-e', revision+'^{commit}'],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if exists.returncode:
        subprocess.run(['git', '-C', str(ROOT), 'fetch', '--quiet', '--depth=1', 'origin', revision], check=True)
    relative = path.relative_to(ROOT).as_posix()
    def read(name):
        return subprocess.check_output(['git', '-C', str(ROOT), 'show', revision+':'+name])
    return json.loads(read(relative)), read(path.with_suffix('.bin').relative_to(ROOT).as_posix())

def validate_library(model, extension, fmt, template):
    directory = ROOT/f'{model}-filters'
    metadata_paths = set(directory.glob('*/*.meta.json'))
    payload_paths = {
        path for path in directory.glob(f'*/*{extension}') if not path.name.endswith('.meta.json')
    }
    assert metadata_paths
    assert payload_paths == {p.with_name(p.name[:-10]+extension) for p in metadata_paths}
    names = set()
    ids = set()
    source_less = []
    for meta_path in sorted(metadata_paths):
        path = ROOT/'filters'/meta_path.parent.name/(meta_path.name[:-10]+'.json')
        if not path.exists():
            # BW-only looks exist for C2/M4 without an R5 native counterpart, so
            # there is no source BIN to bind them to. Verify the download itself.
            meta = load(meta_path)
            blob = (directory/path.parent.name/f'{path.stem}{extension}').read_bytes()
            assert meta['schema'] == 'sony-single-filter-download/1'
            assert meta['model'] == model and meta['format'] == fmt
            assert sha(blob) == meta['sha256'] and not meta['camera_tested']
            source_less.append(path.stem)
            continue
        meta = load(meta_path)
        source, r5_bin = source_version(path, meta)
        assert sha(r5_bin) == source['sha256']
        config = codec.unpack(r5_bin)
        assert len(config['entries']) == 1
        entry = config['entries'][0]
        grid = entry['grid_5x9x9']['coefficients']
        stem = path.stem
        meta = load(meta_path)
        blob = (directory/path.parent.name/f'{stem}{extension}').read_bytes()
        doc = json.loads(blob)
        assert meta['schema'] == 'sony-single-filter-download/1'
        assert meta['model'] == model and meta['format'] == fmt
        assert meta['short_name'] == entry['short_name'] == stem and stem not in names
        names.add(stem)
        assert doc['name'] == meta['name'] == entry['full_name']
        assert sha(blob) == meta['sha256'] and not meta['camera_tested']
        assert meta['metric_source_model'] == 'r5' and meta['training_error'] == source['training_error']
        if model == 'c2':
            assert doc['schema'] == 'a7c2-creative-look/2'
            assert doc['target'] == {'model': 'ILCE-7CM2', 'firmware': '2.01'}
            assert doc['base'] == 'ST' and doc['table_format'] == 'native-5x9x9-s7-planar'
            assert 'edit_native' in doc and 'menu_icon' in doc
            packed = bytes(v & 255 for plane in grid for layer in plane for row in layer for v in row)
            assert len(packed) == 1215 and base64.b64decode(doc['table_base64'], validate=True) == packed
            fitted = doc['edit_native']['fitted']
            assert fitted['gamma_7806_y'] == [v * 2 for v in entry['gamma_native_129'][:128]]
            cc = entry['cc1_delta'][0]
            assert fitted['cc1_direct_raw'] == [cc[i] for i in (3, 0, 1, 2)] + [2 * cc[i] for i in (7, 4, 5, 6)]
            assert meta['source_bin_sha256'] == source['sha256']
        else:
            assert len(blob) <= 131072 and doc['id'] not in ids
            ids.add(doc['id'])
            assert doc['provenance']['source_bin_sha256'] == source['sha256']
            validate_m4(doc, template)
            for branch in ('photo', 'live'):
                params = doc['parameters'][branch]
                assert params['coefficients']['values'] == entry['cc1_delta']
                assert params['matrices']['values'] == entry['block13']
                assert doc['parameters']['grid'][branch] == grid
                # M4 keeps its own endpoint: the 128 fitted nodes are clipped to
                # 130944 and the 129th point is pinned to it, so the record is not
                # a verbatim copy of the R5 table (which repeats g[127] at 128).
                source_points = [min(v, 130944) for v in entry['gamma_native_129'][:128]] + [130944]
                expected = struct.pack('<129I', *source_points)
                assert all(bytes(record[:516]) == expected for record in params['gamma']['records'])
    print(model.upper(), len(metadata_paths), 'single-filter files verified',
          f'({len(source_less)} without an R5 source: {",".join(sorted(source_less)[:4])}...)')

if __name__ == '__main__':
    template = load(ROOT/'tools/m4-adapter/m4-template.json')
    validate_library('c2', '.a7look', 'A7Look /2', template)
    validate_library('m4', '.json', 'camera-look v2', template)
