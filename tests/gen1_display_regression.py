"""Verify V1 Gen1 mode letters, signal bars, alert table rows and the alert data start, using frames a
Gen1 (V3.8945) sent over a V1C LE on the bench (2026-12-16)."""
from pathlib import Path
import subprocess
import tempfile

s = Path('src/v1_packet.cpp').read_text()
code = s[s.index('static uint8_t modeFromBogeyDigit('):s.index('BandArrowData processBandArrow_v2(')]
h = Path('src/v1_packet.h').read_text()
decls = ''.join(h[h.index(start):h.index(end, h.index(start)) + len(end)] + '\n' for start, end in (
    ('enum Direction {', '};'), ('enum Band {', '};'), ('enum Modes {', '};'), ('struct AlertRowInfo {', '};')))
prefix = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>
#define MAX_BARS 6
''' + decls
suffix = r'''
int main(){
 // Idle bogey counter images (bench), with and without the dot.
 assert(modeFromBogeyDigit(0x77)==MODE_ALL_BOGEYS);
 assert(modeFromBogeyDigit(0x18)==MODE_LOGIC);
 assert(modeFromBogeyDigit(0x98)==MODE_LOGIC);
 assert(modeFromBogeyDigit(0x38)==MODE_ADVLOGIC);
 assert(modeFromBogeyDigit(0x3e)==MODE_EURO_K_ON);
 assert(modeFromBogeyDigit(0x1c)==MODE_EURO_K_OFF);
 assert(modeFromBogeyDigit(0x39)==MODE_EURO_CUSTOM_K_ON);
 assert(modeFromBogeyDigit(0x58)==MODE_EURO_CUSTOM_K_OFF);
 // Bogey counts and laser are not modes.
 assert(modeFromBogeyDigit(0x06)==0);  // 1
 assert(modeFromBogeyDigit(0x49)==0);  // laser
 assert(modeFromBogeyDigit(0x00)==0);
 // Gen1 bar graph bytes seen on the bench: 2 to 8 LEDs onto 1 to 6 bars.
 const uint8_t bar[]={0x00,0x01,0x03,0x07,0x0f,0x1f,0x3f,0x7f,0xff};
 const uint8_t bars[]={0,1,1,2,3,4,5,6,6};
 for(int i=0;i<9;++i) assert(gen1BarsFromBarGraph(bar[i])==bars[i]);
 // Whole frames the Gen1 sent (b014 btsnoop and esp.txt). Their checksums prove the transcription.
 typedef std::vector<uint8_t> F;
 const F idleTable={0xaa,0xd6,0xea,0x43,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xb5,0xab};   // 10:40:13.963
 const F kRear={0xaa,0xd6,0xea,0x43,0x08,0x11,0x5e,0x5f,0xbc,0xd7,0x84,0x81,0x1b,0xab};       // 10:41:22.902
 const F kFront={0xaa,0xd6,0xea,0x43,0x08,0x11,0x5e,0x62,0xcb,0xc1,0x24,0x81,0xb7,0xab};       // 10:41:30.342
 const F ka2a={0xaa,0xd6,0xea,0x43,0x08,0x12,0x87,0x6d,0xa0,0xba,0x82,0x81,0x18,0xab};        // 10:41:52.963
 const F ka2b={0xaa,0xd6,0xea,0x43,0x08,0x22,0x87,0x72,0x9e,0xb7,0x82,0x01,0xa8,0xab};        // 10:41:53.021
 const F t3a={0xaa,0xd6,0xea,0x43,0x08,0x13,0x5e,0x5d,0xac,0xbd,0x84,0x01,0x71,0xab};         // 10:44:26.207
 const F t3b={0xaa,0xd6,0xea,0x43,0x08,0x23,0x87,0x6d,0x9f,0xc9,0x82,0x81,0x37,0xab};         // 10:44:26.294
 const F t3c={0xaa,0xd6,0xea,0x43,0x08,0x33,0x87,0x72,0x9f,0xc6,0x82,0x01,0xc9,0xab};         // 10:44:26.415
 const F busy={0xaa,0xd8,0xea,0x66,0x02,0x41,0x15,0xab};                                        // 10:40:12.640 infV1Busy 41
 const F echo={0xaa,0xda,0xe6,0x41,0x01,0xac,0xab};                     // our own reqStartAlertData, echoed by the V1C LE
 const F display={0xaa,0xd8,0xea,0x31,0x09,0x39,0x39,0x00,0x00,0x00,0x3c,0x00,0x00,0x54,0xab}; // idle, C
 const F version={0xaa,0xd6,0xea,0x02,0x08,0x56,0x33,0x2e,0x38,0x39,0x34,0x35,0x05,0xab};     // V3.8945
 for (const F* f : {&idleTable,&kRear,&kFront,&ka2a,&ka2b,&t3a,&t3b,&t3c,&busy,&echo,&display,&version}) {
  unsigned sum=0; for (size_t i=0;i+2<f->size();++i) sum+=(*f)[i];
  assert((sum&0xff)==(*f)[f->size()-2]);
 }
 // Rows decode to band, direction, frequency and priority.
 AlertRowInfo r=decodeAlertRow(&kRear[5]);
 assert(r.index==1&&r.count==1&&r.freqMhz==24159&&r.band==BAND_K&&r.dir==DIR_REAR&&r.priority&&!r.junk);
 assert(r.front==0xbc&&r.rear==0xd7&&r.aux==0x81);
 r=decodeAlertRow(&kFront[5]); assert(r.band==BAND_K&&r.dir==DIR_FRONT&&r.freqMhz==24162);
 r=decodeAlertRow(&ka2a[5]); assert(r.index==1&&r.count==2&&r.band==BAND_KA&&r.dir==DIR_REAR&&r.freqMhz==34669&&r.priority);
 r=decodeAlertRow(&ka2b[5]); assert(r.index==2&&r.count==2&&r.band==BAND_KA&&r.freqMhz==34674&&!r.priority);
 // Three rows: K 24.157 first, but the Ka 34.669 in row 2 is the priority alert.
 r=decodeAlertRow(&t3a[5]); assert(r.index==1&&r.count==3&&r.band==BAND_K&&r.freqMhz==24157&&!r.priority);
 r=decodeAlertRow(&t3b[5]); assert(r.index==2&&r.band==BAND_KA&&r.freqMhz==34669&&r.priority);
 r=decodeAlertRow(&t3c[5]); assert(r.index==3&&r.band==BAND_KA&&r.freqMhz==34674&&!r.priority);
 r=decodeAlertRow(&idleTable[5]); assert(r.count==0&&r.band==BAND_NONE&&r.dir==DIR_NONE);
 // Alert data start, as at the Gen1 connect at 10:40:12: busy replies, the echo of our request,
 // display data and the version do not start it; the first alert table (even empty) does.
 noteV1Connected();
 for (const F* f : {&echo,&busy,&display,&version,&echo,&busy}) {
  noteEspFrame(f->data(),f->size());
  assert(!alertDataStarted());
 }
 noteEspFrame(idleTable.data(),idleTable.size()); assert(alertDataStarted());
 noteV1Connected(); assert(!alertDataStarted());
 noteEspFrame(kRear.data(),kRear.size()); assert(alertDataStarted());
 puts("PASS: Gen1 mode letters (A l L U u C c), bar graph to 6 bars, alert table rows, alert data start");
}
'''
with tempfile.TemporaryDirectory(prefix='v1-gen1-display-') as tmp:
    d = Path(tmp)
    (d/'test.cpp').write_text(prefix + code + suffix)
    subprocess.run(['clang++','-std=c++17','-fsanitize=address,undefined',str(d/'test.cpp'),'-o',str(d/'test')],check=True)
    subprocess.run([str(d/'test')],check=True)
