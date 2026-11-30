#!/usr/bin/env python3
"""Rebuild .56, compare the frozen release, and run CPU checks; never flash USB."""
import argparse
import hashlib
import importlib.metadata
import json
from pathlib import Path
import subprocess
import sys

from prepare_baselines import prepare

ROOT = Path(__file__).resolve().parents[1]
EXPECTED_SHA256 = 'e53271a57c4fd509944b335d60a3ad2be4846bc2de944c8bd278fc9a9e2a4794'
EXPECTED_SIZE = 32524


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
    image = (ROOT / 'src/dist/GTE_ALL_EXP056.bin').read_bytes()
    released = (ROOT / 'release/v0.56-exp/GTE_ALL_EXP056.bin').read_bytes()
    if (len(image) != EXPECTED_SIZE or hashlib.sha256(image).hexdigest() != EXPECTED_SHA256
            or image != released):
        raise SystemExit('Rebuilt .56 differs from the frozen release; refusing verification claim.')
    subprocess.run([sys.executable, str(ROOT / 'src/verify.py'), str(stock)], check=True, cwd=ROOT)
    report = json.loads((ROOT / 'src/dist/verification.json').read_text())
    if report.get('status') != 'PASS' or report.get('check_count') != 8402:
        raise SystemExit('Unexpected verification result; inspect src/dist/verification.json.')
    print('PASS: byte-identical .56 release, four historical hashes, 8402 CPU checks. No hardware accessed.')


if __name__ == '__main__':
    main()
