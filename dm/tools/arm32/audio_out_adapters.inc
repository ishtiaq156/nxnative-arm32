// Legacy PCM AudioOut: reuse the native service. A32's SDK descriptor has
// 64-bit slots but 32-bit guest addresses. Never pass its embedded address
// to the native audio consumer, which may retain the descriptor asynchronously.
struct AudioOutDescriptor {
    void* next=nullptr;void* ptr=nullptr;u64 cap=0,size=0,offset=0;
};
static_assert(sizeof(AudioOutDescriptor)==40 && offsetof(AudioOutDescriptor,ptr)==8 &&
              offsetof(AudioOutDescriptor,size)==24 && offsetof(AudioOutDescriptor,offset)==32);
struct AudioOutBlock {
    AudioOutDescriptor desc;
    std::vector<uint8_t> pcm;
};
struct AudioOutObject {
    std::array<u32,4> info{};
    std::mutex mutex;
    std::map<u32,std::unique_ptr<AudioOutBlock>> pending;
    bool closed=false;
};
std::mutex audio_out_mutex;
std::map<u32,std::shared_ptr<AudioOutObject>> audio_outputs;
void audio_out_service(const ServiceBinding& binding,void* fn,std::array<u32,16>& r){
    using A=ServiceAdapter;
    std::string_view name=binding.name;
    u32 guest=r[0];
    if(binding.adapter==A::AudioOutList){
        int count=int32_t(r[1]);
        if(count>1024)throw std::runtime_error("invalid ARM32 AudioOut list count");
        r[0]=reinterpret_cast<int(*)(void*,int)>(fn)(count>0?pointer(guest,size_t(count)*256,true):nullptr,count);return;
    }
    if(binding.adapter==A::AudioOutOpen){
        bool def=name.find("OpenDefaultAudioOut")!=name.npos,event=name.find("SystemEvent")!=name.npos;
        u32 ev=event?r[1]:0,param=r[1+unsigned(event)+unsigned(!def)];
        const char* device=nullptr;std::string storage;
        if(!def && r[1+unsigned(event)]){storage=string(r[1+unsigned(event)]);device=storage.c_str();}
        pointer(guest,0x110,true);
        auto* parameter=pointer(param,8,false);
        auto* release_event=ev?pointer(ev,0x40,true):nullptr;
        auto output=std::make_shared<AudioOutObject>();
        {std::lock_guard lock(audio_out_mutex);if(audio_outputs.count(guest)){r[0]=0x1299;return;}audio_outputs.emplace(guest,output);}
        auto* g=output->info.data();
        u32 result;
        if(def && event)result=reinterpret_cast<u32(*)(void*,void*,const void*)>(fn)(g,release_event,parameter);
        else if(def)result=reinterpret_cast<u32(*)(void*,const void*)>(fn)(g,parameter);
        else if(event)result=reinterpret_cast<u32(*)(void*,void*,const char*,const void*)>(fn)(g,release_event,device,parameter);
        else result=reinterpret_cast<u32(*)(void*,const char*,const void*)>(fn)(g,device,parameter);
        if(result){std::lock_guard lock(audio_out_mutex);audio_outputs.erase(guest);r[0]=result;return;}
        memcpy(pointer(guest,16,true),g,16);
        // AudioOut's inline device name begins at +0x10 in the SDK. Obtain
        // the actual host device name, not a native pointer in guest registers.
        auto* dst=static_cast<char*>(pointer(guest+16,256,true));memset(dst,0,256);
        auto get=host.forced_symbol?host.forced_symbol("_ZN2nn5audio15GetAudioOutNameEPKNS0_8AudioOutE"):nullptr;
        if(get){auto n=reinterpret_cast<const char*(*)(const void*)>(get)(g);if(n)strncpy(dst,n,255);}
        r[0]=0;return;
    }
    std::shared_ptr<AudioOutObject> output;
    {std::lock_guard lock(audio_out_mutex);auto it=audio_outputs.find(guest);if(it==audio_outputs.end())throw std::runtime_error("invalid ARM32 AudioOut object "+hex(guest));output=it->second;}
    std::lock_guard lock(output->mutex);
    if(output->closed)throw std::runtime_error("closed ARM32 AudioOut object");
    auto* g=output->info.data();
    if(binding.adapter==A::AudioOutAppend){
        u32 address=r[1];if(output->pending.count(address)){r[0]=0;return;}
        pointer(address,40,false);
        u64 cap=read<u64>(address+16),size=read<u64>(address+24),offset=read<u64>(address+32);
        u32 data=read<u32>(address+8);
        if(!data || !size || size>64u*1024*1024 || offset>cap || size>cap-offset || offset>UINT32_MAX || u64(data)+offset+size>u64(UINT32_MAX)+1)
            throw std::runtime_error("invalid ARM32 AudioOut PCM buffer extent");
        auto* pcm=static_cast<const uint8_t*>(pointer(u32(u64(data)+offset),size,false));
        auto block=std::make_unique<AudioOutBlock>();block->pcm.assign(pcm,pcm+size);
        block->desc={nullptr,block->pcm.data(),size,size,0};
        auto [it,inserted]=output->pending.emplace(address,std::move(block));(void)inserted;
        r[0]=reinterpret_cast<unsigned(*)(void*,AudioOutDescriptor*)>(fn)(g,&it->second->desc);
        if(!r[0])output->pending.erase(it);
        return;
    }
    if(binding.adapter==A::AudioOutRelease){
        auto* released=reinterpret_cast<AudioOutDescriptor*(*)(void*)>(fn)(g);
        r[0]=0;if(!released)return;
        for(auto it=output->pending.begin();it!=output->pending.end();++it)if(&it->second->desc==released){r[0]=it->first;output->pending.erase(it);return;}
        throw std::runtime_error("native AudioOut returned an unknown descriptor");
    }
    if(name.find("CloseAudioOut")!=name.npos){
        reinterpret_cast<void(*)(void*)>(fn)(g);
        memcpy(pointer(guest,16,true),g,16);
        output->closed=true;output->pending.clear();
        std::lock_guard registry(audio_out_mutex);audio_outputs.erase(guest);
    }else if(name.find("StartAudioOut")!=name.npos){
        r[0]=reinterpret_cast<u32(*)(void*)>(fn)(g);if(!r[0])write<u32>(guest+12,0);
    }else if(name.find("StopAudioOut")!=name.npos){
        reinterpret_cast<void(*)(void*)>(fn)(g);write<u32>(guest+12,1);
    }else if(name.find("PlayedSampleCount")!=name.npos){
        u64 samples=reinterpret_cast<u64(*)(const void*)>(fn)(g);r[0]=samples;r[1]=samples>>32;
    }else if(name.find("GetAudioOutName")!=name.npos){r[0]=guest+16;}
    else if(name.find("SetAudioOutVolume")!=name.npos){reinterpret_cast<void(*)(void*,float)>(fn)(g,float_arg(0));}
    else if(name.find("GetAudioOutVolume")!=name.npos){float v=reinterpret_cast<float(*)(const void*)>(fn)(g);memcpy(&extregs()[0],&v,4);}
    else if(name.find("FlushAudioOutBuffers")!=name.npos){r[0]=reinterpret_cast<bool(*)(void*)>(fn)(g);}
    else {r[0]=reinterpret_cast<u32(*)(const void*)>(fn)(g);}
}
