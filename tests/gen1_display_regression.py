"""Verify V1 Gen1 mode letters and signal bars, using the values a Gen1 (V3.8945) sent on the bench."""
from pathlib import Path
import subprocess
import tempfile

s = Path('src/v1_packet.cpp').read_text()
code = s[s.index('static uint8_t modeFromBogeyDigit('):s.index('BandArrowData processBandArrow_v2(')]
prefix = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#define MAX_BARS 6
enum Modes {MODE_ALL_BOGEYS=1,MODE_LOGIC=2,MODE_ADVLOGIC=3,MODE_EURO_K_ON=4,MODE_EURO_K_OFF=5,
            MODE_EURO_CUSTOM_K_ON=6,MODE_EURO_CUSTOM_K_OFF=7};
'''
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
 puts("PASS: Gen1 mode letters (A l L U u C c) and bar graph to 6 bars");
}
'''
with tempfile.TemporaryDirectory(prefix='v1-gen1-display-') as tmp:
    d = Path(tmp)
    (d/'test.cpp').write_text(prefix + code + suffix)
    subprocess.run(['clang++','-std=c++17','-fsanitize=address,undefined',str(d/'test.cpp'),'-o',str(d/'test')],check=True)
    subprocess.run([str(d/'test')],check=True)
