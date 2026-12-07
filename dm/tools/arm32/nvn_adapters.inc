// Explicit ARM32 -> native NVN ABI conversions. Included inside invoke_nvn's try block.
#define OBJ(T,K,I) nvn_typed<T>(r[I],K)
#define NEW(T,K,I) nvn_typed<T>(r[I],K,true)
#define NV_VOID(N,...) case nvn_tag(#N): if(name!=#N)break; {reinterpret_cast<NVNT_##N>(fn)(__VA_ARGS__);return;}
#define NV_32(N,...) case nvn_tag(#N): if(name!=#N)break; {r[0]=reinterpret_cast<NVNT_##N>(fn)(__VA_ARGS__);return;}
#define NV_64(N,...) case nvn_tag(#N): if(name!=#N)break; {u64 value=reinterpret_cast<NVNT_##N>(fn)(__VA_ARGS__);r[0]=value;r[1]=value>>32;return;}
#define NV_MAP(N,...) case nvn_tag(#N): if(name!=#N)break; {auto* value=reinterpret_cast<NVNT_##N>(fn)(__VA_ARGS__);r[0]=value?guest_address(value):0;return;}
#define NV_OBJECT(N,...) case nvn_tag(#N): if(name!=#N)break; {r[0]=nvn_guest_object(reinterpret_cast<NVNT_##N>(fn)(__VA_ARGS__));return;}
#define NV_FLOAT(N,...) case nvn_tag(#N): if(name!=#N)break; {float value=reinterpret_cast<NVNT_##N>(fn)(__VA_ARGS__);memcpy(&extregs()[0],&value,4);return;}
#define NV_FINAL(N,T,K) case nvn_tag(#N): if(name!=#N)break; {std::optional<CpuMapMutation> mutation;if constexpr(std::is_same_v<T,NVNmemoryPool> || std::is_same_v<T,NVNbuffer>)mutation.emplace(*this);u32 guest=r[0];reinterpret_cast<NVNT_##N>(fn)(nvn_typed<T>(guest,K));{std::lock_guard<ObjectMutex> lock(object_mutex);retire_nvn_object(guest);command_callbacks.erase(guest);}return;}

switch(tag){
// Device setup and discovery use the same checked hash dispatch as all
// other adapters; ordinary state/recording calls need not scan these names.
case nvn_tag("nvnDeviceGetProcAddress"):
    if(name!="nvnDeviceGetProcAddress")break;
    // Bootstrap loads the initialization functions before the device exists.
    // The native lookup is independent of the device pointer.
    {auto text=string(r[1]);
     r[0]=nvn_function(text,reinterpret_cast<void*(*)(const void*,const char*)>(fn)(nullptr,text.c_str()));return;}
case nvn_tag("nvnDeviceBuilderSetDefaults"):
    if(name!="nvnDeviceBuilderSetDefaults")break;
    {auto* builder=nvn_object(r[0],"device builder",64,true);reinterpret_cast<void(*)(void*)>(fn)(builder);return;}
case nvn_tag("nvnDeviceBuilderSetFlags"):
    if(name!="nvnDeviceBuilderSetFlags")break;
    reinterpret_cast<void(*)(void*,int)>(fn)(nvn_object(r[0],"device builder",64),r[1]);return;
case nvn_tag("nvnDeviceInitialize"):
    if(name!="nvnDeviceInitialize")break;
    {auto* device=nvn_object(r[0],"device",0x3000,true);auto* builder=nvn_object(r[1],"device builder",64);
     r[0]=reinterpret_cast<uint8_t(*)(void*,const void*)>(fn)(device,builder);return;}
case nvn_tag("nvnDeviceGetInteger"):
    if(name!="nvnDeviceGetInteger")break;
    {auto* device=nvn_object(r[0],"device",0x3000);auto* out=pointer(r[2],4,true);
     reinterpret_cast<void(*)(const void*,int,void*)>(fn)(device,r[1],out);return;}
case nvn_tag("nvnDeviceSetWindowOriginMode"):
case nvn_tag("nvnDeviceSetDepthMode"):
    if(name!="nvnDeviceSetWindowOriginMode" && name!="nvnDeviceSetDepthMode")break;
    reinterpret_cast<void(*)(void*,int)>(fn)(nvn_object(r[0],"device",0x3000),r[1]);return;
case nvn_tag("nvnDeviceSetDebugLabel"):
    if(name!="nvnDeviceSetDebugLabel")break;
    {auto label=string(r[1]);reinterpret_cast<void(*)(void*,const char*)>(fn)(nvn_object(r[0],"device",0x3000),label.c_str());return;}
case nvn_tag("nvnDeviceFinalize"):
    if(name!="nvnDeviceFinalize")break;
    {u32 guest=r[0];reinterpret_cast<void(*)(void*)>(fn)(nvn_object(guest,"device",0x3000));
     std::lock_guard<ObjectMutex> lock(object_mutex);retire_nvn_object(guest);return;}

NV_32(nvnProgramInitialize,NEW(NVNprogram,"program",0),OBJ(NVNdevice,"device",1))
NV_FINAL(nvnProgramFinalize,NVNprogram,"program")
case nvn_tag("nvnProgramSetShaders"):
case nvn_tag("nvnProgramSetShadersExt"):
    if(!(name=="nvnProgramSetShaders" || name=="nvnProgramSetShadersExt"))break;
{
    int count=int(r[1]);if(count<0 || count>6)throw std::runtime_error("invalid ARM32 shader stage count");
    // Both AAPCS32 records are 16 bytes: u64 address, u32 control pointer,
    // and either padding or a u32 extension. Native Ext has a 24-byte stride.
    struct ShaderDataExt {u64 data;const void* control;u64 ext;};
    static_assert(sizeof(ShaderDataExt)==24);
    bool extended=name=="nvnProgramSetShadersExt";
    pointer(r[2],size_t(count)*16,false);std::array<NVNshaderData,6> stages{};std::array<ShaderDataExt,6> ext_stages{};
    for(int i=0;i<count;i++){
        u32 at=r[2]+16*i;u64 code=read<u64>(at);u32 control=read<u32>(at+8);
        auto* ctl=control?pointer(control,0x708,false):nullptr;
        u32 code_size=control?read<u32>(control+0x704):0;
        if(control){u32 own=read<u32>(control+0x20);pointer(control,own>=0x760 && own<0x880?own:0x880,false);}
        if(code_size>=1u<<24)throw std::runtime_error("invalid ARM32 shader code extent");
        // Registered NVN buffer addresses are native pool addresses; control remains a CPU pointer.
        stages[i]={code,ctl};
        if(extended)ext_stages[i]={code,ctl,read<u32>(at+12)};
    }
    auto* program=OBJ(NVNprogram,"program",0);
    if(extended)r[0]=reinterpret_cast<NVNboolean(*)(NVNprogram*,int,const ShaderDataExt*)>(fn)(program,count,ext_stages.data());
    else r[0]=reinterpret_cast<NVNT_nvnProgramSetShaders>(fn)(program,count,stages.data());
    return;
}
NV_64(nvnDeviceGetTextureHandle,OBJ(NVNdevice,"device",0),int(r[1]),int(r[2]))
NV_64(nvnDeviceGetImageHandle,OBJ(NVNdevice,"device",0),int(r[1]))
NV_64(nvnDeviceGetTexelFetchHandle,OBJ(NVNdevice,"device",0),int(r[1]))
NV_64(nvnDeviceGetCurrentTimestampInNanoseconds,OBJ(NVNdevice,"device",0))
NV_64(nvnDeviceGetTimestampInNanoseconds,OBJ(NVNdevice,"device",0),static_cast<const NVNcounterData*>(pointer(r[1],sizeof(NVNcounterData),false)))

NV_VOID(nvnMemoryPoolBuilderSetDefaults,NEW(NVNmemoryPoolBuilder,"memory pool builder",0))
NV_VOID(nvnMemoryPoolBuilderSetDevice,NEW(NVNmemoryPoolBuilder,"memory pool builder",0),OBJ(NVNdevice,"device",1))
NV_VOID(nvnMemoryPoolBuilderSetStorage,OBJ(NVNmemoryPoolBuilder,"memory pool builder",0),r[1]?pointer(r[1],r[2],true):nullptr,size_t(r[2]))
NV_VOID(nvnMemoryPoolBuilderSetFlags,OBJ(NVNmemoryPoolBuilder,"memory pool builder",0),int(r[1]))
NV_32(nvnMemoryPoolBuilderGetSize,OBJ(NVNmemoryPoolBuilder,"memory pool builder",0))
NV_32(nvnMemoryPoolBuilderGetFlags,OBJ(NVNmemoryPoolBuilder,"memory pool builder",0))
case nvn_tag("nvnMemoryPoolInitialize"):
    if(!(tag==nvn_tag("nvnMemoryPoolInitialize") && name=="nvnMemoryPoolInitialize"))break;
{
    CpuMapMutation mutation(*this);r[0]=reinterpret_cast<NVNT_nvnMemoryPoolInitialize>(fn)(NEW(NVNmemoryPool,"memory pool",0),OBJ(NVNmemoryPoolBuilder,"memory pool builder",1));return;
}
NV_FINAL(nvnMemoryPoolFinalize,NVNmemoryPool,"memory pool")
NV_MAP(nvnMemoryPoolMap,OBJ(NVNmemoryPool,"memory pool",0))
NV_64(nvnMemoryPoolGetBufferAddress,OBJ(NVNmemoryPool,"memory pool",0))
NV_32(nvnMemoryPoolGetSize,OBJ(NVNmemoryPool,"memory pool",0))
NV_32(nvnMemoryPoolGetFlags,OBJ(NVNmemoryPool,"memory pool",0))
case nvn_tag("nvnMemoryPoolMapVirtual"):
    if(!(name=="nvnMemoryPoolMapVirtual"))break;
{
    CpuMapMutation mutation(*this);
    struct Request{NVNmemoryPool* physical;int64_t physical_offset,virtual_offset;u64 size;int32_t storage_class,pad;};
    static_assert(sizeof(Request)==40);
    int count=int(r[1]);if(count<0 || count>4096)throw std::runtime_error("invalid ARM32 virtual mapping count");
    pointer(r[2],size_t(count)*40,false);std::vector<Request> requests;requests.reserve(count);
    for(int i=0;i<count;i++){u32 at=r[2]+40*i;u32 physical=read<u32>(at);
        requests.push_back({nvn_typed<NVNmemoryPool>(physical,"memory pool"),int64_t(read<u64>(at+8)),int64_t(read<u64>(at+16)),read<u64>(at+24),int32_t(read<u32>(at+32)),0});}
    r[0]=reinterpret_cast<NVNT_nvnMemoryPoolMapVirtual>(fn)(OBJ(NVNmemoryPool,"memory pool",0),count,reinterpret_cast<const NVNmappingRequest*>(requests.data()));return;
}
NV_VOID(nvnMemoryPoolFlushMappedRange,OBJ(NVNmemoryPool,"memory pool",0),ptrdiff_t(int32_t(r[1])),size_t(r[2]))
NV_VOID(nvnMemoryPoolInvalidateMappedRange,OBJ(NVNmemoryPool,"memory pool",0),ptrdiff_t(int32_t(r[1])),size_t(r[2]))

NV_VOID(nvnBufferBuilderSetDefaults,NEW(NVNbufferBuilder,"buffer builder",0))
NV_VOID(nvnBufferBuilderSetDevice,NEW(NVNbufferBuilder,"buffer builder",0),OBJ(NVNdevice,"device",1))
NV_VOID(nvnBufferBuilderSetStorage,OBJ(NVNbufferBuilder,"buffer builder",0),OBJ(NVNmemoryPool,"memory pool",1),ptrdiff_t(int32_t(r[2])),size_t(r[3]))
NV_32(nvnBufferBuilderGetMemoryOffset,OBJ(NVNbufferBuilder,"buffer builder",0))
NV_32(nvnBufferBuilderGetSize,OBJ(NVNbufferBuilder,"buffer builder",0))
case nvn_tag("nvnBufferInitialize"):
    if(!(tag==nvn_tag("nvnBufferInitialize") && name=="nvnBufferInitialize"))break;
{
    CpuMapMutation mutation(*this);r[0]=reinterpret_cast<NVNT_nvnBufferInitialize>(fn)(NEW(NVNbuffer,"buffer",0),OBJ(NVNbufferBuilder,"buffer builder",1));return;
}
NV_FINAL(nvnBufferFinalize,NVNbuffer,"buffer")
NV_MAP(nvnBufferMap,OBJ(NVNbuffer,"buffer",0))
NV_64(nvnBufferGetAddress,OBJ(NVNbuffer,"buffer",0))
NV_OBJECT(nvnBufferGetMemoryPool,OBJ(NVNbuffer,"buffer",0))
NV_32(nvnBufferGetMemoryOffset,OBJ(NVNbuffer,"buffer",0))
NV_32(nvnBufferGetSize,OBJ(NVNbuffer,"buffer",0))
NV_64(nvnBufferGetDebugID,OBJ(NVNbuffer,"buffer",0))
NV_VOID(nvnBufferFlushMappedRange,OBJ(NVNbuffer,"buffer",0),ptrdiff_t(int32_t(r[1])),size_t(r[2]))
NV_VOID(nvnBufferInvalidateMappedRange,OBJ(NVNbuffer,"buffer",0),ptrdiff_t(int32_t(r[1])),size_t(r[2]))

NV_32(nvnSamplerPoolInitialize,NEW(NVNsamplerPool,"sampler pool",0),OBJ(NVNmemoryPool,"memory pool",1),ptrdiff_t(int32_t(r[2])),int(r[3]))
NV_FINAL(nvnSamplerPoolFinalize,NVNsamplerPool,"sampler pool")
NV_VOID(nvnSamplerPoolRegisterSampler,OBJ(NVNsamplerPool,"sampler pool",0),int(r[1]),OBJ(NVNsampler,"sampler",2))
NV_VOID(nvnSamplerPoolRegisterSamplerBuilder,OBJ(NVNsamplerPool,"sampler pool",0),int(r[1]),OBJ(NVNsamplerBuilder,"sampler builder",2))
NV_32(nvnSamplerPoolGetSize,OBJ(NVNsamplerPool,"sampler pool",0))
NV_32(nvnSamplerPoolGetMemoryOffset,OBJ(NVNsamplerPool,"sampler pool",0))
NV_OBJECT(nvnSamplerPoolGetMemoryPool,OBJ(NVNsamplerPool,"sampler pool",0))
NV_32(nvnTexturePoolInitialize,NEW(NVNtexturePool,"texture pool",0),OBJ(NVNmemoryPool,"memory pool",1),ptrdiff_t(int32_t(r[2])),int(r[3]))
NV_FINAL(nvnTexturePoolFinalize,NVNtexturePool,"texture pool")
NV_VOID(nvnTexturePoolRegisterTexture,OBJ(NVNtexturePool,"texture pool",0),int(r[1]),OBJ(NVNtexture,"texture",2),(r[3]?static_cast<NVNtextureView*>(pointer(r[3],16,false)):nullptr))
NV_VOID(nvnTexturePoolRegisterImage,OBJ(NVNtexturePool,"texture pool",0),int(r[1]),OBJ(NVNtexture,"texture",2),(r[3]?static_cast<NVNtextureView*>(pointer(r[3],16,false)):nullptr))
NV_32(nvnTexturePoolGetSize,OBJ(NVNtexturePool,"texture pool",0))
NV_32(nvnTexturePoolGetMemoryOffset,OBJ(NVNtexturePool,"texture pool",0))
NV_OBJECT(nvnTexturePoolGetMemoryPool,OBJ(NVNtexturePool,"texture pool",0))
NV_VOID(nvnSamplerBuilderSetDefaults,NEW(NVNsamplerBuilder,"sampler builder",0))
NV_VOID(nvnSamplerBuilderSetDevice,NEW(NVNsamplerBuilder,"sampler builder",0),OBJ(NVNdevice,"device",1))
NV_VOID(nvnSamplerBuilderSetMinMagFilter,OBJ(NVNsamplerBuilder,"sampler builder",0),NVNminFilter(r[1]),NVNmagFilter(r[2]))
NV_VOID(nvnSamplerBuilderSetWrapMode,OBJ(NVNsamplerBuilder,"sampler builder",0),NVNwrapMode(r[1]),NVNwrapMode(r[2]),NVNwrapMode(r[3]))
NV_VOID(nvnSamplerBuilderSetCompare,OBJ(NVNsamplerBuilder,"sampler builder",0),NVNcompareMode(r[1]),NVNcompareFunc(r[2]))
NV_VOID(nvnSamplerBuilderSetBorderColor,OBJ(NVNsamplerBuilder,"sampler builder",0),static_cast<const float*>(pointer(r[1],16,false)))
NV_VOID(nvnSamplerBuilderSetBorderColori,OBJ(NVNsamplerBuilder,"sampler builder",0),static_cast<const int*>(pointer(r[1],16,false)))
NV_VOID(nvnSamplerBuilderSetBorderColorui,OBJ(NVNsamplerBuilder,"sampler builder",0),static_cast<const uint32_t*>(pointer(r[1],16,false)))
NV_VOID(nvnSamplerBuilderSetReductionFilter,OBJ(NVNsamplerBuilder,"sampler builder",0),NVNsamplerReduction(r[1]))
NV_32(nvnSamplerInitialize,NEW(NVNsampler,"sampler",0),OBJ(NVNsamplerBuilder,"sampler builder",1))
NV_FINAL(nvnSamplerFinalize,NVNsampler,"sampler")
NV_32(nvnSamplerCompare,OBJ(NVNsampler,"sampler",0),OBJ(NVNsampler,"sampler",1))

NV_VOID(nvnQueueBuilderSetDefaults,NEW(NVNqueueBuilder,"queue builder",0))
NV_VOID(nvnQueueBuilderSetDevice,NEW(NVNqueueBuilder,"queue builder",0),OBJ(NVNdevice,"device",1))
NV_VOID(nvnQueueBuilderSetFlags,OBJ(NVNqueueBuilder,"queue builder",0),int(r[1]))
NV_VOID(nvnQueueBuilderSetCommandMemorySize,OBJ(NVNqueueBuilder,"queue builder",0),size_t(r[1]))
NV_VOID(nvnQueueBuilderSetComputeMemorySize,OBJ(NVNqueueBuilder,"queue builder",0),size_t(r[1]))
NV_VOID(nvnQueueBuilderSetControlMemorySize,OBJ(NVNqueueBuilder,"queue builder",0),size_t(r[1]))
NV_VOID(nvnQueueBuilderSetCommandFlushThreshold,OBJ(NVNqueueBuilder,"queue builder",0),size_t(r[1]))
NV_32(nvnQueueBuilderGetQueueMemorySize,OBJ(NVNqueueBuilder,"queue builder",0))
NV_VOID(nvnQueueBuilderSetQueueMemory,OBJ(NVNqueueBuilder,"queue builder",0),r[1]?pointer(r[1],r[2],true):nullptr,size_t(r[2]))
NV_32(nvnQueueInitialize,NEW(NVNqueue,"queue",0),OBJ(NVNqueueBuilder,"queue builder",1))
NV_FINAL(nvnQueueFinalize,NVNqueue,"queue")
NV_VOID(nvnQueueFlush,OBJ(NVNqueue,"queue",0))
NV_VOID(nvnQueueFinish,OBJ(NVNqueue,"queue",0))

NV_VOID(nvnTextureBuilderSetDefaults,NEW(NVNtextureBuilder,"texture builder",0))
NV_VOID(nvnTextureBuilderSetDevice,NEW(NVNtextureBuilder,"texture builder",0),OBJ(NVNdevice,"device",1))
NV_VOID(nvnTextureBuilderSetFlags,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]))
NV_VOID(nvnTextureBuilderSetTarget,OBJ(NVNtextureBuilder,"texture builder",0),NVNtextureTarget(r[1]))
NV_VOID(nvnTextureBuilderSetWidth,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]))
NV_VOID(nvnTextureBuilderSetHeight,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]))
NV_VOID(nvnTextureBuilderSetDepth,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]))
NV_VOID(nvnTextureBuilderSetSize1D,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]))
NV_VOID(nvnTextureBuilderSetSize2D,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]),int(r[2]))
NV_VOID(nvnTextureBuilderSetSize3D,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]),int(r[2]),int(r[3]))
NV_VOID(nvnTextureBuilderSetLevels,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]))
NV_VOID(nvnTextureBuilderSetFormat,OBJ(NVNtextureBuilder,"texture builder",0),NVNformat(r[1]))
NV_VOID(nvnTextureBuilderSetSwizzle,OBJ(NVNtextureBuilder,"texture builder",0),NVNtextureSwizzle(r[1]),NVNtextureSwizzle(r[2]),NVNtextureSwizzle(r[3]),NVNtextureSwizzle(read<u32>(r[13])))
NV_VOID(nvnTextureBuilderSetDepthStencilMode,OBJ(NVNtextureBuilder,"texture builder",0),NVNtextureDepthStencilMode(r[1]))
NV_VOID(nvnTextureBuilderSetPackagedTextureData,OBJ(NVNtextureBuilder,"texture builder",0),r[1]?pointer(r[1],1,false):nullptr)
NV_VOID(nvnTextureBuilderSetPackagedTextureLayout,OBJ(NVNtextureBuilder,"texture builder",0),r[1]?static_cast<const NVNpackagedTextureLayout*>(pointer(r[1],sizeof(NVNpackagedTextureLayout),false)):nullptr)
NV_VOID(nvnTextureBuilderSetSamples,OBJ(NVNtextureBuilder,"texture builder",0),int(r[1]))
NV_VOID(nvnTextureBuilderSetStorage,OBJ(NVNtextureBuilder,"texture builder",0),OBJ(NVNmemoryPool,"memory pool",1),ptrdiff_t(int32_t(r[2])))
NV_VOID(nvnTextureBuilderSetStride,OBJ(NVNtextureBuilder,"texture builder",0),ptrdiff_t(int32_t(r[1])))
NV_32(nvnTextureBuilderGetStorageSize,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetStorageAlignment,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetStorageClass,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetZCullStorageSize,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureInitialize,NEW(NVNtexture,"texture",0),OBJ(NVNtextureBuilder,"texture builder",1))
NV_FINAL(nvnTextureFinalize,NVNtexture,"texture")
NV_32(nvnTextureCompare,OBJ(NVNtexture,"texture",0),OBJ(NVNtexture,"texture",1))
NV_VOID(nvnTextureFlushTexels,OBJ(NVNtexture,"texture",0),r[1]?static_cast<const NVNtextureView*>(pointer(r[1],16,false)):nullptr,static_cast<const NVNcopyRegion*>(pointer(r[2],sizeof(NVNcopyRegion),false)))
NV_VOID(nvnTextureInvalidateTexels,OBJ(NVNtexture,"texture",0),r[1]?static_cast<const NVNtextureView*>(pointer(r[1],16,false)):nullptr,static_cast<const NVNcopyRegion*>(pointer(r[2],sizeof(NVNcopyRegion),false)))
case nvn_tag("nvnTextureWriteTexels"):
case nvn_tag("nvnTextureWriteTexelsStrided"):
case nvn_tag("nvnTextureReadTexels"):
case nvn_tag("nvnTextureReadTexelsStrided"):
    if(!(name=="nvnTextureWriteTexels" || name=="nvnTextureWriteTexelsStrided" || name=="nvnTextureReadTexels" || name=="nvnTextureReadTexelsStrided"))break;
{
    auto* texture=OBJ(NVNtexture,"texture",0);auto* view=r[1]?static_cast<const NVNtextureView*>(pointer(r[1],16,false)):nullptr;
    auto* area=static_cast<const NVNcopyRegion*>(pointer(r[2],sizeof(NVNcopyRegion),false));
    void* get_format=nullptr;{std::lock_guard<ObjectMutex> lock(object_mutex);
        for(auto& f:nvn_functions)if(f.name=="nvnTextureGetFormat"){get_format=f.pointer;break;}}
    if(!get_format || !host.format_block)throw std::runtime_error("ARM32 texture transfer format query unavailable");
    int format=reinterpret_cast<NVNT_nvnTextureGetFormat>(get_format)(texture),bw=0,bh=0;
    int bytes=host.format_block(format,&bw,&bh);
    if(bytes<=0 || bw<=0 || bh<=0 || area->width<=0 || area->height<=0 || area->depth<=0)throw std::runtime_error("invalid ARM32 texture transfer extent");
    u64 width=(u64(area->width)+bw-1)/bw*bytes,rows=(u64(area->height)+bh-1)/bh;
    bool strided=name.ends_with("Strided"),reading=name.find("Read")!=std::string_view::npos;
    int64_t row=strided?int32_t(read<u32>(r[13])):0,image=strided?int32_t(read<u32>(r[13]+4)):0;
    if(row<0 || image<0)throw std::runtime_error("negative ARM32 texture transfer stride");
    u64 stride=row?u64(row):width,slice=image?u64(image):stride*rows;
    if(stride<width || slice<stride*rows || slice>UINT32_MAX || u64(area->depth)>UINT32_MAX/slice)throw std::runtime_error("ARM32 texture transfer overflows buffer");
    size_t size=(u64(area->depth)-1)*slice+(rows-1)*stride+width;auto* data=pointer(r[3],size,reading);
    if(name=="nvnTextureWriteTexels")reinterpret_cast<NVNT_nvnTextureWriteTexels>(fn)(texture,view,area,data);
    else if(name=="nvnTextureWriteTexelsStrided")reinterpret_cast<NVNT_nvnTextureWriteTexelsStrided>(fn)(texture,view,area,data,row,image);
    else if(name=="nvnTextureReadTexels")reinterpret_cast<NVNT_nvnTextureReadTexels>(fn)(texture,view,area,data);
    else reinterpret_cast<NVNT_nvnTextureReadTexelsStrided>(fn)(texture,view,area,data,row,image);
    return;
}
NV_32(nvnTextureGetStorageSize,OBJ(NVNtexture,"texture",0))
NV_64(nvnTextureGetTextureAddress,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetStorageClass,OBJ(NVNtexture,"texture",0))

NV_VOID(nvnWindowBuilderSetDefaults,NEW(NVNwindowBuilder,"window builder",0))
NV_VOID(nvnWindowBuilderSetDevice,NEW(NVNwindowBuilder,"window builder",0),OBJ(NVNdevice,"device",1))
NV_VOID(nvnWindowBuilderSetNativeWindow,OBJ(NVNwindowBuilder,"window builder",0),native_object(r[1],"native window"))
NV_VOID(nvnWindowBuilderSetPresentInterval,OBJ(NVNwindowBuilder,"window builder",0),int(r[1]))
// The native backend implements these NVN entry points without generated
// prototypes. Pass the translated opaque object and signed texture count.
case nvn_tag("nvnWindowBuilderSetNumActiveTextures"):
    if(!(name=="nvnWindowBuilderSetNumActiveTextures"))break;
{
    reinterpret_cast<void(*)(NVNwindowBuilder*,int)>(fn)(OBJ(NVNwindowBuilder,"window builder",0),int(r[1]));return;
}
case nvn_tag("nvnWindowBuilderGetNumActiveTextures"):
    if(!(name=="nvnWindowBuilderGetNumActiveTextures"))break;
{
    r[0]=reinterpret_cast<int(*)(const NVNwindowBuilder*)>(fn)(OBJ(NVNwindowBuilder,"window builder",0));return;
}
case nvn_tag("nvnWindowBuilderSetTextures"):
    if(!(name=="nvnWindowBuilderSetTextures"))break;
{
    int count=int(r[1]);if(count<0 || count>16)throw std::runtime_error("invalid ARM32 window texture count");
    pointer(r[2],size_t(count)*4,false);std::vector<NVNtexture*> textures;
    textures.resize(count);
    for(int i=0;i<count;i++)textures[i]=nvn_typed<NVNtexture>(read<u32>(r[2]+4*i),"texture");
    reinterpret_cast<NVNT_nvnWindowBuilderSetTextures>(fn)(OBJ(NVNwindowBuilder,"window builder",0),count,textures.data());return;
}
NV_32(nvnWindowInitialize,NEW(NVNwindow,"window",0),OBJ(NVNwindowBuilder,"window builder",1))
NV_FINAL(nvnWindowFinalize,NVNwindow,"window")
NV_32(nvnWindowBuilderGetPresentInterval,OBJ(NVNwindowBuilder,"window builder",0))
NV_32(nvnWindowGetPresentInterval,OBJ(NVNwindow,"window",0))
NV_VOID(nvnWindowSetPresentInterval,OBJ(NVNwindow,"window",0),int(r[1]))
case nvn_tag("nvnWindowSetNumActiveTextures"):
    if(!(name=="nvnWindowSetNumActiveTextures"))break;
{
    reinterpret_cast<void(*)(NVNwindow*,int)>(fn)(OBJ(NVNwindow,"window",0),int(r[1]));return;
}
case nvn_tag("nvnWindowGetNumActiveTextures"):
    if(!(name=="nvnWindowGetNumActiveTextures"))break;
{
    r[0]=reinterpret_cast<int(*)(const NVNwindow*)>(fn)(OBJ(NVNwindow,"window",0));return;
}
NV_VOID(nvnWindowSetCrop,OBJ(NVNwindow,"window",0),int(r[1]),int(r[2]),int(r[3]),int(read<u32>(r[13])))
NV_VOID(nvnWindowGetCrop,OBJ(NVNwindow,"window",0),static_cast<NVNrectangle*>(pointer(r[1],sizeof(NVNrectangle),true)))
NV_32(nvnQueueAcquireTexture,OBJ(NVNqueue,"queue",0),OBJ(NVNwindow,"window",1),static_cast<int*>(pointer(r[2],4,true)))
NV_VOID(nvnQueuePresentTexture,OBJ(NVNqueue,"queue",0),OBJ(NVNwindow,"window",1),int(r[2]))
NV_32(nvnSyncInitialize,NEW(NVNsync,"sync",0),OBJ(NVNdevice,"device",1))
NV_FINAL(nvnSyncFinalize,NVNsync,"sync")
NV_VOID(nvnQueueFenceSync,OBJ(NVNqueue,"queue",0),OBJ(NVNsync,"sync",1),NVNsyncCondition(r[2]),int(r[3]))
NV_32(nvnQueueWaitSync,OBJ(NVNqueue,"queue",0),OBJ(NVNsync,"sync",1))
NV_32(nvnSyncWait,OBJ(NVNsync,"sync",0),(u64(r[2])|(u64(r[3])<<32)))
NV_32(nvnWindowAcquireTexture,OBJ(NVNwindow,"window",0),OBJ(NVNsync,"sync",1),static_cast<int*>(pointer(r[2],4,true)))

NV_32(nvnCommandBufferInitialize,NEW(NVNcommandBuffer,"command buffer",0),OBJ(NVNdevice,"device",1))
NV_FINAL(nvnCommandBufferFinalize,NVNcommandBuffer,"command buffer")
case nvn_tag("nvnCommandBufferSetMemoryCallback"):
    if(!(name=="nvnCommandBufferSetMemoryCallback"))break;
{
    {std::lock_guard<ObjectMutex> lock(object_mutex);command_callbacks[r[0]].function=r[1];}
    reinterpret_cast<NVNT_nvnCommandBufferSetMemoryCallback>(fn)(OBJ(NVNcommandBuffer,"command buffer",0),r[1]?command_memory_callback:nullptr);return;
}
case nvn_tag("nvnCommandBufferSetMemoryCallbackData"):
    if(!(name=="nvnCommandBufferSetMemoryCallbackData"))break;
{
    {std::lock_guard<ObjectMutex> lock(object_mutex);command_callbacks[r[0]].data=r[1];}
    reinterpret_cast<NVNT_nvnCommandBufferSetMemoryCallbackData>(fn)(OBJ(NVNcommandBuffer,"command buffer",0),this);return;
}
NV_VOID(nvnCommandBufferAddCommandMemory,OBJ(NVNcommandBuffer,"command buffer",0),OBJ(NVNmemoryPool,"memory pool",1),ptrdiff_t(int32_t(r[2])),size_t(r[3]))
NV_VOID(nvnCommandBufferAddControlMemory,OBJ(NVNcommandBuffer,"command buffer",0),pointer(r[1],r[2],true),size_t(r[2]))
NV_32(nvnCommandBufferGetCommandMemorySize,OBJ(NVNcommandBuffer,"command buffer",0))
NV_32(nvnCommandBufferGetCommandMemoryUsed,OBJ(NVNcommandBuffer,"command buffer",0))
NV_32(nvnCommandBufferGetCommandMemoryFree,OBJ(NVNcommandBuffer,"command buffer",0))
NV_32(nvnCommandBufferGetControlMemorySize,OBJ(NVNcommandBuffer,"command buffer",0))
NV_32(nvnCommandBufferGetControlMemoryUsed,OBJ(NVNcommandBuffer,"command buffer",0))
NV_32(nvnCommandBufferGetControlMemoryFree,OBJ(NVNcommandBuffer,"command buffer",0))
NV_VOID(nvnCommandBufferBeginRecording,OBJ(NVNcommandBuffer,"command buffer",0))
NV_VOID(nvnCommandBufferSetShaderScratchMemory,OBJ(NVNcommandBuffer,"command buffer",0),OBJ(NVNmemoryPool,"memory pool",1),ptrdiff_t(int32_t(r[2])),size_t(r[3]))
NV_VOID(nvnCommandBufferClearColor,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),static_cast<const float*>(pointer(r[2],16,false)),int(r[3]))
NV_VOID(nvnCommandBufferClearColori,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),static_cast<const int*>(pointer(r[2],16,false)),int(r[3]))
NV_VOID(nvnCommandBufferClearColorui,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),static_cast<const uint32_t*>(pointer(r[2],16,false)),int(r[3]))
NV_VOID(nvnCommandBufferClearTexture,OBJ(NVNcommandBuffer,"command buffer",0),OBJ(NVNtexture,"texture",1),r[2]?static_cast<const NVNtextureView*>(pointer(r[2],16,false)):nullptr,static_cast<const NVNcopyRegion*>(pointer(r[3],sizeof(NVNcopyRegion),false)),static_cast<const float*>(pointer(read<u32>(r[13]),16,false)),int(read<u32>(r[13]+4)))
NV_VOID(nvnCommandBufferClearTexturei,OBJ(NVNcommandBuffer,"command buffer",0),OBJ(NVNtexture,"texture",1),r[2]?static_cast<const NVNtextureView*>(pointer(r[2],16,false)):nullptr,static_cast<const NVNcopyRegion*>(pointer(r[3],sizeof(NVNcopyRegion),false)),static_cast<const int*>(pointer(read<u32>(r[13]),16,false)),int(read<u32>(r[13]+4)))
NV_VOID(nvnCommandBufferClearTextureui,OBJ(NVNcommandBuffer,"command buffer",0),OBJ(NVNtexture,"texture",1),r[2]?static_cast<const NVNtextureView*>(pointer(r[2],16,false)):nullptr,static_cast<const NVNcopyRegion*>(pointer(r[3],sizeof(NVNcopyRegion),false)),static_cast<const uint32_t*>(pointer(read<u32>(r[13]),16,false)),int(read<u32>(r[13]+4)))
NV_VOID(nvnCommandBufferSetViewports,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),int(r[2]),static_cast<const float*>(pointer(r[3],size_t(r[2])*16,false)))
NV_VOID(nvnCommandBufferSetScissors,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),int(r[2]),static_cast<const int*>(pointer(r[3],size_t(r[2])*16,false)))
NV_VOID(nvnCommandBufferSetDepthRanges,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),int(r[2]),static_cast<const float*>(pointer(r[3],size_t(r[2])*8,false)))
NV_VOID(nvnCommandBufferSetBlendColor,record_buffer(),static_cast<const float*>(pointer(r[1],16,false)))
// NVNbufferRange declares both address and size as u64 on both architectures.
NV_VOID(nvnCommandBufferBindVertexBuffers,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),int(r[2]),static_cast<const NVNbufferRange*>(pointer(r[3],size_t(r[2])*16,false)))
NV_VOID(nvnCommandBufferBindTransformFeedbackBuffers,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),int(r[2]),static_cast<const NVNbufferRange*>(pointer(r[3],size_t(r[2])*16,false)))
NV_VOID(nvnCommandBufferBindUniformBuffers,OBJ(NVNcommandBuffer,"command buffer",0),NVNshaderStage(r[1]),int(r[2]),int(r[3]),static_cast<const NVNbufferRange*>(pointer(read<u32>(r[13]),size_t(r[3])*16,false)))
NV_VOID(nvnCommandBufferBindStorageBuffers,OBJ(NVNcommandBuffer,"command buffer",0),NVNshaderStage(r[1]),int(r[2]),int(r[3]),static_cast<const NVNbufferRange*>(pointer(read<u32>(r[13]),size_t(r[3])*16,false)))
NV_VOID(nvnCommandBufferBindTextures,OBJ(NVNcommandBuffer,"command buffer",0),NVNshaderStage(r[1]),int(r[2]),int(r[3]),static_cast<const NVNtextureHandle*>(pointer(read<u32>(r[13]),size_t(r[3])*8,false)))
NV_VOID(nvnCommandBufferBindImages,OBJ(NVNcommandBuffer,"command buffer",0),NVNshaderStage(r[1]),int(r[2]),int(r[3]),static_cast<const NVNimageHandle*>(pointer(read<u32>(r[13]),size_t(r[3])*8,false)))
case nvn_tag("nvnCommandBufferUpdateUniformBuffer"):
    if(!(name=="nvnCommandBufferUpdateUniformBuffer"))break;
{
    u64 address=u64(r[2])|(u64(r[3])<<32);u32 capacity=read<u32>(r[13]),size=read<u32>(r[13]+8);
    int32_t offset=read<u32>(r[13]+4);u32 data=read<u32>(r[13]+12);
    if(offset<0 || u64(offset)+size>capacity)throw std::runtime_error("ARM32 uniform update exceeds buffer");
    reinterpret_cast<NVNT_nvnCommandBufferUpdateUniformBuffer>(fn)(OBJ(NVNcommandBuffer,"command buffer",0),address,capacity,offset,size,pointer(data,size,false));return;
}
case nvn_tag("nvnCommandBufferSetRenderTargets"):
    if(!(name=="nvnCommandBufferSetRenderTargets"))break;
{
    int count=int(r[1]);if(count<0 || count>8)throw std::runtime_error("invalid ARM32 render target count");
    pointer(r[2],size_t(count)*4,false);if(r[3])pointer(r[3],size_t(count)*4,false);
    std::array<const NVNtexture*,8> textures{};std::array<const NVNtextureView*,8> views{};
    for(int i=0;i<count;i++){
        textures[i]=nvn_typed<NVNtexture>(read<u32>(r[2]+4*i),"texture");
        u32 view=r[3]?read<u32>(r[3]+4*i):0;views[i]=view?static_cast<const NVNtextureView*>(pointer(view,16,false)):nullptr;
    }
    u32 depth=read<u32>(r[13]),view=read<u32>(r[13]+4);
    reinterpret_cast<NVNT_nvnCommandBufferSetRenderTargets>(fn)(OBJ(NVNcommandBuffer,"command buffer",0),count,textures.data(),r[3]?views.data():nullptr,nvn_typed<NVNtexture>(depth,"texture"),view?static_cast<const NVNtextureView*>(pointer(view,16,false)):nullptr);return;
}
NV_64(nvnCommandBufferEndRecording,OBJ(NVNcommandBuffer,"command buffer",0))
NV_VOID(nvnCommandBufferCallCommands,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),static_cast<const NVNcommandHandle*>(pointer(r[2],size_t(r[1])*8,false)))
NV_VOID(nvnCommandBufferCopyCommands,OBJ(NVNcommandBuffer,"command buffer",0),int(r[1]),static_cast<const NVNcommandHandle*>(pointer(r[2],size_t(r[1])*8,false)))
NV_VOID(nvnQueueSubmitCommands,OBJ(NVNqueue,"queue",0),int(r[1]),static_cast<const NVNcommandHandle*>(pointer(r[2],size_t(r[1])*8,false)))

// Fixed-width state records use guest backing, preserving by-value copies.
NV_VOID(nvnTextureViewSetDefaults,static_cast<NVNtextureView*>(pointer(r[0],16,true)))
NV_VOID(nvnTextureViewSetLevels,static_cast<NVNtextureView*>(pointer(r[0],16,true)),int(r[1]),int(r[2]))
NV_VOID(nvnTextureViewSetLayers,static_cast<NVNtextureView*>(pointer(r[0],16,true)),int(r[1]),int(r[2]))
NV_VOID(nvnTextureViewSetFormat,static_cast<NVNtextureView*>(pointer(r[0],16,true)),NVNformat(r[1]))
NV_VOID(nvnTextureViewSetSwizzle,static_cast<NVNtextureView*>(pointer(r[0],16,true)),NVNtextureSwizzle(r[1]),NVNtextureSwizzle(r[2]),NVNtextureSwizzle(r[3]),NVNtextureSwizzle(read<u32>(r[13]+0)))
NV_VOID(nvnTextureViewSetDepthStencilMode,static_cast<NVNtextureView*>(pointer(r[0],16,true)),NVNtextureDepthStencilMode(r[1]))
NV_VOID(nvnTextureViewSetTarget,static_cast<NVNtextureView*>(pointer(r[0],16,true)),NVNtextureTarget(r[1]))
NV_32(nvnTextureViewGetLevels,static_cast<const NVNtextureView*>(pointer(r[0],16,false)),static_cast<int*>(pointer(r[1],4,true)),static_cast<int*>(pointer(r[2],4,true)))
NV_32(nvnTextureViewGetLayers,static_cast<const NVNtextureView*>(pointer(r[0],16,false)),static_cast<int*>(pointer(r[1],4,true)),static_cast<int*>(pointer(r[2],4,true)))
NV_32(nvnTextureViewGetFormat,static_cast<const NVNtextureView*>(pointer(r[0],16,false)),static_cast<NVNformat*>(pointer(r[1],4,true)))
NV_32(nvnTextureViewGetSwizzle,static_cast<const NVNtextureView*>(pointer(r[0],16,false)),static_cast<NVNtextureSwizzle*>(pointer(r[1],4,true)),static_cast<NVNtextureSwizzle*>(pointer(r[2],4,true)),static_cast<NVNtextureSwizzle*>(pointer(r[3],4,true)),static_cast<NVNtextureSwizzle*>(pointer(read<u32>(r[13]+0),4,true)))
NV_32(nvnTextureViewGetDepthStencilMode,static_cast<const NVNtextureView*>(pointer(r[0],16,false)),static_cast<NVNtextureDepthStencilMode*>(pointer(r[1],4,true)))
NV_32(nvnTextureViewGetTarget,static_cast<const NVNtextureView*>(pointer(r[0],16,false)),static_cast<NVNtextureTarget*>(pointer(r[1],4,true)))
NV_32(nvnTextureViewCompare,static_cast<const NVNtextureView*>(pointer(r[0],16,false)),static_cast<const NVNtextureView*>(pointer(r[1],16,true)))
NV_VOID(nvnBlendStateSetDefaults,static_cast<NVNblendState*>(pointer(r[0],8,true)))
NV_VOID(nvnBlendStateSetBlendTarget,static_cast<NVNblendState*>(pointer(r[0],8,true)),int(r[1]))
NV_VOID(nvnBlendStateSetBlendFunc,static_cast<NVNblendState*>(pointer(r[0],8,true)),NVNblendFunc(r[1]),NVNblendFunc(r[2]),NVNblendFunc(r[3]),NVNblendFunc(read<u32>(r[13]+0)))
NV_VOID(nvnBlendStateSetBlendEquation,static_cast<NVNblendState*>(pointer(r[0],8,true)),NVNblendEquation(r[1]),NVNblendEquation(r[2]))
NV_VOID(nvnBlendStateSetAdvancedMode,static_cast<NVNblendState*>(pointer(r[0],8,true)),NVNblendAdvancedMode(r[1]))
NV_VOID(nvnBlendStateSetAdvancedOverlap,static_cast<NVNblendState*>(pointer(r[0],8,true)),NVNblendAdvancedOverlap(r[1]))
NV_VOID(nvnBlendStateSetAdvancedPremultipliedSrc,static_cast<NVNblendState*>(pointer(r[0],8,true)),uint32_t(r[1]))
NV_VOID(nvnBlendStateSetAdvancedNormalizedDst,static_cast<NVNblendState*>(pointer(r[0],8,true)),uint32_t(r[1]))
NV_32(nvnBlendStateGetBlendTarget,static_cast<const NVNblendState*>(pointer(r[0],8,false)))
NV_VOID(nvnBlendStateGetBlendFunc,static_cast<const NVNblendState*>(pointer(r[0],8,false)),static_cast<NVNblendFunc*>(pointer(r[1],4,true)),static_cast<NVNblendFunc*>(pointer(r[2],4,true)),static_cast<NVNblendFunc*>(pointer(r[3],4,true)),static_cast<NVNblendFunc*>(pointer(read<u32>(r[13]+0),4,true)))
NV_VOID(nvnBlendStateGetBlendEquation,static_cast<const NVNblendState*>(pointer(r[0],8,false)),static_cast<NVNblendEquation*>(pointer(r[1],4,true)),static_cast<NVNblendEquation*>(pointer(r[2],4,true)))
NV_32(nvnBlendStateGetAdvancedMode,static_cast<const NVNblendState*>(pointer(r[0],8,false)))
NV_32(nvnBlendStateGetAdvancedOverlap,static_cast<const NVNblendState*>(pointer(r[0],8,false)))
NV_32(nvnBlendStateGetAdvancedPremultipliedSrc,static_cast<const NVNblendState*>(pointer(r[0],8,false)))
NV_32(nvnBlendStateGetAdvancedNormalizedDst,static_cast<const NVNblendState*>(pointer(r[0],8,false)))
NV_VOID(nvnColorStateSetDefaults,static_cast<NVNcolorState*>(pointer(r[0],4,true)))
NV_VOID(nvnColorStateSetBlendEnable,static_cast<NVNcolorState*>(pointer(r[0],4,true)),int(r[1]),uint32_t(r[2]))
NV_VOID(nvnColorStateSetLogicOp,static_cast<NVNcolorState*>(pointer(r[0],4,true)),NVNlogicOp(r[1]))
NV_VOID(nvnColorStateSetAlphaTest,static_cast<NVNcolorState*>(pointer(r[0],4,true)),NVNalphaFunc(r[1]))
NV_32(nvnColorStateGetBlendEnable,static_cast<const NVNcolorState*>(pointer(r[0],4,false)),int(r[1]))
NV_32(nvnColorStateGetLogicOp,static_cast<const NVNcolorState*>(pointer(r[0],4,false)))
NV_32(nvnColorStateGetAlphaTest,static_cast<const NVNcolorState*>(pointer(r[0],4,false)))
NV_VOID(nvnChannelMaskStateSetDefaults,static_cast<NVNchannelMaskState*>(pointer(r[0],4,true)))
NV_VOID(nvnChannelMaskStateSetChannelMask,static_cast<NVNchannelMaskState*>(pointer(r[0],4,true)),int(r[1]),uint32_t(r[2]),uint32_t(r[3]),uint32_t(read<u32>(r[13]+0)),uint32_t(read<u32>(r[13]+4)))
NV_VOID(nvnChannelMaskStateGetChannelMask,static_cast<const NVNchannelMaskState*>(pointer(r[0],4,false)),int(r[1]),static_cast<NVNboolean*>(pointer(r[2],1,true)),static_cast<NVNboolean*>(pointer(r[3],1,true)),static_cast<NVNboolean*>(pointer(read<u32>(r[13]+0),1,true)),static_cast<NVNboolean*>(pointer(read<u32>(r[13]+4),1,true)))
NV_VOID(nvnMultisampleStateSetDefaults,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)))
NV_VOID(nvnMultisampleStateSetMultisampleEnable,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),uint32_t(r[1]))
NV_VOID(nvnMultisampleStateSetSamples,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),int(r[1]))
NV_VOID(nvnMultisampleStateSetAlphaToCoverageEnable,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),uint32_t(r[1]))
NV_VOID(nvnMultisampleStateSetAlphaToCoverageDither,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),uint32_t(r[1]))
NV_32(nvnMultisampleStateGetMultisampleEnable,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_32(nvnMultisampleStateGetSamples,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_32(nvnMultisampleStateGetAlphaToCoverageEnable,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_32(nvnMultisampleStateGetAlphaToCoverageDither,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_VOID(nvnMultisampleStateSetRasterSamples,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),int(r[1]))
NV_32(nvnMultisampleStateGetRasterSamples,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)))
NV_VOID(nvnMultisampleStateSetCoverageModulationMode,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),NVNcoverageModulationMode(r[1]))
NV_32(nvnMultisampleStateGetCoverageModulationMode,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_VOID(nvnMultisampleStateSetCoverageToColorEnable,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),uint32_t(r[1]))
NV_32(nvnMultisampleStateGetCoverageToColorEnable,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_VOID(nvnMultisampleStateSetCoverageToColorOutput,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),int(r[1]))
NV_32(nvnMultisampleStateGetCoverageToColorOutput,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_VOID(nvnMultisampleStateSetSampleLocationsEnable,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),uint32_t(r[1]))
NV_32(nvnMultisampleStateGetSampleLocationsEnable,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_VOID(nvnMultisampleStateGetSampleLocationsGrid,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),static_cast<int*>(pointer(r[1],4,true)),static_cast<int*>(pointer(r[2],4,true)))
NV_VOID(nvnMultisampleStateSetSampleLocationsGridEnable,static_cast<NVNmultisampleState*>(pointer(r[0],10,true)),uint32_t(r[1]))
NV_32(nvnMultisampleStateGetSampleLocationsGridEnable,static_cast<const NVNmultisampleState*>(pointer(r[0],10,false)))
NV_VOID(nvnPolygonStateSetDefaults,static_cast<NVNpolygonState*>(pointer(r[0],4,true)))
NV_VOID(nvnPolygonStateSetCullFace,static_cast<NVNpolygonState*>(pointer(r[0],4,true)),NVNface(r[1]))
NV_VOID(nvnPolygonStateSetFrontFace,static_cast<NVNpolygonState*>(pointer(r[0],4,true)),NVNfrontFace(r[1]))
NV_VOID(nvnPolygonStateSetPolygonMode,static_cast<NVNpolygonState*>(pointer(r[0],4,true)),NVNpolygonMode(r[1]))
NV_VOID(nvnPolygonStateSetPolygonOffsetEnables,static_cast<NVNpolygonState*>(pointer(r[0],4,true)),int(r[1]))
NV_32(nvnPolygonStateGetCullFace,static_cast<const NVNpolygonState*>(pointer(r[0],4,false)))
NV_32(nvnPolygonStateGetFrontFace,static_cast<const NVNpolygonState*>(pointer(r[0],4,false)))
NV_32(nvnPolygonStateGetPolygonMode,static_cast<const NVNpolygonState*>(pointer(r[0],4,false)))
NV_32(nvnPolygonStateGetPolygonOffsetEnables,static_cast<const NVNpolygonState*>(pointer(r[0],4,false)))
NV_VOID(nvnDepthStencilStateSetDefaults,static_cast<NVNdepthStencilState*>(pointer(r[0],8,true)))
NV_VOID(nvnDepthStencilStateSetDepthTestEnable,static_cast<NVNdepthStencilState*>(pointer(r[0],8,true)),uint32_t(r[1]))
NV_VOID(nvnDepthStencilStateSetDepthWriteEnable,static_cast<NVNdepthStencilState*>(pointer(r[0],8,true)),uint32_t(r[1]))
NV_VOID(nvnDepthStencilStateSetDepthFunc,static_cast<NVNdepthStencilState*>(pointer(r[0],8,true)),NVNdepthFunc(r[1]))
NV_VOID(nvnDepthStencilStateSetStencilTestEnable,static_cast<NVNdepthStencilState*>(pointer(r[0],8,true)),uint32_t(r[1]))
NV_VOID(nvnDepthStencilStateSetStencilFunc,static_cast<NVNdepthStencilState*>(pointer(r[0],8,true)),NVNface(r[1]),NVNstencilFunc(r[2]))
NV_VOID(nvnDepthStencilStateSetStencilOp,static_cast<NVNdepthStencilState*>(pointer(r[0],8,true)),NVNface(r[1]),NVNstencilOp(r[2]),NVNstencilOp(r[3]),NVNstencilOp(read<u32>(r[13]+0)))
NV_32(nvnDepthStencilStateGetDepthTestEnable,static_cast<const NVNdepthStencilState*>(pointer(r[0],8,false)))
NV_32(nvnDepthStencilStateGetDepthWriteEnable,static_cast<const NVNdepthStencilState*>(pointer(r[0],8,false)))
NV_32(nvnDepthStencilStateGetDepthFunc,static_cast<const NVNdepthStencilState*>(pointer(r[0],8,false)))
NV_32(nvnDepthStencilStateGetStencilTestEnable,static_cast<const NVNdepthStencilState*>(pointer(r[0],8,false)))
NV_32(nvnDepthStencilStateGetStencilFunc,static_cast<const NVNdepthStencilState*>(pointer(r[0],8,false)),NVNface(r[1]))
NV_VOID(nvnDepthStencilStateGetStencilOp,static_cast<const NVNdepthStencilState*>(pointer(r[0],8,false)),NVNface(r[1]),static_cast<NVNstencilOp*>(pointer(r[2],4,true)),static_cast<NVNstencilOp*>(pointer(r[3],4,true)),static_cast<NVNstencilOp*>(pointer(read<u32>(r[13]+0),4,true)))
NV_VOID(nvnVertexAttribStateSetDefaults,static_cast<NVNvertexAttribState*>(pointer(r[0],4,true)))
NV_VOID(nvnVertexAttribStateSetFormat,static_cast<NVNvertexAttribState*>(pointer(r[0],4,true)),NVNformat(r[1]),ptrdiff_t(int32_t(r[2])))
NV_VOID(nvnVertexAttribStateSetStreamIndex,static_cast<NVNvertexAttribState*>(pointer(r[0],4,true)),int(r[1]))
NV_32(nvnVertexAttribStateGetStreamIndex,static_cast<const NVNvertexAttribState*>(pointer(r[0],4,false)))
NV_VOID(nvnVertexStreamStateSetDefaults,static_cast<NVNvertexStreamState*>(pointer(r[0],8,true)))
NV_VOID(nvnVertexStreamStateSetStride,static_cast<NVNvertexStreamState*>(pointer(r[0],8,true)),ptrdiff_t(int32_t(r[1])))
NV_VOID(nvnVertexStreamStateSetDivisor,static_cast<NVNvertexStreamState*>(pointer(r[0],8,true)),int(r[1]))
NV_32(nvnVertexStreamStateGetStride,static_cast<const NVNvertexStreamState*>(pointer(r[0],8,false)))
NV_32(nvnVertexStreamStateGetDivisor,static_cast<const NVNvertexStreamState*>(pointer(r[0],8,false)))

// Scalar command arguments follow AAPCS32, including even-register u64 alignment.
NV_VOID(nvnCommandBufferBindBlendState,record_buffer(),static_cast<const NVNblendState*>(pointer(r[1],8,false)))
NV_VOID(nvnCommandBufferBindChannelMaskState,record_buffer(),static_cast<const NVNchannelMaskState*>(pointer(r[1],4,false)))
NV_VOID(nvnCommandBufferBindColorState,record_buffer(),static_cast<const NVNcolorState*>(pointer(r[1],4,false)))
NV_VOID(nvnCommandBufferBindMultisampleState,record_buffer(),static_cast<const NVNmultisampleState*>(pointer(r[1],10,false)))
NV_VOID(nvnCommandBufferBindPolygonState,record_buffer(),static_cast<const NVNpolygonState*>(pointer(r[1],4,false)))
NV_VOID(nvnCommandBufferBindDepthStencilState,record_buffer(),static_cast<const NVNdepthStencilState*>(pointer(r[1],8,false)))
NV_VOID(nvnCommandBufferBindVertexAttribState,record_buffer(),int(r[1]),static_cast<const NVNvertexAttribState*>(pointer(r[2],size_t(r[1])*4,false)))
NV_VOID(nvnCommandBufferBindVertexStreamState,record_buffer(),int(r[1]),static_cast<const NVNvertexStreamState*>(pointer(r[2],size_t(r[1])*8,false)))
NV_VOID(nvnCommandBufferBindProgram,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNprogram>(r[1],"program"),int(r[2]))
NV_VOID(nvnCommandBufferBindVertexBuffer,record_buffer(),int(r[1]),(u64(r[2])|(u64(r[3])<<32)),size_t(read<u32>(r[13]+0)))
NV_VOID(nvnCommandBufferBindUniformBuffer,record_buffer(),NVNshaderStage(r[1]),int(r[2]),read<u64>(r[13]+0),size_t(read<u32>(r[13]+8)))
NV_VOID(nvnCommandBufferBindTransformFeedbackBuffer,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]),(u64(r[2])|(u64(r[3])<<32)),size_t(read<u32>(r[13]+0)))
NV_VOID(nvnCommandBufferBindStorageBuffer,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNshaderStage(r[1]),int(r[2]),read<u64>(r[13]+0),size_t(read<u32>(r[13]+8)))
NV_VOID(nvnCommandBufferBindTexture,record_buffer(),NVNshaderStage(r[1]),int(r[2]),read<u64>(r[13]+0))
NV_VOID(nvnCommandBufferBindImage,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNshaderStage(r[1]),int(r[2]),read<u64>(r[13]+0))
NV_VOID(nvnCommandBufferSetPatchSize,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]))
NV_VOID(nvnCommandBufferSetPrimitiveRestart,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),uint32_t(r[1]),int(r[2]))
NV_VOID(nvnCommandBufferBeginTransformFeedback,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferEndTransformFeedback,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferPauseTransformFeedback,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferResumeTransformFeedback,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferDrawTransformFeedback,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNdrawPrimitive(r[1]),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferDrawArrays,record_buffer(),NVNdrawPrimitive(r[1]),int(r[2]),int(r[3]))
NV_VOID(nvnCommandBufferDrawElements,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNdrawPrimitive(r[1]),NVNindexType(r[2]),int(r[3]),read<u64>(r[13]+0))
NV_VOID(nvnCommandBufferDrawElementsBaseVertex,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNdrawPrimitive(r[1]),NVNindexType(r[2]),int(r[3]),read<u64>(r[13]+0),int(read<u32>(r[13]+8)))
NV_VOID(nvnCommandBufferDrawArraysInstanced,record_buffer(),NVNdrawPrimitive(r[1]),int(r[2]),int(r[3]),int(read<u32>(r[13]+0)),int(read<u32>(r[13]+4)))
NV_VOID(nvnCommandBufferDrawElementsInstanced,record_buffer(),NVNdrawPrimitive(r[1]),NVNindexType(r[2]),int(r[3]),read<u64>(r[13]+0),int(read<u32>(r[13]+8)),int(read<u32>(r[13]+12)),int(read<u32>(r[13]+16)))
NV_VOID(nvnCommandBufferDrawArraysIndirect,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNdrawPrimitive(r[1]),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferDrawElementsIndirect,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNdrawPrimitive(r[1]),NVNindexType(r[2]),read<u64>(r[13]+0),read<u64>(r[13]+8))
NV_VOID(nvnCommandBufferMultiDrawArraysIndirectCount,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNdrawPrimitive(r[1]),(u64(r[2])|(u64(r[3])<<32)),read<u64>(r[13]+0),int(read<u32>(r[13]+8)),ptrdiff_t(int32_t(read<u32>(r[13]+12))))
NV_VOID(nvnCommandBufferMultiDrawElementsIndirectCount,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNdrawPrimitive(r[1]),NVNindexType(r[2]),read<u64>(r[13]+0),read<u64>(r[13]+8),read<u64>(r[13]+16),int(read<u32>(r[13]+24)),ptrdiff_t(int32_t(read<u32>(r[13]+28))))
NV_VOID(nvnCommandBufferDispatchCompute,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]),int(r[2]),int(r[3]))
NV_VOID(nvnCommandBufferDispatchComputeIndirect,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferSetViewport,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]),int(r[2]),int(r[3]),int(read<u32>(r[13]+0)))
NV_VOID(nvnCommandBufferSetScissor,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]),int(r[2]),int(r[3]),int(read<u32>(r[13]+0)))
NV_VOID(nvnCommandBufferSetTiledCacheAction,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNtiledCacheAction(r[1]))
NV_VOID(nvnCommandBufferSetTiledCacheTileSize,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]),int(r[2]))
NV_VOID(nvnCommandBufferBindSeparateTexture,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNshaderStage(r[1]),int(r[2]),NVNseparateTextureHandle{read<u64>(r[13])})
NV_VOID(nvnCommandBufferBindSeparateSampler,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNshaderStage(r[1]),int(r[2]),NVNseparateSamplerHandle{read<u64>(r[13])})
NV_VOID(nvnCommandBufferSetStencilValueMask,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNface(r[1]),int(r[2]))
NV_VOID(nvnCommandBufferSetStencilMask,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNface(r[1]),int(r[2]))
NV_VOID(nvnCommandBufferSetStencilRef,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNface(r[1]),int(r[2]))
NV_VOID(nvnCommandBufferSetSampleMask,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]))
NV_VOID(nvnCommandBufferSetRasterizerDiscard,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),uint32_t(r[1]))
NV_VOID(nvnCommandBufferSetDepthClamp,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),uint32_t(r[1]))
NV_VOID(nvnCommandBufferSetConservativeRasterEnable,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),uint32_t(r[1]))
NV_VOID(nvnCommandBufferSetSubpixelPrecisionBias,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]),int(r[2]))
NV_VOID(nvnCommandBufferCopyBufferToBuffer,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)),read<u64>(r[13]+0),size_t(read<u32>(r[13]+8)),int(read<u32>(r[13]+12)))
// NVN buffer addresses are 64-bit GPU addresses, not guest CPU pointers.
case nvn_tag("nvnCommandBufferCopyBufferToTexture"):
case nvn_tag("nvnCommandBufferCopyTextureToBuffer"):
case nvn_tag("nvnCommandBufferCopyTextureToTexture"):
    if(!(name=="nvnCommandBufferCopyBufferToTexture" || name=="nvnCommandBufferCopyTextureToBuffer" || name=="nvnCommandBufferCopyTextureToTexture"))break;
{
    auto view=[&](u32 address){return address?static_cast<const NVNtextureView*>(pointer(address,sizeof(NVNtextureView),false)):nullptr;};
    auto region=[&](u32 address){return static_cast<const NVNcopyRegion*>(pointer(address,sizeof(NVNcopyRegion),false));};
    auto* cb=OBJ(NVNcommandBuffer,"command buffer",0);
    if(name=="nvnCommandBufferCopyBufferToTexture"){
        reinterpret_cast<NVNT_nvnCommandBufferCopyBufferToTexture>(fn)(cb,u64(r[2])|(u64(r[3])<<32),nvn_typed<NVNtexture>(read<u32>(r[13]),"texture"),view(read<u32>(r[13]+4)),region(read<u32>(r[13]+8)),int(read<u32>(r[13]+12)));
    }else if(name=="nvnCommandBufferCopyTextureToBuffer"){
        reinterpret_cast<NVNT_nvnCommandBufferCopyTextureToBuffer>(fn)(cb,OBJ(NVNtexture,"texture",1),view(r[2]),region(r[3]),read<u64>(r[13]),int(read<u32>(r[13]+8)));
    }else{
        reinterpret_cast<NVNT_nvnCommandBufferCopyTextureToTexture>(fn)(cb,OBJ(NVNtexture,"texture",1),view(r[2]),region(r[3]),nvn_typed<NVNtexture>(read<u32>(r[13]),"texture"),view(read<u32>(r[13]+4)),region(read<u32>(r[13]+8)),int(read<u32>(r[13]+12)));
    }
    return;
}
NV_VOID(nvnCommandBufferClearBuffer,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)),size_t(read<u32>(r[13]+0)),uint32_t(read<u32>(r[13]+4)))
NV_VOID(nvnCommandBufferReportCounter,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNcounterType(r[1]),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferResetCounter,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNcounterType(r[1]))
NV_VOID(nvnCommandBufferReportValue,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),uint32_t(r[1]),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferSetRenderEnable,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),uint32_t(r[1]))
NV_VOID(nvnCommandBufferSetRenderEnableConditional,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),NVNconditionalRenderMode(r[1]),(u64(r[2])|(u64(r[3])<<32)))
NV_VOID(nvnCommandBufferDiscardColor,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]))
NV_VOID(nvnCommandBufferDiscardDepthStencil,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"))
NV_VOID(nvnCommandBufferDownsample,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNtexture>(r[1],"texture"),nvn_typed<NVNtexture>(r[2],"texture"))
NV_VOID(nvnCommandBufferTiledDownsample,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNtexture>(r[1],"texture"),nvn_typed<NVNtexture>(r[2],"texture"))
NV_VOID(nvnCommandBufferDownsampleTextureView,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNtexture>(r[1],"texture"),static_cast<const NVNtextureView*>(pointer(r[2],16,false)),nvn_typed<NVNtexture>(r[3],"texture"),static_cast<const NVNtextureView*>(pointer(read<u32>(r[13]+0),16,false)))
NV_VOID(nvnCommandBufferTiledDownsampleTextureView,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNtexture>(r[1],"texture"),static_cast<const NVNtextureView*>(pointer(r[2],16,false)),nvn_typed<NVNtexture>(r[3],"texture"),static_cast<const NVNtextureView*>(pointer(read<u32>(r[13]+0),16,false)))
NV_VOID(nvnCommandBufferBarrier,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),int(r[1]))
NV_VOID(nvnCommandBufferWaitSync,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNsync>(r[1],"sync"))
NV_VOID(nvnCommandBufferFenceSync,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNsync>(r[1],"sync"),NVNsyncCondition(r[2]),int(r[3]))
NV_VOID(nvnCommandBufferSetTexturePool,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNtexturePool>(r[1],"texture pool"))
NV_VOID(nvnCommandBufferSetSamplerPool,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),nvn_typed<NVNsamplerPool>(r[1],"sampler pool"))
NV_VOID(nvnCommandBufferSaveZCullData,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)),size_t(read<u32>(r[13]+0)))
NV_VOID(nvnCommandBufferRestoreZCullData,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),(u64(r[2])|(u64(r[3])<<32)),size_t(read<u32>(r[13]+0)))
NV_VOID(nvnCommandBufferSetCopyRowStride,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),ptrdiff_t(int32_t(r[1])))
NV_VOID(nvnCommandBufferSetCopyImageStride,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),ptrdiff_t(int32_t(r[1])))
NV_32(nvnCommandBufferGetCopyRowStride,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"))
NV_32(nvnCommandBufferGetCopyImageStride,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"))
NV_VOID(nvnCommandBufferResolveDepthBuffer,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"))
// NXNative's debug markers are no-ops. The host does not retain or inspect the labels.
NV_VOID(nvnCommandBufferPushDebugGroupDynamic,OBJ(NVNcommandBuffer,"command buffer",0),r[1],nullptr)
NV_VOID(nvnCommandBufferPushDebugGroupStatic,OBJ(NVNcommandBuffer,"command buffer",0),r[1],nullptr)
NV_VOID(nvnCommandBufferPushDebugGroup,OBJ(NVNcommandBuffer,"command buffer",0),r[1],nullptr)
NV_VOID(nvnCommandBufferInsertDebugMarkerDynamic,OBJ(NVNcommandBuffer,"command buffer",0),r[1],nullptr)
NV_VOID(nvnCommandBufferInsertDebugMarkerStatic,OBJ(NVNcommandBuffer,"command buffer",0),r[1],nullptr)
NV_VOID(nvnCommandBufferInsertDebugMarker,OBJ(NVNcommandBuffer,"command buffer",0),nullptr)
NV_VOID(nvnCommandBufferPopDebugGroup,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"))
NV_VOID(nvnCommandBufferPopDebugGroupId,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"),uint32_t(r[1]))
NV_32(nvnCommandBufferIsRecording,nvn_typed<NVNcommandBuffer>(r[0],"command buffer"))


NV_32(nvnDeviceRegisterFastClearColor,OBJ(NVNdevice,"device",0),static_cast<const float*>(pointer(r[1],16,false)),NVNformat(r[2]))
NV_32(nvnDeviceRegisterFastClearColori,OBJ(NVNdevice,"device",0),static_cast<const int*>(pointer(r[1],16,false)),NVNformat(r[2]))
NV_32(nvnDeviceRegisterFastClearColorui,OBJ(NVNdevice,"device",0),static_cast<const uint32_t*>(pointer(r[1],16,false)),NVNformat(r[2]))

NV_32(nvnTextureBuilderGetFlags,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetTarget,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetWidth,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetHeight,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetDepth,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetLevels,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetFormat,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetSamples,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetDepthStencilMode,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetStride,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetGLTextureName,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureBuilderGetMemoryOffset,OBJ(NVNtextureBuilder,"texture builder",0))
NV_32(nvnTextureGetZCullStorageSize,OBJ(NVNtexture,"texture",0))
case nvn_tag("nvnTextureGetFlags"):
    if(!(name=="nvnTextureGetFlags"))break;
{
    if(!r[0])throw std::runtime_error("null ARM32 texture argument in nvnTextureGetFlags");
    r[0]=reinterpret_cast<NVNT_nvnTextureGetFlags>(fn)(OBJ(NVNtexture,"texture",0));return;
}
NV_32(nvnTextureGetTarget,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetWidth,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetHeight,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetDepth,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetLevels,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetFormat,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetSamples,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetDepthStencilMode,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetStride,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetMemoryOffset,OBJ(NVNtexture,"texture",0))
NV_64(nvnTextureGetDebugID,OBJ(NVNtexture,"texture",0))
NV_32(nvnTextureGetViewOffset,OBJ(NVNtexture,"texture",0),r[1]?static_cast<const NVNtextureView*>(pointer(r[1],16,false)):nullptr)

// The original NVN callers use AAPCS-VFP: scalar floats are in s0, s1, ...
NV_32(nvnDeviceRegisterFastClearDepth,OBJ(NVNdevice,"device",0),float_arg(0))
NV_VOID(nvnSamplerBuilderSetLodClamp,OBJ(NVNsamplerBuilder,"sampler builder",0),float_arg(0),float_arg(1))
NV_VOID(nvnSamplerBuilderSetLodBias,OBJ(NVNsamplerBuilder,"sampler builder",0),float_arg(0))
NV_VOID(nvnSamplerBuilderSetMaxAnisotropy,OBJ(NVNsamplerBuilder,"sampler builder",0),float_arg(0))
NV_VOID(nvnSamplerBuilderSetLodSnap,OBJ(NVNsamplerBuilder,"sampler builder",0),float_arg(0))
NV_FLOAT(nvnSamplerBuilderGetLodBias,OBJ(NVNsamplerBuilder,"sampler builder",0))
NV_FLOAT(nvnSamplerBuilderGetMaxAnisotropy,OBJ(NVNsamplerBuilder,"sampler builder",0))
NV_FLOAT(nvnSamplerBuilderGetLodSnap,OBJ(NVNsamplerBuilder,"sampler builder",0))
NV_FLOAT(nvnSamplerGetLodBias,OBJ(NVNsampler,"sampler",0))
NV_FLOAT(nvnSamplerGetMaxAnisotropy,OBJ(NVNsampler,"sampler",0))
NV_VOID(nvnCommandBufferClearDepthStencil,OBJ(NVNcommandBuffer,"command buffer",0),float_arg(0),uint32_t(r[1]),int(r[2]),int(r[3]))
NV_VOID(nvnCommandBufferSetDepthRange,OBJ(NVNcommandBuffer,"command buffer",0),float_arg(0),float_arg(1))
NV_VOID(nvnCommandBufferSetDepthBounds,OBJ(NVNcommandBuffer,"command buffer",0),uint32_t(r[1]),float_arg(0),float_arg(1))
NV_VOID(nvnCommandBufferSetPointSize,OBJ(NVNcommandBuffer,"command buffer",0),float_arg(0))
NV_VOID(nvnCommandBufferSetLineWidth,OBJ(NVNcommandBuffer,"command buffer",0),float_arg(0))
NV_VOID(nvnCommandBufferSetPolygonOffsetClamp,record_buffer(),float_arg(0),float_arg(1),float_arg(2))
NV_VOID(nvnCommandBufferSetAlphaRef,OBJ(NVNcommandBuffer,"command buffer",0),float_arg(0))
NV_VOID(nvnCommandBufferSetConservativeRasterDilate,OBJ(NVNcommandBuffer,"command buffer",0),float_arg(0))

NV_VOID(nvnQueueSetDebugLabel,OBJ(NVNqueue,"queue",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnWindowSetDebugLabel,OBJ(NVNwindow,"window",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnProgramSetDebugLabel,OBJ(NVNprogram,"program",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnMemoryPoolSetDebugLabel,OBJ(NVNmemoryPool,"memory pool",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnTexturePoolSetDebugLabel,OBJ(NVNtexturePool,"texture pool",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnSamplerPoolSetDebugLabel,OBJ(NVNsamplerPool,"sampler pool",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnBufferSetDebugLabel,OBJ(NVNbuffer,"buffer",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnTextureSetDebugLabel,OBJ(NVNtexture,"texture",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnSamplerSetDebugLabel,OBJ(NVNsampler,"sampler",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnCommandBufferSetDebugLabel,OBJ(NVNcommandBuffer,"command buffer",0),r[1]?string(r[1]).c_str():nullptr)
NV_VOID(nvnSyncSetDebugLabel,OBJ(NVNsync,"sync",0),r[1]?string(r[1]).c_str():nullptr)

default: break;
}

#undef OBJ
#undef NEW
#undef NV_VOID
#undef NV_32
#undef NV_64
#undef NV_MAP
#undef NV_OBJECT
#undef NV_FLOAT
#undef NV_FINAL
