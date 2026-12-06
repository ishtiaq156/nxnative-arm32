// ARM32 SDK CPU/manual audio: original renderer, SDK-created worker and native
// sound-card pacing. This file is included inside Runtime, like nvn_adapters.inc.
struct AudioState {
    std::atomic<bool> open{false};u32 allocation=0,thread_type=0;
    std::array<u32,2> handle{};std::vector<int16_t> frame;
    std::recursive_mutex render_mutex;u64 frames=0,nonsilent=0;
    arm32_audio::Layout layout=arm32_audio::Layout::unknown;unsigned incomplete=0;
} audio;
u32 arm_immediate(u32 instruction){return std::rotr(instruction&255,int((instruction>>8)&15)*2);}
u32 arm_branch_target(u32 pc,u32 instruction){
    u32 target=pc+8+(int32_t(instruction<<8)>>6);
    // ARM ELF PLT: ADD ip,pc,#...; ADD ip,ip,#...; LDR pc,[ip,#...].
    u32 a=read<u32>(target),b=read<u32>(target+4),c=read<u32>(target+8);
    if((a&0xfffff000)==0xe28fc000 && (b&0xfffff000)==0xe28cc000 && (c&0xfffff000)==0xe5bcf000)
        return read<u32>(target+8+arm_immediate(a)+arm_immediate(b)+(c&4095));
    return target;
}
u32 member_before_call(const char* function,const char* callee){
    u32 start=original_export(function),expected=original_export(callee);
    std::array<std::optional<u32>,16> offsets{};offsets[0]=0;
    for(u32 pc=start;pc<start+128;pc+=4){
        u32 op=read<u32>(pc),dst=(op>>12)&15,src=(op>>16)&15;
        if((op&0xffff0ff0)==0xe1a00000)offsets[dst]=offsets[op&15];
        else if((op&0xfff00000)==0xe2800000)offsets[dst]=offsets[src]?std::optional<u32>(*offsets[src]+arm_immediate(op)):std::nullopt;
        else if((op&0xff000000)==0xeb000000){
            if(arm_branch_target(pc,op)==expected && offsets[0])return *offsets[0];
            for(auto n:{0,1,2,3,12})offsets[n].reset();
        }
    }
    throw std::runtime_error(std::string("unrecognized ARM32 audio member access: ")+function);
}
void audio_start(u32 handle){
    if(!host.pcm_open || !host.pcm_write || !host.pcm_close)throw std::runtime_error("ARM32 audio output bridge is unavailable");
    if(audio.open.load())throw std::runtime_error("a second ARM32 audio renderer is not supported");
    audio.handle={read<u32>(handle),read<u32>(handle+4)};
    // As in the native backend, use SDK allocation and thread construction: the
    // original thread wrapper initializes ThreadType, TLS and lock ownership.
    audio.allocation=guest_call_at(original_export("malloc"),{0x12200,0,0,0});
    if(!audio.allocation)throw std::runtime_error("ARM32 audio worker allocation failed");
    audio.thread_type=(audio.allocation+15)&~15u;
    memset(pointer(audio.thread_type,0x200,true),0,0x200);
    u32 stack=(audio.thread_type+0x200+4095)&~4095u;
    std::array<u32,2> tail{0x10000,9};
    u32 result=guest_call_at(original_export("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_ji"),{audio.thread_type,ReturnPC+48,0,stack},tail);
    if(result)throw std::runtime_error("ARM32 audio CreateThread failed "+hex(result));
    audio.frames=audio.nonsilent=0;audio.layout=arm32_audio::Layout::unknown;audio.incomplete=0;audio.open=true;
    guest_call_at(original_export("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE"),{audio.thread_type,0,0,0});
    log("ARM32 audio: SDK worker started, CPU/manual renderer paced by native output");
}
void audio_close(u32 object,u32 state){
    bool ours=audio.open.load() && audio.handle[0]==object;
    if(ours){
        audio.open=false;
        guest_call_at(original_export("_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE"),{audio.thread_type,0,0,0});
        guest_call_at(original_export("_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE"),{audio.thread_type,0,0,0});
    }
    guest_call_at(original_export("_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE"),{object,state,0,0});
    if(ours){guest_call_at(original_export("free"),{audio.allocation,0,0,0});audio.allocation=audio.thread_type=0;}
}
void audio_loop(){
    if(host.mark_host_thread)host.mark_host_thread();
    void* output=host.pcm_open();
    struct Close{Runtime& runtime;void* output;~Close(){runtime.host.pcm_close(output);}} close{*this,output};
    u32 execute=original_export("_ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE");
    while(audio.open.load()){
        std::vector<int16_t> frame;
        {std::lock_guard lock(audio.render_mutex);audio.frame.clear();
            u32 rc=guest_call_at(execute,{audio.handle[0],audio.handle[1],0,0});
            if(rc)throw std::runtime_error("ARM32 ExecuteAudioRendererRendering failed "+hex(rc));
            frame=audio.frame;
        }
        // Before the SDK has generated a DeviceSink, the renderer still signals
        // its event and the output clock must advance, as in the native backend.
        if(frame.empty())frame.resize(480);
        host.pcm_write(output,frame.data(),frame.size()/2);
    }
}
u32 audio_execute(u32 implementation){
    std::lock_guard lock(audio.render_mutex);
    constexpr const char* execute="_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRendererRenderingEv";
    constexpr const char* update="_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvjS3_jPKvj";
    constexpr const char* lock_name="_ZN2nn2os9LockMutexEPNS0_9MutexTypeE";
    u32 system=implementation+member_before_call(execute,"_ZNK2nn5audio6server17AudioRenderSystem16GetExecutionModeEv");
    u32 mutex=system+member_before_call(update,lock_name);
    guest_call_at(original_export(lock_name),{mutex,0,0,0});
    u32 rc=guest_call_at(original_export(execute),{implementation,0,0,0});
    if(!rc){
        u32 commands=guest_call_at(original_export("_ZNK2nn5audio6server17AudioRenderSystem26GetCommandBufferWorkBufferEv"),{system,0,0,0});
        u32 size=guest_call_at(original_export("_ZNK2nn5audio6server17AudioRenderSystem30GetCommandBufferWorkBufferSizeEv"),{system,0,0,0});
        audio_capture(commands,size);
    }
    guest_call_at(original_export("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE"),{mutex,0,0,0});
    return rc;
}
void audio_capture(u32 list,u32 capacity){
    if(capacity<0x18 || capacity>64u<<20)throw std::runtime_error("invalid ARM32 audio command capacity");
    u32 count=read<u32>(list+4),mix=read<u32>(list+8),buffers=read<u32>(list+12),samples=read<u32>(list+16),rate=read<u32>(list+20);
    if(!count)return;
    if(count>100000 || !samples || samples>1024)throw std::runtime_error("invalid ARM32 audio command header");
    auto bytes=std::span<const uint8_t>(static_cast<const uint8_t*>(pointer(list,capacity,false)),capacity);
    using arm32_audio::Layout;
    if(audio.layout==Layout::unknown){
        audio.layout=arm32_audio::detect(bytes,count);
        if(audio.layout==Layout::unknown){
            // Like the native renderer, do not infer an ABI from an incomplete
            // or ambiguous list before the game's first RequestUpdate.
            if(++audio.incomplete==1)log("ARM32 audio: incomplete or ambiguous initial command list; waiting for a complete layout");
            if(audio.incomplete>200)throw std::runtime_error("unrecognized ARM32 audio command layout after startup");
            return;
        }
        log(std::string("ARM32 audio: command layout ")+(audio.layout==Layout::legacy?"legacy (size/ID)":"modern (enabled/ID/size)"));
    }
    if(!arm32_audio::walks(bytes,count,audio.layout))throw std::runtime_error("malformed ARM32 audio command list");
    u32 at=0x18;
    for(u32 i=0;i<count;i++){
        arm32_audio::Command cmd{};if(!arm32_audio::command_at(bytes,at,audio.layout,cmd))throw std::runtime_error("invalid ARM32 audio command");
        u32 command=list+at,size=cmd.size;
        if(arm32_audio::device_sink(audio.layout,cmd) && cmd.enabled){
            // Both verified A32 sinks have pointer +0x118 and count +0x11c.
            // Legacy indices are s8; the modern 0x130-byte sink uses s16.
            if(rate!=48000)throw std::runtime_error("unsupported ARM32 DeviceSink sample rate");
            u32 inputs=read<u32>(command+0x11c);if(!inputs)return;
            if(inputs>6)throw std::runtime_error("invalid ARM32 DeviceSink input count");
            std::array<u32,6> channels{};
            for(u32 c=0;c<inputs;c++){int index=arm32_audio::input_index(bytes,audio.layout,cmd,c);if(index<0 || u32(index)>=buffers)throw std::runtime_error("ARM32 DeviceSink input exceeds mix buffers");u64 addr=u64(mix)+u64(index)*samples*4;if(addr>UINT32_MAX)throw std::runtime_error("ARM32 DeviceSink mix address overflow");channels[c]=u32(addr);pointer(channels[c],samples*4,false);}
            audio.frame.resize(samples*2);bool loud=false;
            for(u32 s=0;s<samples;s++){
                auto value=[&](unsigned c)->int64_t{return read<int32_t>(channels[c]+s*4);};
                int64_t left=value(0),right=inputs>1?value(1):left;
                if(inputs==6){int64_t center=value(2)*23167+value(3)*8224;left=(left*32768+center+value(4)*23167)>>15;right=(right*32768+center+value(5)*23167)>>15;}
                audio.frame[2*s]=int16_t(std::clamp<int64_t>(left,-32768,32767));audio.frame[2*s+1]=int16_t(std::clamp<int64_t>(right,-32768,32767));
                loud|=audio.frame[2*s]!=0 || audio.frame[2*s+1]!=0;
            }
            audio.frames++;audio.nonsilent+=loud;
            if(audio.frames==1 || audio.frames%2000==0)log("ARM32 audio: rendered "+std::to_string(audio.frames)+" frames, nonsilent="+std::to_string(audio.nonsilent)+" samples="+std::to_string(samples));
            return;
        }
        at+=size;
    }
}
