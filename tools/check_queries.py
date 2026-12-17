"""Test compound inputs, real 0x06 assembly, CPU DMA scheduler and interrupt."""
import sys, hashlib, json, struct
from pathlib import Path
from check_touch import ROOT, HEADER, MOVE, STOP, reply, v

def run(stock):
    old,new=[(ROOT/f'src/dist/GTE_ALL_EXP0{i}.bin').read_bytes() for i in (60,64)]
    assert hashlib.sha256(old).hexdigest()=='a46d4851a30c9459734eadee9476e6900a7f219ce32141fcb3db295ccc806ad9'
    def board(image=new,index=2,fn=False):
        b=v.Board(image,stock,index,False)
        b.w32(0x40020410,0 if fn else 0x1000)
        b.u.emu_start(0x08022e05,0x08022e1e,count=1000)
        b.request(11,bytes(2))
        b.u.mem_write(0x20000584,bytes(8))
        b.u.mem_write(0x20000441,b'\x05')
        b.w16(0x200006c0,100)
        b.w16(0x200006c4,100)
        b.w32(0x20000448,5040)
        return b
    def rec(tag,arg):
        return struct.pack('<BH',tag,arg)
    def send(b,cmd):
        b.request(4,HEADER+cmd,1)
    def transmit(b,tail):
        b.u.mem_write(0x20000441,b'\x06')
        b.call(0x08021a00)
        size=48+len(tail)
        v.dma_cycle(b,6,size)
        actual=b.read(0x20001000,size)
        assert actual[45:-3]==tail
        assert actual==v.frame(6,actual[6:-3],1,actual[4])
    q=rec(34,4096)
    ans=rec(34,0x700)
    reverse=rec(46,0x700)
    back=rec(46,4096)
    for i in range(6):
        for fn in (False,True):
            a,b=[board(img,i,fn) for img in (old,new)]
            active=i==2 and not fn
            caps=bytearray(a.prepare(1,41)[6:-3])
            if active:
                caps[4]|=2
                caps[5]|=32
            assert b.prepare(1,41)[6:-3]==caps
            for mid,n in ((5,105),(6,48),(8,210),(40,44),(63,74)):
                assert b.prepare(mid,n)==a.prepare(mid,n)
            send(b,q+reverse)
            assert reply(b)==(ans+back if active else b'')
            assert b.r16(0x200006c4)==100
    for image,goal in ((old,100),(new,300)):
        b=board(image)
        send(b,q+MOVE)
        assert b.r16(0x200006c4)==goal
        if goal==300:
            b.call(0x08021c94)
            assert b.read(0x200006b4,1)==bytes([2])
            transmit(b,ans)
            send(b,reverse+rec(29,4096+40*4)+bytes(2))
            assert b.r16(0x200006c4)==40
            assert b.read(0x200006b4,1)==bytes([4])
            transmit(b,back)
            send(b,q+STOP)
            transmit(b,b'\x1c\x01'+ans)
            transmit(b,b'')
    for num in range(1,6):
        for stop in (False,True):
            b=board()
            send(b,q*num+(STOP if stop else b''))
            transmit(b,(b'\x1c\x01' if stop else b'')+ans*min(num,4))
            transmit(b,b'')
    b=board()
    last=0x700
    for pos in range(501):
        b.w16(0x200006c0,pos)
        distance=int.from_bytes(b.prepare(5,105)[26:28],'little')
        assert distance<=last
        last=distance
        send(b,rec(34,4096+4*pos)+rec(46,distance))
        tail=reply(b)
        assert tail[:4]==rec(34,distance)+bytes([46]) and len(tail)==6
        target=int.from_bytes(tail[4:],'little')
        assert 4096<=target<=4096+4*pos and target%4==0
        b.w16(0x200006c0,(target-4096)//4)
        assert int.from_bytes(b.prepare(5,105)[26:28],'little')==distance
        assert b.r16(0x200006c4)==100 and b.read(0x20000442,1)==b'\0'
    for state in (8,9,10):
        b=board()
        b.u.mem_write(0x20000441,bytes([state]))
        send(b,q+MOVE)
        assert b.r16(0x200006c4)==100 and reply(b)==b''
    b=board()
    send(b,q)
    b.request(11,bytes(2))
    assert reply(b)==b''
    print(json.dumps(dict(profiles_and_boot_modes=12,encoder_cases=501,dma_frames=24,
                     compound_target_060=100,compound_target_064=300,reverse_target_064=40,
                     scope='Synthetic ARM only, no evidence of queries at camera touch time'),indent=2))

if __name__=='__main__':
    if not __debug__:raise SystemExit('Enable assertions')
    run(Path(sys.argv[1]).read_bytes())
