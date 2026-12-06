#include "audio_command_layout.h"
#include <array>
#include <cassert>
#include <cstdio>

template<class T> void store(std::span<uint8_t> data,size_t offset,T value){std::memcpy(data.data()+offset,&value,sizeof value);}
int main(){
    using namespace arm32_audio;
    std::array<uint8_t,0x400> data{};
    for(auto layout:{Layout::legacy,Layout::modern}){
        data.fill(0);uint32_t at=0x18;bool old=layout==Layout::legacy;
        auto header=[&](uint32_t offset,uint16_t size,uint16_t id){
            store(data,offset,uint32_t(0xcafebabe));
            if(old){store(data,offset+4,size);store(data,offset+6,id);data[offset+0x10]=1;}
            else{data[offset+4]=1;data[offset+5]=uint8_t(id);store(data,offset+6,size);}
        };
        header(at,0x20,4);at+=0x20;
        header(at,old?0x128:0x130,old?15:16);
        if(old){store(data,at+0x120,int8_t(-2));store(data,at+0x121,int8_t(7));}
        else{store(data,at+0x120,int16_t(-2));store(data,at+0x122,int16_t(257));}
        assert(detect(data,2)==layout);assert(walks(data,2,layout));
        Command cmd{};assert(command_at(data,at,layout,cmd));assert(cmd.enabled && device_sink(layout,cmd));
        assert(input_index(data,layout,cmd,0)==-2);assert(input_index(data,layout,cmd,1)==(old?7:257));
        assert(!walks(std::span<const uint8_t>(data.data(),at+0x20),2,layout));
        assert(detect(data,3)==Layout::unknown);
    }
    data.fill(0);assert(detect(data,1)==Layout::unknown);
    puts("both ARM32 audio command formats, index widths and malformed lists passed");
}
