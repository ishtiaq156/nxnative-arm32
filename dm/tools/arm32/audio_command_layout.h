#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <span>

namespace arm32_audio {
enum class Layout { unknown, legacy, modern };
struct Command { uint32_t offset, size, id; bool enabled; };
template<class T> T load(std::span<const uint8_t> bytes, size_t offset) {
    T value; std::memcpy(&value,bytes.data()+offset,sizeof value);return value;
}
inline bool command_at(std::span<const uint8_t> bytes, uint32_t at, Layout layout, Command& out) {
    if(layout==Layout::unknown || at>bytes.size() || bytes.size()-at<0x14 || load<uint32_t>(bytes,at)!=0xcafebabe)return false;
    bool legacy=layout==Layout::legacy;
    uint32_t size=load<uint16_t>(bytes,at+(legacy?4:6));
    if(size<0x14 || size>bytes.size()-at)return false;
    out={at,size,legacy?uint32_t(load<uint16_t>(bytes,at+6)):uint32_t(bytes[at+5]),bool(bytes[at+(legacy?0x10:4)])};
    return true;
}
inline bool walks(std::span<const uint8_t> bytes,uint32_t count,Layout layout) {
    uint32_t at=0x18;Command cmd{};
    for(uint32_t i=0;i<count;i++){if(!command_at(bytes,at,layout,cmd))return false;at+=cmd.size;}
    return true;
}
inline Layout detect(std::span<const uint8_t> bytes,uint32_t count) {
    if(!count)return Layout::unknown;
    bool a=walks(bytes,count,Layout::legacy),b=walks(bytes,count,Layout::modern);
    return a==b?Layout::unknown:a?Layout::legacy:Layout::modern;
}
inline bool device_sink(Layout layout,const Command& c) {
    return layout==Layout::legacy?c.id==15 && c.size==0x128:layout==Layout::modern && c.id==16 && c.size==0x130;
}
inline int input_index(std::span<const uint8_t> bytes,Layout layout,const Command& c,unsigned i) {
    return layout==Layout::legacy?load<int8_t>(bytes,c.offset+0x120+i):load<int16_t>(bytes,c.offset+0x120+2*i);
}
}
