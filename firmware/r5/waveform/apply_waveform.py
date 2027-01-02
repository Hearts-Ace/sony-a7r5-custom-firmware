#!/usr/bin/env python3
"""Apply waveform-display-v2 (with 4.74 ASP2 cropped-metering bridge) onto built AP/CP."""
from pathlib import Path
import argparse
import json
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from patch import patch_ap, patch_cp, CP_ASPECT_DESC_MAGIC_V2

ASPECT_CP_SEQUENCE_VA = 0x01a39498


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock-ap', type=Path, required=True)
    parser.add_argument('--stock-cp', type=Path, required=True)
    parser.add_argument('--ap', type=Path, required=True)
    parser.add_argument('--cp', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)

    ap_after, ap_audit = patch_ap(
        args.ap.read_bytes(),
        args.stock_ap.read_bytes(),
        out / 'ap-assembly',
    )
    assert ap_audit['reverse_exact'] is True
    args.ap.write_bytes(ap_after)
    (out / 'ap_audit.json').write_text(json.dumps(ap_audit, ensure_ascii=False, indent=2) + '\n')

    cp_meta = json.loads((args.cp.parent / 'build.json').read_text())
    veneers = [int(cp_meta['symbols'][f'wfm2_cp_veneer_{i}'], 0) for i in range(5)]
    cp_after, cp_audit = patch_cp(
        args.cp.read_bytes(),
        args.stock_cp.read_bytes(),
        out / 'cp-assembly',
        aspect_desc=(CP_ASPECT_DESC_MAGIC_V2, ASPECT_CP_SEQUENCE_VA),
        veneers=veneers,
    )
    assert cp_audit['reverse_exact'] is True
    assert cp_audit['code_bytes'] <= 16384
    args.cp.write_bytes(cp_after)
    (out / 'cp_audit.json').write_text(json.dumps(cp_audit, ensure_ascii=False, indent=2) + '\n')

    summary = {
        'passed': True,
        'ap_target_sha256': ap_audit['target_sha256'],
        'ap_code_bytes': ap_audit['code_bytes'],
        'ap_bss_bytes': ap_audit['bss_bytes'],
        'ap_prev_set_string_va': hex(ap_audit['prev_set_string_va']),
        'cp_target_sha256': cp_audit['target_sha256'],
        'cp_code_bytes': cp_audit['code_bytes'],
        'cp_loader_bytes': cp_audit['loader_bytes'],
        'cp_aspect_desc': {
            'va': hex(cp_audit['aspect_desc_va']),
            'magic': hex(cp_audit['aspect_desc_magic']),
            'base': hex(cp_audit['aspect_desc_base']),
        },
    }
    (out / 'summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(summary, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
