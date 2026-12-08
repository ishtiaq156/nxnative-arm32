// Authored host callbacks for ARM32 ABI tests. No game code or assets.
#include "runtime.h"
#include "../../../host/movie_foreign.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <thread>
#include <stdexcept>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
static uint64_t authored_clock=1000000000ull;
static uint64_t clock_ns(){if(getenv("ARM32_TEST_FIXED_CLOCK"))return authored_clock;return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
static void log(const char* s){fprintf(stderr,"%s\n",s);}
static void progress(const char*,long,long){}
static void run(void (*fn)()){fn();}
static void finish(int){}
static thread_local bool native_service_identity=false;
static uint32_t result_service(){fprintf(stderr,"authored result service invoked\n");return 0x1234;}
static void void_service(){
    if(!native_service_identity)throw std::runtime_error("SDK service moved off its original native thread");
    if(getenv("ARM32_TEST_TRACE_TOGGLE")){
        static unsigned calls=0;authored_clock+=11000000000ull;
        if(++calls==1)setenv("DM_ARM32_PC_TRACE","1",1);else unsetenv("DM_ARM32_PC_TRACE");
    }else if(getenv("ARM32_TEST_FIXED_CLOCK"))authored_clock+=10000000;
    fprintf(stderr,"authored void service invoked\n");
}
static uint32_t notification_service(uint32_t* out){static unsigned count;if(count++)return 0;*out=31;return 1;}
static uint32_t vibration_batch(const uint32_t* handles,const float* values,int count){
    if(count!=2 || handles[0]!=17 || handles[1]!=18 || values[0]!=0.5f || values[4]!=1.0f)throw std::runtime_error("vibration batch ABI mismatch");
    return 0x42;
}
static uint32_t size_service(size_t* out){fprintf(stderr,"authored size service invoked\n");*out=getenv("ARM32_TEST_LARGE_SIZE")?0x100000000ull:0x1000;return 0;}
static uint64_t wide_service(){return 0x123456789abcdef0ull;}
static void scalar_service(uint32_t a,uint32_t b){fprintf(stderr,"authored scalar args %u/%u\n",a,b);}
static void oe_inactivity(uint32_t on){fprintf(stderr,"authored inactivity extension %u\n",on);}
static void cpu_boost(uint32_t m){if(m!=1)throw std::runtime_error("CPU boost ABI mismatch");fprintf(stderr,"authored CPU boost invoked\n");}
static void fs_priority(uint32_t p){if(p!=7)throw std::runtime_error("filesystem priority ABI mismatch");fprintf(stderr,"authored filesystem priority passed\n");}
static uint32_t fs_access_log(uint32_t mask){if(mask!=7)throw std::runtime_error("access log mask ABI mismatch");return 0;}
static constexpr uint64_t authored_dir_handle=0x123456789abcdef0ull;
static uint32_t directory_open(uint64_t* out,const char* path,int mode){
    if(strcmp(path,"rom:/test") || mode!=3)throw std::runtime_error("directory open ABI mismatch");
    *out=authored_dir_handle;return 0;
}
static uint32_t directory_count(int64_t* out,uint64_t h){
    if(h!=authored_dir_handle)throw std::runtime_error("directory count handle mismatch");
    *out=2;return 0;
}
static uint32_t directory_read(int64_t* out,void* entries,uint64_t h,int64_t max){
    if(h!=authored_dir_handle || max!=2)throw std::runtime_error("directory read ABI mismatch");
    auto* p=static_cast<uint8_t*>(entries);memset(p,0,0x620);
    memcpy(p,"first",6);p[0x304]=1;
    uint64_t size=0x123456789ull;memcpy(p+0x308,&size,8);
    memcpy(p+0x310,"second",7);p[0x310+0x304]=0;
    *out=2;return 0;
}
static void directory_close(uint64_t h){
    if(h!=authored_dir_handle)throw std::runtime_error("directory close handle mismatch");
    fprintf(stderr,"authored directory closed\n");
}
static uint32_t fs_uid(const void* uid){auto* p=static_cast<const uint8_t*>(uid);if(p[0]!=0x42 || p[15]!=0x77)throw std::runtime_error("filesystem UID ABI mismatch");return 0x42;}
static uint32_t account_try(void* out){uint64_t h[3]={0x1122334455667788ull,0x8877665544332211ull,0x5553455200000001ull};memcpy(out,h,sizeof h);return 1;}
static uint32_t account_last(void* out){const uint64_t uid[2]={0x1122334455667788ull,0x8877665544332211ull};memcpy(out,uid,sizeof uid);return 0;}
static uint32_t account_get_uid(void* out,const void* handle){memcpy(out,handle,16);return 0;}
static void account_close(const void* handle){const auto* h=static_cast<const uint64_t*>(handle);if(h[0]!=0x1122334455667788ull || h[1]!=0x8877665544332211ull || h[2]!=0x5553455200000001ull)throw std::runtime_error("account close ABI mismatch");fprintf(stderr,"authored account close passed\n");}
static uint32_t fs_app_uid(uint64_t app,const void* uid){if(app!=0x123456789abcdef0ull)throw std::runtime_error("filesystem application ID ABI mismatch");return fs_uid(uid);}
static uint32_t fs_mount_app_uid(const char* name,uint64_t app,const void* uid){if(strcmp(name,"save"))throw std::runtime_error("filesystem mount name ABI mismatch");return fs_app_uid(app,uid);}
static void float_service(float a,float b){if(a!=0.5f || b!=1.25f)throw std::runtime_error("hard-float service ABI mismatch");fprintf(stderr,"authored float service passed\n");}
static uint32_t report_save(void* self,const unsigned char* uid){
    if(static_cast<unsigned char*>(self)[0]!=0x44 || uid[0]!=0x55 || uid[15]!=0x66)throw std::runtime_error("report UID ABI mismatch");
    fprintf(stderr,"authored report save passed\n");return 0x42;
}
static uint32_t mii_get(void*,int* out,unsigned char* data,int count,int source){
    if(count!=2 || source!=2)throw std::runtime_error("Mii array ABI mismatch");
    data[0]=17;data[92]=34;*out=2;return 0;
}
static uint32_t system_data_size(size_t* out,uint64_t id){if(id!=0x0100000000000802ull)throw std::runtime_error("system data id ABI mismatch");*out=0x1000;return 0;}
static uint32_t system_data_mount(const char* name,uint64_t id,unsigned char* cache,size_t size){
    if(strcmp(name,"mii") || id!=0x0100000000000802ull || size!=4)throw std::runtime_error("system data mount ABI mismatch");cache[0]=0x44;return 0;
}
static uint64_t language_service(){return 0x53552d6e65ull;}
static uint64_t language_make(uint32_t language){return 0x1122334400000000ull|language;}
static uint32_t time_snapshot(void* out){memset(out,0x19,0xd0);return 0;}
static int64_t time_snapshot_diff(const uint8_t* a,const uint8_t* b){
    if(a[0xcf]!=0x19 || b[0xcf]!=0x19)throw std::runtime_error("clock snapshot ABI mismatch");
    return 0x20000002a;
}
static uint32_t time_posix(void* out){uint64_t t=0x123456789abcdef0ull;memcpy(out,&t,8);return 0;}
struct AudioOutTestDesc{void* next;void* ptr;uint64_t cap,size,offset;};
static void* audio_out_key=nullptr;
static AudioOutTestDesc* audio_out_pending=nullptr;
static uint32_t audio_out_open(void* g,const void* param){
    if(audio_out_key || static_cast<const uint32_t*>(param)[0]!=48000)throw std::runtime_error("AudioOut open ABI mismatch");
    uint32_t info[4]={48000,2,2,1};memcpy(g,info,16);audio_out_key=g;return 0;
}
static const char* audio_out_name(const void* g){if(g!=audio_out_key)throw std::runtime_error("AudioOut name key");return "DeviceOut";}
static uint32_t audio_out_start(void* g){if(g!=audio_out_key)throw std::runtime_error("AudioOut start key");return 0;}
static void audio_out_stop(void* g){if(g!=audio_out_key)throw std::runtime_error("AudioOut stop key");}
static unsigned audio_out_append(void* g,AudioOutTestDesc* b){
    if(g!=audio_out_key || b->next || b->size!=4 || b->cap!=4 || b->offset || memcmp(b->ptr,"ABCD",4))throw std::runtime_error("AudioOut descriptor ABI mismatch");
    if(audio_out_pending)return 0;audio_out_pending=b;return 1;
}
static AudioOutTestDesc* audio_out_release(void* g){
    if(g!=audio_out_key)throw std::runtime_error("AudioOut release key");
    auto* b=audio_out_pending;
    if(b && memcmp(b->ptr,"ABCD",4))throw std::runtime_error("AudioOut PCM lifetime mismatch");
    audio_out_pending=nullptr;return b;
}
static uint64_t audio_out_played(const void* g){if(g!=audio_out_key)throw std::runtime_error("AudioOut played key");return 0x123456789abcdef0ull;}
static void audio_out_close(void* g){if(g!=audio_out_key || audio_out_pending)throw std::runtime_error("AudioOut close key/queue mismatch");audio_out_key=nullptr;static_cast<uint32_t*>(g)[3]=1;fprintf(stderr,"authored AudioOut lifecycle passed\n");}
static dm_movie_foreign_ops movie_ops{};
static void movie_backend(const dm_movie_foreign_ops* ops){movie_ops=*ops;}
static void** movie_key=nullptr;
static void* movie_input=nullptr;
static void movie_ctor(void** self,int type,int fmt,int mode,int priority){
    if(movie_key || type!=1 || fmt!=4 || mode!=1 || priority!=31 || !movie_ops.signal)throw std::runtime_error("movie constructor ABI mismatch");
    movie_key=self;self[1]=reinterpret_cast<void*>(0x100000011ull);
    movie_input=movie_ops.allocate_input(4096);if(!movie_input)throw std::runtime_error("movie input allocation failed");
    memcpy(movie_input,"MOVI",4);
}
static int movie_events(void** self,void* events){
    if(self!=movie_key || !events || uintptr_t(events)>UINT32_MAX)throw std::runtime_error("movie events ABI mismatch");
    auto* ev=movie_ops.event_at(events,0);if(!ev || movie_ops.event_at(events,1))throw std::runtime_error("movie event array layout mismatch");
    movie_ops.signal(ev);return 0;
}
static int movie_get_input(void** self,int i,void* buffer){
    if(self!=movie_key || i!=3 || !buffer)throw std::runtime_error("movie input ABI mismatch");
    movie_ops.set_data(buffer,movie_input,4096);movie_ops.set_range(buffer,0,4);
    return 0;
}
static int movie_send(void** self,int i,int off,int size,int64_t pts,uint32_t flags){
    if(self!=movie_key || i!=3 || off!=7 || size!=99 || pts!=0x123456789abcdef0ll || flags!=4)throw std::runtime_error("movie packet ABI mismatch");
    if(memcmp(movie_input,"DATA",4))throw std::runtime_error("movie guest mapping did not share decoder bytes");
    return 0x42;
}
static int movie_acquire(void** self,int* i,int64_t* t,uint32_t* f,int* left){
    if(self!=movie_key)throw std::runtime_error("movie output key mismatch");
    *i=8;*t=0x1122334455667788ll;*f=4;*left=2;return 0;
}
static void movie_destroy(void** self){
    if(self!=movie_key || self[1]!=reinterpret_cast<void*>(0x100000011ull))throw std::runtime_error("movie shadow object lifetime mismatch");
    movie_ops.free_input(movie_input);movie_input=nullptr;movie_key=nullptr;self[1]=nullptr;fprintf(stderr,"authored movie decoder ABI passed\n");
}
static uint32_t audio_device_event(void* event){static_cast<uint8_t*>(event)[0x3f]=0x42;return 0x499;}
static void audio_device_name(void* name){memset(name,0,0x100);static_cast<uint8_t*>(name)[0xff]=0x42;}
static int audio_device_names(void* names,int count){if(count==0 && !names)return 0;if(count!=2 || !names)throw std::runtime_error("audio device count ABI mismatch");audio_device_name(names);return 1;}
static uint32_t time_calendar(void* cal,void* info,const void* pt){uint64_t t;memcpy(&t,pt,8);if(t!=0x123456789abcdef0ull)throw std::runtime_error("calendar POSIX time ABI mismatch");if(cal)memset(cal,0x42,8);if(info)memset(info,0x43,24);return 0;}
static uint64_t time_calendar_utc(const void* pt){uint64_t t;memcpy(&t,pt,8);if(t!=0x123456789abcdef0ull)throw std::runtime_error("UTC calendar POSIX time ABI mismatch");return 0x1122334455667788ull;}
static uint32_t language_compare(const void* lang,const void* code){return *static_cast<const uint32_t*>(lang)==1 && !memcmp(code,"en-US\0\0\0",8);}
static uint32_t language_compare_reverse(const void* code,const void* lang){return language_compare(lang,code);}
static constexpr uint64_t native_file=0x4000000000001230ull;
static uint32_t file_open(uint64_t* out,const char*,int mode){if(mode!=1)throw std::runtime_error("wrong open mode");*out=native_file;return 0;}
static uint32_t file_read(size_t* out,uint64_t h,int64_t offset,void* data,size_t size){
    if(h!=native_file || offset!=0x100000005ll || size!=3)throw std::runtime_error("file read ABI mismatch");
    memcpy(data,"XYZ",3);*out=3;return 0;
}
static uint32_t file_create(const char* path,int64_t size){if(strcmp(path,"XYZ") || size!=0x100000005ll)throw std::runtime_error("file create ABI mismatch");fprintf(stderr,"authored file create passed\n");return 0x42;}
static uint32_t file_write(uint64_t h,int64_t offset,const void* data,size_t size,const uint32_t* option){
    if(h!=native_file || offset!=0x100000005ll || size!=3 || memcmp(data,"XYZ",3) || *option!=1)throw std::runtime_error("file write ABI mismatch");
    fprintf(stderr,"authored file write passed\n");return 0;
}
static uint32_t file_resize(uint64_t h,int64_t size){if(h!=native_file || size!=0x200000007ll)throw std::runtime_error("file resize ABI mismatch");fprintf(stderr,"authored file resize passed\n");return 0;}
static uint32_t fs_commit(const char* mount){if(strcmp(mount,"SaveData"))throw std::runtime_error("save commit mount mismatch");return 0x62;}
static uint32_t file_flush(uint64_t h){if(h!=native_file)throw std::runtime_error("file flush handle mismatch");fprintf(stderr,"authored file flush passed\n");return 0x77;}
static void view_defaults(void* data){memset(data,0,16);static_cast<uint32_t*>(data)[0]=0x12345678;}
static void clear_depth(void* buffer,float depth,uint32_t mask,int stencil,int stencil_mask){
    if(buffer || depth!=0.5f || mask!=1 || stencil!=7 || stencil_mask!=255)throw std::runtime_error("hard-float NVN argument mismatch");
    fprintf(stderr,"authored hard-float NVN call passed\n");
}
static float sampler_bias(const void*){return 1.25f;}
static uint32_t texture_flags(const void*){throw std::runtime_error("invalid texture reached native host");}
static void vertex_defaults(void* p){memset(p,0,16);static_cast<uint32_t*>(p)[0]=0x25;}
static uint32_t vertex_format(const void* p){return static_cast<const uint32_t*>(p)[0];}
static void window_defaults(void* p){*static_cast<int*>(p)=1;}
struct ShaderDataExtFixture {uint64_t data;const void* control;uint64_t ext;};
static uint8_t shader_program_init(void* p,const void*){if(!p)throw std::runtime_error("missing program");return 1;}
static uint8_t shader_program_ext(void* p,int n,const ShaderDataExtFixture* stages){
    if(!p || n!=2 || stages[0].data!=0x1122334455667788ull || !stages[0].control ||
       *static_cast<const uint8_t*>(stages[0].control)!=0x42 || stages[0].ext!=0xf1234567u ||
       stages[1].data!=0x8877665544332211ull || stages[1].control || stages[1].ext!=0x1234u)
        throw std::runtime_error("extended shader ABI mismatch");
    return 1;
}
static void debug_pad_state(void* p){memset(p,0,0x20);static_cast<uint8_t*>(p)[0x1f]=0x42;}
static uint32_t hid_support(void* out,const int8_t* arg){
    if(!arg || arg[0]!=2 || arg[1]!=4)throw std::runtime_error("controller support argument ABI mismatch");
    if(out){uint32_t result[2]={2,1};memcpy(out,result,8);}
    fprintf(stderr,"authored controller support invoked\n");return 0x42;
}
static uint32_t hid_support_no_result(const int8_t* arg){return hid_support(nullptr,arg);}
static uint32_t hid_get_styles(){return 0x1f;}
static void hid_bind_style(const uint32_t* id,void* event,int clear){if(*id!=7 || clear!=1)throw std::runtime_error("style event ABI mismatch");static_cast<uint8_t*>(event)[0x3f]=0x42;}
static void hid_single_state(void* p,const uint32_t* id){if(*id!=7)throw std::runtime_error("controller state ABI mismatch");static_cast<uint8_t*>(p)[0x27]=0x42;}
static void hid_motion_state(void* p,const uint32_t* id){if(*id!=7)throw std::runtime_error("motion state ABI mismatch");static_cast<uint8_t*>(p)[0x5f]=0x42;}
static void hid_swap(const uint32_t* a,const uint32_t* b){if(*a!=7 || *b!=8)throw std::runtime_error("controller swap ABI mismatch");}
static void keyboard_state(void* p){memset(p,0,0x30);static_cast<uint8_t*>(p)[0x2f]=0x42;}
static int mouse_states(void* p,int n){if(n!=2)throw std::runtime_error("mouse count ABI mismatch");memset(p,0,0x28*n);static_cast<uint8_t*>(p)[0x28*n-1]=0x42;return n;}
static void window_active_set(void* p,int count){if(!p || (count!=2 && count!=3))throw std::runtime_error("window active texture ABI mismatch");*static_cast<int*>(p)=count;}
static int window_active_get(const void* p){return *static_cast<const int*>(p);}
static uint8_t window_initialize(void* p,const void* builder){if(!p || !builder)throw std::runtime_error("window initialize ABI mismatch");*static_cast<int*>(p)=*static_cast<const int*>(builder);return 1;}
static uint8_t* authored_map_backing;
static unsigned authored_map_calls;
static uintptr_t authored_guard_page;
static size_t authored_page_size;
static volatile sig_atomic_t authored_guard_faults;
static void authored_guard_handler(int sig,siginfo_t* info,void*){
    uintptr_t at=reinterpret_cast<uintptr_t>(info->si_addr);
    if(at<authored_guard_page || at-authored_guard_page>=authored_page_size)_exit(128+sig);
    if(mprotect(reinterpret_cast<void*>(authored_guard_page),authored_page_size,PROT_READ|PROT_WRITE))_exit(99);
    authored_guard_faults=authored_guard_faults+1;
}
static void map_device_integer(const void* device,int parameter,void* out){
    if(device || parameter)throw std::runtime_error("authored map query ABI mismatch");
    authored_map_backing=static_cast<uint8_t*>(out);*static_cast<uint32_t*>(out)=0x55;
}
static uint8_t map_buffer_initialize(void* buffer,const void* builder){
    if(!buffer || builder)throw std::runtime_error("authored buffer initialization ABI mismatch");
    *static_cast<uint64_t*>(buffer)=0x425546;return 1;
}
static uintptr_t authored_pool_address;
static uint8_t map_pool_initialize(void* pool,const void* builder){
    auto result=map_buffer_initialize(pool,builder);
    authored_pool_address=reinterpret_cast<uintptr_t>(pool);
    return result;
}
static void* buffer_get_pool(const void* buffer){
    if(!buffer || *static_cast<const uint64_t*>(buffer)!=0x425546)throw std::runtime_error("authored buffer pool query ABI mismatch");
    return reinterpret_cast<void*>(authored_pool_address);
}
static void* map_buffer(const void* buffer){
    if(!buffer || *static_cast<const uint64_t*>(buffer)!=0x425546)throw std::runtime_error("authored buffer map ABI mismatch");
    ++authored_map_calls;
    const char* mode=getenv("ARM32_TEST_BUFFER_MAP");
    if(mode && !strcmp(mode,"second_null") && authored_map_calls>1)return nullptr;
    if(mode && !strcmp(mode,"alternating"))return authored_map_backing+(authored_map_calls%2?4:8);
    if(mode && !strcmp(mode,"null"))return nullptr;
    if(mode && !strcmp(mode,"foreign")){static uint8_t foreign[4];return foreign;}
    if(mode && !strcmp(mode,"guarded")){
        authored_guard_page=reinterpret_cast<uintptr_t>(authored_map_backing)&~(authored_page_size-1);
        if(mprotect(reinterpret_cast<void*>(authored_guard_page),authored_page_size,PROT_READ))throw std::runtime_error("authored guard protection failed");
    }
    return authored_map_backing+4;
}
static void map_buffer_finalize(void* buffer){
    if(!buffer || *static_cast<const uint64_t*>(buffer)!=0x425546)throw std::runtime_error("authored map finalize ABI mismatch");
    *static_cast<uint64_t*>(buffer)=0;
}
static void copy_b2t(void* cb,uint64_t gpu,const void* tex,const void* view,const int* region,int flags){
    if(!cb || gpu!=0x1122334455667788ull || !tex || *static_cast<const uint32_t*>(tex)!=0x42 || view || !region || region[0]!=3 || region[3]!=1280 || region[4]!=720 || region[5]!=1 || flags!=7)
        throw std::runtime_error("ARM32 texture upload ABI mismatch");
    fprintf(stderr,"authored texture upload invoked\n");
}
static void copy_t2b(void* cb,const void* tex,const uint32_t* view,const int* region,uint64_t gpu,int flags){
    if(!cb || !tex || *static_cast<const uint32_t*>(tex)!=0x42 || !view || view[0]!=0x12345678 || !region || region[0]!=3 || region[3]!=1280 || region[4]!=720 || region[5]!=1 || gpu!=0x1122334455667788ull || flags!=9)
        throw std::runtime_error("ARM32 texture readback ABI mismatch");
    fprintf(stderr,"authored texture readback invoked\n");
}
static uint64_t buffer_address(const void* buffer){
    if(!buffer || *static_cast<const uint64_t*>(buffer)!=0x425546)throw std::runtime_error("authored buffer address ABI mismatch");
    return 0x123456789abcdef0ull;
}
static unsigned record_checks,record_calls;
static const void* authored_checked_record_buffer;
static void (*authored_record_cb)(void*,int,size_t,void*);
static void* authored_record_data;
static int record_inline(const void* cb){
    if(!cb)throw std::runtime_error("record guard got no command buffer");
    authored_checked_record_buffer=cb;
    return ++record_checks==1;
}
static void record_callback_set(void*,void (*cb)(void*,int,size_t,void*)){authored_record_cb=cb;}
static void record_callback_data(void*,void* data){authored_record_data=data;}
static void record_begin(void* cb){
    if(!cb)throw std::runtime_error("record begin missing command buffer");
    *static_cast<uint32_t*>(cb)=0x42454749;
}
static void record_control(void* cb,void* p,size_t size){
    if(!cb || *static_cast<uint32_t*>(cb)!=0x42454749 || !p || size!=16)
        throw std::runtime_error("record control ABI mismatch");
    static_cast<uint32_t*>(p)[3]=0x1234;
}
static void record_finalize(void* cb){
    if(!cb || *static_cast<uint32_t*>(cb)!=0x42454749)throw std::runtime_error("record finalize ABI mismatch");
    fprintf(stderr,"authored record finalized\n");
}
static void record_texture(void* cb,int stage,int slot,uint64_t handle){
    if(!cb || cb!=authored_checked_record_buffer || stage!=1 || slot!=3 || handle!=0x123456789abcdef0ull)
        throw std::runtime_error("authored record ABI mismatch");
    unsigned n=++record_calls;
    if(n==2){
        if(!authored_record_cb || !authored_record_data)throw std::runtime_error("record callback not installed");
        authored_record_cb(cb,1,64,authored_record_data);
    }
    fprintf(stderr,"authored record %u complete\n",n);
}
static void* nvn_bootstrap(const char* name){
    if(!strcmp(name,"nvnCommandBufferBindTexture"))return reinterpret_cast<void*>(record_texture);
    if(!strcmp(name,"nvnCommandBufferSetMemoryCallback"))return reinterpret_cast<void*>(record_callback_set);
    if(!strcmp(name,"nvnCommandBufferSetMemoryCallbackData"))return reinterpret_cast<void*>(record_callback_data);
    if(!strcmp(name,"nvnCommandBufferInitialize"))return reinterpret_cast<void*>(shader_program_init);
    if(!strcmp(name,"nvnCommandBufferBeginRecording"))return reinterpret_cast<void*>(record_begin);
    if(!strcmp(name,"nvnCommandBufferAddControlMemory"))return reinterpret_cast<void*>(record_control);
    if(!strcmp(name,"nvnCommandBufferFinalize"))return reinterpret_cast<void*>(record_finalize);
    if(!strcmp(name,"nvnCommandBufferCopyBufferToTexture"))return reinterpret_cast<void*>(copy_b2t);
    if(!strcmp(name,"nvnCommandBufferCopyTextureToBuffer"))return reinterpret_cast<void*>(copy_t2b);
    if(!strcmp(name,"nvnProgramInitialize"))return reinterpret_cast<void*>(shader_program_init);
    if(!strcmp(name,"nvnProgramSetShadersExt"))return reinterpret_cast<void*>(shader_program_ext);
    if(!strcmp(name,"nvnWindowBuilderSetDefaults"))return reinterpret_cast<void*>(window_defaults);
    if(!strcmp(name,"nvnWindowBuilderSetNumActiveTextures") || !strcmp(name,"nvnWindowSetNumActiveTextures"))return reinterpret_cast<void*>(window_active_set);
    if(!strcmp(name,"nvnWindowBuilderGetNumActiveTextures") || !strcmp(name,"nvnWindowGetNumActiveTextures"))return reinterpret_cast<void*>(window_active_get);
    if(!strcmp(name,"nvnWindowInitialize"))return reinterpret_cast<void*>(window_initialize);
    if(!strcmp(name,"nvnTextureViewSetDefaults"))return reinterpret_cast<void*>(view_defaults);
    if(!strcmp(name,"nvnCommandBufferClearDepthStencil"))return reinterpret_cast<void*>(clear_depth);
    if(!strcmp(name,"nvnSamplerBuilderGetLodBias"))return reinterpret_cast<void*>(sampler_bias);
    if(!strcmp(name,"nvnTextureGetFlags"))return reinterpret_cast<void*>(texture_flags);
    if(!strcmp(name,"nvnVertexAttribStateSetDefaults"))return reinterpret_cast<void*>(vertex_defaults);
    if(!strcmp(name,"nvnVertexAttribStateGetStreamIndex"))return reinterpret_cast<void*>(vertex_format);
    if(!strcmp(name,"nvnDeviceGetInteger"))return reinterpret_cast<void*>(map_device_integer);
    if(!strcmp(name,"nvnBufferInitialize"))return reinterpret_cast<void*>(map_buffer_initialize);
    if(!strcmp(name,"nvnBufferGetMemoryPool"))return reinterpret_cast<void*>(buffer_get_pool);
    if(!strcmp(name,"nvnBufferGetAddress"))return reinterpret_cast<void*>(buffer_address);
    if(!strcmp(name,"nvnBufferMap"))return reinterpret_cast<void*>(map_buffer);
    if(!strcmp(name,"nvnBufferFinalize"))return reinterpret_cast<void*>(map_buffer_finalize);
    if(!strcmp(name,"nvnMemoryPoolInitialize"))return reinterpret_cast<void*>(map_pool_initialize);
    if(!strcmp(name,"nvnMemoryPoolMap"))return reinterpret_cast<void*>(map_buffer);
    if(!strcmp(name,"nvnMemoryPoolFinalize"))return reinterpret_cast<void*>(map_buffer_finalize);
    return nullptr;
}
static void (*worker_entry)(uint64_t,uint64_t,uint64_t);
static uint64_t entry_pc,entry_arg,entry_stack;
static std::thread worker;
static void set_worker(void (*fn)(uint64_t,uint64_t,uint64_t)){worker_entry=fn;}
static uint32_t init_thread(){native_service_identity=true;return 0x1001;}
static int thread_service(int svc,uint64_t* r){
    if(!native_service_identity)throw std::runtime_error("kernel service moved off its original native thread");
    switch(svc){
    case 0x0d:r[0]=0;return 1;
    case 0x10:r[0]=1;return 1;
    case 0x08:entry_pc=r[1];entry_arg=r[2];entry_stack=r[3];r[0]=0;r[1]=0x1002;return 1;
    case 0x09:worker=std::thread([]{native_service_identity=true;worker_entry(entry_pc,entry_arg,entry_stack);});r[0]=0;return 1;
    case 0x18:worker.join();r[0]=0;r[1]=0;return 1;
    case 0x34:{
        uint64_t timeout=getenv("ARM32_TEST_INFINITE_WAIT")?UINT64_MAX:0x1234567887654321ull;
        if(r[1]!=2 || r[2]!=7 || r[3]!=timeout || *reinterpret_cast<uint32_t*>(r[0])!=7)
            throw std::runtime_error("address-arbiter wait ABI mismatch");
        fprintf(stderr,"authored address-arbiter wait passed\n");r[0]=0xea01;return 1;
    }
    case 0x35:
        if(r[1]!=1 || r[2]!=7 || uint32_t(r[3])!=UINT32_MAX || *reinterpret_cast<uint32_t*>(r[0])!=7)
            throw std::runtime_error("address-arbiter signal ABI mismatch");
        *reinterpret_cast<uint32_t*>(r[0])=8;
        fprintf(stderr,"authored address-arbiter signal passed\n");r[0]=0;return 1;
    default:throw std::runtime_error("unexpected authored thread SVC");
    }
}
static int opus_decode(void*,size_t* consumed,int* samples,int16_t* out,size_t out_size,const void* in,size_t in_size){
    if(!consumed || !samples || !out || out_size!=8 || !in || in_size!=17)
        throw std::runtime_error("authored Opus decode ABI mismatch");
    *consumed=17;*samples=4;out[0]=23;
    return 0;
}
static void* resolve(const char* name){
    if(!strcmp(name,"_ZN2nn5codec33DecodeOpusInterleavedWithHardwareEPNS0_23HardwareOpusDecoderTypeEPmPiPsmPKvm"))
        return reinterpret_cast<void*>(opus_decode);
    if(!strcmp(name,"_ZN2nn2sf4hipc31InitializeHipcServiceResolutionEv"))return reinterpret_cast<void*>(result_service);
    if(!strcmp(name,"_ZN2nn2oe10InitializeEv"))return reinterpret_cast<void*>(void_service);
    if(!strcmp(name,"_ZN2nn2oe25TryPopNotificationMessageEPj"))return reinterpret_cast<void*>(notification_service);
    if(!strcmp(name,"_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi"))return reinterpret_cast<void*>(vibration_batch);
    if(!strcmp(name,"_ZN2nn3hid16GetDebugPadStateEPNS0_13DebugPadStateE"))return reinterpret_cast<void*>(debug_pad_state);
    if(!strcmp(name,"_ZN2nn3hid24GetSupportedNpadStyleSetEv") || !strcmp(name,"_ZN2nn3hid18GetNpadJoyHoldTypeEv"))return reinterpret_cast<void*>(hid_get_styles);
    if(!strcmp(name,"_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE"))return reinterpret_cast<void*>(hid_support);
    if(!strcmp(name,"_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE"))return reinterpret_cast<void*>(hid_support_no_result);
    if(!strcmp(name,"_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE"))return reinterpret_cast<void*>(hid_bind_style);
    if(!strcmp(name,"_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj"))return reinterpret_cast<void*>(hid_single_state);
    if(!strcmp(name,"_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE"))return reinterpret_cast<void*>(hid_motion_state);
    if(!strcmp(name,"_ZN2nn3hid18SwapNpadAssignmentERKjS2_"))return reinterpret_cast<void*>(hid_swap);
    if(!strcmp(name,"_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE"))return reinterpret_cast<void*>(keyboard_state);
    if(!strcmp(name,"_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi"))return reinterpret_cast<void*>(mouse_states);
    if(!strcmp(name,"_ZN2nn2fs22QueryMountRomCacheSizeEPm"))return reinterpret_cast<void*>(size_service);
    if(!strcmp(name,"_ZN2nn6applet23GetAppletResourceUserIdEv"))return reinterpret_cast<void*>(wide_service);
    if(!strcmp(name,"_ZN2nn2oe38SetUserInactivityDetectionTimeExtendedEb"))return reinterpret_cast<void*>(oe_inactivity);
    if(!strcmp(name,"_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE"))return reinterpret_cast<void*>(cpu_boost);
    if(!strcmp(name,"_ZN2nn2oe27SetPerformanceConfigurationENS0_15PerformanceModeEi"))return reinterpret_cast<void*>(scalar_service);
    if(!strcmp(name,"_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE"))return reinterpret_cast<void*>(fs_priority);
    if(!strcmp(name,"_ZN2nn2fs6detail18IsEnabledAccessLogEj"))return reinterpret_cast<void*>(fs_access_log);
    if(!strcmp(name,"_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci"))return reinterpret_cast<void*>(directory_open);
    if(!strcmp(name,"_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE"))return reinterpret_cast<void*>(directory_count);
    if(!strcmp(name,"_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl"))return reinterpret_cast<void*>(directory_read);
    if(!strcmp(name,"_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE"))return reinterpret_cast<void*>(directory_close);
    if(!strcmp(name,"_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE") || !strcmp(name,"_ZN2nn2fs18IsSaveDataExistingERKNS_7account3UidE"))return reinterpret_cast<void*>(fs_uid);
    if(!strcmp(name,"_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE"))return reinterpret_cast<void*>(account_try);
    if(!strcmp(name,"_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE"))return reinterpret_cast<void*>(account_last);
    if(!strcmp(name,"_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE"))return reinterpret_cast<void*>(account_get_uid);
    if(!strcmp(name,"_ZN2nn7account9CloseUserERKNS0_10UserHandleE"))return reinterpret_cast<void*>(account_close);
    if(!strcmp(name,"_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE"))return reinterpret_cast<void*>(fs_app_uid);
    if(!strcmp(name,"_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE"))return reinterpret_cast<void*>(fs_mount_app_uid);
    if(!strcmp(name,"_ZN2nn2oe24SetExpectedVolumeBalanceEff"))return reinterpret_cast<void*>(float_service);
    if(!strcmp(name,"_ZN2nn5prepo10PlayReport4SaveERKNS_7account3UidE"))return reinterpret_cast<void*>(report_save);
    if(!strcmp(name,"_ZN2nn3mii8Database3GetEPiPNS0_15CharInfoElementEii"))return reinterpret_cast<void*>(mii_get);
    if(!strcmp(name,"_ZN2nn2fs29QueryMountSystemDataCacheSizeEPmNS_3ncm12SystemDataIdE"))return reinterpret_cast<void*>(system_data_size);
    if(!strcmp(name,"_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdEPvm"))return reinterpret_cast<void*>(system_data_mount);
    if(!strcmp(name,"_ZN2nn2oe18GetDesiredLanguageEv"))return reinterpret_cast<void*>(language_service);
    if(!strcmp(name,"_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE"))return reinterpret_cast<void*>(language_make);
    if(!strcmp(name,"_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_"))return reinterpret_cast<void*>(time_snapshot);
    if(!strcmp(name,"_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_"))return reinterpret_cast<void*>(time_snapshot_diff);
    if(!strcmp(name,"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE"))return reinterpret_cast<void*>(time_posix);
    if(!strcmp(name,"_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi"))return reinterpret_cast<void*>(movie_ctor);
    if(!strcmp(name,"_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE"))return reinterpret_cast<void*>(movie_events);
    if(!strcmp(name,"_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE"))return reinterpret_cast<void*>(movie_get_input);
    if(!strcmp(name,"_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj"))return reinterpret_cast<void*>(movie_send);
    if(!strcmp(name,"_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_"))return reinterpret_cast<void*>(movie_acquire);
    if(!strcmp(name,"_ZN5movie7DecoderD1Ev"))return reinterpret_cast<void*>(movie_destroy);
    if(!strcmp(name,"_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE"))return reinterpret_cast<void*>(audio_out_open);
    if(!strcmp(name,"_ZN2nn5audio15GetAudioOutNameEPKNS0_8AudioOutE"))return reinterpret_cast<void*>(audio_out_name);
    if(!strcmp(name,"_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE"))return reinterpret_cast<void*>(audio_out_start);
    if(!strcmp(name,"_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE"))return reinterpret_cast<void*>(audio_out_stop);
    if(!strcmp(name,"_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE"))return reinterpret_cast<void*>(audio_out_append);
    if(!strcmp(name,"_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE"))return reinterpret_cast<void*>(audio_out_release);
    if(!strcmp(name,"_ZN2nn5audio28GetAudioOutPlayedSampleCountEPKNS0_8AudioOutE"))return reinterpret_cast<void*>(audio_out_played);
    if(!strcmp(name,"_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE"))return reinterpret_cast<void*>(audio_out_close);
    if(!strcmp(name,"_ZN2nn5audio39AcquireAudioDeviceNotificationForOutputEPNS_2os11SystemEventE") || !strcmp(name,"_ZN2nn5audio36AcquireAudioOutputDeviceNotificationEPNS_2os11SystemEventE"))return reinterpret_cast<void*>(audio_device_event);
    if(!strcmp(name,"_ZN2nn5audio19ListAudioDeviceNameEPNS0_15AudioDeviceNameEi") || !strcmp(name,"_ZN2nn5audio25ListAudioOutputDeviceNameEPNS0_15AudioDeviceNameEi"))return reinterpret_cast<void*>(audio_device_names);
    if(!strcmp(name,"_ZN2nn5audio24GetActiveAudioDeviceNameEPNS0_15AudioDeviceNameE") || !strcmp(name,"_ZN2nn5audio30GetActiveAudioOutputDeviceNameEPNS0_15AudioDeviceNameE"))return reinterpret_cast<void*>(audio_device_name);
    if(!strcmp(name,"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE"))return reinterpret_cast<void*>(time_calendar);
    if(!strcmp(name,"_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE"))return reinterpret_cast<void*>(time_calendar_utc);
    if(!strcmp(name,"_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE"))return reinterpret_cast<void*>(language_compare);
    if(!strcmp(name,"_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE"))return reinterpret_cast<void*>(language_compare_reverse);
    if(!strcmp(name,"_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci"))return reinterpret_cast<void*>(file_open);
    if(!strcmp(name,"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm"))return reinterpret_cast<void*>(file_read);
    if(!strcmp(name,"_ZN2nn2fs10CreateFileEPKcl"))return reinterpret_cast<void*>(file_create);
    if(!strcmp(name,"_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE"))return reinterpret_cast<void*>(file_write);
    if(!strcmp(name,"_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl"))return reinterpret_cast<void*>(file_resize);
    if(!strcmp(name,"_ZN2nn2fs6CommitEPKc"))return reinterpret_cast<void*>(fs_commit);
    if(!strcmp(name,"_ZN2nn2fs9FlushFileENS0_10FileHandleE"))return reinterpret_cast<void*>(file_flush);
    if(!strcmp(name,"nvnBootstrapLoader"))return reinterpret_cast<void*>(nvn_bootstrap);
    if(!strcmp(name,"_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE"))return reinterpret_cast<void*>(result_service);
    if(!strcmp(name,"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm"))return reinterpret_cast<void*>(result_service);
    return nullptr;
}
static void glslc_save(const char*,const uint8_t* output,uint32_t size){
    if(size!=0x48 || memcmp(output,"\x91\x68\x86\x19",4))
        throw std::runtime_error("authored GLSLC output ABI mismatch");
    fprintf(stderr,"authored GLSLC output captured\n");
}
int main(int argc,char** argv){if(argc!=2)return 2;native_service_identity=true;dm_arm32_host host={clock_ns,log,progress,run,finish,resolve};
    if(getenv("ARM32_TEST_MOVIE"))host.movie_backend=movie_backend;
    host.glslc_save=glslc_save;
    if(getenv("ARM32_TEST_INLINE_RECORD"))host.nvn_record_inline=record_inline;
    if(getenv("ARM32_TEST_THREADS")){host.init_thread=init_thread;host.thread_svc=thread_service;host.thread_backend=set_worker;}
    const char* mode=getenv("ARM32_TEST_BUFFER_MAP");
    if(mode && !strcmp(mode,"guarded")){
        authored_page_size=getpagesize();
        struct sigaction action{};action.sa_sigaction=authored_guard_handler;action.sa_flags=SA_SIGINFO;
        sigemptyset(&action.sa_mask);
        if(sigaction(SIGBUS,&action,nullptr) || sigaction(SIGSEGV,&action,nullptr))return 98;
    }
    int result=dm_arm32_run(argv[1],&host,0);
    if(getenv("ARM32_TEST_REPORT_MAP_CALLS"))fprintf(stderr,"authored native map calls=%u\n",authored_map_calls);
    if(mode && !strcmp(mode,"guarded"))fprintf(stderr,"authored native write guard handled %d fault(s)\n",int(authored_guard_faults));
    if(getenv("ARM32_TEST_REPORT_MAP_WORD") && authored_map_backing)
        fprintf(stderr,"authored mapped word after execution %#x\n",*reinterpret_cast<uint32_t*>(authored_map_backing));
    return result;}
