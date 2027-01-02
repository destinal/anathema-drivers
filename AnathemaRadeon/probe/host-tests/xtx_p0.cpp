// SPDX-License-Identifier: MIT
#include <initializer_list>
#include <functional>
// Exercise the real XTX-only P0 start path against synthetic IORegistry and BARs.
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
extern "C" {
#include "radeon_probe.h"
}
using UInt32 = uint32_t;
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x,y)
#define OSDynamicCast(t,x) static_cast<t *>(x)
static const char *boot;
static void PE_parse_boot_argn(const char *, char *out, size_t n) { snprintf(out,n,"%s",boot); }
// Only the firmware-ready and size words may precede display admission.
static unsigned extraReads;
static void noteRead(uint32_t reg) {
    if (reg!=RP_mmRCC_CONFIG_MEMSIZE && reg!=RP_mmMP0_SMN_C2PMSG_33) ++extraReads;
}
static unsigned sleeps, allocs, frees, fail, mapped, released;
struct PE_Video { uint64_t v_baseAddr, v_rowBytes, v_height, v_length, v_offset, v_width, v_depth; };
static PE_Video console{0x90000001,7680,1080,0,0,1920,32};
static bool moveAfterCapture, failCapture;
static unsigned consoleAt;
static std::function<void()> afterConsole;
static int PE_current_console(PE_Video *v) {
    if (failCapture) { failCapture=false; return 1; }
    *v=console;
    if (consoleAt && !--consoleAt) afterConsole();
    if (moveAfterCapture) { moveAfterCapture=false; console.v_baseAddr+=4; }
    return 0;
}
static uint32_t *flip;
static bool changeRow;
static uint32_t *changeOnPoll;
static void IOSleep(unsigned n) {
    sleeps+=n;
    if (changeOnPoll && n==1) { *changeOnPoll ^= 4; changeOnPoll=nullptr; }
    if (flip && n==20) *flip ^= 1;
    if (changeRow && n==20) console.v_rowBytes+=64;
}
static void *IOMalloc(size_t n) { return ++allocs==fail ? nullptr : malloc(n); }
static void IOFree(void *p, size_t) { ++frees; free(p); }
enum {kernel_task=0, kIOMapAnywhere=1, kIOMapInhibitCache=2, kIOMapReadOnly=4};
struct OSData {
    UInt32 v, n=4;
    size_t getLength() { return n; }
    void *getBytesNoCopy() { return &v; }
};
static uint64_t expectedOffset=0x5ffff0000ULL;
static constexpr size_t dbBytes=524;
struct IOMemoryMap {
    void *p; size_t n;
    uint32_t *changeOnRelease=nullptr;
    bool held=false;
    uint64_t *changeConsole=nullptr;
    uint32_t *changeOnMap=nullptr;
    std::function<void()> onMap{}, onAddress{}, onRelease{};
    bool rejectAddress=false;
    uintptr_t getVirtualAddress() {
        assert(!rejectAddress);
        if (onAddress) onAddress();
        return (uintptr_t)p;
    }
    size_t getLength() { return n; }
    void release() {
        assert(held); held=false; ++released;
        if (onRelease) onRelease();
        if (changeConsole) { *changeConsole ^= 4; changeConsole=nullptr; }
        if (changeOnRelease) { *changeOnRelease ^= 1; changeOnRelease=nullptr; }
    }
};
struct IODeviceMemory {
    UInt32 tag; uint64_t size; IOMemoryMap map;
    unsigned calls=0; bool reject=false;
    uint64_t address=0xf000000000ULL;
    IOMemoryMap *dbMaps[2]={};
    unsigned dbCalls=0;
    uint64_t getPhysicalAddress() { return address; }
    UInt32 getTag() { return tag; }
    uint64_t getLength() { return size; }
    IOMemoryMap *createMappingInTask(int,int,int flags,uint64_t pos,size_t n) {
        ++calls;
        assert(flags==7 && pos<=size && n<=size-pos);
        const bool db=!strcmp(boot,"xtx-vga-db");
        auto m=&map;
        if (tag==0x10 && pos==(24560ULL<<20)-0x100000) {
            assert(db && n==dbBytes && dbCalls<2);
            m=dbMaps[dbCalls++];
        } else if (tag==0x10) assert(pos==expectedOffset && n==RP_DISCOVERY_TMR_SIZE);
        else {
            const bool guarded=db || !strcmp(boot,"xtx-dark") || !strcmp(boot,"xtx-vga");
            assert(tag==0x24 && !pos && n==4*(guarded?0x1a8ee:RP_mmMP0_SMN_C2PMSG_33+1));
        }
        if (reject || !m) return nullptr;
        if (m->onMap) m->onMap();
        if (m->changeOnMap) { *m->changeOnMap ^= 1; m->changeOnMap=nullptr; }
        assert(!m->held); m->held=true;
        ++mapped;
        return m;
    }
};
struct IOService;
static IOService *apu;
static unsigned apus=1;
static bool validRegistry=true;
struct Registry {
    unsigned index=0;
    IOService *getNextObject() { return index++<apus ? apu : nullptr; }
    void release() { delete this; }
    bool isValid() { return validRegistry; }
};
struct IOService {
    uint64_t registry=1;
    uint64_t getRegistryEntryID() { return registry; }
    UInt32 revision=0x030000c8, subsystem=0x79011eae;
    UInt32 lo=0xc, hi=0xf0, bar5=0xdd800000, command=2;
    UInt32 configRead32(unsigned offset) {
        switch(offset) {
        case 0: return props[0].v | props[1].v<<16;
        case 4: return command;
        case 8: return revision;
        case 0x2c: return subsystem;
        case 0x10: return lo;
        case 0x14: return hi;
        case 0x24: return bar5;
        default: assert(false); return 0;
        }
    }
    static Registry *serviceMatching(const char *) { return new Registry; }
    static Registry *getMatchingServices(Registry *) { return new Registry; }
    OSData props[8]={{0x1002},{0x744c},{0xc8},{0x1eae},{0x7901},{0x30000},{0x30000,120},{0,0}};
    IODeviceMemory *bars[3]={}; unsigned count=2;
    char result[128]={}, parent[128]={};
    bool published=false;
    char versions[256]={}, source[16]={}, summary[256]={};
    unsigned enumerations=0, blocks=0, dies=0, version=0;
    char guard[40]={}, snapshot[128]={}, clocks[128]={};
    const char *expectedSnapshot=nullptr;
    char issue[32]={}; unsigned failedId=0;
    char harvestTable[16]={};
    char primary[80]={}, secondary[80]={};
    char runtimeDB[96]={};
    bool sawScpm=false, sawSize=false;
    virtual bool start(IOService *) { return true; }
    OSData *getProperty(const char *s) {
        const char *keys[]={"vendor-id","device-id","revision-id","subsystem-vendor-id",
                            "subsystem-id","class-code","reg","iommu-parent"};
        for (unsigned i=0;i<8;i++) if (!strcmp(keys[i],s)) return props[i].n ? &props[i] : nullptr;
        return nullptr;
    }
    void setProperty(const char *key,const char *value) {
        if (!strcmp(key,"DisplayClocks")) {
            assert(*value && !clocks[0]);
            snprintf(clocks,sizeof clocks,"%s",value);
        }
        if (!strcmp(key,"BlankingSnapshot")) {
            assert(*value && !snapshot[0]);
            snprintf(snapshot,sizeof snapshot,"%s",value);
        }
        if (!strcmp(key,"OffscreenGuard")) snprintf(guard,sizeof guard,"%s",value);
        if (!strcmp(key,"ProfileIssue")) snprintf(issue,sizeof issue,"%s",value);
        if (!strcmp(key,"HarvestTable")) snprintf(harvestTable,sizeof harvestTable,"%s",value);
        if (!strcmp(key,"SDMA0Discovery")) snprintf(primary,sizeof primary,"%s",value);
        if (!strcmp(key,"SDMA1Discovery")) snprintf(secondary,sizeof secondary,"%s",value);
        if (!strcmp(key,"Versions")) snprintf(versions,sizeof versions,"%s",value);
        if (!strcmp(key,"DiscoverySource")) snprintf(source,sizeof source,"%s",value);
        if (!strcmp(key,"IPSummary")) snprintf(summary,sizeof summary,"%s",value);
        if (!strcmp(key,"Result")) snprintf(result,sizeof result,"%s",value);
        if (!strcmp(key,"IOMMUParentProperty")) snprintf(parent,sizeof parent,"%s",value);
        if (!strcmp(key,"RuntimeDB")) snprintf(runtimeDB,sizeof runtimeDB,"%s",value);
        if (!strncmp(value,"scpm=",5)) sawScpm=true; // A later write must not hide a faulty publication.
    }
    void setProperty(const char *key,uint64_t value,unsigned bits) {
        if (!strcmp(key,"ProfileHWID")) { assert(bits==32); failedId=value; }
        if (!strcmp(key,"DiscoveryTableVersion")) { assert(bits==32); version=value; }
        if (!strcmp(key,"DiscoveryDies")) { assert(bits==32); dies=value; }
        if (!strcmp(key,"VRAMMiB")) sawSize=true;
        if (!strcmp(key,"DiscoveryBlocks")) { assert(bits==32); blocks=value; }
    }
    unsigned changeCountAt=0;
    unsigned getDeviceMemoryCount() {
        return ++enumerations==changeCountAt ? count+1 : count;
    }
    IODeviceMemory *getDeviceMemoryWithIndex(unsigned i) { return bars[i]; }
    void registerService() { published=true; }
};
using IOPCIDevice = IOService;
#include "p0.inc"

static uint32_t regs[xtxGuardWords];
alignas(4) static uint8_t table[RP_DISCOVERY_TMR_SIZE];
static void put(uint8_t *p,unsigned x) { p[0]=x; p[1]=x>>8; }
static unsigned sum(const uint8_t *p,size_t n) { unsigned s=0; while(n--) s+=*p++; return s; }
static void fixture(unsigned hubMinor=0) {
    memset(table,0,sizeof(table));
    auto b=table, ip=b+96, die=ip+80;
    put(b,0x1407); put(b+2,0x2821); put(b+4,1); put(b+10,252);
    put(b+12,96); put(b+16,156);
    put(ip,0x5049); put(ip+2,0x5344); put(ip+4,3); put(ip+6,156);
    put(ip+12,1); put(ip+16,176); put(die+2,6);
    const unsigned ids[]={11,42,255,1,271,34}, majors[]={11,6,13,13,3,3};
    for (unsigned i=0;i<6;i++) {
        auto e=die+4+i*12;
        put(e,ids[i]); e[3]=1; e[4]=majors[i]; e[5]=i==4?2:i==5?hubMinor:0; e[9]=i+1;
    }
    put(b+14,sum(ip,156)); put(b+8,sum(b+10,242));
}
// Model the seven revisions and base counts reported by the Fedora XTX.
// The table layout and base values are invented. No register contents are used.
static void boardFixture(unsigned dmaRevision, bool segments=false, unsigned mpBases=5) {
    memset(table,0,sizeof(table));
    auto b=table, ip=b+96, die=ip+80, e=die+4;
    const struct { unsigned id, major, minor, bases; } blocks[]={
        {11,11,0,4},{42,6,0,4},{43,6,0,4},{255,13,0,mpBases},
        {1,13,0,5},{271,3,2,5},{34,3,0,2}
    };
    put(b,0x1407); put(b+2,0x2821); put(b+4,1); put(b+12,96);
    put(ip,0x5049); put(ip+2,0x5344); put(ip+4,3);
    put(ip+12,1); put(ip+16,176); put(die+2,sizeof blocks/sizeof *blocks);
    for (auto block:blocks) {
        put(e,block.id); e[3]=block.bases; e[4]=block.major; e[5]=block.minor;
        if (block.id==42) e[6]=dmaRevision;
        for (unsigned j=0;j<block.bases;++j) put(e+8+4*j,32*block.id+j);
        if (segments && block.id==271) put(e+16,0x34c0);
        if (segments && block.id==34) { put(e+8,0xa000); put(e+10,1); }
        e+=8+4*block.bases;
    }
    put(b+10,e-b); put(b+16,e-ip); put(ip+6,e-ip);
    put(b+14,sum(ip,e-ip)); put(b+8,sum(b+10,e-b-10));
}
// Append an optional v3 harvest table with independent entries for both engines.
static void exclusions(unsigned mask, unsigned instance) {
    unsigned n=table[10]+256*table[11];
    constexpr unsigned bytes=8+32*4;
    assert(n+bytes<=sizeof(table));
    auto h=table+n;
    memset(h,0,bytes);
    memcpy(h,"HARV",4); put(h+4,1);
    for (unsigned k=0;k<2;k++) if (mask & (1u<<k)) {
        put(h+8+4*k,42+k); h[10+4*k]=instance;
    }
    put(table+28,n); put(table+30,sum(h,bytes)); put(table+32,bytes);
    put(table+10,n+bytes); put(table+8,sum(table+10,n+bytes-10));
}
// A rejection alone would miss a read of an unqualified pipe.
struct PowerTrace {
    unsigned seen, dependent, clocks, pass, failPass, failPipe, failClock;
    bool failRead=false;
    unsigned controls=0, stopControl=0;
    bool drift=false;
    XtxRequests requests{{99,99,99,99,99},99};
    void empty() const {
        const auto &h=requests.hubp;
        assert(!requests.dpp && !h.enabled && !h.disp_r && !h.dpp_g && !h.dcf_r && !h.dcf_g);
    }
    static int read(void *ctx,uint32_t word,uint32_t *value) {
        auto &t=*static_cast<PowerTrace *>(ctx);
        t.empty(); // No mask can be published before the final power check.
        assert(word<xtxGuardWords);
        *value=regs[word];
        const unsigned off=word-xtxDcn;
        if (off==XTX_PIPE_DIS) { ++t.pass; t.seen=0; return 1; }
        if (off==XTX_IP_REQUEST) return 1;
        for (unsigned n=0;n<XTX_PIPES;++n) {
            if (off==XTX_DOMAIN_PG_CONFIG+n*XTX_DOMAIN_STRIDE) return 1;
            if (off==XTX_DOMAIN_PG_STATUS+n*XTX_DOMAIN_STRIDE) {
                if (t.pass==t.failPass && t.failPipe==n) *value=0x80000000;
                else t.seen |= 1u<<n;
                return 1;
            }
            if (off==XTX_DPP_CONTROL+n*XTX_DPP_STRIDE || off==XTX_HUBP_CLK_CNTL+n*XTX_HUBP_STRIDE)
                if (++t.clocks==t.failClock) {
                    if (t.failRead) return 0;
                    *value=UINT32_MAX;
                }
        }
        assert(t.seen==15);
        if (t.pass==3) {
            // The clock readings and their power check must precede the
            // second set of controls. Never continue past a mismatch.
            assert(t.clocks==2*XTX_PIPES && t.controls<2*XTX_PIPES);
            const unsigned n=t.controls/2;
            const bool timing=t.controls%2;
            assert(off==(timing ? XTX_OTG_CONTROL+n*XTX_OTG_STRIDE : XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE));
            if (++t.controls==t.stopControl) {
                if (t.failRead) return 0;
                if (t.drift) *value ^= timing ? 0x300u : unsigned(XTX_HUBP_TTU_DISABLE);
                else *value=UINT32_MAX;
            }
        }
        ++t.dependent;
        return 1;
    }
};
static void checkPower() {
    xtx_guard_memory m{24560ULL<<20,0xf000000000ULL,32ULL<<30,0x80000000,0x100000};
    for (unsigned n=0;n<XTX_PIPES;++n) for (unsigned pass=1;pass<=4;++pass) {
        PowerTrace t{0,0,0,0,pass,n,0};
        xtx_guard_regs io{PowerTrace::read,&t,sizeof regs,xtxDcn,xtxHub};
        xtx_offscreen_sample sample{};
        sample.valid=1;
        const char *issue=xtxCheckedDisplay(io,m,sample,t.requests);
        assert(issue && !strcmp(issue,pass==1?"dcn-power-unconfirmed":"dcn-power-changed"));
        assert(!sample.valid);
        t.empty();
        assert(t.pass==pass && (!!t.dependent)==(pass>1) && t.clocks==(pass>=3?8u:0u));
        assert(t.controls==(pass==4?8u:0u));
    }
    for (unsigned stop=1;stop<=2*XTX_PIPES;++stop) for (unsigned fail=0;fail<=1;++fail) {
        PowerTrace t{0,0,0,0,0,0,stop,!!fail};
        xtx_guard_regs io{PowerTrace::read,&t,sizeof regs,xtxDcn,xtxHub};
        xtx_offscreen_sample sample{};
        const char *issue=xtxCheckedDisplay(io,m,sample,t.requests);
        assert(issue && !strcmp(issue,"clock-unreadable"));
        assert(t.clocks==stop && t.pass==2 && !t.controls && !sample.valid);
        t.empty();
    }
    for (unsigned stop=1;stop<=2*XTX_PIPES;++stop) for (unsigned mode=0;mode<3;++mode) {
        PowerTrace t{};
        t.stopControl=stop;
        t.failRead=mode==1;
        t.drift=mode==2; // Still quiet and missing requests, but different raw controls.
        xtx_guard_regs io{PowerTrace::read,&t,sizeof regs,xtxDcn,xtxHub};
        xtx_offscreen_sample sample{};
        const char *issue=xtxCheckedDisplay(io,m,sample,t.requests);
        assert(issue && !strcmp(issue,t.drift?"display-changed":"display-unreadable"));
        assert(t.controls==stop && t.pass==3 && !sample.valid);
        t.empty();
    }
}
int main() {
    IODeviceMemory zero{0x10,256ULL<<20,{table,sizeof table}}, five{0x24,524288,{regs,4*(RP_mmMP0_SMN_C2PMSG_33+1)}};
    IOService pci;
    pci.bars[0]=&zero; pci.bars[1]=&five;
    unsigned checks=0, marked=0;
    bool withTable=false;
    rp_result duplicate{};
    duplicate.count=2;
    duplicate.block[0].hw_id=duplicate.block[1].hw_id=SDMA1_HWID;
    IOService report;
    xtxCopyBlock(&report,duplicate,SDMA1_HWID,"SDMA1Discovery");
    assert(!strcmp(report.secondary,"ambiguous"));
    unsigned hubpMask=0, dppMask=0;
    const char *guard="";
    auto start=[&](AnathemaRadeonP0 &p,const char *want,const char *arg) {
        pci.enumerations=extraReads=0; ++checks; boot=arg;
        allocs=frees=mapped=released=sleeps=zero.calls=five.calls=zero.dbCalls=0;
        bool ok=p.start(&pci);
        assert(mapped==released && frees+(fail && fail<=allocs)==allocs);
        assert(!strcmp(guard,p.guard));
        if (!strcmp(guard,"blank-status-only")) {
            char expected[128];
            auto h=[&](unsigned n){ return zero.dbCalls ? 0xf000au+(n<<4) : regs[xtxDcn+XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE]; };
            snprintf(expected,sizeof expected,
                "sample=%u hubp=%08x,%08x,%08x,%08x otg=00000300,00000300,00000300,00000300",
                flip ? 2u : 1u,h(0),h(1),h(2),h(3));
            assert(!strcmp(p.snapshot,p.expectedSnapshot ? p.expectedSnapshot : expected));
            snprintf(expected,sizeof expected,"sample=%u hubp_en=%x dpp_en=%x disp_r=f dpp_g=0 dcf_r=f dcf_g=0",
                     flip ? 2u : 1u,hubpMask,dppMask);
            assert(!strcmp(p.clocks,expected));
        } else assert(!p.snapshot[0] && !p.clocks[0]);
        assert(ok==!!want && ok==p.published);
        if (want) assert(p.result[0] && !strcmp(want,p.result));
        else assert(!pci.enumerations && !five.calls && !zero.calls);
    };
    auto check=[&](const char *want,const char *arg="xtx") {
        AnathemaRadeonP0 p;
        start(p,want,arg);
        assert(!p.sawScpm);
        if (want) {
            if (!strcmp(want,"profile-mismatch")) {
                assert(p.failedId==(p.blocks==6?34:42));
                assert(!strcmp(p.issue,withTable?"harvested":"version"));
            } else assert(!p.failedId && !p.issue[0]);
            assert(!strcmp(p.parent,pci.props[7].n?"present":"absent"));
            if (p.blocks) {
                assert(p.version==3 && p.dies==1);
                assert(!strcmp(p.harvestTable,withTable?"parsed":"none"));
                if (withTable) {
                    assert(!strcmp(p.primary,(marked&1)?"6.0.0 bases 4 harvest 1":"6.0.0 bases 4 harvest 0"));
                    assert(!strcmp(p.secondary,(marked&2)?"6.0.0 bases 4 harvest 1":"6.0.0 bases 4 harvest 0"));
                    if (!strcmp(arg,"xtx")) printf("REPORT %u | %s | %s | %s\n",marked,p.primary,p.secondary,p.result);
                }
            } else assert(!p.version && !p.dies && !p.harvestTable[0]);
            if (!strcmp(want,"profile-match-only")) {
                assert(!strcmp(p.source,"BAR0"));
                if (p.blocks==6) {
                    assert(!strcmp(p.primary,"6.0.0 bases 1 harvest 0") && !strcmp(p.secondary,"absent"));
                } else {
                    assert(p.blocks==7);
                    if (!withTable) assert(!strcmp(p.primary,"6.0.0 bases 4 harvest 0") && !strcmp(p.secondary,"6.0.0 bases 4 harvest 0"));
                }
                assert(strstr(p.versions,"SDMA 6.0.0") && strstr(p.versions,"GC 11.0.0"));
                assert(strstr(p.versions,"MMHUB 3.0.0") && p.summary[0]);
            }
            if (!strcmp(want,"outside-bar0")) assert(!strcmp(p.source,"none") && !p.versions[0]);
        }
    };
    const char *args[]={"","off","mp0","bar2","mmindex","xtx-extra"};
    for(auto a:args) check(nullptr,a);
    pci.props[1].v=0x13c0;
    for (auto a:args) check(nullptr,a);
    check(nullptr);
    pci.props[1].v=0x744c;
    for(unsigned i=0;i<7;i++) {
        OSData old=pci.props[i];
        pci.props[i].n=0; check(nullptr);
        pci.props[i].n=3; check(nullptr);
        pci.props[i]=old; pci.props[i].v^=i==6?256:1; check(nullptr);
        pci.props[i]=old;
    }
    pci.count=3; pci.bars[2]=&zero; check("duplicate-bar0");
    pci.bars[2]=&five; check("duplicate-bar5"); pci.count=2;
    pci.bars[0]=nullptr; check("missing-bar0"); pci.bars[0]=&zero;
    pci.bars[1]=nullptr; check("short-or-missing-bar5"); pci.bars[1]=&five;
    five.reject=true; check("bar5-map-failed"); five.reject=false;
    five.map.n--; check("invalid-bar5-map"); five.map.n++;
    fail=1; check("no-memory"); fail=2; check("no-memory"); fail=0;
    auto &mb=regs[RP_mmRCC_CONFIG_MEMSIZE], &msg=regs[RP_mmMP0_SMN_C2PMSG_33];
    msg=0x80000000; mb=24576;
    check("outside-bar0"); assert(!zero.calls);
    zero.size=expectedOffset+sizeof(table)-1; check("outside-bar0"); assert(!zero.calls);
    zero.size++; pci.props[7].n=4;
    msg=~0u; check("status-unreadable"); assert(!zero.calls);
    msg=0; check("firmware-timeout"); assert(sleeps==1000 && !zero.calls);
    msg=0x80000000; mb=256; check("unexpected-vram"); assert(!zero.calls);
    mb=24576; zero.reject=true; check("aperture-failed"); zero.reject=false;
    zero.map.n--; check("aperture-failed"); zero.map.n++;
    fixture(); zero.map.changeOnRelease=&msg; check("unstable-status"); msg=0x80000000;
    zero.map.changeOnRelease=&mb; check("unstable-status"); mb=24576;
    fixture();
    rp_result parsed{};
    assert(!rp_parse_discovery(table,sizeof table,&parsed,nullptr,0));
    auto mismatch=[&](const char *why,unsigned expected) {
        unsigned id=999;
        const char *issue=xtxProfileIssue(parsed,id);
        assert(issue && !strcmp(issue,why) && id==expected);
    };
    parsed.num_dies=2; mismatch("table-shape",0); parsed.num_dies=1;
    parsed.block[1].instance=1; mismatch("absent",42); parsed.block[1].instance=0;
    parsed.block[1].die=1; mismatch("wrong-die",42); parsed.block[1].die=0;
    parsed.block[1].num_base=0; mismatch("missing-base",42); parsed.block[1].num_base=1;
    parsed.block[2]=parsed.block[1]; mismatch("duplicate",42);
    fixture(1); check("profile-mismatch");
    fixture(); check("profile-match-only"); assert(zero.calls==1);
    table[225]^=1; check("invalid-table");
    // A valid outer checksum must not extend the checked IP payload.
    const unsigned truncated[]={8,78,80,84,92,155};
    for (auto n:truncated) {
        fixture(); put(table+102,n); put(table+16,n);
        put(table+14,sum(table+96,n)); put(table+8,sum(table+10,242));
        check("invalid-table");
    }
    fixture();
    const unsigned rejected[]={24496,24511,24513,24559,24575,24577,24592};
    for (unsigned v : rejected) {
        mb=v; check("unexpected-vram"); assert(!zero.calls);
    }
    for (unsigned v=24512;v<=24576;v+=16) {
        mb=v; expectedOffset=uint64_t(v)*1048576-65536;
        if (v==24560) assert(expectedOffset==0x5feff0000ULL);
        zero.size=256ULL<<20; check("outside-bar0"); assert(!zero.calls);
        zero.size=expectedOffset+sizeof(table)-1; check("outside-bar0"); assert(!zero.calls);
        ++zero.size; check("profile-match-only"); assert(zero.calls==1);
    }
    mb=24560; expectedOffset=0x5feff0000ULL; zero.size=32ULL<<30;
    boardFixture(0); check("profile-match-only"); assert(zero.calls==1);
    withTable=true;
    for (unsigned instance=0;instance<2;instance++) for (unsigned mask=0;mask<4;mask++) {
        boardFixture(0);
        exclusions(mask,instance);
        marked=instance?0:mask;
        check(marked&1?"profile-mismatch":"profile-match-only");
    }
    withTable=false;
    boardFixture(1); check("profile-mismatch"); assert(zero.calls==1);
    boardFixture(0); pci.props[1].v=0x13c0; check(nullptr);
    pci.props[1].v=0x744c; check("profile-match-only"); assert(zero.calls==1);
    check(nullptr,"off"); check(nullptr,"mmindex");
    IOService desktop;
    desktop.registry=2;
    IODeviceMemory igpu{0x10,256ULL<<20,{nullptr,0}};
    igpu.address=0x90000000;
    desktop.props[1].v=0x13c0;
    desktop.bars[0]=&igpu; desktop.count=1; apu=&desktop;
    five.address=pci.bar5;
    desktop.lo=0x9000000c; desktop.hi=0;
    five.map.n=sizeof regs;
    auto dark=[&](const char *expected) {
        guard=expected;
        check(!strcmp(expected,"idle-samples-only")?"offscreen-observed-only":"offscreen-refused","xtx-dark");
        guard="";
    };
    dark("unexpected-dcn");
    auto displayFixture=[&](bool harvest,unsigned mpBases=5) {
        boardFixture(0,true,mpBases);
        withTable=harvest;
        marked=0;
        if (harvest) exclusions(0,0);
    };
    displayFixture(false);
    regs[xtxDcn+XTX_IP_REQUEST]=1;
    regs[xtxDcn+XTX_PIPE_DIS]=0x10000;
    for (unsigned n=0;n<XTX_PIPES;++n) {
        regs[xtxDcn+XTX_DOMAIN_PG_STATUS+n*XTX_DOMAIN_STRIDE]=0x10000000;
        regs[xtxDcn+XTX_HUBP_CLK_CNTL+n*XTX_HUBP_STRIDE]=0x500000;
        regs[xtxDcn+XTX_DPP_CONTROL+n*XTX_DPP_STRIDE]=0x70000000;
    }
    regs[xtxHub+XTX_FB_BASE]=0x8000;
    regs[xtxHub+XTX_FB_TOP]=0x85ff;
    for(unsigned n=0;n<4;++n) regs[xtxDcn+XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE]=0xf000b;
    // Same display and valid segment bases. Only the separate v3
    // harvest table distinguishes the two discovery results.
    dark("missing-harvest"); assert(!extraReads && !sleeps && !zero.dbCalls);
    displayFixture(true);
    pci.revision++; check("xtx-bar-stale","xtx-dark"); assert(!five.calls); pci.revision--;
    pci.subsystem++; check("xtx-bar-stale","xtx-dark"); assert(!five.calls); pci.subsystem--;
    pci.command=0; check("xtx-bar-stale","xtx-dark"); assert(!five.calls && !zero.calls); pci.command=2;
    // No additional non-null BAR and no descriptor change. A different
    // count alone invalidates the enumeration, even during the recheck.
    for (unsigned at:{2u,4u}) {
        pci.changeCountAt=at;
        check(at==2 ? "board-changed" : "xtx-bar-stale","xtx-dark");
        assert(pci.enumerations==at && !five.calls && !zero.calls);
    }
    pci.changeCountAt=0;
    // A valid status half must not rescue a missing command word.
    pci.command=0xffff; check("xtx-bar-stale","xtx-dark");
    assert(!five.calls && !zero.calls); pci.command=2;
    pci.hi++; check("xtx-bar-stale","xtx-dark"); assert(!five.calls); pci.hi--;
    pci.bar5+=4096; check("xtx-bar-stale","xtx-dark"); assert(!five.calls); pci.bar5-=4096;
    // Mapping can drop the original PCI observation. No caller may request
    // the virtual address of a mapping after detecting a different board.
    for (auto mode:{"xtx-dark","xtx-vga","xtx-vga-db"}) {
        for (auto m:{&five.map,&zero.map}) {
            auto changed=[&](auto action) {
                bool ran=false;
                m->onMap=[&] { action(); ran=true; };
                m->rejectAddress=true;
                AnathemaRadeonP0 p;
                start(p,"board-changed",mode);
                assert(ran && !p.blocks && !p.source[0] && !p.sawScpm && !zero.dbCalls);
                assert(five.calls==1 && zero.calls==(m==&zero.map) && !sleeps);
                m->onMap={};
                m->rejectAddress=false;
            };
            for (auto word:{&pci.props[1].v,&pci.hi,&pci.bar5,&pci.revision,&pci.subsystem,&pci.command}) {
                auto saved=*word;
                changed([&] { *word ^= word==&pci.command ? 4u : 1u; });
                *word=saved;
            }
            // A different bus or slot can still describe a valid function zero.
            for (auto bit:{1u<<11,1u<<16}) {
                changed([&] { pci.props[6].v ^= bit; });
                pci.props[6].v ^= bit;
            }
            for (unsigned n=0;n<2;++n) {
                auto original=pci.bars[n];
                IODeviceMemory same=*original;
                changed([&] { pci.bars[n]=&same; }); pci.bars[n]=original;
                changed([&] { ++original->size; }); --original->size;
                changed([&] { original->address+=4096; }); original->address-=4096;
                changed([&] { pci.bars[2]=original; pci.count=3; }); pci.count=2; pci.bars[2]=nullptr;
            }
        }
        for (auto word:{&pci.hi,&pci.bar5,&pci.command}) {
            auto saved=*word;
            zero.map.changeOnRelease=word;
            AnathemaRadeonP0 p;
            start(p,"board-changed",mode);
            assert(!zero.map.changeOnRelease && !p.blocks && !p.source[0] && !zero.dbCalls);
            *word=saved;
        }
        for (unsigned n=0;n<2;++n) {
            auto original=pci.bars[n];
            IODeviceMemory same=*original;
            zero.map.onRelease=[&] { pci.bars[n]=&same; };
            AnathemaRadeonP0 p;
            start(p,"board-changed",mode);
            assert(pci.bars[n]==&same && !p.blocks && !p.source[0] && !zero.dbCalls);
            zero.map.onRelease={}; pci.bars[n]=original;
        }
        // A new, plausible size or ready word can disappear on release.
        // Never obtain the window pointer when the initial pair changed.
        for (bool restore:{false,true}) for (auto word:{&msg,&mb}) {
            uint32_t saved=*word;
            uint32_t alternate=word==&msg ? msg^1u : (mb==24576 ? 24560u : 24576u);
            for (uint32_t value:{0u,~0u,alternate}) {
                assert(value!=saved);
                zero.map.rejectAddress=true;
                zero.map.onMap=[&] { *word=value; };
                zero.map.onRelease=[&] { if (restore) *word=saved; };
                AnathemaRadeonP0 p;
                start(p,"unstable-status",mode);
                assert(zero.calls==1 && !p.blocks && !p.source[0] && !zero.dbCalls);
                assert(!p.sawSize && *word==(restore ? saved : value));
                zero.map.onMap={}; zero.map.onRelease={};
                zero.map.rejectAddress=false;
                *word=saved;
            }
        }
        for (auto word:{&msg,&mb}) {
            uint32_t saved=*word;
            zero.map.changeOnRelease=word;
            AnathemaRadeonP0 p;
            start(p,"unstable-status",mode);
            assert(!zero.map.changeOnRelease && !p.sawSize && !p.source[0] && !p.blocks && !zero.dbCalls);
            *word=saved;
        }
        // Change after the first check, then restore on release. The
        // second check must discard the copy before the mapping is gone.
        for (auto word:{&msg,&mb,&pci.command,&pci.hi}) {
            uint32_t saved=*word;
            bool changed=false;
            zero.map.onAddress=[&] { *word^=word==&pci.command ? 4u : 1u; changed=true; };
            zero.map.onRelease=[&] { *word=saved; };
            AnathemaRadeonP0 p;
            start(p,(word==&msg || word==&mb) ? "unstable-status" : "board-changed",mode);
            assert(changed && *word==saved && !p.sawSize && !p.source[0] && !p.blocks && !zero.dbCalls);
            zero.map.onAddress={}; zero.map.onRelease={};
        }
        {
            uint32_t saved=mb;
            mb=256;
            AnathemaRadeonP0 p;
            start(p,"unexpected-vram",mode);
            assert(p.sawSize && !strcmp(p.source,"none") && !zero.calls);
            mb=saved;
        }
        msg=0; changeOnPoll=&pci.command;
        check("board-changed",mode);
        assert(!changeOnPoll && sleeps==1 && !zero.calls);
        pci.command=2; msg=0x80000000;
    }
    // PCI status above the command word can change independently.
    zero.map.onMap=[&] { pci.command ^= 1u<<16; };
    {
        AnathemaRadeonP0 p;
        guard="idle-samples-only";
        start(p,"offscreen-observed-only","xtx-dark");
        assert(p.sawSize && !strcmp(p.source,"BAR0"));
        guard="";
    }
    zero.map.onMap={}; pci.command=2;
    flip=&pci.hi; dark("board-changed"); flip=nullptr; pci.hi=0xf0;
    flip=&desktop.hi; dark("apu-bar-stale"); flip=nullptr; desktop.hi=0;
    dark("idle-samples-only"); assert(sleeps==20 && extraReads);
    // Both old and new APU ranges contain the same picture, with matching
    // PCI values each time. Only the range comparison can see the change.
    for (bool base:{false,true}) {
        consoleAt=2;
        afterConsole=[&] {
            if (base) { igpu.address-=0x1000000; desktop.lo-=0x1000000; }
            else igpu.size/=2;
        };
        dark("console-changed");
        assert(!consoleAt && !sleeps && extraReads);
        afterConsole={};
        igpu.address=0x90000000; desktop.lo=0x9000000c; igpu.size=256ULL<<20;
    }
    apus=0; dark("apu-absent"); apus=2; dark("apu-ambiguous"); apus=1;
    validRegistry=false; dark("registry-changed"); validRegistry=true;
    igpu.size=7680*1080-1; dark("picture-outside-apu"); igpu.size=256ULL<<20;
    desktop.props[1].v=0x744c; dark("apu-absent"); desktop.props[1].v=0x13c0;
    desktop.command=0xffff; dark("apu-bar-stale");
    desktop.command=0xffff0002; dark("idle-samples-only"); desktop.command=2;
    flip=&regs[xtxDcn+XTX_OTG_CONTROL]; dark("display-active");
    *flip=~0u; flip=nullptr; dark("display-unreadable");
    regs[xtxDcn+XTX_OTG_CONTROL]=0;
    flip=&regs[xtxHub+XTX_FB_OFFSET]; dark("changed");
    flip=&pci.props[1].v; dark("board-changed"); pci.props[1].v=0x744c;
    flip=&msg; dark("status-changed"); flip=nullptr; msg=0x80000000;
    console.v_baseAddr=zero.getPhysicalAddress()|1; dark("picture-outside-apu");
    igpu.address=zero.getPhysicalAddress(); desktop.hi=0xf0; desktop.lo=0xc;
    dark("bars-overlap"); igpu.address=0x90000000; desktop.hi=0; desktop.lo=0x9000000c;
    auto vga=[&](const char *expected) {
        guard=expected;
        check(!strcmp(expected,"idle-samples-only")?"offscreen-observed-only":"offscreen-refused","xtx-vga");
        guard="";
    };
    // To reach sample two, request blanking on every pipe and clear
    // the first request during the simulated delay.
    auto prepare=[&](unsigned pass) {
        if (pass==2) {
            for (unsigned i=0;i<4;++i) regs[xtxDcn+XTX_HUBP_CNTL+i*XTX_HUBP_STRIDE] |= 1;
            flip=&regs[xtxDcn+XTX_HUBP_CNTL];
        }
    };
    auto runtimeDBTests=[&]() {
        // Only the WideLab blank-status-only case gets this synthetic MP0 and DB.
        displayFixture(false);
        auto mp=table+180+3*24; // Three four-base entries precede MP0.
        assert(mp[0]==255 && !mp[1] && mp[3]==5);
        auto put32=[](uint8_t *p,uint32_t x) { put(p,x); put(p+2,x>>16); };
        auto checksum=[] {
            put(table+14,sum(table+96,table[16]+256*table[17]));
            put(table+8,sum(table+10,table[10]+256*table[11]-10));
        };
        put32(mp+8,0x16000); checksum();
        auto &loader=regs[0x16063], &counter=regs[0x16091];
        const auto oldLoader=loader, oldCounter=counter;
        assert(msg==0x80000000 && mb==24560 && zero.size==(32ULL<<30) && pci.command==2);
        loader=0x80000000; counter=0;
        auto domain=[](unsigned n) -> uint32_t & {
            return regs[xtxDcn+XTX_DOMAIN_PG_STATUS+n*XTX_DOMAIN_STRIDE];
        };
        auto &pipe=regs[xtxDcn+dbPipeDisable], &request=regs[xtxDcn+dbIpRequest];
        auto oldPipe=pipe, oldRequest=request;
        pipe=0x10000; request=1;
        uint32_t oldDomains[XTX_PIPES];
        for (unsigned n=0;n<XTX_PIPES;n++) {
            oldDomains[n]=domain(n); domain(n)=0x10000000;
        }

        alignas(4) uint8_t data[2][dbBytes]={};
        for (auto &d:data) {
            put32(d,0x01000ed5); put(d+4,1);
            put32(d+8,6); put(d+12,520); put(d+14,4);
            put32(d+520,0x40000000);
        }
        IOMemoryMap copies[2]={{data[0],dbBytes},{data[1],dbBytes}};
        for (unsigned i=0;i<2;i++) zero.dbMaps[i]=&copies[i];
        auto db=[&](unsigned attempts,bool success=false,const char *expected="blank-status-only",
                    const char *result="offscreen-refused") {
            AnathemaRadeonP0 p;
            guard=expected;
            start(p,result,"xtx-vga-db");
            guard="";
            assert(zero.dbCalls==attempts && p.sawScpm==success);
            if (!strcmp(expected,"missing-harvest") || !strcmp(expected,"status-changed"))
                assert(!strcmp(p.runtimeDB,"guard-not-matched"));
            if (success) assert(!strcmp(p.runtimeDB,"scpm=40000000 boot=absent issue=unknown"));
            if (!strcmp(result,"profile-mismatch")) assert(p.failedId==255);
        };
        check("profile-match-only");
        vga("missing-harvest"); assert(!extraReads && !sleeps && !zero.dbCalls);
        db(0,false,"missing-harvest"); assert(!extraReads);
        exclusions(0,0);
        withTable=true;
        // Even with the complete fixture, only the exact opt-in may map the DB.
        check(nullptr,"xtx-vga-db-x");
        check("profile-match-only"); dark("apu-absent"); vga("blank-status-only");
        // The runtime owner capture adds one console read ahead of the samples.
        for (unsigned pass:{1u,2u}) {
            for (auto word:{&msg,&mb}) for (unsigned capture:{2u,3u}) {
                auto saved=*word;
                prepare(pass);
                consoleAt=2*(pass-1)+capture;
                afterConsole=[&] { *word ^= word==&msg ? 1u : 16u; };
                db(0,false,"status-changed");
                assert(!consoleAt && sleeps==20*(pass-1));
                afterConsole={}; flip=nullptr; *word=saved;
            }
        }
        for (unsigned i=0;i<4;++i) regs[xtxDcn+XTX_HUBP_CNTL+i*XTX_HUBP_STRIDE] &= ~1u;
        // A refusal can have the right label but different pipe words.
        // Restore the exact DB profile at the closing console check.
        for (unsigned pass:{1u,2u}) for (unsigned n=0;n<XTX_PIPES;++n) {
            struct Change { uint32_t hubp, otg; };
            const Change changes[]={{0,0},{XTX_HUBP_TTU_DISABLE,0},{1u<<4,0},{1,0},{0,0x300}};
            for (auto change:changes) {
                bool same=!change.hubp && !change.otg;
                if (same && n) continue;
                prepare(pass);
                uint32_t h[]={0xf000a,0xf001a,0xf002a,0xf003a},t[]={0x300,0x300,0x300,0x300};
                h[n]^=change.hubp;
                t[n]^=change.otg;
                char saved[128];
                snprintf(saved,sizeof saved,"sample=%u hubp=%08x,%08x,%08x,%08x otg=%08x,%08x,%08x,%08x",
                         pass,h[0],h[1],h[2],h[3],t[0],t[1],t[2],t[3]);
                unsigned calls=0;
                consoleAt=2*pass;
                afterConsole=[&] {
                    bool opening=++calls==1;
                    for (unsigned i=0;i<XTX_PIPES;++i) {
                        regs[xtxDcn+XTX_HUBP_CNTL+i*XTX_HUBP_STRIDE]=opening?h[i]:0xf000a+(i<<4);
                        regs[xtxDcn+XTX_OTG_CONTROL+i*XTX_OTG_STRIDE]=opening?t[i]:0x300;
                    }
                    if (opening) consoleAt=1;
                };
                AnathemaRadeonP0 p;
                guard="blank-status-only";
                p.expectedSnapshot=saved;
                start(p,"offscreen-refused","xtx-vga-db");
                guard="";
                assert(calls==2 && !consoleAt && sleeps==20*(pass-1));
                assert(zero.dbCalls==(same?2u:0u) && p.sawScpm==same);
                assert(!strcmp(p.runtimeDB,same?"scpm=40000000 boot=absent issue=unknown":"runtime-profile"));
                flip=nullptr; afterConsole={};
            }
        }
        failCapture=true; db(0); assert(!failCapture);
        moveAfterCapture=true; db(0); assert(!moveAfterCapture); console.v_baseAddr-=4;
        db(2,true);
        for (unsigned i=0;i<2;i++) {
            // The VGA provider can be replaced without moving its BAR.
            copies[i].onMap=[&] { ++desktop.registry; };
            db(i+1); copies[i].onMap={}; --desktop.registry;
            copies[i].onRelease=[&] { ++desktop.registry; };
            db(i+1); copies[i].onRelease={}; --desktop.registry;
            zero.dbMaps[i]=nullptr; db(i+1); zero.dbMaps[i]=&copies[i];
            copies[i].p=nullptr; db(i+1); copies[i].p=data[i];
            --copies[i].n; db(i+1); ++copies[i].n;
            copies[i].p=data[i]+1; db(i+1); copies[i].p=data[i];
            for (auto field:{&console.v_baseAddr,&console.v_rowBytes,&console.v_height,
                             &console.v_width,&console.v_length,&console.v_depth,&console.v_offset}) {
                auto old=*field;
                copies[i].changeConsole=field; db(i+1);
                assert(*field==(old^4)); *field=old;
            }
            // Change live state on release of either copy, including the last.
            for (auto word:{&pci.props[1].v,&pci.hi,&pci.bar5,&pci.command,&mb,&msg,&loader,&counter,
                            &desktop.lo,&desktop.props[0].v,&domain(0),&domain(3),&pipe,&request,
                            &regs[xtxDcn+dbDomainConfig],&regs[xtxDcn+dbDomainConfig+3*XTX_DOMAIN_STRIDE],
                            &regs[xtxDcn+XTX_HUBP_CNTL],&regs[xtxDcn+XTX_OTG_CONTROL+3*XTX_OTG_STRIDE]}) {
                auto old=*word;
                copies[i].changeOnMap=word; db(i+1);
                assert(*word==(old^1)); *word=old;
                copies[i].changeOnRelease=word; db(i+1);
                assert(*word==(old^1)); *word=old;
            }
        }
        data[1][520]^=1; db(2); data[1][520]^=1;
        for (auto &d:data) put32(d+520,~0u);
        db(1);
        for (auto &d:data) put32(d+520,0x40000000);
        // Identical but malformed header, count, type, offset or size.
        for (unsigned at:{0u,4u,8u,12u,14u}) {
            for (auto &d:data) d[at]^=1;
            db(1);
            for (auto &d:data) d[at]^=1;
        }

        apus=0; db(0,false,"vga-absent"); apus=1;
        ++pci.hi; db(0,false,"","xtx-bar-stale"); --pci.hi;
        pci.command=6; db(0); pci.command=2;
        --zero.size; db(0); ++zero.size;
        const auto oldOffset=expectedOffset;
        mb=24576; expectedOffset=(24576ULL<<20)-65536; db(0);
        mb=24560; expectedOffset=oldOffset;
        for (auto word:{&msg,&loader,&counter}) { *word^=1; db(0); *word^=1; }
        mp[8]^=1; checksum(); db(0); mp[8]^=1;
        for (unsigned at:{0u,2u,4u,5u,6u}) { // ID, instance and version
            mp[at]^=1; checksum(); db(0,false,"","profile-mismatch"); mp[at]^=1;
        }
        auto harvest=table+table[28]+256*table[29];
        auto exclude=[&](unsigned id, unsigned instance) {
            put(harvest+8,id); harvest[10]=instance;
            put(table+30,sum(harvest,8+32*4)); checksum();
        };
        // A parsed table can still exclude the DCN or MMHUB we need.
        for (unsigned id:{271u,34u}) {
            exclude(id,0);
            for (const char *arg:{"xtx-dark","xtx-vga","xtx-vga-db"}) {
                AnathemaRadeonP0 p;
                start(p,"profile-mismatch",arg);
                assert(!strcmp(p.harvestTable,"parsed") && !strcmp(p.issue,"harvested"));
                assert(!extraReads && p.failedId==id && !p.runtimeDB[0] && !p.sawScpm && !zero.dbCalls && !sleeps);
            }
            exclude(id,1); // A different instance must not hide instance zero.
            db(2,true);
        }
        exclude(255,0);
        db(0,false,"","profile-mismatch");
        for (unsigned bases:{4u,6u}) {
            displayFixture(true,bases); put32(mp+8,0x16000); checksum(); db(0);
        }

        zero.dbMaps[0]=zero.dbMaps[1]=nullptr;
        for (unsigned n=0;n<XTX_PIPES;n++) domain(n)=oldDomains[n];
        pipe=oldPipe; request=oldRequest;
        loader=oldLoader; counter=oldCounter;
        displayFixture(true);
    };
    vga("vga-absent");
    desktop.props[0].v=0x1234; desktop.props[1].v=0x1111;
    desktop.lo=0x80000008; igpu.address=0x80000000; igpu.size=16ULL<<20;
    console.v_baseAddr=0x80000001;
    dark("apu-absent");
    vga("idle-samples-only"); assert(sleeps==20);
    // Change the second sample without starting timing or clearing blank.
    auto drift=[&](uint32_t &word,uint32_t mask) {
        consoleAt=3;
        afterConsole=[&] { word ^= mask; };
        vga("changed");
        assert(!consoleAt && sleeps==20 && !zero.dbCalls);
        afterConsole={}; word ^= mask;
    };
    for (unsigned n=0;n<XTX_PIPES;++n) {
        drift(regs[xtxDcn+XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE],XTX_HUBP_TTU_DISABLE);
        drift(regs[xtxDcn+XTX_OTG_CONTROL+n*XTX_OTG_STRIDE],0x300);
    }
    regs[xtxDcn+XTX_OTG_CONTROL]=1; vga("display-active");
    regs[xtxDcn+XTX_OTG_CONTROL]=0;
    regs[xtxDcn+XTX_HUBP_CNTL]=0; vga("display-active");
    regs[xtxDcn+XTX_HUBP_CNTL]=0xf000b;
    console.v_baseAddr=zero.getPhysicalAddress()|1; vga("picture-outside-vga");
    console.v_baseAddr=0x80000001;
    console.v_length=igpu.size; vga("idle-samples-only");
    // The full BAR contains both pitches. Only the row comparison can reject this.
    changeRow=true; vga("changed"); changeRow=false;
    assert(console.v_rowBytes==7744); console.v_rowBytes=7680;
    ++console.v_length; vga("picture-outside-vga"); console.v_length=0;
    for (unsigned timing : {0u, 0x300u}) {
        for (unsigned mask=0;mask<16;mask++) {
            for (unsigned n=0;n<4;n++) {
                regs[xtxDcn+XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE]=(mask&(1u<<n)) ? 0 : 0xf000b;
                regs[xtxDcn+XTX_OTG_CONTROL+n*XTX_OTG_STRIDE]=timing;
            }
            vga(mask ? "display-active" : "idle-samples-only");
        }
    }
    // WideLab physical XTX readback. Queue status alone cannot admit the device.
    for (unsigned n=0;n<4;n++) {
        regs[xtxDcn+XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE]=0xf000a+(n<<4);
        regs[xtxDcn+XTX_OTG_CONTROL+n*XTX_OTG_STRIDE]=0x300;
    }
    runtimeDBTests();
    vga("blank-status-only");
    // Change the desktop just after the first console read of each
    // sample, or the provider during the second, after the display reads.
    // The harness also checks that neither optional property appeared.
    for (unsigned pass=1;pass<=2;++pass) {
        auto stale=[&](unsigned capture, const char *reason) {
            prepare(pass);
            consoleAt=2*(pass-1)+capture;
            vga(reason);
            assert(!consoleAt && !zero.dbCalls && sleeps==20*(pass-1));
            afterConsole={}; flip=nullptr;
        };
        // A PCI match can survive a change in either discovery status
        // word. Exercise both ends of the sample that refused blanking.
        for (auto word:{&msg,&mb}) for (unsigned capture:{1u,2u}) {
            auto saved=*word;
            afterConsole=[&] { *word ^= word==&msg ? 1u : 16u; };
            stale(capture,"status-changed"); *word=saved;
        }
        // Reject the stale status before consulting the display profile.
        auto &request=regs[xtxDcn+XTX_IP_REQUEST];
        auto saved=request;
        afterConsole=[&] { msg ^= 1; request=0; };
        stale(1,"status-changed"); msg ^= 1; request=saved;
        for (auto word:{&console.v_baseAddr,&console.v_rowBytes,&console.v_height,
                       &console.v_width,&console.v_length,&console.v_depth,&console.v_offset}) {
            auto saved=*word;
            afterConsole=[&] { *word ^= 4; };
            stale(1,"console-changed"); *word=saved;
        }
        afterConsole=[&] { ++desktop.registry; };
        stale(2,"console-changed"); --desktop.registry;
        afterConsole=[&] { desktop.command ^= 4; };
        stale(2,"console-changed"); desktop.command ^= 4;
        afterConsole=[&] { pci.command ^= 4; };
        stale(2,"board-changed"); pci.command ^= 4;
    }
    for (unsigned i=0;i<4;++i) regs[xtxDcn+XTX_HUBP_CNTL+i*XTX_HUBP_STRIDE] &= ~1u;
    vga("blank-status-only");
    checkPower();
    auto fault=[&](unsigned off,unsigned value,const char *issue) {
        auto &v=regs[xtxDcn+off]; unsigned save=v;
        v=value; vga(issue); v=save;
    };
    for (auto v:{0u,~0u}) fault(XTX_IP_REQUEST,v,"dcn-power-unconfirmed");
    fault(XTX_PIPE_DIS,0x1000,"dcn-power-unconfirmed");
    for (unsigned n=0;n<XTX_PIPES;++n) {
        fault(XTX_PIPE_DIS,1u<<n,"dcn-power-unconfirmed");
        for (auto v:{1u,0x100u,~0u})
            fault(XTX_DOMAIN_PG_CONFIG+n*XTX_DOMAIN_STRIDE,v,"dcn-power-unconfirmed");
        for (auto v:{0u,0x40000000u,0x80000000u,0xc0000000u,~0u})
            fault(XTX_DOMAIN_PG_STATUS+n*XTX_DOMAIN_STRIDE,v,"dcn-power-unconfirmed");
        const unsigned h=XTX_HUBP_CLK_CNTL+n*XTX_HUBP_STRIDE, d=XTX_DPP_CONTROL+n*XTX_DPP_STRIDE;
        fault(h,~0u,"clock-unreadable"); fault(d,~0u,"clock-unreadable");
        hubpMask=1u<<n; fault(h,0x500001,"blank-status-only"); hubpMask=0;
        dppMask=1u<<n; fault(d,0x70000010,"blank-status-only"); dppMask=0;
    }
    for (unsigned n=0;n<4;n++) {
        auto &h=regs[xtxDcn+XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE];
        for (unsigned bit : {1u,3u,16u,17u,18u,19u}) {
            h ^= 1u<<bit; vga("display-active"); h ^= 1u<<bit;
        }
        h |= 1;
    }
    vga("idle-samples-only");
    for (unsigned n=0;n<4;n++) {
        auto &h=regs[xtxDcn+XTX_HUBP_CNTL+n*XTX_HUBP_STRIDE];
        // Lose just this pipe's blank request during the sampling interval.
        flip=&h; vga("blank-status-only"); flip=nullptr;
        assert(!(h & 1)); h |= 1;
        auto &t=regs[xtxDcn+XTX_OTG_CONTROL+n*XTX_OTG_STRIDE];
        t=~0u; vga("display-unreadable"); t=0x300;
        for (unsigned bit : {1u,3u,16u,17u,18u,19u}) {
            h ^= 1u<<bit; vga("blank-not-drained"); h ^= 1u<<bit;
        }
        // A fault on this pipe must win even when only its blank request is absent.
        const auto blanked=h;
        for (unsigned bit : {2u,11u,20u,21u,22u,23u,28u,29u,30u}) {
            h=blanked | (1u<<bit); vga("display-fault");
            h &= ~1u; vga("display-fault");
        }
        h=blanked;
    }
    for (unsigned n=0;n<4;n++) {
        auto &t=regs[xtxDcn+XTX_OTG_CONTROL+n*XTX_OTG_STRIDE];
        t=0x10300; vga("display-active"); // current only
        t=0x00301; vga("display-active"); // requested only, still blanked
        t=0;
    }
    vga("idle-samples-only");
    desktop.command=0xffff; vga("vga-bar-stale");
    desktop.command=0xffff0002; vga("idle-samples-only"); desktop.command=2;
    apus=2; vga("vga-ambiguous"); apus=1;
    desktop.registry=0; vga("vga-bar-stale"); desktop.registry=2;
    desktop.command=0; vga("vga-bar-stale"); desktop.command=2;
    desktop.lo|=4; vga("vga-bar-stale"); desktop.lo=0x80000008;
    // The picture still fits and the PCI value agrees with the descriptor.
    igpu.address-=0x800000; desktop.lo-=0x800000; vga("vga-bar-stale");
    igpu.address+=0x800000; desktop.lo+=0x800000;
    igpu.size*=2; vga("vga-bar-stale"); igpu.size/=2;
    flip=&desktop.lo; vga("vga-bar-stale"); flip=nullptr; desktop.lo=0x80000008;
    console.v_baseAddr=0x80fff001; vga("picture-outside-vga");
    desktop.props[0].v=0x1002; desktop.props[1].v=0x13c0;
    desktop.lo=0x9000000c; igpu.address=0x90000000; igpu.size=256ULL<<20;
    console.v_baseAddr=0; dark("console-unknown");
    console.v_baseAddr=0xffff800000000001ULL; dark("console-unknown");
    console.v_baseAddr=0x90000001; console.v_offset=UINT64_MAX; dark("console-unknown");
    five.size=sizeof regs-1; check("short-or-missing-bar5","xtx-dark");
    pci.props[1].v=0x13c0; check(nullptr,"xtx-dark");
    printf("XTX P0 diagnostic passed %u simulated start cases\n",checks);
}
