#!/usr/bin/env python3
"""Apply 4.77 AI Auto + A-mount LA-EA5 AF overlays onto built AP/CP components."""
from pathlib import Path
import argparse
import json
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from af_port.af_overlay import load_or_extract_donor, patch_ap_af, patch_cp_auto


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock-ap', type=Path, required=True)
    parser.add_argument('--stock-cp', type=Path, required=True)
    parser.add_argument('--stock-n8', type=Path, required=True)
    parser.add_argument('--a7cr-dat', type=Path, required=True)
    parser.add_argument('--donor-cache', type=Path, required=True)
    parser.add_argument('--ap', type=Path, required=True)
    parser.add_argument('--cp', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    donor = load_or_extract_donor(args.a7cr_dat.expanduser().resolve(), args.donor_cache.expanduser().resolve())

    ap_after, ap_audit = patch_ap_af(
        args.ap.read_bytes(),
        args.stock_ap.read_bytes(),
        donor['appFw'],
    )
    assert ap_audit['reverse_exact'] is True
    args.ap.write_bytes(ap_after)
    (out / 'ap_af_audit.json').write_text(json.dumps(ap_audit, ensure_ascii=False, indent=2) + '\n')

    cp_after, cp_audit = patch_cp_auto(
        args.cp.read_bytes(),
        args.stock_cp.read_bytes(),
        args.stock_n8.read_bytes(),
        donor['cp'],
    )
    assert cp_audit['reverse_exact'] is True
    args.cp.write_bytes(cp_after)
    (out / 'cp_auto_audit.json').write_text(json.dumps(cp_audit, ensure_ascii=False, indent=2) + '\n')

    summary = {
        'passed': True,
        'ap_target_sha256': ap_audit['target_sha256'],
        'ap_auto_sender_va': ap_audit['ap_auto_sender_va'],
        'ap_patch_count': ap_audit['patch_count'],
        'ap_total_bytes': ap_audit['total_bytes'],
        'cp_target_sha256': cp_audit['target_sha256'],
        'cp_patch_count': cp_audit['patch_count'],
        'cp_total_bytes': cp_audit['total_bytes'],
    }
    (out / 'summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(summary, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
