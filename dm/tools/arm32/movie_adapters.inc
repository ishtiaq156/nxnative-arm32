// Movie decoder ABI bridge. The SDK retains its own extractor and Buffer /
// MediaData / Event implementations; the native decoder supplies actual video
// and audio decoding. Never expose a native pointer as an A32 object address.
struct MovieObject {
    std::array<void*,2> native{};
    int mode=0;
};
std::mutex movie_objects_mutex;
std::map<u32,std::shared_ptr<MovieObject>> movie_objects;
void (*movie_signal_body)(void*)=nullptr;
void* movie_signal_arg=nullptr;
u32 movie_signal_allocation=0;
inline static thread_local int movie_buffer_access=0; // read, CPU output, NVN output
static void* movie_opaque(u32 a){return reinterpret_cast<void*>(uintptr_t(a));}
static u32 movie_guest(const void* a){
    if(uintptr_t(a)>UINT32_MAX)throw std::runtime_error("movie object is not a guest address");
    return u32(uintptr_t(a));
}
u32 movie_call(const char* name,std::array<u32,4> args,std::span<const u32> tail={}){
    return guest_call_at(original_export(name),args,tail);
}
u32 movie_scratch(){return regs()[13]-0xc0;}
u32 movie_string(const char* s,u32 at){
    size_t n=strlen(s)+1;if(n>64)throw std::runtime_error("movie metadata string too long");
    memcpy(pointer(at,n,true),s,n);return at;
}
static void movie_signal(void* ev){
    auto& rt=*callback_runtime;
    rt.movie_call("_ZN2nn2os11SignalEventEPNS0_9EventTypeE",{movie_guest(ev),0,0,0});
}
static void movie_set_data(void* b,void* data,size_t size){
    auto& rt=*callback_runtime;
    if(size>UINT32_MAX)throw std::runtime_error("movie buffer capacity exceeds A32");
    rt.movie_call("_ZN5movie6Buffer18SetDataAndCapacityEPvj",{movie_guest(b),rt.guest_address(data),u32(size),0});
}
static void movie_set_range(void* b,int offset,int size){
    callback_runtime->movie_call("_ZN5movie6Buffer8SetRangeEii",{movie_guest(b),u32(offset),u32(size),0});
}
u32 movie_getter(const char* c,const char* m,u32 b){
    // The earliest movie SDKs export mutable getters instead.
    u32 target=lookup(c);if(!target)target=lookup(m);
    if(!target)throw std::runtime_error(std::string("missing movie Buffer getter ")+c);
    return guest_call_at(target,{b,0,0,0});
}
static size_t movie_cap(const void* b){
    return callback_runtime->movie_getter("_ZNK5movie6Buffer8CapacityEv","_ZN5movie6Buffer8CapacityEv",movie_guest(b));
}
static size_t movie_size(const void* b){
    return callback_runtime->movie_getter("_ZNK5movie6Buffer4SizeEv","_ZN5movie6Buffer4SizeEv",movie_guest(b));
}
static void* movie_data(const void* b){
    auto& rt=*callback_runtime;
    u32 a=rt.movie_getter("_ZNK5movie6Buffer4DataEv","_ZN5movie6Buffer4DataEv",movie_guest(b));if(!a)return nullptr;
    if(movie_buffer_access==2)return rt.nvn_typed<NVNtexture>(a,"texture");
    size_t cap=movie_cap(b),off=rt.movie_getter("_ZNK5movie6Buffer6OffsetEv","_ZN5movie6Buffer6OffsetEv",movie_guest(b));
    if(off>cap)throw std::runtime_error("movie Buffer offset exceeds capacity");
    size_t extent=movie_buffer_access==1?cap-off:movie_size(b);
    if(extent>cap-off)throw std::runtime_error("movie Buffer size exceeds capacity");
    return rt.pointer(a,extent,movie_buffer_access==1);
}
static void* movie_sync(const void* b){
    auto& rt=*callback_runtime;u32 target=rt.lookup("_ZNK5movie6Buffer10GetNvnSyncEv");if(!target)return nullptr;
    u32 a=rt.guest_call_at(target,{movie_guest(b),0,0,0});return a?rt.nvn_typed<NVNsync>(a,"sync"):nullptr;
}
static void movie_set_i32(void* md,const char* key,int value){
    auto& rt=*callback_runtime;u32 p=rt.movie_string(key,rt.movie_scratch());
    rt.movie_call("_ZN5movie9MediaData8SetInt32EPKci",{movie_guest(md),p,u32(value),0});
}
static void movie_set_str(void* md,const char* key,const char* value){
    auto& rt=*callback_runtime;u32 p=rt.movie_scratch();
    rt.movie_string(key,p);rt.movie_string(value,p+64);
    rt.movie_call("_ZN5movie9MediaData9SetStringEPKcS2_",{movie_guest(md),p,p+64,0});
}
static void movie_set_rect(void* md,const char* key,int l,int t,int r,int b){
    auto& rt=*callback_runtime;u32 p=rt.movie_string(key,rt.movie_scratch());
    std::array<u32,2> tail{u32(r),u32(b)};
    rt.movie_call("_ZN5movie9MediaData7SetRectEPKciiii",{movie_guest(md),p,u32(l),u32(t)},tail);
}
static int movie_find_i32(const void* md,const char* key,int* out){
    auto& rt=*callback_runtime;u32 p=rt.movie_string(key,rt.movie_scratch()),q=p+64;
    u32 ok=rt.movie_call("_ZNK5movie9MediaData9FindInt32EPKcPi",{movie_guest(md),p,q,0});
    if(ok)*out=int32_t(rt.read<u32>(q));return ok!=0;
}
static int movie_find_buf(const void* md,const char* key,void** out){
    auto& rt=*callback_runtime;u32 p=rt.movie_string(key,rt.movie_scratch()),q=p+64;
    u32 ok=rt.movie_call("_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE",{movie_guest(md),p,q,0});
    if(ok)*out=movie_opaque(rt.read<u32>(q));return ok!=0;
}
// Decoder-owned buffers are not game heap allocations on the console.
// Reserve the unused window between NVN trampolines and stack mappings;
// each buffer has ordinary guest-visible storage and a native backing.
static void* movie_alloc_input(size_t size){
    auto& rt=*callback_runtime;
    constexpr u32 begin=0xf3000000,end=StackBase;
    if(!size || size>end-begin)throw std::runtime_error("invalid movie input allocation");
    size=(size+4095)&~size_t(4095);
    std::lock_guard<GuestMemoryMutex> lock(rt.memory_mutex);
    u32 address=begin;
    for(auto& [base,region]:rt.regions){
        if(u64(base)+region->size<=address)continue;
        if(u64(address)+size<=base)break;
        if(u64(base)+region->size>=end) return nullptr;
        address=u32(u64(base)+region->size);
    }
    if(u64(address)+size>end)return nullptr;
    return rt.map(address,size,3,"movie decoder input").data;
}
static void movie_free_input(void* p){
    if(!p)return;
    auto& rt=*callback_runtime;std::lock_guard<GuestMemoryMutex> lock(rt.memory_mutex);
    for(auto it=rt.regions.begin();it!=rt.regions.end();++it)
        if(it->second->data==p && it->second->name=="movie decoder input"){rt.regions.erase(it);return;}
    throw std::runtime_error("unknown movie input allocation");
}
static void* movie_event_at(const void* events,int index){
    auto& rt=*callback_runtime;
    if(index<0 || index>=4)return nullptr;
    try{
        u32 p=rt.read<u32>(movie_guest(events)+4*index);
        if(!p || (p&3))return nullptr;
        rt.pointer(p,4,false);return movie_opaque(p);
    }catch(const std::runtime_error&){return nullptr;}
}
static void movie_spawn(void (*fn)(void*),void* arg,int priority,size_t size){
    auto& rt=*callback_runtime;
    if(rt.movie_signal_body)throw std::runtime_error("second movie event dispatcher");
    if(size>0x100000 || size<4096)throw std::runtime_error("invalid movie dispatcher stack size");
    // Use the SDK's thread wrapper, exactly as the audio renderer does. A
    // raw pthread cannot run SignalEvent (the SDK requires ThreadType/TLS).
    u32 a=rt.movie_call("malloc",{u32(size)+0x2200,0,0,0});
    if(!a)throw std::runtime_error("movie dispatcher allocation failed");
    rt.movie_signal_allocation=a;u32 tt=(a+15)&~15u,stack=(tt+0x200+4095)&~4095u;
    memset(rt.pointer(tt,0x200,true),0,0x200);
    std::array<u32,2> tail{u32(size),u32(priority)};
    u32 result=rt.movie_call("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_ji",{tt,ReturnPC+64,0,stack},tail);
    if(result)throw std::runtime_error("ARM32 movie CreateThread failed "+hex(result));
    rt.movie_signal_body=fn;rt.movie_signal_arg=arg;
    rt.movie_call("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE",{tt,0,0,0});
    rt.log("ARM32 movie: SDK event dispatcher started");
}
void movie_loop(){
    if(host.mark_host_thread)host.mark_host_thread();
    if(!movie_signal_body)throw std::runtime_error("ARM32 movie dispatcher not initialized");
    movie_signal_body(movie_signal_arg);
}
void movie_init_backend(){
    dm_movie_foreign_ops ops{movie_signal,movie_set_data,movie_set_range,movie_data,movie_cap,
        movie_set_i32,movie_set_str,movie_set_rect,movie_find_i32,movie_find_buf,movie_size,movie_sync,
        movie_alloc_input,movie_free_input,movie_event_at,movie_spawn,0};
    host.movie_backend(&ops);
}
void movie_service(const ServiceBinding& binding,void* fn,std::array<u32,16>& r){
    std::string_view name=binding.name;
    u32 guest=r[0];pointer(guest,8,true);
    auto opaque=[](u32 a){return movie_opaque(a);};
    if(name.find("DecoderC")!=name.npos){
        auto object=std::make_shared<MovieObject>();
        void** self=object->native.data();
        int type=r[1],format=r[2],mode=r[3],priority=0;
        if(name.ends_with("ModeEi")){
            priority=read<u32>(r[13]);
            reinterpret_cast<void(*)(void**,int,int,int,int)>(fn)(self,type,format,mode,priority);
        }else if(name.ends_with("ModeE")){
            reinterpret_cast<void(*)(void**,int,int,int)>(fn)(self,type,format,mode);
        }else{
            mode=1;reinterpret_cast<void(*)(void**,int,int)>(fn)(self,type,format);
        }
        object->mode=mode;
        // The guest virtual table is already relocated to ARM32 trampolines.
        // Keep the guest object itself two words wide, not two native pointers.
        write<u32>(guest,original_export("_ZTVN5movie7DecoderE")+8);
        write<u32>(guest+4,self[1]?guest:0);
        {std::lock_guard lock(movie_objects_mutex);if(!movie_objects.emplace(guest,object).second)throw std::runtime_error("movie decoder constructed twice");}
        r[0]=guest;return;
    }
    std::shared_ptr<MovieObject> object;
    {std::lock_guard lock(movie_objects_mutex);auto it=movie_objects.find(guest);if(it==movie_objects.end())throw std::runtime_error("unknown ARM32 movie decoder "+hex(guest));object=it->second;}
    void** self=object->native.data();
    if(name.find("DecoderD")!=name.npos){
        reinterpret_cast<void(*)(void**)>(fn)(self);
        {std::lock_guard lock(movie_objects_mutex);movie_objects.erase(guest);}
        write<u32>(guest+4,0);
        if(name.find("D0Ev")!=name.npos)movie_call("_ZdlPv",{guest,0,0,0});
        r[0]=guest;
    }else if(name.find("SendInputBufferForDecode")!=name.npos){
        // AAPCS32: r0=self, r1=index, r2=offset, r3=size; aligned 64-bit
        // timestamp at SP and the flags word at SP+8.
        int64_t pts=int64_t(read<u64>(r[13]));u32 flags=read<u32>(r[13]+8);
        r[0]=reinterpret_cast<int(*)(void**,int,int,int,int64_t,u32)>(fn)(self,r[1],r[2],r[3],pts,flags);
    }else if(name.find("AcquireOutputBufferIndex")!=name.npos){
        u32 idx=r[1],pts=r[2],flags=r[3],left=read<u32>(r[13]);
        pointer(idx,4,true);pointer(pts,8,true);pointer(flags,4,true);pointer(left,4,true);
        int i=-1,n=0;int64_t t=0;u32 f=0;
        u32 rc=reinterpret_cast<int(*)(void**,int*,int64_t*,u32*,int*)>(fn)(self,&i,&t,&f,&n);
        write<u32>(idx,i);write<u32>(left,n);if(!rc){write<u64>(pts,t);write<u32>(flags,f);}r[0]=rc;
    }else if(name.find("AcquireInputBufferIndex")!=name.npos || name.find("GetOutputBufferSize")!=name.npos){
        r[0]=reinterpret_cast<int(*)(void**,void*,void*)>(fn)(self,pointer(r[1],4,true),pointer(r[2],4,true));
    }else if(name.find("GetOutputBufferEi")!=name.npos){
        struct Access {int previous;Access(int n):previous(movie_buffer_access){movie_buffer_access=n;}~Access(){movie_buffer_access=previous;}} access(object->mode==2?2:1);
        if(name.find("MediaData")!=name.npos)r[0]=reinterpret_cast<int(*)(void**,int,void*,void*)>(fn)(self,r[1],opaque(r[2]),opaque(r[3]));
        else r[0]=reinterpret_cast<int(*)(void**,int,void*)>(fn)(self,r[1],opaque(r[2]));
    }else if(name.find("GetInputBuffer")!=name.npos || name.find("GetOutputBufferFormat")!=name.npos){
        r[0]=reinterpret_cast<int(*)(void**,int,void*)>(fn)(self,r[1],opaque(r[2]));
    }else if(name.find("Configure")!=name.npos || name.find("RegisterClientEvents")!=name.npos || name.find("GetOutputFormat")!=name.npos){
        r[0]=reinterpret_cast<int(*)(void**,void*)>(fn)(self,opaque(r[1]));
    }else if(name.find("ReleaseOutputBufferIndex")!=name.npos){
        r[0]=reinterpret_cast<int(*)(void**,int)>(fn)(self,r[1]);
    }else r[0]=reinterpret_cast<int(*)(void**)>(fn)(self);
}
