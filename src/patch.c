/* Experimental SHOTEN GTE .04 extension. Not hardware-validated.
 * 0.64 serializes pending replies on the 0.63 G35 query baseline.
 * Calibration, PID gains, PWM timing and mechanical limits are retained.
 * Fixed addresses are accepted only for the exact stock SHA-256 in build.py.
 */
#include <stdint.h>
#include <stddef.h>
#include "profiles.h"

#define B(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define H(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define W(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define PTR(a) ((volatile uint8_t *)(uintptr_t)(a))
#define RX PTR(0x20000590)
#define TX PTR(0x20000484)
#define BIG PTR(0x20001000)
#define DMA_M0AR W(0x400264c4)
#define CTX ((volatile struct context *)(uintptr_t)0x20001200)
#define MAGIC 0x47544531u
#define STOCK_QUEUE ((void (*)(uint32_t,uint32_t,uint32_t,uint32_t))0x0802233du)
#define STOCK_MOTOR_STOP ((void (*)(void))0x08022089u)
#define FN_BOOT_MODE B(0x20000446)

enum { SLOTS = 4 };
struct query { uint8_t id, param; };
struct context {
    uint32_t magic;
    uint8_t file_selected, file_p0, file_p1, file_seq;
    uint8_t profile_seen, rx_invalid, capture_iris, reserved;
    uint32_t file_requests, focus_commands, unsupported_commands;
    uint32_t settle_since, settle_last, early_completions;
    uint16_t settle_anchor, settle_goal;
    uint8_t settling, settle_samples;
    uint8_t answer_bytes, answers[12];
    uint8_t head, used;
    struct query fifo[SLOTS];
};
_Static_assert(sizeof(struct context) <= 0x100, "context exceeds reservation");

static unsigned get16(const volatile uint8_t *p) { return p[0] | (unsigned)p[1]<<8; }
static void put16(volatile uint8_t *p,unsigned x) {p[0]=(uint8_t)x;p[1]=(uint8_t)(x>>8);}
static void zero(volatile uint8_t *p,unsigned n) {while(n--)*p++=0;}
static void copy(volatile uint8_t *d,const volatile uint8_t *s,unsigned n) {while(n--)*d++=*s++;}

static void ensure(void) {
    if(CTX->magic == MAGIC) return;
    zero(PTR(0x20001200),sizeof(struct context));
    unsigned idx=3;
    for(unsigned i=0;i<0x4000;i++) {
        unsigned v=B(0x0800c000+i);
        if(v==255)break;
        if(v<6)idx=v;
    }
    B(0x20000422)=(uint8_t)idx;
    CTX->profile_seen=(uint8_t)idx;
    CTX->magic=MAGIC;
}
static unsigned index_now(void) {ensure();unsigned x=B(0x20000422);return x<6?x:3;}
static const struct lens_profile *profile(void) {return &profiles[index_now()];}

static unsigned checksum(const volatile uint8_t *p,unsigned n) {
    unsigned sum=0;for(unsigned i=1;i+3<n;i++)sum+=p[i];return sum&65535;
}
static void finish(volatile uint8_t *p,unsigned n) {
    p[0]=0xf0;put16(p+1,n);put16(p+n-3,checksum(p,n));p[n-1]=0x55;
}
static int rx_valid(unsigned *n) {
    *n=get16(RX+1);
    if(RX[0]!=0xf0 || *n<9 || *n>256 || RX[*n-1]!=0x55) return 0;
    return get16(RX+*n-3)==checksum(RX,*n);
}

/* All positions remain in the stock protocol's 0x1000 + encoder*4 scale.
 * Mechanical travel in um is an explicitly documented unmeasured estimate.
 */
static unsigned limit(void) {unsigned x=H(0x20000450);return x<=500?x:500;}
static unsigned current(void) {unsigned x=H(0x200006c0),m=limit();return x<m?x:m;}

/* Stock TIM2 runs at 100 kHz in this exact image. The original main loop
 * samples the ADC-derived position before calling its motor poll. Observe
 * it at most once per nominal millisecond. A missed observation (>4 ms),
 * changed target, drift or leaving the original +/-3-count target tolerance
 * starts the settling window again. No "done" is inferred from time alone.
 */
static void settle_arm(unsigned now,unsigned goal,uint32_t tick) {
    CTX->settle_anchor=(uint16_t)now;CTX->settle_goal=(uint16_t)goal;
    CTX->settle_since=tick;CTX->settle_last=tick;
    CTX->settle_samples=1;CTX->settling=1;
}

void patch_motion_poll(void) {
    /* This hook also runs before protocol init and during homing. Do not
     * initialise the extension or change any such stock operation here. */
    if(CTX->magic!=MAGIC)return;
    unsigned state=B(0x20000441),run=B(0x20000442),dir=B(0x200006b4);
    unsigned m=limit(),now=H(0x200006c0),goal=H(0x200006c4);
    if((state!=5 && state!=6) || run!=3 || (dir!=2 && dir!=4) ||
       !m || now>m || goal>m) {CTX->settling=0;return;}
    int error=(int)goal-(int)now;
    if(error>3 || error< -3){CTX->settling=0;return;}
    uint32_t tick=W(0x2000043c);
    if(!CTX->settling || CTX->settle_goal!=goal) {settle_arm(now,goal,tick);return;}
    uint32_t gap=tick-CTX->settle_last;
    if(gap<100)return;
    int drift=(int)now-(int)CTX->settle_anchor;
    if(gap>400 || drift>1 || drift< -1) {settle_arm(now,goal,tick);return;}
    CTX->settle_last=tick;
    if(CTX->settle_samples<255)CTX->settle_samples++;
    if(tick-CTX->settle_since<1200 || CTX->settle_samples<8)return;
    STOCK_MOTOR_STOP();
    B(0x200006b4)=0;B(0x200006b6)=1;B(0x20000442)=0;
    CTX->settling=0;CTX->early_completions++;
    /* The existing pending Move event is assembled by the original normal
     * loop. A replacement, explicit Stop or power-down keeps its own path. */
}

/* Replaces only the original PID output clamp at 0x08021544.
 * The hash-locked stock image initializes base=5040; TIM3 ARR=8399, giving
 * 8400 timer counts. Full boost is 7056, or nominal 84% versus 60% baseline.
 * This is an output-demand ceiling, not a measured motor-speed increase.
 * Nothing here writes the PWM channels, timer configuration or PID gains.
 */
int patch_drive_limit(int demand) {
    unsigned base=W(0x20000448),cap;
    if(base>8400)base=8400;
    cap=base;
    unsigned state=B(0x20000441),run=B(0x20000442),dir=B(0x200006b4);
    unsigned m=limit(),now=H(0x200006c0),to=H(0x200006c4);
    if(base==5040 && H(0x4000042c)==8399 &&
       (state==5 || state==6) && run==3 && m && now<=m && to<=m) {
        int error=(int)to-(int)now;
        /* Boost only motion toward the target. A reverse/braking demand
         * keeps the exact original ceiling. */
        /* The unmodified PID subtracts TARGET from CURRENT, so its demand
         * has the opposite sign from the geometric error above. */
        if((error>0 && dir==2 && demand<0) ||
           (error<0 && dir==4 && demand>0)) {
            unsigned distance=error<0?(unsigned)-error:(unsigned)error;
            unsigned margin=now<m-now?now:m-now;
            if(distance>32 && margin>32) {
                unsigned band=distance-32;
                if(band>margin-32)band=margin-32;
                if(band>32)band=32;
                cap+=(2016u*band)/32u;
            }
        }
    }
    if(demand>(int)cap)return (int)cap;
    if(demand<-(int)cap)return -(int)cap;
    return demand;
}

static unsigned distance_mm(unsigned count) {
    unsigned m=limit();
    if(!count || !m)return 0;
    unsigned x=(count*4500u)/m;
    if(!x)return 0;
    unsigned lens=profile()->focal_mm10;
    return lens*(lens*100u+x)/(10u*x);
}

/* Same rigid-lens estimate for both channels. Keep -1 at infinity and
 * saturate at -128 rather than wrapping short distances to positive. */
static uint8_t coarse_distance(unsigned mm) {
    unsigned d=mm?(32000u+mm/2)/mm:1;
    return (uint8_t)(0u-(d>128?128:(d?d:1)));
}

static unsigned encode_distance(unsigned mm) {
    if(!mm)return 0x700;
    unsigned e=0,v=mm;while(v>1){v>>=1;e++;}
    unsigned q=mm<<(30-e),frac=0;
    for(unsigned i=0;i<6;i++) {
        uint64_t sq=(uint64_t)q*q;q=(unsigned)(sq>>30);frac<<=1;
        if(sq & ((uint64_t)1<<61)){q>>=1;frac|=1;}
    }
    int result=384+(int)(e*64+frac)-638;
    return result<0?0:result>0x700?0x700:(unsigned)result;
}
static unsigned distance_code(unsigned count) {return encode_distance(distance_mm(count));}
static unsigned count_for_distance(unsigned code) {
    if(code>=0x700)return 0;
    unsigned lo=0,hi=limit();
    while(lo<hi){unsigned mid=(lo+hi)/2;if(distance_code(mid)>code)lo=mid+1;else hi=mid;}
    return lo;
}

static void event(unsigned tag) {
    /* A newer target replaces the running move. Do not eventually acknowledge
     * every intermediate target as though it had been physically reached. */
    B(0x200006b7)=(uint8_t)tag;
    B(0x200006bc)=1;
}
static void target(int next,unsigned tag) {
    unsigned now=current(),m=limit();
    if(next<0)next=0;if((unsigned)next>m)next=(int)m;
    event(tag);
    H(0x200006c4)=(uint16_t)next;
    int err=next-(int)now;
    if(err<=3 && err>=-3) {
        /* Changing a software flag does not change the H-bridge outputs.
         * The stock stop brakes both PWM channels and clears PID history. */
        STOCK_MOTOR_STOP();
        B(0x200006b4)=0;B(0x200006b6)=1;B(0x20000442)=0;
    } else {
        unsigned dir=err>0?2:4;
        unsigned active=B(0x20000442),old_dir=B(0x200006b4);
        if(old_dir!=dir || (active!=2 && active!=3)) {
            /* The stock state 2 selects the physical direction and resets
             * its movement timers. State 1 is only a wait, not a start. */
            STOCK_MOTOR_STOP();
            B(0x20000442)=2;
        }
        B(0x200006b4)=(uint8_t)dir;B(0x200006b6)=0;
        W(0x20000430)=10000; /* same movement watchdog interval as stock */
    }
}

static void apply_rows(volatile uint8_t *f,unsigned a,unsigned b) {
    const struct lens_profile *p=profile();
    unsigned m=limit(),ext=m?(current()*4500u)/m:0;
    unsigned focal=p->actual_mm10*100u;
    unsigned mantissa=((p->xpd_mm10*100u+ext)*1024u+focal/2)/focal;
    if(mantissa>2047)mantissa=2047;
    zero(f+a,6);zero(f+b,6);
    f[b]=(uint8_t)(0x20u|(mantissa>>8));f[b+1]=(uint8_t)mantissa;
}
/* The G35 lab profile negotiates these two records as a pair. The
 * registration session, every other lens and all motor limits stay stock
 * relative to 0.60. No new trajectory is inferred from a lookup. */
static int g35_queries(void) {
    return !FN_BOOT_MODE && index_now()==2;
}

static void capability(void) {
    /* Advertise only implemented channels. Record IDs share this bitmap. */
    volatile uint8_t *p=PTR(0x2000001e);zero(p,32);
    if(g35_queries()) {p[4]|=0x02u;p[5]|=0x20u;} /* 0x22, 0x2e */
    const uint8_t ids[]={1,2,3,4,5,6,7,8,9,10,11,12,13,16,22,25,27,28,29,40,58,59,61,63};
    for(unsigned i=0;i<sizeof(ids);i++){unsigned n=ids[i]-1;p[n/8]|=1u<<(n%8);}
}
static void descriptions(void) {
    const struct lens_profile *p=profile();
    capability();
    volatile uint8_t *m7=PTR(0x20000041);
    m7[6]=1; m7[12]=0x64; /* experimental version 0.64, not an official .05 */
    put16(m7+15,0xc563u+index_now());
    volatile uint8_t *m8=PTR(0x20000081);
    m8[15]=1; /* native single-position feedback; no eight-sample trace claim */
    m8[19]=0xa1; /* full-frame, existing 105-byte normal status */
    m8[38]&=(uint8_t)~1u;
    volatile uint8_t *m5=PTR(0x2000019e);
    m5[65]&=(uint8_t)~3u;
    apply_rows(m5,38,44);apply_rows(PTR(0x20000247),17,23);
    /* Keep EXIF and IBIS nominal focal lengths for primes; zoom is explicitly
     * a manual 70mm preset, since the adapter cannot read zoom position. */
    put16(m5+30,p->focal_mm10);put16(m5+32,p->focal_mm10);
    put16(PTR(0x20000251),p->focal_mm10);put16(PTR(0x20000253),p->focal_mm10);
    put16(m8+22,p->focal_bcd);
    if(index_now()==5) { /* actual maximum aperture at the telephoto preset */
        put16(m8+6,0x1500);m8[26]=0x56;
        m5[50]=m5[52]=m5[57]=0x30;
    }
    /* The stock boot reads Fn on GPIOB pin 12 and records its registration
     * session at 0x20000446. Keep the original aperture range there so F2.8
     * through F16 can still select one of the six focal-length profiles.
     * In a normal session, a single reported aperture removes the body's
     * dial range while preserving native-lens identity and physical iris
     * control at the adapted lens. For G35 this is F2.0 (0x1200 / 0x18).
     */
    if(!FN_BOOT_MODE) {
        unsigned fixed=get16(m8+6);
        put16(m8+8,fixed);       /* 0x08 minimum = maximum */
        put16(m5+6,fixed);       /* 0x05 current aperture, twice */
        put16(m5+8,fixed);
        m5[52]=m5[50];          /* 0x05 second maximum */
        m5[58]=m5[50];          /* 0x05 minimum */
    }
}

/* Once normal decoding stops, accept only a real Stop at a known record
 * boundary. Never search operand bytes or launch previously ignored moves.
 * Lengths include the tag (E-mount-protocol-RE, autofocus section 2.3).
 * No Scan or Drive capability or completion is implied. */
static void trailing_stop(unsigned off,unsigned end) {
    if (RX[3]!=1 || (B(0x20000441)!=5 && B(0x20000441)!=6))return;
    while(off<end) {
        unsigned size;
        switch(RX[off]) {
        case 0x1c:target((int)current(),0x1c);return;
        case 0x1d:size=5;break;
        case 0x22:case 0x2e:case 0x2f:size=3;break;
        case 0x1f:size=14;break;
        case 0x3c:size=8;break;
        default:return;
        }
        if(size>end-off)return;
        off+=size;
    }
}

#define STOCK_STATUS ((void (*)(void))0x08021a01u)
#define STOCK_TX     ((void (*)(void))0x08021d71u)
#define RX_STATE B(0x20000690)
#define SESSION B(0x20000441)

static void fixed_iris(unsigned param) {
    volatile uint8_t *iris=PTR(0x2000027d);
    unsigned fixed=get16(PTR(0x20000081)+6);
    put16(iris+6,fixed);put16(iris+8,fixed);
    iris[10]=0;iris[15]|=1;
    STOCK_QUEUE(0x1b,param,19,20);
}

static int normal_session(void) {
    unsigned state=SESSION;
    return (state==5 || state==6) && !FN_BOOT_MODE && CTX->magic==MAGIC;
}

static int tx_occupied(void) {
    /* Length is set immediately. Busy alone misses the pre-DMA delay. */
    return H(0x2000058a) || B(0x20000585) || B(0x20000584);
}

/* Only the foreground loop owns this FIFO. Leave timekeeping, DMA, IRQ
 * and the original per-frame delay entirely to the stock transmitter. */
void patch_service(void) {
    if(!normal_session()) {
        CTX->used=CTX->head=0;
        STOCK_STATUS();
    } else if(!tx_occupied()) {
        if(SESSION==6) {
            STOCK_STATUS(); /* complete the 05/06 pair first */
        } else if(CTX->used) {
            unsigned i=CTX->head;
            unsigned id=CTX->fifo[i].id, param=CTX->fifo[i].param;
            CTX->head=(i+1)%SLOTS;
            CTX->used--;
            if(id==0x1b)fixed_iris(param);
            else STOCK_QUEUE(id,param,id==0x19?10:44,20);
        } else if(RX_STATE!=3) {
            STOCK_STATUS(); /* leave the 05 request flag set until serviced */
        }
    }
    STOCK_TX();
}

int patch_ready(void) {
    if(RX_STATE!=3)return 0;
    if(!normal_session())return 1;
    unsigned id=RX[5], n;
    /* Cyclic inputs do not schedule replies. Power-down intentionally
     * supersedes outstanding queries, with stock busy and validation. */
    if(id==3 || id==4 || id==0x16)return 1;
    if(!tx_occupied() && !CTX->used && SESSION!=6)return 1;
    /* Derive descriptors only from validated, self-contained requests.
     * All other frames wait in the original RX slot. Never write RX data. */
    if(CTX->used<SLOTS && RX[3]==2 &&
       (id==0x19 || id==0x28 || id==0x1b) && rx_valid(&n) &&
       n==(id==0x1b?19u:10u)) {
        unsigned i=(CTX->head+CTX->used)%SLOTS;
        CTX->fifo[i].id=(uint8_t)id;
        CTX->fifo[i].param=RX[6];
        CTX->used++;
        RX_STATE=0;
    }
    return 0;
}

/* Called instead of the stock input dispatcher; 0 delegates to its unchanged
 * first instructions, 1 consumes this input. The stock RX buffer is reused.
 */
int patch_dispatch(void) {
    ensure();unsigned n;
    if(!rx_valid(&n)){CTX->rx_invalid++;return 1;}
    unsigned id=RX[5];
    if(id==1 || id==0x0b || id==0x16)CTX->answer_bytes=0;
    if(id==0x3d){descriptions();STOCK_QUEUE(0x3d,0,72,20);return 1;}
    if(id==0x3a || id==0x3b) {
        if(RX[3]!=3 || n<10)return 1;
        CTX->file_p0=RX[6];CTX->file_p1=n>10?RX[7]:0;CTX->file_seq=RX[4];
        if(id==0x3a)CTX->file_selected=(RX[6]==0);
        CTX->file_requests++;
        STOCK_QUEUE(id,0,id==0x3a?32:500,20);return 1;
    }
    if(id==8 && RX[3]==2 && n==17)
        CTX->capture_iris=(RX[7]&0x80u)==0;
    if(id==0x1b && !FN_BOOT_MODE) {
        /* Stock 0x0eaa falls through into lens registration even when
         * the request has no valid registration code. Outside Fn boot
         * keep the existing stock TX template and queue, never write Flash. */
        if(n==19 && RX[3]==2) {
            fixed_iris(RX[6]);
        }
        return 1;
    }
    if(id!=4)return 0;
    if(n<22)return 1;
    unsigned end=n-3,off=19,after_query=0;
    unsigned state=B(0x20000441);
    int allow_query=RX[3]==1 && (state==5 || state==6) && g35_queries();
    while(off<end) {
        unsigned tag=RX[off];
        if(tag==0x2f){if(end-off<3)break;off+=3;continue;}
        if((tag==0x22 || tag==0x2e) && allow_query) {
            unsigned used=CTX->answer_bytes;
            if(end-off<3 || used>sizeof(CTX->answers)-3) {
                CTX->unsupported_commands++;trailing_stop(off,end);break;
            }
            unsigned arg=get16(RX+off+1),value;
            if(tag==0x22) {
                unsigned count=arg>4096?(arg-4096)/4:0,m=limit();
                value=distance_code(count>m?m:count);
            } else {
                /* Zero has undocumented semantics. Use the bounded near
                 * endpoint, consistent with the existing distance model. */
                value=4096+4*count_for_distance(arg);
            }
            CTX->answers[used]=(uint8_t)tag;
            put16(CTX->answers+used+1,value);
            CTX->answer_bytes=(uint8_t)(used+3);
            after_query=1;off+=3;continue;
        }
        if(tag==0x1c){target((int)current(),0x1c);off++;continue;}
        if(tag!=0x1d || end-off<5){CTX->unsupported_commands++;trailing_stop(off,end);break;}
        unsigned operand=get16(RX+off+1),mode=RX[off+4]&7,now=current();int next;
        if(operand==0x7fff){off+=5;continue;}
        /* Newly reachable compound Moves must be in-range absolute
         * positions. Never turn an unknown operand into end-stop travel. */
        if(after_query && (mode!=0 || operand<4096 || operand>4096+4*limit())) {
            CTX->unsupported_commands++;trailing_stop(off+5,end);break;
        }
        if(mode==3)next=(int)count_for_distance(operand);
        else if(mode==4)next=(int)now+(int16_t)operand/4;
        else if(mode==6) {
            unsigned scale=H(0x2000021a);if(!scale || scale>1024)scale=8;
            next=(int)now+((int32_t)(int16_t)operand*(int)scale)/4;
        } else if(mode<=2)next=((int)operand-4096)/4;
        else {CTX->unsupported_commands++;trailing_stop(off+5,end);break;}
        target(next,0x1d);CTX->focus_commands++;off+=5;
    }
    return 1;
}

static unsigned template_address(unsigned id) {
    switch(id) {
    case 1:return 0x20000018;case 5:return 0x2000019e;case 6:return 0x20000207;
    case 7:return 0x20000041;case 8:return 0x20000081;case 0x28:return 0x20000247;
    case 0x3f:return 0x20000290;default:return 0;
    }
}
int patch_prepare(unsigned id,unsigned n) {
    ensure();descriptions();
    unsigned src=template_address(id);
    if(!src && id!=0x3d && id!=0x3a && id!=0x3b) {DMA_M0AR=0x20000484;return 0;}
    if(n<9 || n>500) {H(0x2000058a)=0;return 1;}
    zero(BIG,500);
    if(src) {
        if(n>256){H(0x2000058a)=0;return 1;}
        copy(BIG,PTR(src),n);
        if(id==5) {
            unsigned mm=distance_mm(current());
            put16(BIG+26,encode_distance(mm));
            if(!FN_BOOT_MODE)BIG[29]=coarse_distance(mm);
            BIG[28]=(uint8_t)((BIG[28]&~0x40u)|0x80u|
                             (B(0x200006b4)?0x40u:0u));
        }
        if(id==0x28 && n==44 && !FN_BOOT_MODE) {
            const volatile uint8_t *live=PTR(0x2000019e);
            unsigned mm=distance_mm(current());
            put16(BIG+6,encode_distance(mm));BIG[9]=coarse_distance(mm);
            put16(BIG+15,CTX->capture_iris?get16(live+6):0);
            copy(BIG+29,live+50,9);
        }
        if(id==6) {
            unsigned now=current(),m=limit(),pos=4096+now*4;
            unsigned dir=B(0x200006b4);
            /* Native NOW and one-frame-ahead fields must agree at rest.
             * No measured velocity predictor exists here: report the sampled
             * position in both, instead of leaving native NOW frozen at zero. */
            put16(BIG+8,pos);put16(BIG+26,pos);
            put16(BIG+11,4096);put16(BIG+13,4096);put16(BIG+15,4096+m*4);
            BIG[7]=(uint8_t)dir;
            BIG[6]=(uint8_t)(0x02u|(dir?0u:0x80u));
            if(now<=7)BIG[6]|=0x10;
            if(m-now<=7)BIG[6]|=0x08;
            /* The original event assembler uses an ordinal parameter. A
             * native Stop completion carries 1, not that ordinal zero. */
            for(unsigned at=45;at+3<n;at+=2)
                if(BIG[at]==0x1c)BIG[at+1]=1;
            /* Append after completion processing so operands equal to 1c
             * are never rewritten. The stock DMA scheduler reads 058a
             * again after preparation. Do not grow the stock template. */
            unsigned count=CTX->answer_bytes;
            if(count && count<=sizeof(CTX->answers) && (n==48 || n==50) && g35_queries()) {
                copy(BIG+n-3,CTX->answers,count);
                n+=count;
                H(0x2000058a)=(uint16_t)n;
            }
            CTX->answer_bytes=0;
        }
    } else if(id==0x3d) {
        BIG[3]=2;BIG[4]=0;BIG[5]=0x3d;BIG[6]=1;
    } else if(id==0x3a) {
        BIG[3]=3;BIG[4]=0;BIG[5]=0x3a;
        if(CTX->file_selected) {
            unsigned total=profile()->file_size+16u;
            put16(BIG+7,total);put16(BIG+11,(total+487)/488);
        }
    } else {
        BIG[3]=3;BIG[4]=CTX->file_seq;BIG[5]=0x3b;
        const struct lens_profile *p=profile();unsigned page=CTX->file_p0;
        unsigned pages=(p->file_size+16u+487)/488;
        if(!page)page=1;if(page>pages)page=pages;
        BIG[6]=0;BIG[7]=CTX->file_p0;BIG[8]=CTX->file_p1;
        unsigned start=(page-1)*488u;
        if(CTX->file_selected && start<p->file_size) {
            unsigned count=p->file_size-start;if(count>488)count=488;
            copy(BIG+9,p->file+start,count);
        }
    }
    finish(BIG,n);DMA_M0AR=0x20001000;return 1;
}
