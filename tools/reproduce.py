#!/usr/bin/env python3
"""Reproduce the 0.64 prerelease and run CPU checks without accessing USB."""
import argparse
import hashlib
import importlib.metadata
import json
from pathlib import Path
import subprocess
import sys
import shutil
import tempfile

from prepare_baselines import prepare

ROOT = Path(__file__).resolve().parents[1]
EXPECTED_SHA256 = 'c3f5d21632c50a9892082181bc3f6395a6caa60e98c2efe584c37af6567fb726'
EXPECTED_SIZE = 34032


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock', type=Path, default=ROOT / 'vendor/Ver.04.bin')
    args = parser.parse_args()
    for package, expected in [('ziglang', '0.17.1'), ('unicorn', '2.1.4')]:
        actual = importlib.metadata.version(package)
        if actual != expected:
            raise SystemExit(f'{package}: expected {expected}, found {actual}; install requirements.txt.')
    stock = args.stock.resolve()
    if not stock.is_file():
        raise SystemExit('Stock input missing. Run python3 tools/fetch_stock.py or pass --stock.')
    prepare(stock)
    subprocess.run([sys.executable, str(ROOT / 'src/build.py'), str(stock)], check=True, cwd=ROOT)
    image = (ROOT / 'src/dist/GTE_ALL_EXP064.bin').read_bytes()
    if len(image) != EXPECTED_SIZE or hashlib.sha256(image).hexdigest() != EXPECTED_SHA256:
        raise SystemExit('Unexpected 0.64 firmware; refusing verification claim.')
    subprocess.run([sys.executable, str(ROOT / 'src/verify.py'), str(stock)], check=True, cwd=ROOT)
    report = json.loads((ROOT / 'src/dist/verification.json').read_text())
    if report.get('status') != 'PASS' or report.get('check_count') != 8402:
        raise SystemExit('Unexpected verification result; inspect src/dist/verification.json.')
    published = ROOT / 'release/v0.64-exp/GTE_ALL_EXP064.bin'
    if published.read_bytes() != image:
        raise SystemExit('Rebuilt image differs from published 0.64.')
    # The public source archive does not contain private lab commit history.
    # Reconstruct only the three synthetic test baselines, outside the checkout.
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        for name in ('build.py','entries.S','patch.c','patch.ld'):
            shutil.copyfile(ROOT/'src'/name, base/name)
        for version in (63,60,58):
            patch = ROOT/f'history/compare/to-0.{version}.patch'
            subprocess.run(['git','apply','-p2',str(patch)],cwd=base,check=True)
            subprocess.run([sys.executable,str(base/'build.py'),str(stock)],check=True,cwd=base)
            name = f'GTE_ALL_EXP0{version}.bin'
            shutil.copyfile(base/'dist'/name, ROOT/'src/dist'/name)
    queue = subprocess.check_output([sys.executable, str(ROOT / 'tools/check_queue.py'), str(stock)], cwd=ROOT)
    (ROOT / 'src/dist/queue.json').write_bytes(queue)
    queries = subprocess.check_output([sys.executable, str(ROOT / 'tools/check_queries.py'), str(stock)], cwd=ROOT)
    (ROOT / 'src/dist/queries.json').write_bytes(queries)
    capture = subprocess.check_output([sys.executable, str(ROOT / 'tools/check_capture.py'), str(stock)], cwd=ROOT)
    (ROOT / 'src/dist/capture.json').write_bytes(capture)
    result = subprocess.check_output([sys.executable, str(ROOT / 'tools/check_touch.py'), str(stock)], cwd=ROOT)
    (ROOT / 'src/dist/touch.json').write_bytes(result)
    print('PASS: 0.64 release hash, queue, query, capture and mixed Stop comparisons, four historical hashes, 8402 CPU checks. No hardware accessed.')


if __name__ == '__main__':
    main()
