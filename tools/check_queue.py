"""Run compiled foreground scheduler, RX gate and DMA IRQ on synthetic frames."""
import hashlib
import itertools
import json
from pathlib import Path
import sys

from check_touch import ROOT, HEADER, STOP, drive, v
from reproduce import EXPECTED_SHA256

HASHES = {63: '7056b63cc4676edb3016e4634ae771b65cdcd400b40b6984a106442ecea6f9a1',
          64: EXPECTED_SHA256}
IRIS, CAPTURE, QUERY = 0x1b, 0x28, 0x19
TX, RX, READY = 0x20000584, 0x20000590, 0x20000690
STATE, STATUS, TIMER = 0x20000441, 0x20000443, 0x20000434


class Loop(v.Board):
    def __init__(self, image, stock, profile=2):
        super().__init__(image, stock, profile)
        self.write8(STATE, 5)
        self.u.mem_write(TX, bytes(12))
        self.sent = []
        self.params = []

    def write8(self, addr, val):
        self.u.mem_write(addr, bytes([val]))

    def byte(self, addr):
        return self.read(addr, 1)[0]

    def step(self, ticks=1000):
        if self.byte(TX)==2:
            self.w32(0x40026404, 0x08000000)
            self.call(0x08020658)
            assert self.byte(TX)==3
        self.w32(TIMER, ticks)
        self.w16(TX+2, 6)
        self.call(0x08022e20, until=0x08022e5e)
        if self.byte(TX)==2:
            n=self.r32(0x400264bc)
            addr=self.r32(0x400264c4)
            assert addr in (0x20001000, 0x20000484) and n==self.r16(TX+6)
            data=self.read(addr, n)
            assert data[0]==0xf0 and data[-1]==0x55 and data[5]==self.byte(TX+4)
            assert int.from_bytes(data[1:3],'little')==n
            assert int.from_bytes(data[-3:-1],'little')==sum(data[1:-3])&65535
            self.sent.append(data)
            self.params.append(self.byte(TX+5))

    def deliver(self, mid, ticks=0, param=0, packet=None):
        assert not self.byte(READY)
        if packet is None:
            payload=bytes([param])+(bytes.fromhex('12 00 12')+bytes(6) if mid==IRIS else b'')
            packet=v.frame(mid,payload)
        self.u.mem_write(RX,packet)
        self.write8(READY,2)
        self.step(ticks)
        assert self.read(RX,len(packet))==packet

    def drain(self):
        for _ in range(48):
            self.step()
        assert not any((self.byte(TX),self.byte(TX+1),self.r16(TX+6),self.byte(READY)))
        return [f[5] for f in self.sent]


def run(stock):
    assert hashlib.sha256(stock).hexdigest()==v.build.STOCK_HASH
    images={}
    for version,digest in HASHES.items():
        img=(ROOT/f'src/dist/GTE_ALL_EXP0{version}.bin').read_bytes()
        assert hashlib.sha256(img).hexdigest()==digest
        images[version]=img
    timings=[0,1,10,19,20,21,60]
    replay={}
    for version,img in images.items():
        replay[version]={}
        for delay in timings:
            b=Loop(img,stock)
            b.deliver(IRIS)
            b.deliver(CAPTURE,delay)
            ids=b.drain()
            assert ids==([CAPTURE] if version==63 and delay<20 else [IRIS,CAPTURE])
            replay[version][delay]=[hex(i) for i in ids]

    pairs=bursts=0
    for profile in range(6):
        for a,c in itertools.product([IRIS,CAPTURE,QUERY],repeat=2):
            for delay in timings:
                b=Loop(images[64],stock,profile)
                b.deliver(a,param=1)
                b.deliver(c,delay,param=2)
                assert b.drain()==[a,c] and b.params==[1,2]
                pairs+=1
        b=Loop(images[64],stock,profile)
        seq=[IRIS,CAPTURE,QUERY,QUERY,CAPTURE,IRIS]
        for k,mid in enumerate(seq):
            b.deliver(mid,param=k)
            assert b.byte(READY)==(3 if k==5 else 0)
        assert b.drain()==seq and b.params==list(range(6))
        bursts+=1

    # A 05/06 status pair must not lose either frame or replace a pending query.
    for before in (True,False):
        b=Loop(images[64],stock)
        if before:
            b.write8(STATUS,1)
        b.deliver(IRIS)
        if not before:
            b.write8(STATUS,1)
        b.deliver(CAPTURE)
        assert b.drain()==([5,6,IRIS,CAPTURE] if before else [IRIS,CAPTURE,5,6])

    b=Loop(images[64],stock)
    b.deliver(IRIS)
    b.deliver(QUERY,packet=v.frame(QUERY,b'\0')[:-1]+b'\0')
    assert b.drain()==[IRIS]
    b=Loop(images[64],stock)
    b.deliver(IRIS)
    b.deliver(0x3d)
    assert b.byte(READY)==3 and b.drain()==[IRIS,0x3d]
    b=Loop(images[64],stock)
    b.deliver(IRIS)
    b.deliver(QUERY)
    b.deliver(0x16)
    assert b.byte(STATE)==10 and b.byte(TX+4)==0x16 and b.r32(TX+8)==300000
    b=Loop(images[64],stock)
    b.w16(0x200006c0,100)
    b.w32(0x20000448,5040)
    drive(b)
    b.deliver(IRIS)
    b.deliver(CAPTURE)
    b.deliver(4,packet=v.frame(4,HEADER+bytes.fromhex('22 00 10')+STOP,1))
    assert b.byte(READY)==0 and (b.r32(0x4000043c),b.r32(0x40000440))==(8500,8500)
    b.write8(STATUS,1)
    assert b.drain()==[IRIS,CAPTURE,5,6]
    assert b.sent[-1][45:-3]==bytes.fromhex('1c 01 22 00 07')
    # Repeated cycles without a collision must match .63 byte for byte.
    # These are protocol commands with injected targets, not touch events.
    cycles=[]
    for version in (63,64):
        b=Loop(images[version],stock)
        b.w16(0x200006c0,100)
        b.w32(0x20000448,5040)
        for k,goal in enumerate([300,40,300]):
            b.deliver(3,packet=v.frame(3,HEADER,1,k))
            move=b'\x1d'+(4096+4*goal).to_bytes(2,'little')+bytes(2)
            b.deliver(4,packet=v.frame(4,HEADER+bytes.fromhex('22 00 10')+move,1,k))
            assert b.r16(0x200006c4)==goal
            b.write8(STATUS,1)
            assert b.drain()==[5,6]*(k+1)
        cycles.append(b.sent)
    assert cycles[0]==cycles[1]
    b=Loop(images[64],stock)
    b.write8(0x20000446,1)
    b.deliver(QUERY)
    b.deliver(CAPTURE)
    assert b.drain()==[CAPTURE]  # Fn mode explicitly keeps original scheduler.
    b=Loop(images[64],stock)
    b.deliver(QUERY)
    b.deliver(CAPTURE,20)
    b.deliver(IRIS,21)
    assert b.byte(TX)==2 and b.byte(READY)==0
    assert b.drain()==[QUERY,CAPTURE,IRIS]
    return dict(status='PASS',normal_cycle_frames_equal=len(cycles[0]),
                fn_unchanged=True,arrival_during_dma=True,scope='Synthetic ARM timings only. No physical RX, camera tracking or motor model.',
                replay=replay,pair_cases=pairs,full_fifo_with_waiting_rx=bursts,
                status_pair_orderings=2,invalid_dropped=True,other_request_preserved=True,
                shutdown_priority=True,stop_and_G35_query_preserved=True)


if __name__=='__main__':
    if not __debug__:
        raise SystemExit('Assertions must be enabled')
    print(json.dumps(run(Path(sys.argv[1]).read_bytes()),indent=2))
