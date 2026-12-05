"""Verify the on-screen brightness slider is saved across reboots with one flash write per adjustment."""
from pathlib import Path
import subprocess
import tempfile

s = Path('src/utils.cpp').read_text()
start = s.index('static bool brightnessSavePending')
code = s[start:s.index('\n}\n', s.index('void serviceBrightnessSave()')) + 3]
prefix = r'''
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <map>
#include <string>
#define BRIGHTNESS_SAVE_DELAY_MS 1500
unsigned long now = 0;
unsigned long millis(){return now;}
struct {void printf(const char*, ...){}} Serial;
struct {uint8_t level=175; void setBrightness(uint8_t v){level=v;}} amoled;
struct {uint8_t brightness=175;} settings;
struct Prefs {
 std::map<std::string,unsigned> nvs; int writes=0; bool open=false;
 void begin(const char*, bool){open=true;}
 void end(){open=false;}
 void putUInt(const char*k, unsigned v){assert(open);nvs[k]=v;++writes;}
} preferences;
'''
suffix = r'''
int main(){
 // A drag reports many values; only the final one is written, once
 for(int v=200;v>=60;v-=10){set_var_brightness(v);now+=50;serviceBrightnessSave();}
 assert(amoled.level==60 && settings.brightness==60);
 assert(preferences.writes==0);
 now+=BRIGHTNESS_SAVE_DELAY_MS;serviceBrightnessSave();
 assert(preferences.writes==1 && preferences.nvs["brightness"]==60);
 // Nothing more is written until the slider moves again
 now+=10000;serviceBrightnessSave();
 assert(preferences.writes==1);
 set_var_brightness(120);now+=BRIGHTNESS_SAVE_DELAY_MS;serviceBrightnessSave();
 assert(preferences.writes==2 && preferences.nvs["brightness"]==120);
 puts("PASS: slider brightness is saved once after the slider settles");
}
'''
with tempfile.TemporaryDirectory(prefix='v1-brightness-') as tmp:
    d = Path(tmp)
    (d/'test.cpp').write_text(prefix + code.replace('extern "C" ', '') + suffix)
    subprocess.run(['clang++','-std=c++17','-fsanitize=address,undefined',str(d/'test.cpp'),'-o',str(d/'test')],check=True)
    subprocess.run([str(d/'test')],check=True)
