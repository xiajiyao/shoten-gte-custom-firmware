"""Run synthetic mixed AF packets against the actual ARM images, without hardware."""
import hashlib
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'src'))
import verify as v

HEADER = bytes.fromhex('00 00 19 83 00 00 28 00 00 00 41 00 00')
MOVE = bytes.fromhex('1d b0 14 00 00')
STOP = b'\x1c'
PREFIXES = [bytes.fromhex(x) for x in (
    '22 00 10', '2e 10 00', '1d 00 10 00 05', '1d 00 10 00 07',
    '1f' + '00'*13, '3c' + '00'*7, '22 00 10 2f 01 00 1d 00 10 00 00')]
NEGATIVE = [bytes.fromhex(x) for x in (
    '22 1c 00', '2e 00 1c', '22 1c', '1f 00 1c', '3c 1c', 'ee 1c',
    '22 00 10 ee 1c', '22 00 10 1d 1c 00 00 00', '22 00 10 1d b0 14 00 00')]


def reply(b):
    b.u.mem_write(0x20000441, b'\x06')
    b.call(0x08021a00)
    b.call(0x080221b4,(6,b.r16(0x2000058a)))
    n=b.r16(0x2000058a)
    frame=b.read(b.r32(0x400264c4),n)
    assert frame[0]==240 and frame[5]==6 and frame[-1]==85 and int.from_bytes(frame[1:3],'little')==n
    assert int.from_bytes(frame[-3:-1],'little')==sum(frame[1:-3])&65535
    b.u.mem_write(0x20000584, bytes(8))
    return frame[45:-3]


def drive(b):
    b.request(4, HEADER + MOVE, 1)
    b.call(0x08021c94)
    assert b.read(0x20000442, 1) == b'\x03'
    assert b.r16(0x200006c4) == 300


def run(stock):
    assert hashlib.sha256(stock).hexdigest() == v.build.STOCK_HASH
    results = {}
    for version, digest in (
        (64,'c3f5d21632c50a9892082181bc3f6395a6caa60e98c2efe584c37af6567fb726'),
        (55,'01abe933e35a26572aa3fac63c741d69ae3bda55023a74de35796c9ade94373c'),
        (56,'e53271a57c4fd509944b335d60a3ad2be4846bc2de944c8bd278fc9a9e2a4794'),
        (58,'b74d8ebb6948eb7fdb17a35e0ade7f974d7876255c200321bc1aadcb08f43255')):
        folder = ROOT / ('src/dist' if version >= 58 else f'release/v0.{version}-exp')
        image = (folder / f'GTE_ALL_EXP0{version}.bin').read_bytes()
        assert hashlib.sha256(image).hexdigest() == digest
        counts = dict(mixed_stop_ack=0, mixed_stop_missed=0, normal_stop_ack=0, no_false_stop=0)
        for i in range(len(v.build.LENSES)):
            for state in (5,6):
                for data, kind in ([(x+STOP,'mixed') for x in PREFIXES] +
                                   [(x,'negative') for x in NEGATIVE] +
                                   [(STOP,'normal'), (b'\x2f\x00\x00'+STOP,'normal')]):
                    b = v.Board(image, stock, i)
                    b.u.mem_write(0x20000441, bytes([state]))
                    b.w16(0x200006c0,100)
                    b.w32(0x20000448,5040)
                    drive(b)
                    b.request(4, HEADER + data, 1)
                    extra=b''
                    if version==64 and i==2 and len(data)>=3:
                        if data[0]==0x22:extra=bytes.fromhex('22 00 07')
                        if data[0]==0x2e:
                            extra=bytes.fromhex('2e 00 10' if data[2]==0x1c else '2e d0 17')
                    if kind == 'normal' or (kind == 'mixed' and version >= 58):
                        assert (b.r32(0x4000043c), b.r32(0x40000440)) == (8500,8500)
                        assert reply(b) == STOP+b'\x01'+extra
                        assert reply(b) == b''
                        drive(b)
                        counts[kind+'_stop_ack'] += 1
                    else:
                        assert b.read(0x20000442,1) == b'\x03'
                        assert b.r16(0x200006c4) == 300
                        assert reply(b) == extra
                        counts['no_false_stop' if kind == 'negative' else 'mixed_stop_missed'] += 1
        results[version] = counts
    print(json.dumps(dict(scope='Synthetic ARM only. No camera trace or hardware.', results=results), indent=2))


if __name__ == '__main__':
    if not __debug__:
        raise SystemExit('Assertions must be enabled')
    run(Path(sys.argv[1]).read_bytes())
