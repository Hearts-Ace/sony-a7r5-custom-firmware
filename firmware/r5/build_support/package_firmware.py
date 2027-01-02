#!/usr/bin/env python3
"""Stream a fully verified local 5.19 DAT from the original archive.

Only the final DAT and replacement members are stored. No second complete TAR,
FDAT plaintext or previous custom-firmware archive is created or consumed.
"""
from pathlib import Path
import argparse
import json
import sys
import tarfile

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE / 'lib'), str(HERE / 'templates'), str(HERE.parent)]
from prepare_templates import build_templates
from image_io import digest_stream, update_sum
from overlay import Overlay
from stock_inputs import identity, load_inputs, save, sha
import package
from freeze_sources import check
from validation465 import load_validation, match_components
from af_port.af_overlay import patch_ap_dmm


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('inputs', 'build', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--reference-dat', type=Path, help='Regenerate and compare every output byte to an existing read-only DAT')
    parser.add_argument('--strict-component-hashes', action='store_true', help='Require component SHA256 to match author validation.lock.json exactly')
    args = parser.parse_args()
    assert __debug__, 'Do not run with python -O'
    check()
    validation = load_validation(HERE.parent / 'validation.lock.json')
    config = load_inputs(args.inputs, signing=True)
    report = json.loads((args.build / 'build.json').read_text())
    component_hash_diffs = match_components(validation, report['components'], strict=args.strict_component_hashes)
    assert report['passed'] and report['version'] == '5.26'
    assert set(report['partitions']) == {'nflasha3', 'nflasha5', 'nflasha8', 'nflasha15'}
    for name, row in report['partitions'].items():
        assert identity(args.build / 'partitions' / name) == row
    out = args.output.resolve()
    source = HERE.parent
    if out.exists() or out == source or out.is_relative_to(source) or source.is_relative_to(out):
        parser.error('Output must be a new directory outside the source distribution')
    out.mkdir(parents=True)
    evidence, inputs = out / 'evidence', out / 'work' / 'inputs'
    evidence.mkdir()
    inputs.mkdir(parents=True)
    for key, name in {'original_dat': 'original.DAT', 'original_fdat': 'original.fdat',
        'updater': 'updater.img', 'public_key': 'public.pem',
        'sony_public_key': 'sony_public.pem', 'private_key': 'private.pem'}.items():
        if key in config:
            (inputs / name).symlink_to(config[key])
    if 'stock_fdat_prefix' in config and 'original_fdat' not in config:
        # Only the header and the updater precede the verified TAR view.
        (inputs / 'original.fdat').symlink_to(config['stock_fdat_prefix'])
    replacements = {'0700_part_image/dev/' + name: args.build / 'partitions' / name
        for name in report['partitions']}
    with config['original_tar'].open('rb') as source_stream, tarfile.open(fileobj=source_stream, mode='r:') as archive:
        members = archive.getmembers()
        by_name = {member.name: member for member in members}
        assert len(by_name) == len(members)
        sum_name = '0701_part_image_sum/part_image.sum'
        mapping = {'dev/' + name: args.build / 'partitions' / name for name in report['partitions']}
        text, changes = update_sum(archive.extractfile(sum_name).read().decode('ascii'), mapping,
            {key: path.stat().st_size for key, path in mapping.items()})
        assert len(changes) == 4
        sums = out / 'part_image.sum'
        sums.write_text(text)
        replacements[sum_name] = sums
        ap_dmm_name = '0800_appli/setting/DmmCfg.bin'
        ap_dmm_out = out / 'DmmCfg.bin'
        ap_dmm_out.write_bytes(patch_ap_dmm(archive.extractfile(ap_dmm_name).read()))
        replacements[ap_dmm_name] = ap_dmm_out
        appli_sum_name = '0801_appli_sum/appli.sum'
        appli_text, appli_changes = update_sum(
            archive.extractfile(appli_sum_name).read().decode('ascii'),
            {'setting/DmmCfg.bin': ap_dmm_out},
            {'setting/DmmCfg.bin': ap_dmm_out.stat().st_size},
        )
        assert len(appli_changes) == 1
        appli_sums = out / 'appli.sum'
        appli_sums.write_text(appli_text)
        replacements[appli_sum_name] = appli_sums
    tpl_replacements, tpl_manifest = build_templates(config['original_tar'], out / 'templates')
    assert tpl_manifest['passed'] and tpl_manifest['count'] == 12
    replacements.update(tpl_replacements)
    ranges = []
    for name, path in sorted(replacements.items(), key=lambda item: by_name[item[0]].offset_data):
        member = by_name[name]
        assert member.isfile() and path.stat().st_size == member.size
        ranges.append((member.offset_data, member.offset_data + member.size, path))
    overlay = Overlay(config['original_tar'], ranges)
    with overlay.open('rb') as stream:
        archive_sha = digest_stream(stream)
    facts = []
    with config['original_tar'].open('rb') as stock, tarfile.open(fileobj=stock, mode='r:') as original, \
            overlay.open('rb') as stream, tarfile.open(fileobj=stream, mode='r:') as result:
        assert [member.get_info() for member in original.getmembers()] == [member.get_info() for member in result.getmembers()]
        for member in members:
            if not member.isfile():
                continue
            before = digest_stream(original.extractfile(member))
            after = digest_stream(result.extractfile(member))
            assert after == (sha(replacements[member.name]) if member.name in replacements else before)
            facts.append(dict(member=member.name, sha256=after, changed_from_stock=before != after))
    archive_receipt = dict(passed=True, output_sha256=archive_sha, changed_members=list(replacements),
        members=facts, original_headers_padding_trailer_preserved=True,
        previous_custom_firmware_input=False,
        factory_defaults_and_backup_sum_unchanged=False)
    expected_changed = {'0700_part_image/dev/' + name for name in ('nflasha3','nflasha5','nflasha8','nflasha15')}
    expected_changed.update({'0701_part_image_sum/part_image.sum', '0800_appli/setting/DmmCfg.bin', '0801_appli_sum/appli.sum'})
    expected_changed.update(tpl_replacements.keys())
    assert {row['member'] for row in facts if row['changed_from_stock']} == expected_changed
    assert set(replacements) == expected_changed
    save(evidence / 'archive_verification_472.json', archive_receipt)
    package.ROOT = out / 'work'
    package.OUT = out
    package.TAR = overlay
    package.VERSION = '5.26'
    package.TAG = '472'
    package.NAME = 'BODYDATA.DAT'
    package.REFERENCE_DAT = args.reference_dat.expanduser().resolve() if args.reference_dat else None
    package.components = lambda: dict(upstream_commit='086df3b1e33dfa0206553ac2bb003535c58ddb80', components=report['components'])
    original_digest = package.digest_file
    package.digest_file = lambda path: archive_sha if path is overlay else original_digest(path)
    package.build_package()
    receipt = json.loads((out / 'verification.json').read_text())
    status = validation.get('release_status', 'reviewed_offline')
    receipt.update(state=('OFFLINE_SIGNED_UNVERIFIED_CANDIDATE' if status == 'unverified_candidate'
                          else 'OFFLINE_VERIFIED_LOCAL_PACKAGE_CAMERA_UNTESTED'),
        release_status=status,
        open_owner_boundaries=[key for key, gate in validation['owner_handoff'].items() if not gate['passed']],
        source='Original R5 4.00 and reviewed source patches', previous_custom_firmware_input=False,
        exact_five_member_scope_verified=False, AWB_white_priority=97, AWB_ambience=-1, template_awb_st_fl23_merged=True,
        source_component_hashes=report['components'],
        component_hash_diffs=component_hash_diffs,
        validation_receipt_sha256=sha(HERE.parent / 'validation.lock.json'),
        factory_defaults_and_backup_sum_unchanged=False,
        device_acceptance_tested=False)
    save(out / 'verification.json', receipt)
    check()
    print(json.dumps(dict(passed=True, version='5.26', output_sha256=receipt['output_sha256'],
        all_plaintext_verified=True, camera_io=False), ensure_ascii=False))


if __name__ == '__main__':
    main()
