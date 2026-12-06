// Compile-only ARM32 -> ARM64 probe. Generated blocks are relocatable objects,
// not a runnable game. No guest instruction or generated block is executed.
#include <algorithm>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <vector>
#include <boost/variant.hpp>
#include <oaknut/oaknut.hpp>
#include <dynarmic/frontend/A32/a32_location_descriptor.h>
#include <dynarmic/frontend/A32/translate/a32_translate.h>
#include <dynarmic/frontend/A32/translate/translate_callbacks.h>
#include <dynarmic/backend/arm64/a32_jitstate.h>
#include <dynarmic/backend/arm64/emit_arm64.h>
#include <dynarmic/backend/arm64/fastmem.h>
#include <dynarmic/common/fp/fpcr.h>
#include <dynarmic/ir/basic_block.h>
#include <dynarmic/ir/microinstruction.h>
#include <dynarmic/ir/opcodes.h>
#include <dynarmic/ir/opt/passes.h>
using namespace Dynarmic;
using namespace Dynarmic::Backend::Arm64;
struct Input : A32::TranslateCallbacks {
    std::vector<char> image; uint32_t text_size, base; unsigned reads=0;
    std::optional<uint32_t> MemoryReadCode(uint32_t pc) override {
        if (++reads > 65536) throw std::runtime_error("basic block exceeds compile probe instruction limit");
        if (pc < base || pc-base > text_size || text_size-(pc-base)<4) return std::nullopt;
        uint32_t v; std::memcpy(&v,image.data()+(pc-base),4); return v;
    }
    bool PreCodeReadHook(bool, uint32_t, A32::IREmitter&) override { return true; }
    void PreCodeTranslationHook(bool, uint32_t, A32::IREmitter&) override {}
    uint64_t GetTicksForCode(bool,uint32_t,uint32_t) override { return 1; }
};
struct Targets : boost::static_visitor<void> {
    std::set<uint64_t>& next;
    explicit Targets(std::set<uint64_t>& n):next(n){}
    void operator()(const IR::Term::Interpret&) const { throw std::runtime_error("ARM32 instruction requires an interpreter fallback"); }
    void operator()(const IR::Term::Invalid&) const { throw std::runtime_error("invalid translated terminal"); }
    void operator()(const IR::Term::LinkBlock& t) const {next.insert(t.next.Value());}
    void operator()(const IR::Term::LinkBlockFast& t) const {next.insert(t.next.Value());}
    void operator()(const IR::Term::If& t) const {boost::apply_visitor(*this,t.then_);boost::apply_visitor(*this,t.else_);}
    void operator()(const IR::Term::CheckBit& t) const {boost::apply_visitor(*this,t.then_);boost::apply_visitor(*this,t.else_);}
    void operator()(const IR::Term::CheckHalt& t) const {boost::apply_visitor(*this,t.else_);}
    template<class T> void operator()(const T&) const {}
};
static EmitConfig Config() {
    EmitConfig c{};
    c.optimizations = all_safe_optimizations;
    c.page_table_address_space_bits=32; c.fastmem_address_space_bits=32;
    c.enable_cycle_counting=true;
    c.descriptor_to_fpcr=[](const IR::LocationDescriptor& d){return FP::FPCR{A32::LocationDescriptor{d}.FPSCR().Value()};};
    c.emit_cond=EmitA32Cond; c.emit_condition_failed_terminal=EmitA32ConditionFailedTerminal;
    c.emit_terminal=EmitA32Terminal; c.emit_check_memory_abort=EmitA32CheckMemoryAbort;
    c.state_nzcv_offset=offsetof(A32JitState,cpsr_nzcv);
    c.state_fpsr_offset=offsetof(A32JitState,fpsr);
    c.state_exclusive_state_offset=offsetof(A32JitState,exclusive_state);
    return c;
}
static void U64(std::ostream& o,uint64_t v) { for(int i=0;i<8;i++)o.put(char(v>>(8*i))); }
static void Compile(int argc,char** argv) {
    if(argc!=6)throw std::runtime_error("usage: nx_arm32_compile <module image> <text size> <guest base> <seed descriptors> <output object>");
    Input in; std::ifstream f(argv[1],std::ios::binary); if(!f)throw std::runtime_error("cannot open module image");
    in.image.assign(std::istreambuf_iterator<char>(f),{});
    in.text_size=std::stoull(argv[2],nullptr,0); if(in.text_size>in.image.size())throw std::runtime_error("text extends beyond module image");
    auto base=std::stoull(argv[3],nullptr,0);
    if(base>0xffffffffull || (base&3))throw std::runtime_error("invalid ARM32 guest base");
    in.base=base;
    if(uint64_t(in.base)+in.image.size()>0x100000000ull)throw std::runtime_error("module exceeds ARM32 address space");
    std::ifstream seeds(argv[4]); if(!seeds)throw std::runtime_error("cannot read seed descriptors");
    std::deque<uint64_t> queue;uint64_t seed;
    while(seeds>>std::hex>>seed)queue.push_back(seed);
    if(!seeds.eof())throw std::runtime_error("invalid seed descriptor");
    std::set<uint64_t> seen;
    std::string partial=std::string(argv[5])+".partial";
    std::ofstream out(partial,std::ios::binary|std::ios::trunc); if(!out)throw std::runtime_error("cannot create compiled object");
    out.write("NXA32OB1",8); U64(out,1);
    Dynarmic::Backend::ExceptionHandler eh; FastmemManager fm(eh); auto conf=Config();
    std::vector<uint32_t> buf(1<<20);
    uint64_t count=0, bytes=0;
    while(!queue.empty()) {
        auto value=queue.front();queue.pop_front();
        if(!seen.insert(value).second)continue;
        A32::LocationDescriptor loc{IR::LocationDescriptor{value}};
        if(loc.PC()<in.base || loc.PC()-in.base>=in.text_size)continue; // external module target; retained in the relocation record.
        std::cerr<<"COMPILE "<<std::hex<<value<<std::dec<<"\n";
        in.reads=0;
        auto block=A32::Translate(loc,&in,{A32::ArchVersion::v8,false,true, uint16_t((1u<<10)|(1u<<11)|(1u<<15))});
        std::set<uint64_t> next;
        boost::apply_visitor(Targets(next),block.GetTerminal());
        if(block.HasConditionFailedLocation())next.insert(block.ConditionFailedLocation().Value());
        for(const auto& inst:block)if(inst.GetOpcode()==IR::Opcode::PushRSB && inst.GetArg(0).IsImmediate())next.insert(inst.GetArg(0).GetU64());
        Optimization::PolyfillPass(block,{}); Optimization::NamingPass(block);
        Optimization::A32GetSetElimination(block,{.convert_nzc_to_nz=true});
        Optimization::DeadCodeElimination(block); Optimization::ConstantPropagation(block);
        Optimization::DeadCodeElimination(block); Optimization::IdentityRemovalPass(block); Optimization::VerificationPass(block);
        const auto end=block.EndLocation().Value();
        oaknut::CodeGenerator code(buf.data(),buf.data());
        auto obj=EmitArm64(code,std::move(block),conf,fm);
        if(!obj.fastmem_patch_info.empty())throw std::runtime_error("unexpected process-specific fastmem patch in offline object");
        std::vector<std::pair<uint64_t,std::vector<BlockRelocation>>> links;
        for(auto& [desc,relocs]:obj.block_relocations)links.emplace_back(desc.Value(),relocs);
        std::sort(links.begin(),links.end(),[](auto& a,auto& b){return a.first<b.first;});
        U64(out,value); U64(out,end); U64(out,obj.size); U64(out,obj.relocations.size()); U64(out,links.size());
        out.write(reinterpret_cast<const char*>(obj.entry_point),obj.size);
        for(auto& rel:obj.relocations) {U64(out,rel.code_offset);U64(out,static_cast<uint64_t>(rel.target));}
        for(auto& [desc,relocs]:links){U64(out,desc);U64(out,relocs.size());for(auto& rel:relocs){U64(out,rel.code_offset);U64(out,static_cast<uint64_t>(rel.type));}}
        if(!out)throw std::runtime_error("compiled object write failed");
        for(auto target:next)queue.push_back(target);
        ++count; bytes+=obj.size;
        if(count%256==0)std::cout<<"PROGRESS "<<count<<" blocks "<<bytes<<" native bytes\n"<<std::flush;
        if(count>1000000)throw std::runtime_error("compile probe block limit reached");
    }
    out.flush();if(!out)throw std::runtime_error("compiled object flush failed");out.close();
    if(!count)throw std::runtime_error("no blocks compiled");
    std::filesystem::rename(partial,argv[5]);
    std::cout<<"COMPILED "<<count<<" blocks "<<bytes<<" native bytes; guest execution: disabled\n";
}
int main(int argc,char** argv){try{
    if(argc==2 && std::string(argv[1])=="--layout") {
        std::cout<<"{\"state_size\":"<<sizeof(A32JitState)
                 <<",\"tpidrurw_offset\":"<<offsetof(A32JitState,tpidrurw)
                 <<",\"tpidruro_offset\":"<<offsetof(A32JitState,tpidruro)
                 <<",\"exception_target\":"<<static_cast<unsigned>(LinkTarget::ExceptionRaised)
                 <<",\"counter_target\":"<<static_cast<unsigned>(LinkTarget::GetCNTPCT)
                 <<",\"link_target_count\":"<<(static_cast<unsigned>(LinkTarget::GetTicksRemaining)+1)<<"}\n";
        return 0;
    }
    Compile(argc,argv);return 0;}catch(const std::exception& e){std::cerr<<"[RED] "<<e.what()<<"\n";return 1;}}
