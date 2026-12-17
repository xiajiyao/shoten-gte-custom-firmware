"""Compare stock-dispatched capture and live feedback on the compiled lab images."""
from check_touch import ROOT, v, HEADER, STOP, reply
from pathlib import Path
from unicorn.arm_const import UC_ARM_REG_R4
import sys, json, hashlib

def clear(b):
    b.u.mem_write(0x20000584,bytes(8))

def compare(stock):
    old,new=[(ROOT/f'src/dist/GTE_ALL_EXP0{i}.bin').read_bytes() for i in (58,64)]
    assert hashlib.sha256(old).hexdigest()=='b74d8ebb6948eb7fdb17a35e0ade7f974d7876255c200321bc1aadcb08f43255'
    pairs=iris=stops=0
    for index in range(6):
        for option in (0x61,0xe1):
            a,b=[v.Board(img,stock,index) for img in (old,new)]
            for x in (a,b):
                clear(x)
                x.request(8,bytes([0xc2,option,0,0,0,12,98,2]))
                x.u.mem_write(0x20000441,b'\x05')
                clear(x)
            for pos in (0,1,7,50,100,200,300,490,500,100,0):
                for x in (a,b):
                    x.w16(0x200006c0,pos)
                live=b.prepare(5,105)
                prior=a.prepare(5,105)
                assert live[:29]==prior[:29] and live[30:-3]==prior[30:-3]
                assert a.prepare(6,48)==b.prepare(6,48)
                clear(b)
                b.request(40,b'\x00')
                snap=b.prepare(40,44)
                assert live[26:28]==snap[6:8] and live[29]==snap[9]
                assert snap[10:14]==live[30:34]
                assert snap[15:17]==(bytes(2) if option&128 else live[6:8])
                assert snap[17:38]==live[38:59]
                assert 128<=live[29]<=255
                if pos==0: assert live[29]==255 and snap[6:8]==b'\x00\x07'
                if pos==500: assert live[29]<255
                pairs+=1
            for reg in (0,1,2,3,4,5,255):
                for request in (live[6:8],b'\x00\x15'):
                    clear(b)
                    b.u.reg_write(UC_ARM_REG_R4,reg)
                    b.request(27,request*2+bytes(6))
                    assert b.r16(0x2000058a)==19 and b.read(0x20000588,1)==b'\x1b'
                    f=b.prepare(27,19)
                    assert f[5]==27 and f[6:10]==live[6:10] and not f[10] and f[15]&1
                    assert b.read(0x20000422,1)==bytes([index])
                    iris+=1
            clear(b)
            b.request(4,HEADER+STOP,1)
            assert reply(b)==STOP+b'\x01' and reply(b)==b''
            stops+=1
    print(json.dumps(dict(live_capture_pairs=pairs,normal_iris_no_flash=iris,
                          post_capture_stops=stops,scope='ARM only, no camera touch events or timing'),indent=2))

if __name__=='__main__':
    if not __debug__: raise SystemExit('Enable assertions')
    compare(Path(sys.argv[1]).read_bytes())
