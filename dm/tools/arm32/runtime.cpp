// ARM32 module loader and offline-cache consumer. Unsupported Horizon services
// stop with their actual SVC number and guest PC; they are never successful stubs.
#include "runtime.h"
#include "guest_memory_lock.h"
#include "object_mutex.h"
#include "core_turn_queue.h"
#include "core_executor.h"
#include "audio_command_layout.h"
#include "../../host/movie_foreign.h"
#include "../../gfx/nvn/nvn_protos.h"
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_vi.h>
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/exclusive_monitor.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <CommonCrypto/CommonDigest.h>
#include <fstream>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <deque>
#include <memory>
#include <set>
#include <sstream>
#include <span>
#include <string_view>
#include <stdexcept>
#include <sys/mman.h>
#include <libkern/OSCacheControl.h>
#include <vector>
#include <unordered_map>
namespace {
using u32=uint32_t; using u64=uint64_t;
constexpr u32 HeapBase=0x30000000,HeapCapacity=0xc0000000,ThreadLocalBase=0xf0000000,StackBase=0xf8000000;
constexpr u32 NvnCallBase=0xf2000000;
constexpr u32 WebEventBase=NvnCallBase+65536;
constexpr u32 ObjectTokenBase=0xf1000000;
constexpr u32 ObjectTokenSpan=NvnCallBase-ObjectTokenBase;
constexpr u32 ReturnPC=0xffe00000, CallbackA=ReturnPC+16, CallbackB=ReturnPC+32, CallbackC=ReturnPC+80;
// Frequent graphics calls leave the core after only a few guest instructions.
// A 100k-instruction rival slice between every such call starved the frame
// thread for seconds. Short, FIFO turns bound that latency without guest sleeps.
constexpr u64 CpuQuantum=1000;
u64 number(std::istream& f){unsigned char b[8];if(!f.read((char*)b,8))throw std::runtime_error("truncated cached object");u64 v=0;for(unsigned i=0;i<8;i++)v|=u64(b[i])<<(i*8);return v;}
std::vector<char> file(const std::string& path){std::ifstream f(path,std::ios::binary);if(!f)throw std::runtime_error("cannot read "+path);return {std::istreambuf_iterator<char>(f),{}};}
std::string sha256(const std::string& path){
    std::ifstream f(path,std::ios::binary);if(!f)throw std::runtime_error("cannot hash "+path);
    CC_SHA256_CTX state;CC_SHA256_Init(&state);std::array<char,65536> buffer;
    while(f){f.read(buffer.data(),buffer.size());if(f.gcount())CC_SHA256_Update(&state,buffer.data(),f.gcount());}
    if(!f.eof())throw std::runtime_error("cache hash read failed");
    unsigned char bytes[32];CC_SHA256_Final(bytes,&state);std::ostringstream out;
    for(auto b:bytes)out<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(b);return out.str();
}
struct Region {
    u32 base; size_t size; unsigned permission; std::string name; uint8_t* data;bool owns;
    Region(u32 b,size_t s,unsigned p,std::string n,uint8_t* backing=nullptr,bool round_size=true):base(b),size(round_size?(s+4095)&~size_t(4095):s),permission(p),name(std::move(n)),owns(!backing) {
        if(backing){data=backing;return;}
        data=(uint8_t*)mmap(nullptr,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
        if(data==MAP_FAILED)throw std::runtime_error("guest memory allocation failed");
    }
    ~Region(){if(owns)munmap(data,size);}
};
struct Module {
    std::string name,image_hash,object_hash;u32 base,text,data_start;size_t image_size,bss;u64 expected_blocks=0;
    std::map<u32,u32> dynamic;
    struct Symbol {std::string name;u32 value,size;unsigned char info,other;uint16_t section;};
    std::vector<Symbol> symbols; Region* memory;
};
enum class ServiceAdapter{NoArgs,OutSize32,MountRom,SystemDataSize,SystemDataMount,Int1,Int2,Float2,Self,SelfInt,SelfUid,MiiGet,MiiDefault,MiiRandom,MiiIndex,U64Result0,Struct8Result0,Struct8Result1,BufferSize2,LaunchParameter,OeExecuteProgram,OutMemoryInfo,ViVsync,ViDisplay,ViLayer,ViWindow,ViScaling,ViCrop,ViReleaseDisplay,ViReleaseLayer,NvnBootstrap,FileOpen,FileSize,FileRead,FileReadExact,FileWrite,FileSetSize,FileFlush,FileCreate,FileClose,DirectoryOpen,DirectoryRead,DirectoryCount,DirectoryClose,EntryType,IdArray,Ref32,Out32,UserOpen,UserTryOpen,UserOpenUid,UserPop,UserClose,UserId,Nickname,String1,StringUid,HidStates,TouchState,TouchStates16,MotionStates,HidHandles,VibrationInfo,VibrationValue,VibrationBatch,AudioWorkSize,AudioOpen,AudioInit,AudioConfig,AudioDeviceVolume,AudioClose,AudioExecute,DebugPadState,KeyboardState,MouseStates,LanguageCompare,LanguageCompareReverse,HidBindStyle,HidControllerSupport,HidStateSingle,MotionStateSingle,Ref32Pair,TimePosixOut,TimeCalendar,TimeCalendarUtc,TimeSnapshot,TimeUserDiff,AudioDeviceEvent,AudioDeviceNames,AudioDeviceName,UidRef,UidOut,AppUid,MountAppUid,AudioOutOpen,AudioOutList,AudioOutOp,AudioOutAppend,AudioOutRelease,MovieDecoder,GlslcCompile,OpusWorkSize,OpusInit,OpusDecode,OpusObject,VkCreateInstance,VkEnumeratePhysicalDevices,VkPhysicalProperties,VkPhysicalMemory,VkQueueFamilyProperties,VkPhysicalFeatures,VkCreateDevice,VkGetDeviceQueue,VkDescriptorPoolCreate,VkCommandPoolCreate,VkCommandBuffersAllocate,VkFenceCreate,VkFenceDestroy,VkFenceReset,VkFenceWait,VkFenceStatus,VkRenderPassCreate,VkRenderPassDestroy,VkShaderModuleCreate,VkShaderModuleDestroy,VkSurfaceCreate,VkSurfaceSupport,VkSurfaceFormats,VkSurfaceCapabilities,VkSurfacePresentModes,VkSemaphoreCreate,VkSemaphoreDestroy,VkSwapchainCreate,VkSwapchainImages,VkSwapchainAcquire,VkSwapchainPresent,VkSwapchainDestroy,VkSamplerCreate,VkSamplerDestroy,VkDescriptorLayoutCreate,VkDescriptorLayoutDestroy,VkImageViewCreate,VkImageViewDestroy,VkFramebufferCreate,VkFramebufferDestroy,VkBufferCreate,VkBufferDestroy,VkBufferRequirements,VkMemoryAllocate,VkBufferBind,VkMemoryMap,VkMemoryUnmap,VkMemoryFree,VkPipelineLayoutCreate,VkPipelineLayoutDestroy,VkGraphicsPipelinesCreate,VkPipelineDestroy,VkDescriptorSetsAllocate,VkDescriptorSetsUpdate,VkQueryPoolCreate,VkQueryPoolResults,VkQueryPoolDestroy,VkImageCreate,VkImageDestroy,VkImageRequirements,VkImageRequirements2,VkBufferRequirements2,VkImageBind,VkImageBind2,VkBufferBind2,VkCommandBufferReset,VkCommandBufferBegin,VkCommandBufferEnd,VkCmdBindPipeline,VkCmdBindDescriptorSets,VkCmdBindVertexBuffers,VkCmdBindIndexBuffer,VkCmdDraw,VkCmdDrawIndexed,VkCmdDispatch,VkCmdSetViewport,VkCmdSetScissor,VkCmdWriteTimestamp,VkCmdResetQueryPool,VkCmdBeginQuery,VkCmdEndQuery,VkCmdCopyQueryPoolResults,VkCmdPushConstants,VkCmdPipelineBarrier,VkCmdCopyBuffer,VkCmdCopyBufferToImage,VkCmdCopyImageToBuffer,VkCmdCopyImage,VkCmdBlitImage,VkCmdBeginRenderPass,VkCmdNextSubpass,VkCmdEndRenderPass,VkImageSubresourceLayout,VkMappedRangesSync,VkQueueSubmit,VkQueueWaitIdle,VkDeviceWaitIdle,VkPipelineCacheCreate,VkPipelineCacheDestroy,VkPipelineCacheData,VkPipelineCacheMerge,MemoryCopy,MemoryMove,MemorySet,AeabiSet,MemoryClear,WebInitialize,WebStart,WebSend,WebReceive,WebWait};
struct ServiceBinding {const char* name;bool returns_result;ServiceAdapter adapter=ServiceAdapter::NoArgs;const char* native_name=nullptr;};
// Explicit ABI recipes call the same authored service implementations as the
// native loader. Guest pointers and 32-bit output sizes are validated/adapted.
constexpr ServiceBinding ServiceBindings[] = {
    {"glslcCompile",false,ServiceAdapter::GlslcCompile},
    {"vkCreateInstance",true,ServiceAdapter::VkCreateInstance},
    {"vkEnumeratePhysicalDevices",true,ServiceAdapter::VkEnumeratePhysicalDevices},
    {"vkGetPhysicalDeviceProperties",false,ServiceAdapter::VkPhysicalProperties},
    {"vkGetPhysicalDeviceMemoryProperties",false,ServiceAdapter::VkPhysicalMemory},
    {"vkGetPhysicalDeviceQueueFamilyProperties",false,ServiceAdapter::VkQueueFamilyProperties},
    {"vkGetPhysicalDeviceFeatures",false,ServiceAdapter::VkPhysicalFeatures},
    {"vkCreateDevice",true,ServiceAdapter::VkCreateDevice},
    {"vkGetDeviceQueue",false,ServiceAdapter::VkGetDeviceQueue},
    {"vkCreateDescriptorPool",true,ServiceAdapter::VkDescriptorPoolCreate},
    {"vkCreateCommandPool",true,ServiceAdapter::VkCommandPoolCreate},
    {"vkAllocateCommandBuffers",true,ServiceAdapter::VkCommandBuffersAllocate},
    {"vkCreateFence",true,ServiceAdapter::VkFenceCreate},
    {"vkDestroyFence",false,ServiceAdapter::VkFenceDestroy},
    {"vkResetFences",true,ServiceAdapter::VkFenceReset},
    {"vkGetFenceStatus",true,ServiceAdapter::VkFenceStatus},
    {"vkWaitForFences",true,ServiceAdapter::VkFenceWait},
    {"vkCreateRenderPass",true,ServiceAdapter::VkRenderPassCreate},
    {"vkDestroyRenderPass",false,ServiceAdapter::VkRenderPassDestroy},
    {"vkCreateShaderModule",true,ServiceAdapter::VkShaderModuleCreate},
    {"vkDestroyShaderModule",false,ServiceAdapter::VkShaderModuleDestroy},
    {"vkCreateViSurfaceNN",true,ServiceAdapter::VkSurfaceCreate},
    {"vkGetPhysicalDeviceSurfaceSupportKHR",true,ServiceAdapter::VkSurfaceSupport},
    {"vkGetPhysicalDeviceSurfaceFormatsKHR",true,ServiceAdapter::VkSurfaceFormats},
    {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR",true,ServiceAdapter::VkSurfaceCapabilities},
    {"vkGetPhysicalDeviceSurfacePresentModesKHR",true,ServiceAdapter::VkSurfacePresentModes},
    {"vkCreateSemaphore",true,ServiceAdapter::VkSemaphoreCreate},
    {"vkDestroySemaphore",false,ServiceAdapter::VkSemaphoreDestroy},
    {"vkCreateSwapchainKHR",true,ServiceAdapter::VkSwapchainCreate},
    {"vkGetSwapchainImagesKHR",true,ServiceAdapter::VkSwapchainImages},
    {"vkAcquireNextImageKHR",true,ServiceAdapter::VkSwapchainAcquire},
    {"vkQueuePresentKHR",true,ServiceAdapter::VkSwapchainPresent},
    {"vkDestroySwapchainKHR",false,ServiceAdapter::VkSwapchainDestroy},
    {"vkCreateSampler",true,ServiceAdapter::VkSamplerCreate},
    {"vkDestroySampler",false,ServiceAdapter::VkSamplerDestroy},
    {"vkCreateDescriptorSetLayout",true,ServiceAdapter::VkDescriptorLayoutCreate},
    {"vkDestroyDescriptorSetLayout",false,ServiceAdapter::VkDescriptorLayoutDestroy},
    {"vkCreateImageView",true,ServiceAdapter::VkImageViewCreate},
    {"vkDestroyImageView",false,ServiceAdapter::VkImageViewDestroy},
    {"vkCreateFramebuffer",true,ServiceAdapter::VkFramebufferCreate},
    {"vkDestroyFramebuffer",false,ServiceAdapter::VkFramebufferDestroy},
    {"vkCreateBuffer",true,ServiceAdapter::VkBufferCreate},
    {"vkDestroyBuffer",false,ServiceAdapter::VkBufferDestroy},
    {"vkGetBufferMemoryRequirements",false,ServiceAdapter::VkBufferRequirements},
    {"vkAllocateMemory",true,ServiceAdapter::VkMemoryAllocate},
    {"vkBindBufferMemory",true,ServiceAdapter::VkBufferBind},
    {"vkMapMemory",true,ServiceAdapter::VkMemoryMap},
    {"vkUnmapMemory",false,ServiceAdapter::VkMemoryUnmap},
    {"vkFreeMemory",false,ServiceAdapter::VkMemoryFree},
    {"vkCreatePipelineLayout",true,ServiceAdapter::VkPipelineLayoutCreate},
    {"vkDestroyPipelineLayout",false,ServiceAdapter::VkPipelineLayoutDestroy},
    {"vkCreateGraphicsPipelines",true,ServiceAdapter::VkGraphicsPipelinesCreate},
    {"vkDestroyPipeline",false,ServiceAdapter::VkPipelineDestroy},
    {"vkAllocateDescriptorSets",true,ServiceAdapter::VkDescriptorSetsAllocate},
    {"vkUpdateDescriptorSets",false,ServiceAdapter::VkDescriptorSetsUpdate},
    {"vkCreateQueryPool",true,ServiceAdapter::VkQueryPoolCreate},
    {"vkGetQueryPoolResults",true,ServiceAdapter::VkQueryPoolResults},
    {"vkDestroyQueryPool",false,ServiceAdapter::VkQueryPoolDestroy},
    {"vkCreateImage",true,ServiceAdapter::VkImageCreate},
    {"vkDestroyImage",false,ServiceAdapter::VkImageDestroy},
    {"vkGetImageMemoryRequirements",false,ServiceAdapter::VkImageRequirements},
    {"vkGetImageMemoryRequirements2",false,ServiceAdapter::VkImageRequirements2},
    {"vkGetBufferMemoryRequirements2",false,ServiceAdapter::VkBufferRequirements2},
    {"vkBindImageMemory",true,ServiceAdapter::VkImageBind},
    {"vkBindImageMemory2",true,ServiceAdapter::VkImageBind2},
    {"vkBindBufferMemory2",true,ServiceAdapter::VkBufferBind2},
    {"vkResetCommandBuffer",true,ServiceAdapter::VkCommandBufferReset},
    {"vkBeginCommandBuffer",true,ServiceAdapter::VkCommandBufferBegin},
    {"vkEndCommandBuffer",true,ServiceAdapter::VkCommandBufferEnd},
    {"vkCmdBindPipeline",false,ServiceAdapter::VkCmdBindPipeline},
    {"vkCmdBindDescriptorSets",false,ServiceAdapter::VkCmdBindDescriptorSets},
    {"vkCmdBindVertexBuffers",false,ServiceAdapter::VkCmdBindVertexBuffers},
    {"vkCmdBindIndexBuffer",false,ServiceAdapter::VkCmdBindIndexBuffer},
    {"vkCmdDraw",false,ServiceAdapter::VkCmdDraw},
    {"vkCmdDrawIndexed",false,ServiceAdapter::VkCmdDrawIndexed},
    {"vkCmdDispatch",false,ServiceAdapter::VkCmdDispatch},
    {"vkCmdSetViewport",false,ServiceAdapter::VkCmdSetViewport},
    {"vkCmdSetScissor",false,ServiceAdapter::VkCmdSetScissor},
    {"vkCmdWriteTimestamp",false,ServiceAdapter::VkCmdWriteTimestamp},
    {"vkCmdResetQueryPool",false,ServiceAdapter::VkCmdResetQueryPool},
    {"vkCmdBeginQuery",false,ServiceAdapter::VkCmdBeginQuery},
    {"vkCmdEndQuery",false,ServiceAdapter::VkCmdEndQuery},
    {"vkCmdCopyQueryPoolResults",false,ServiceAdapter::VkCmdCopyQueryPoolResults},
    {"vkCmdPushConstants",false,ServiceAdapter::VkCmdPushConstants},
    {"vkCmdPipelineBarrier",false,ServiceAdapter::VkCmdPipelineBarrier},
    {"vkCmdCopyBuffer",false,ServiceAdapter::VkCmdCopyBuffer},
    {"vkCmdCopyBufferToImage",false,ServiceAdapter::VkCmdCopyBufferToImage},
    {"vkCmdCopyImageToBuffer",false,ServiceAdapter::VkCmdCopyImageToBuffer},
    {"vkCmdCopyImage",false,ServiceAdapter::VkCmdCopyImage},
    {"vkCmdBlitImage",false,ServiceAdapter::VkCmdBlitImage},
    {"vkCmdBeginRenderPass",false,ServiceAdapter::VkCmdBeginRenderPass},
    {"vkCmdNextSubpass",false,ServiceAdapter::VkCmdNextSubpass},
    {"vkCmdEndRenderPass",false,ServiceAdapter::VkCmdEndRenderPass},
    {"vkGetImageSubresourceLayout",false,ServiceAdapter::VkImageSubresourceLayout},
    {"vkFlushMappedMemoryRanges",true,ServiceAdapter::VkMappedRangesSync},
    {"vkInvalidateMappedMemoryRanges",true,ServiceAdapter::VkMappedRangesSync},
    {"vkQueueSubmit",true,ServiceAdapter::VkQueueSubmit},
    {"vkQueueWaitIdle",true,ServiceAdapter::VkQueueWaitIdle},
    {"vkDeviceWaitIdle",true,ServiceAdapter::VkDeviceWaitIdle},
    {"vkCreatePipelineCache",true,ServiceAdapter::VkPipelineCacheCreate},
    {"vkDestroyPipelineCache",false,ServiceAdapter::VkPipelineCacheDestroy},
    {"vkGetPipelineCacheData",true,ServiceAdapter::VkPipelineCacheData},
    {"vkMergePipelineCaches",true,ServiceAdapter::VkPipelineCacheMerge},
    {"memcpy",false,ServiceAdapter::MemoryCopy},{"memmove",false,ServiceAdapter::MemoryMove},
    {"memset",false,ServiceAdapter::MemorySet},
    {"__aeabi_memcpy",false,ServiceAdapter::MemoryCopy},
    {"__aeabi_memcpy4",false,ServiceAdapter::MemoryCopy},{"__aeabi_memcpy8",false,ServiceAdapter::MemoryCopy},
    {"__aeabi_memmove",false,ServiceAdapter::MemoryMove},
    {"__aeabi_memmove4",false,ServiceAdapter::MemoryMove},{"__aeabi_memmove8",false,ServiceAdapter::MemoryMove},
    {"__aeabi_memset",false,ServiceAdapter::AeabiSet},
    {"__aeabi_memset4",false,ServiceAdapter::AeabiSet},{"__aeabi_memset8",false,ServiceAdapter::AeabiSet},
    {"__aeabi_memclr",false,ServiceAdapter::MemoryClear},
    {"__aeabi_memclr4",false,ServiceAdapter::MemoryClear},{"__aeabi_memclr8",false,ServiceAdapter::MemoryClear},
    {"_ZN2nn2sf4hipc31InitializeHipcServiceResolutionEv",true},
    {"_ZN2nn2sf4hipc29FinalizeHipcServiceResolutionEv",false},
    {"nndiagStartup",false},{"_ZN2nn2oe10InitializeEv",false},
    {"_ZN2nn3aoc10InitializeEv",false},{"_ZN2nn3err26InitializeContextWriterApiEv",false},
    {"_ZN2nn2fs24InitializeForApplicationEv",false},{"_ZN2nn4pctl10InitializeEv",false},
    {"_ZN2nn4diag34InitializeApplicationAbortObserverEv",false},
    {"_ZN2nn2oe16GetOperationModeEv",true},{"_ZN2nn2oe18GetPerformanceModeEv",true},
    {"_ZN2nn2oe20GetCurrentFocusStateEv",true},
    {"_ZN2nn2oe31EnterExitRequestHandlingSectionEv",false},
    {"_ZN2nn2oe31LeaveExitRequestHandlingSectionEv",false},
    {"_ZN2nn2oe25TryPopNotificationMessageEPj",true,ServiceAdapter::Out32},
    {"_ZN2nn2oe22PopNotificationMessageEv",true},
    {"_ZN2nn2oe24SetExpectedVolumeBalanceEff",false,ServiceAdapter::Float2},
    {"_ZN2nn6socket10InitializeERKNS0_6ConfigE",true,ServiceAdapter::Ref32},
    {"_ZN2nn4nifm10InitializeEv",true},
    {"_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv",false},
    {"_ZN2nn4nifm20CancelNetworkRequestEv",false},
    {"_ZN2nn4nifm22IsNetworkRequestOnHoldEv",true},
    {"_ZN2nn4nifm18IsNetworkAvailableEv",true},
    {"_ZN2nn4nifm31HandleNetworkRequestErrorResultEv",true},
    {"_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE",true,ServiceAdapter::Out32},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE",true,ServiceAdapter::Out32},
    {"_ZN2nn3ssl10InitializeEv",true},
    {"_ZN2nn3ssl8FinalizeEv",true},
    // Reuse the native engine's documented offline telemetry adaptation: no
    // Horizon prepo service exists on macOS and no reports are transmitted.
    {"_ZN2nn5prepo10InitializeEv",true},
    {"_ZN2nn5prepo28RequestImmediateTransmissionEv",true},
    {"_ZN2nn5prepo10PlayReport4SaveEv",true,ServiceAdapter::Self},
    {"_ZN2nn5prepo10PlayReport4SaveERKNS_7account3UidE",true,ServiceAdapter::SelfUid},
    {"_ZN2nn2oe18GetDesiredLanguageEv",false,ServiceAdapter::Struct8Result0},
    // Offline web applets share the native host's real web view and input path.
    {"_ZN2nn3web17OfflineWebSessionC1Ev",false,ServiceAdapter::Self},
    {"_ZN2nn3web17OfflineWebSessionC2Ev",false,ServiceAdapter::Self,"_ZN2nn3web17OfflineWebSessionC1Ev"},
    {"_ZN2nn3web17OfflineWebSessionD1Ev",false,ServiceAdapter::Self},
    {"_ZN2nn3web17OfflineWebSessionD2Ev",false,ServiceAdapter::Self,"_ZN2nn3web17OfflineWebSessionD1Ev"},
    {"_ZN2nn3web17OfflineWebSession17GetWorkBufferSizeEv",true},
    {"_ZN2nn3web17OfflineWebSession10InitializeEPvj",false,ServiceAdapter::WebInitialize,"_ZN2nn3web17OfflineWebSession10InitializeEPvm"},
    {"_ZN2nn3web17OfflineWebSession8FinalizeEv",false,ServiceAdapter::Self},
    {"_ZN2nn3web17OfflineWebSession5StartEPPNS_2os15SystemEventTypeERKNS0_22ShowOfflineHtmlPageArgE",true,ServiceAdapter::WebStart,"dm_arm32_web_start"},
    {"_ZN2nn3web17OfflineWebSession6AppearEv",true,ServiceAdapter::Self},
    {"_ZN2nn3web17OfflineWebSession21TrySendContentMessageEPKcj",true,ServiceAdapter::WebSend,"_ZN2nn3web17OfflineWebSession21TrySendContentMessageEPKcm"},
    {"_ZN2nn3web17OfflineWebSession24TryReceiveContentMessageEPjPcj",true,ServiceAdapter::WebReceive,"_ZN2nn3web17OfflineWebSession24TryReceiveContentMessageEPmPcm"},
    {"_ZNK2nn3web17OfflineWebSession16NeedsWaitForExitEv",true,ServiceAdapter::Self},
    {"_ZN2nn3web17OfflineWebSession11RequestExitEv",false,ServiceAdapter::Self},
    {"_ZN2nn3web17OfflineWebSession11WaitForExitEPNS0_26OfflineHtmlPageReturnValueE",true,ServiceAdapter::WebWait},
    {"_ZN2nn4time10InitializeEv",true},
    {"_ZN2nn4time8FinalizeEv",true},
    {"_ZN2nn4time13IsInitializedEv",true},
    {"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE",true,ServiceAdapter::TimePosixOut},
    {"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE",true,ServiceAdapter::TimeCalendar},
    {"_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE",false,ServiceAdapter::TimeCalendarUtc},
    {"_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_",true,ServiceAdapter::TimeSnapshot},
    {"_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_",false,ServiceAdapter::TimeUserDiff},
    {"_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE",false,ServiceAdapter::Struct8Result1},
    {"_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE",true,ServiceAdapter::LanguageCompare},
    {"_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE",true,ServiceAdapter::LanguageCompareReverse},
    {"_ZN2nn3hid18InitializeDebugPadEv",false},
    {"_ZN2nn3hid16GetDebugPadStateEPNS0_13DebugPadStateE",false,ServiceAdapter::DebugPadState},
    {"_ZN2nn3hid18InitializeKeyboardEv",false},
    {"_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE",false,ServiceAdapter::KeyboardState},
    {"_ZN2nn3hid15InitializeMouseEv",false},
    {"_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi",true,ServiceAdapter::MouseStates},
    {"_ZN2nn3hid14InitializeNpadEv",false},
    {"_ZN2nn3hid21InitializeTouchScreenEv",false},
    {"_ZN2nn3hid22SetSupportedNpadIdTypeEPKjj",false,ServiceAdapter::IdArray,"_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm"},
    {"_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE",false,ServiceAdapter::Int1},
    {"_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE",false,ServiceAdapter::Int1},
    {"_ZN2nn3hid24GetSupportedNpadStyleSetEv",true},
    {"_ZN2nn3hid18GetNpadJoyHoldTypeEv",true},
    {"_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE",true,ServiceAdapter::HidControllerSupport},
    {"_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE",true,ServiceAdapter::HidControllerSupport},
    {"_ZN2nn3hid15GetNpadStyleSetERKj",true,ServiceAdapter::Ref32},
    {"_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE",false,ServiceAdapter::HidBindStyle},
    {"_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj",false,ServiceAdapter::HidStateSingle},
    {"_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj",false,ServiceAdapter::HidStateSingle},
    {"_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj",false,ServiceAdapter::HidStateSingle},
    {"_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj",false,ServiceAdapter::HidStateSingle},
    {"_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj",false,ServiceAdapter::HidStateSingle},
    {"_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE",false,ServiceAdapter::MotionStateSingle},
    {"_ZN2nn3hid18SwapNpadAssignmentERKjS2_",false,ServiceAdapter::Ref32Pair},
    {"_ZN2nn3hid20GetNpadJoyAssignmentERKj",true,ServiceAdapter::Ref32},
    {"_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj",true,ServiceAdapter::HidStates},
    {"_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj",true,ServiceAdapter::HidStates},
    {"_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj",true,ServiceAdapter::HidStates},
    {"_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj",true,ServiceAdapter::HidStates},
    {"_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj",true,ServiceAdapter::HidStates},
    {"_ZN2nn3hid19GetTouchScreenStateILj1EEEvPNS0_16TouchScreenStateIXT_EEE",false,ServiceAdapter::TouchState,"_ZN2nn3hid19GetTouchScreenStateILm1EEEvPNS0_16TouchScreenStateIXT_EEE"},
    {"_ZN2nn3hid20GetTouchScreenStatesILj16EEEiPNS0_16TouchScreenStateIXT_EEEi",true,ServiceAdapter::TouchStates16,
     "_ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi"},
    {"_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE",true,ServiceAdapter::MotionStates},
    {"_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE",true,ServiceAdapter::HidHandles},
    {"_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE",true,ServiceAdapter::HidHandles},
    {"_ZN2nn3hid25SetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleERKNS0_22GyroscopeZeroDriftModeE",false,ServiceAdapter::Ref32Pair},
    {"_ZN2nn3hid25GetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleE",true,ServiceAdapter::Ref32},
    {"_ZN2nn3hid21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE",true,ServiceAdapter::Ref32},
    {"_ZN2nn3hid25EnableSixAxisSensorFusionERKNS0_19SixAxisSensorHandleEb",false,ServiceAdapter::SelfInt},
    {"_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE",false,ServiceAdapter::Ref32},
    {"_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE",false,ServiceAdapter::Ref32},
    {"_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE",false,ServiceAdapter::Ref32},
    {"_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE",false,ServiceAdapter::VibrationInfo},
    {"_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE",false,ServiceAdapter::VibrationValue},
    {"_ZN2nn3hid20IsVibrationPermittedEv",true},
    {"_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi",true,ServiceAdapter::VibrationBatch},
    {"_ZN2nn3hid28SetNpadJoyAssignmentModeDualERKj",false,ServiceAdapter::Ref32},
    {"_ZN2nn3hid30SetNpadJoyAssignmentModeSingleERKj",false,ServiceAdapter::Ref32},
    {"_ZN2nn3hid14DisconnectNpadERKj",false,ServiceAdapter::Ref32},
    {"_ZN2nn3hid21StartLrAssignmentModeEv",false},
    {"_ZN2nn3hid20StopLrAssignmentModeEv",false},
    {"_ZN2nn3mii8Database10InitializeEv",true,ServiceAdapter::Self},
    {"_ZN2nn3mii8Database8FinalizeEv",false,ServiceAdapter::Self},
    {"_ZNK2nn3mii8Database11IsAvailableEv",true,ServiceAdapter::Self},
    {"_ZNK2nn3mii8Database14IsFullDatabaseEv",true,ServiceAdapter::Self},
    {"_ZN2nn3mii8Database6FormatEv",true,ServiceAdapter::Self},
    {"_ZN2nn3mii8Database9IsUpdatedEi",true,ServiceAdapter::SelfInt},
    {"_ZNK2nn3mii8Database8GetCountEi",true,ServiceAdapter::SelfInt},
    {"_ZN2nn3mii8Database3GetEPiPNS0_15CharInfoElementEii",true,ServiceAdapter::MiiGet},
    {"_ZN2nn3mii8Database3GetEPiPNS0_8CharInfoEii",true,ServiceAdapter::MiiGet},
    {"_ZNK2nn3mii8Database12BuildDefaultEPNS0_8CharInfoEi",true,ServiceAdapter::MiiDefault},
    {"_ZNK2nn3mii8Database12UpdateLatestEPNS0_8CharInfoEi",true,ServiceAdapter::MiiDefault},
    {"_ZN2nn3mii8Database11BuildRandomEPNS0_8CharInfoERKNS0_10RandomDescE",true,ServiceAdapter::MiiRandom},
    {"_ZNK2nn3mii8Database8GetIndexEPiRKNS0_8CharInfoE",true,ServiceAdapter::MiiIndex},
    {"_ZN2nn7account10InitializeEv",false},
    {"_ZN2nn7account12GetUserCountEPi",true,ServiceAdapter::Out32},
    {"_ZN2nn7account19OpenPreselectedUserEPNS0_10UserHandleE",true,ServiceAdapter::UserOpen},
    {"_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE",true,ServiceAdapter::UserTryOpen},
    {"_ZN2nn7account8OpenUserEPNS0_10UserHandleERKNS0_3UidE",true,ServiceAdapter::UserOpenUid},
    {"_ZN2nn7account12PopOpenUsersEPiPNS0_10UserHandleEi",false,ServiceAdapter::UserPop},
    {"_ZN2nn7account9CloseUserERKNS0_10UserHandleE",false,ServiceAdapter::UserClose},
    {"_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE",true,ServiceAdapter::UidOut},
    {"_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE",true,ServiceAdapter::UserId},
    {"_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE",true,ServiceAdapter::Nickname},
    {"_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE",true,ServiceAdapter::AudioWorkSize},
    {"_ZN2nn5audio29IsValidAudioRendererParameterERKNS0_22AudioRendererParameterE",true,ServiceAdapter::AudioWorkSize},
    {"_ZN2nn5audio36GetAudioRendererConfigWorkBufferSizeERKNS0_22AudioRendererParameterE",true,ServiceAdapter::AudioWorkSize},
    {"_ZN2nn5audio41GetRequiredBufferSizeForPerformanceFramesERKNS0_22AudioRendererParameterE",true,ServiceAdapter::AudioWorkSize},
    {"_ZN2nn5audio32InitializeAudioRendererParameterEPNS0_22AudioRendererParameterE",false,ServiceAdapter::AudioInit},
    {"_ZN2nn5audio29InitializeAudioRendererConfigEPNS0_19AudioRendererConfigERKNS0_22AudioRendererParameterEPvj",true,ServiceAdapter::AudioConfig},
    {"_ZN2nn5codec36GetHardwareOpusDecoderWorkBufferSizeEiii",true,ServiceAdapter::OpusWorkSize},
    {"_ZN2nn5codec29InitializeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeEiiPvji",true,ServiceAdapter::OpusInit,
     "_ZN2nn5codec29InitializeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeEiiPvmi"},
    {"_ZN2nn5codec33DecodeOpusInterleavedWithHardwareEPNS0_23HardwareOpusDecoderTypeEPjPiPsjPKvj",true,ServiceAdapter::OpusDecode,
     "_ZN2nn5codec33DecodeOpusInterleavedWithHardwareEPNS0_23HardwareOpusDecoderTypeEPmPiPsmPKvm"},
    {"_ZN2nn5codec27FinalizeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE",false,ServiceAdapter::OpusObject},
    {"_ZN2nn5codec24ResetHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE",false,ServiceAdapter::OpusObject},
    {"_ZN2nn5codec32GetHardwareOpusDecoderSampleRateEPKNS0_23HardwareOpusDecoderTypeE",true,ServiceAdapter::OpusObject},
    {"_ZN2nn5codec34GetHardwareOpusDecoderChannelCountEPKNS0_23HardwareOpusDecoderTypeE",true,ServiceAdapter::OpusObject},
    {"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvj",true,ServiceAdapter::AudioOpen,"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm"},
    {"_ZN2nn6applet23GetAppletResourceUserIdEv",false,ServiceAdapter::Struct8Result0},
    {"_ZN2nn5audio26SetAudioDeviceOutputVolumeEPKNS0_15AudioDeviceNameEf",false,ServiceAdapter::AudioDeviceVolume},
    {"_ZN2nn5audio39AcquireAudioDeviceNotificationForOutputEPNS_2os11SystemEventE",true,ServiceAdapter::AudioDeviceEvent},
    {"_ZN2nn5audio36AcquireAudioOutputDeviceNotificationEPNS_2os11SystemEventE",true,ServiceAdapter::AudioDeviceEvent},
    {"_ZN2nn5audio19ListAudioDeviceNameEPNS0_15AudioDeviceNameEi",true,ServiceAdapter::AudioDeviceNames},
    {"_ZN2nn5audio25ListAudioOutputDeviceNameEPNS0_15AudioDeviceNameEi",true,ServiceAdapter::AudioDeviceNames},
    {"_ZN2nn5audio24GetActiveAudioDeviceNameEPNS0_15AudioDeviceNameE",false,ServiceAdapter::AudioDeviceName},
    {"_ZN2nn5audio30GetActiveAudioOutputDeviceNameEPNS0_15AudioDeviceNameE",false,ServiceAdapter::AudioDeviceName},
    {"_ZN2nn5audio41GetActiveAudioDeviceChannelCountForOutputEv",true},
    {"_ZN2nn5audio12OpenAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventEPKcRKNS0_17AudioOutParameterE",true,ServiceAdapter::AudioOutOpen},
    {"_ZN2nn5audio12OpenAudioOutEPNS0_8AudioOutEPKcRKNS0_17AudioOutParameterE",true,ServiceAdapter::AudioOutOpen},
    {"_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventERKNS0_17AudioOutParameterE",true,ServiceAdapter::AudioOutOpen},
    {"_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE",true,ServiceAdapter::AudioOutOpen},
    {"_ZN2nn5audio13ListAudioOutsEPNS0_12AudioOutInfoEi",true,ServiceAdapter::AudioOutList},
    {"_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE",true,ServiceAdapter::AudioOutAppend},
    {"_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE",true,ServiceAdapter::AudioOutRelease},
    {"_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE",false,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE",false,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio16GetAudioOutStateEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio22GetAudioOutBufferCountEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio28GetAudioOutPlayedSampleCountEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio15GetAudioOutNameEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio17SetAudioOutVolumeEPNS0_8AudioOutEf",false,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio17GetAudioOutVolumeEPKNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN2nn5audio20FlushAudioOutBuffersEPNS0_8AudioOutE",true,ServiceAdapter::AudioOutOp},
    {"_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatE",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatE",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7DecoderD0Ev",false,ServiceAdapter::MovieDecoder, "_ZN5movie7DecoderD1Ev"},
    {"_ZN5movie7DecoderD1Ev",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7DecoderD2Ev",false,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder5StartEv",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder4StopEv",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder5ResetEv",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder5FlushEv",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder24SendInputBufferForDecodeEiiixj",true,ServiceAdapter::MovieDecoder, "_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj"},
    {"_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPxPjS1_",true,ServiceAdapter::MovieDecoder, "_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_"},
    {"_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder24ReleaseOutputBufferIndexEi",true,ServiceAdapter::MovieDecoder},
    {"_ZN5movie7Decoder12GetLastErrorEv",true,ServiceAdapter::MovieDecoder},
    {"_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE",false,ServiceAdapter::AudioClose},
    {"_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRendererRenderingEv",true,ServiceAdapter::AudioExecute},
    {"_ZN2nn2oe42SetOperationModeChangedNotificationEnabledEb",false,ServiceAdapter::Int1},
    {"_ZN2nn2oe44SetPerformanceModeChangedNotificationEnabledEb",false,ServiceAdapter::Int1},
    {"_ZN2nn2oe28SetResumeNotificationEnabledEb",false,ServiceAdapter::Int1},
    {"_ZN2nn2oe20SetFocusHandlingModeENS0_17FocusHandlingModeE",false,ServiceAdapter::Int1},
    {"_ZN2nn2oe38SetUserInactivityDetectionTimeExtendedEb",false,ServiceAdapter::Int1},
    {"_ZN2nn2oe15EnableRecordingEv",false},
    {"_ZN2nn2oe16DisableRecordingEv",false},
    {"_ZN2nn2oe21TryPopLaunchParameterEPjPvj",true,ServiceAdapter::LaunchParameter},
    {"_ZN2nn2oe14ExecuteProgramEiPKvj",false,ServiceAdapter::OeExecuteProgram,"_ZN2nn2oe14ExecuteProgramEiPKvm"},
    // Legacy applet and newer oe APIs request the same CPU boost policy.
    {"_ZN2nn6applet15SetCpuBoostModeEi",false,ServiceAdapter::Int1,"_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE"},
    {"_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE",false,ServiceAdapter::Int1},
    {"_ZN2nn2oe27SetPerformanceConfigurationENS0_15PerformanceModeEi",false,ServiceAdapter::Int2},
    {"_ZN2nn2oe27GetPerformanceConfigurationENS0_15PerformanceModeE",true,ServiceAdapter::Int1},
    {"_ZN2nn2oe16EnableScreenShotEv",false},{"_ZN2nn2oe17DisableScreenShotEv",false},
    {"nvnBootstrapLoader",false,ServiceAdapter::NvnBootstrap},
    {"_ZN2nn2vi10InitializeEv",false},{"_ZN2nn2vi8FinalizeEv",false},
    {"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE",true,ServiceAdapter::ViVsync},
    {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE",true,ServiceAdapter::ViDisplay},
    {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE",true,ServiceAdapter::ViLayer},
    {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE",true,ServiceAdapter::ViWindow},
    {"_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE",true,ServiceAdapter::ViScaling},
    {"_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii",true,ServiceAdapter::ViCrop},
    {"_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE",false,ServiceAdapter::ViReleaseDisplay},
    {"_ZN2nn2vi12DestroyLayerEPNS0_5LayerE",false,ServiceAdapter::ViReleaseLayer},
    {"_ZN2nn6crypto36GenerateCryptographicallyRandomBytesEPvj",false,ServiceAdapter::BufferSize2,
     "_ZN2nn6crypto36GenerateCryptographicallyRandomBytesEPvm"},
    {"_ZN2nv18InitializeGraphicsEPvj",false,ServiceAdapter::BufferSize2,"_ZN2nv18InitializeGraphicsEPvm"},
    {"_ZN2nv16FinalizeGraphicsEv",false},{"_ZN2nv22DumpGraphicsMemoryInfoEv",false},
    {"_ZN2nv21GetGraphicsMemoryInfoEPNS_10MemoryInfoE",false,ServiceAdapter::OutMemoryInfo},
    {"_ZN2nn2fs22QueryMountRomCacheSizeEPj",true,ServiceAdapter::OutSize32,"_ZN2nn2fs22QueryMountRomCacheSizeEPm"},
    {"_ZN2nn2fs8MountRomEPKcPvj",true,ServiceAdapter::MountRom,"_ZN2nn2fs8MountRomEPKcPvm"},
    {"_ZN2nn2fs29QueryMountSystemDataCacheSizeEPjNS_3ncm12SystemDataIdE",true,ServiceAdapter::SystemDataSize,"_ZN2nn2fs29QueryMountSystemDataCacheSizeEPmNS_3ncm12SystemDataIdE"},
    {"_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdEPvj",true,ServiceAdapter::SystemDataMount,"_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdEPvm"},
    {"_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci",true,ServiceAdapter::FileOpen},
    {"_ZN2nn2fs11GetFileSizeEPxNS0_10FileHandleE",true,ServiceAdapter::FileSize,"_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE"},
    {"_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvj",true,ServiceAdapter::FileRead,"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm"},
    {"_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvjRKNS0_10ReadOptionE",true,ServiceAdapter::FileRead,"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm"},
    {"_ZN2nn2fs8ReadFileENS0_10FileHandleExPvj",true,ServiceAdapter::FileReadExact,"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm"},
    {"_ZN2nn2fs8ReadFileENS0_10FileHandleExPvjRKNS0_10ReadOptionE",true,ServiceAdapter::FileReadExact,"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm"},
    {"_ZN2nn2fs9CloseFileENS0_10FileHandleE",false,ServiceAdapter::FileClose},
    {"_ZN2nn2fs10CreateFileEPKcx",true,ServiceAdapter::FileCreate,"_ZN2nn2fs10CreateFileEPKcl"},
    {"_ZN2nn2fs9WriteFileENS0_10FileHandleExPKvjRKNS0_11WriteOptionE",true,ServiceAdapter::FileWrite,"_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE"},
    {"_ZN2nn2fs11SetFileSizeENS0_10FileHandleEx",true,ServiceAdapter::FileSetSize,"_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl"},
    {"_ZN2nn2fs9FlushFileENS0_10FileHandleE",true,ServiceAdapter::FileFlush},
    {"_ZN2nn2fs10DeleteFileEPKc",true,ServiceAdapter::String1},
    {"_ZN2nn2fs15CreateDirectoryEPKc",true,ServiceAdapter::String1},
    {"_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci",true,ServiceAdapter::DirectoryOpen},
    {"_ZN2nn2fs13ReadDirectoryEPxPNS0_14DirectoryEntryENS0_15DirectoryHandleEx",true,ServiceAdapter::DirectoryRead,"_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl"},
    {"_ZN2nn2fs22GetDirectoryEntryCountEPxNS0_15DirectoryHandleE",true,ServiceAdapter::DirectoryCount,"_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE"},
    {"_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE",false,ServiceAdapter::DirectoryClose},
    {"_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc",true,ServiceAdapter::EntryType},
    {"_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE",true,ServiceAdapter::StringUid},
    {"_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE",false,ServiceAdapter::Int1},
    {"_ZN2nn2fs6detail18IsEnabledAccessLogEj",true,ServiceAdapter::Int1},
    {"_ZN2nn2fs6detail18IsEnabledAccessLogEv",true},
    {"_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE",true,ServiceAdapter::UidRef},
    {"_ZN2nn2fs18IsSaveDataExistingERKNS_7account3UidE",true,ServiceAdapter::UidRef},
    {"_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE",true,ServiceAdapter::AppUid},
    {"_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE",true,ServiceAdapter::MountAppUid},
    {"_ZN2nn2fs7UnmountEPKc",false,ServiceAdapter::String1},
    {"_ZN2nn2fs6CommitEPKc",true,ServiceAdapter::String1},
    {"_ZN2nn2fs14CommitSaveDataEPKc",true,ServiceAdapter::String1,"_ZN2nn2fs6CommitEPKc"}
};
class Runtime;
static Runtime* callback_runtime;
class Runtime final:public Dynarmic::A32::UserCallbacks {
    const dm_arm32_host host;std::string root;
    std::map<u32,std::unique_ptr<Region>> regions;
    struct TransferMemory{u32 base,size,permission;};
    std::map<u32,TransferMemory> transfers;
    struct StackAlias{u32 source,size;};std::map<u32,StackAlias> stack_aliases;
    struct NativeObject{void* pointer;std::string kind;};
    std::map<u32,NativeObject> native_objects;
    std::map<std::pair<void*,std::string>,u32> tokens_by_native_object;
    u32 next_object=ObjectTokenBase+16;
    struct VulkanMemory {u64 size;u32 mapped_address=0;};
    // Like the backing regions, allocation sizes and mappings are guarded by memory_mutex.
    std::map<u32,VulkanMemory> vulkan_memory;
    std::map<u32,u64> file_handles,directory_handles;
    std::map<u32,std::array<u64,3>> user_handles;
    std::vector<Module> modules;
    std::unordered_map<std::string,u32> globals;
    // The module symbols are immutable once sorted and loaded. Keep their
    // original addresses separately from globals, which HLE may redirect.
    std::unordered_map<std::string_view,u32> original_exports;
    const char* glslc_capture=getenv("DM_GLSLC_CAPTURE");
    u32 glslc_compile=0;
    std::array<void*,std::size(ServiceBindings)> service_functions{};
    std::array<bool,std::size(ServiceBindings)> service_active{};
    struct NvnFunction{std::string name;void* pointer;bool printed=false;u64 tag=0;bool inline_state=false;unsigned cpu_map=0;u32 index=0;bool inline_record=false;};std::deque<NvnFunction> nvn_functions;
    // Trampolines are immutable after publication; a stable deque address
    // avoids taking the shared object lock merely to dispatch a known call.
    std::array<std::atomic<NvnFunction*>,8192> nvn_entries{};
    const bool semaphore_handoff=getenv("DM_ARM32_CORE_SEMAPHORE") && strcmp(getenv("DM_ARM32_CORE_SEMAPHORE"),"0");
    const bool executor_scheduler=getenv("DM_ARM32_CORE_EXECUTOR") && strcmp(getenv("DM_ARM32_CORE_EXECUTOR"),"0");
    const bool targeted_scheduler=getenv("DM_ARM32_TARGETED_SCHEDULER") && strcmp(getenv("DM_ARM32_TARGETED_SCHEDULER"),"0");
    const bool direct_memory=getenv("DM_ARM32_DIRECT_MEMORY") && strcmp(getenv("DM_ARM32_DIRECT_MEMORY"),"0");
    const bool verbose_trace=getenv("DM_ARM32_TRACE")!=nullptr;
    const u32 scalar_page_mask=getenv("DM_ARM32_PAGE_CACHE_64")?63:1023;
    const bool profile_memory=getenv("DM_ARM32_MEMORY_PROFILE")!=nullptr;
    const bool bound_trace_poll=!getenv("DM_ARM32_BOUND_TRACE_POLL") || strcmp(getenv("DM_ARM32_BOUND_TRACE_POLL"),"0");
    const bool scalar_cache=!getenv("DM_ARM32_MEMORY_CACHE") || strcmp(getenv("DM_ARM32_MEMORY_CACHE"),"0");
    const bool inline_scalar_callbacks=!getenv("DM_ARM32_INLINE_SCALAR") || strcmp(getenv("DM_ARM32_INLINE_SCALAR"),"0");
    const bool inline_tick=!getenv("DM_ARM32_INLINE_TICK") || strcmp(getenv("DM_ARM32_INLINE_TICK"),"0");
    const bool inline_memory=!getenv("DM_ARM32_INLINE_MEMORY") || strcmp(getenv("DM_ARM32_INLINE_MEMORY"),"0");
    const bool native_memory=!getenv("DM_ARM32_NATIVE_MEMORY") || strcmp(getenv("DM_ARM32_NATIVE_MEMORY"),"0");
    const bool mapping_epoch=!getenv("DM_ARM32_MAPPING_EPOCH") || strcmp(getenv("DM_ARM32_MAPPING_EPOCH"),"0");
    const bool inline_buffer_map=!getenv("DM_ARM32_INLINE_BUFFER_MAP") || strcmp(getenv("DM_ARM32_INLINE_BUFFER_MAP"),"0");
    const bool profile_buffer_map=getenv("DM_ARM32_BUFFER_MAP_PROFILE")!=nullptr;
    const bool cached_cpu_maps=getenv("DM_ARM32_CACHED_CPU_MAPS") && strcmp(getenv("DM_ARM32_CACHED_CPU_MAPS"),"0");
    const bool inline_nvn=!getenv("DM_ARM32_INLINE_NVN") || strcmp(getenv("DM_ARM32_INLINE_NVN"),"0");
    const bool inline_lifecycle=getenv("DM_ARM32_INLINE_LIFECYCLE") && !strcmp(getenv("DM_ARM32_INLINE_LIFECYCLE"),"1");
    const bool inline_record=getenv("DM_ARM32_INLINE_RECORD") && strcmp(getenv("DM_ARM32_INLINE_RECORD"),"0");
    std::array<bool,std::size(ServiceBindings)> service_printed{};std::set<u32> svc_printed;
    struct NvnObject{std::string kind;std::vector<uint64_t> memory;};std::unordered_map<u32,NvnObject> nvn_objects;
    std::unordered_map<const void*,u32> nvn_object_addresses;
    u64 nvn_object_generation=1; // protected by object_mutex, including cached use
    struct CommandCallback{u32 function=0,data=0;};std::map<u32,CommandCallback> command_callbacks;
    Dynarmic::ExclusiveMonitor monitor{4};
    std::unique_ptr<Dynarmic::A32::Jit> cpu,audio_cpu;std::array<std::unique_ptr<Dynarmic::A32::Jit>,2> worker_cpus;
    u64 imported=0,cached_total=0;std::atomic<u64> ticks{0},code_reads{0},module_code_reads{0};
    enum class Event{None,Return,Initializers,Finalizers,HostService,Kernel,AudioLoop,MovieLoop};
    struct ThreadState{
        CoreTurnQueue::Waiter turn_waiter;
        Dynarmic::A32::Jit* core=nullptr;unsigned core_index=0;
        std::array<u32,16> registers{};std::array<u32,64> ext{};
        u32 cpsr=0x10,fpscr=0,rw=0,ro=ThreadLocalBase,stack_top=StackBase+(8<<20)-0x1000;
        std::string fault;Event event=Event::None;bool executing=false,pending_nvn=false;
        size_t pending_service=0;u32 pending_kernel=0;u64 remaining=CpuQuantum,serial=0,last_snapshot=0,slice_ticks=0;std::array<u64,2> cpu_map_calls{};unsigned call_depth=0;
        u32 trace_poll_slices=1023;
        struct CpuMapCache{u64 mappings=0,objects=0,reverse_mappings=0;u32 guest=0,reverse_guest=0;void* object=nullptr;const void* reverse_native=nullptr;};
        std::array<CpuMapCache,2> cpu_maps{};
        u64 cpu_map_hits=0,cpu_map_misses=0;
        std::set<std::array<u32,3>> traced_waits;
        u64 callback_reads=0,callback_writes=0,unaligned_reads=0,unaligned_writes=0,cross_page_reads=0,cross_page_writes=0,slow_accesses=0,epoch_misses=0,page_collisions=0,new_permissions=0,host_accesses=0,query_memory_calls=0,get_info_calls=0,profile_slices=0,last_memory_report=0;
        struct ScalarPage{u64 generation=0;u32 page=0;uint8_t* data=nullptr;unsigned checked=0;};
        std::array<ScalarPage,1024> scalar_pages{};u64 scalar_generation=0;
    } main_thread;
    static thread_local ThreadState* local_thread;
    struct CoreQueue{CoreTurnQueue targeted;std::mutex mutex;std::condition_variable changed;u64 next=0,serving=0,previous_thread=UINT64_MAX;};
    std::array<CoreQueue,3> core_queues;
    std::array<std::unique_ptr<CoreExecutor<ThreadState>>,3> core_executors;
    struct CoreTurn{
        CoreQueue& queue;bool targeted;
        CoreTurn(Runtime& r,ThreadState& state):queue(r.core_queues.at(state.core_index)),targeted(r.targeted_scheduler){
            if(targeted)queue.targeted.acquire(state.turn_waiter,r.semaphore_handoff);
            else{std::unique_lock lock(queue.mutex);u64 ticket=queue.next++;
                queue.changed.wait(lock,[&]{return queue.serving==ticket;});}
        }
        ~CoreTurn(){
            if(targeted)queue.targeted.release();
            else{{std::lock_guard lock(queue.mutex);queue.serving++;}queue.changed.notify_all();}
        }
    };
    GuestMemoryMutex memory_mutex;
    ObjectMutex object_mutex{getenv("DM_ARM32_OBJECT_MUTEX") && !strcmp(getenv("DM_ARM32_OBJECT_MUTEX"),"1")};
    using DirectPages=std::array<uint8_t*,1u<<20>;
    std::unique_ptr<DirectPages> direct_reads,direct_writes;
    std::mutex direct_pages_mutex;std::atomic<u64> direct_generation{0};std::atomic<u64> direct_rebuilds{0};
    // All CPUs hold the metadata read lock during Run(). After a writer, every
    // new reader must publish/observe the refreshed tables before executing.
    // No CPU can still be using the old epoch when that writer completes.
    void ensure_direct_pages(){
        if(!direct_memory)return;
        u64 generation=memory_mutex.generation();
        if(direct_generation.load(std::memory_order_acquire)==generation)return;
        std::lock_guard lock(direct_pages_mutex);
        if(direct_generation.load(std::memory_order_relaxed)==generation)return;
        direct_reads->fill(nullptr);direct_writes->fill(nullptr);
        for(auto& [base,owned]:regions){auto& r=*owned;
            u64 end=u64(base)+(base==HeapBase?heap_size:r.size);
            for(u64 page=(u64(base)+4095)&~4095ull;page+4096<=end;page+=4096){
                auto* backing=r.data+page-base;size_t index=page>>12;
                if(r.permission&1)(*direct_reads)[index]=backing;
                bool writable=(r.permission&2)!=0;
                for(auto& m:modules)if(page<u64(m.base)+m.data_start && page+4096>m.base)writable=false;
                if(writable)(*direct_writes)[index]=backing;
            }
        }
        auto exclude=[&](u32 base,u32 size,bool read,bool write){
            for(u64 page=base;page<u64(base)+size;page+=4096){size_t i=page>>12;if(read)(*direct_reads)[i]=nullptr;if(write)(*direct_writes)[i]=nullptr;}
        };
        for(auto& [handle,t]:transfers)exclude(t.base,t.size,!(t.permission&1),!(t.permission&2));
        for(auto& [destination,a]:stack_aliases)exclude(a.source,a.size,true,true);
        ++direct_rebuilds;direct_generation.store(generation,std::memory_order_release);
    }

    const bool pause_on_fault=getenv("DM_ARM32_PAUSE_ON_FAULT")!=nullptr;
    std::atomic<bool> paused{false};std::mutex pause_mutex;std::condition_variable pause_condition;
    std::atomic<u64> next_thread{1};
    std::vector<u32> free_thread_locals;u32 next_thread_local=1;
    bool loading=true,rtld_initialized=false;
    u32 heap_size=0;std::array<u64,4> entropy{};u32 system_resource=0,main_priority=44,main_core=0,main_handle=0x1001;u64 main_core_mask=1;
public:
    Runtime(std::string r,const dm_arm32_host& h):host(h),root(std::move(r)){local_thread=&main_thread;arc4random_buf(entropy.data(),sizeof(entropy));}
    ThreadState& thread(){if(!local_thread)throw std::runtime_error("ARM32 execution context is not installed on this thread");return *local_thread;}
    Dynarmic::A32::Jit* active_cpu(){return thread().core?thread().core:cpu.get();}
    std::array<u32,16>& regs(){return thread().executing?active_cpu()->Regs():thread().registers;}
    std::array<u32,64>& extregs(){return thread().executing?active_cpu()->ExtRegs():thread().ext;}
    u32 cpsr(){return thread().executing?active_cpu()->Cpsr():thread().cpsr;}
    u32 fpscr(){return thread().executing?active_cpu()->Fpscr():thread().fpscr;}
    void set_cpsr(u32 value){if(thread().executing)active_cpu()->SetCpsr(value);else thread().cpsr=value;}
    void set_fpscr(u32 value){if(thread().executing)active_cpu()->SetFpscr(value);else thread().fpscr=value;}
    float float_arg(unsigned index){float value;u32 bits=extregs().at(index);memcpy(&value,&bits,4);return value;}
    void halt(){if(thread().executing)active_cpu()->HaltExecution();}
    void wait_if_paused(){if(paused.load()){std::unique_lock lock(pause_mutex);pause_condition.wait(lock,[]{return false;});}}
    void run_slice(){
        auto& t=thread();
        if(executor_scheduler && t.core_index<3){core_executors.at(t.core_index)->execute(t);return;}
        run_cpu_slice(false);
    }
    void run_cpu_slice(bool executor){
        wait_if_paused();
        auto& t=thread();std::optional<CoreTurn> turn;if(!executor && t.core_index<3)turn.emplace(*this,t);
        // getenv serializes across native CPUs on Darwin. Diagnostics need not
        // acquire that process-wide lock at every 1,000-instruction quantum.
        // Check the first step, then every 1,024 steps per guest context. This
        // still observes live DM_CTL env changes; guest clock/tick paths do not
        // use this cadence. The opt-out exists only for controlled comparisons.
        if((!bound_trace_poll || (t.trace_poll_slices++&1023u)==1023u) && getenv("DM_ARM32_PC_TRACE") && host.clock_ns()/10000000000ull!=t.last_snapshot){
            t.last_snapshot=host.clock_ns()/10000000000ull;auto& r=t.registers;
            log("ARM32 snapshot context="+std::to_string(t.serial)+" time="+std::to_string(host.clock_ns()/1000000000ull)+" pc="+hex(r[15])+" lr="+hex(r[14])+" sp="+hex(r[13]));
            for(unsigned i=0;i<13;i++)log("ARM32 snapshot context="+std::to_string(t.serial)+" r"+std::to_string(i)+"="+hex(r[i]));
            unsigned n=0;for(u32 off=0;off<1024 && n<12;off+=4){if(!region(r[13]+off,4))break;u32 v=read<u32>(r[13]+off);
                for(auto& m:modules)if(v>=m.base && u64(v)<u64(m.base)+m.text){log("ARM32 snapshot stack context="+std::to_string(t.serial)+" +"+hex(off)+": "+m.name+"+"+hex(v-m.base));n++;break;}}
        }
        active_cpu()->Regs()=t.registers;active_cpu()->ExtRegs()=t.ext;active_cpu()->SetCpsr(t.cpsr);active_cpu()->SetFpscr(t.fpscr);active_cpu()->SetThreadRegisters(t.rw,t.ro);
        if(t.core_index<3 && core_queues[t.core_index].previous_thread!=t.serial){active_cpu()->ClearExclusiveState();core_queues[t.core_index].previous_thread=t.serial;}
        // Only the diagnostic total is shared. Accumulate it on the current
        // guest context, then publish once per slice instead of per block.
        // The remaining instruction budget is still updated on every callback.
        t.slice_ticks=0;
        active_cpu()->ClearHalt();{GuestMemoryRead memory(memory_mutex);ensure_direct_pages();if(mapping_epoch)t.scalar_generation=memory_mutex.generation();else ++t.scalar_generation;t.executing=true;active_cpu()->Run();t.executing=false;}
        ticks.fetch_add(t.slice_ticks,std::memory_order_relaxed);
        t.registers=active_cpu()->Regs();t.ext=active_cpu()->ExtRegs();t.cpsr=active_cpu()->Cpsr();t.fpscr=active_cpu()->Fpscr();
        auto tls=active_cpu()->ThreadRegisters();t.rw=tls[0];t.ro=tls[1];
        if(profile_memory && ++t.profile_slices%1024==0){
            u64 now=host.clock_ns();if(now-t.last_memory_report>=1000000000ull){t.last_memory_report=now;
                log("ARM32 memory profile context="+std::to_string(t.serial)+" time_ns="+std::to_string(now)+" reads="+std::to_string(t.callback_reads)+" writes="+std::to_string(t.callback_writes)+" unaligned_reads="+std::to_string(t.unaligned_reads)+" unaligned_writes="+std::to_string(t.unaligned_writes)+" cross_page_reads="+std::to_string(t.cross_page_reads)+" cross_page_writes="+std::to_string(t.cross_page_writes)+" slow="+std::to_string(t.slow_accesses)+" epoch="+std::to_string(t.epoch_misses)+" collision="+std::to_string(t.page_collisions)+" permission="+std::to_string(t.new_permissions)+" host="+std::to_string(t.host_accesses)+" query="+std::to_string(t.query_memory_calls)+" info="+std::to_string(t.get_info_calls)+" pc="+hex(t.registers[15]));
            }
        }
    }
    void log(const std::string& s){host.log(s.c_str());}
    static std::string hex(u64 n){std::ostringstream s;s<<"0x"<<std::hex<<n;return s.str();}
    Region& map(u32 base,size_t size,unsigned permission,const std::string& name,uint8_t* backing=nullptr,bool round_size=true){
        std::lock_guard<GuestMemoryMutex> lock(memory_mutex);
        if(!size || u64(base)+size>0x100000000ull)throw std::runtime_error("invalid guest mapping");
        for(auto& [b,r]:regions)if(u64(base)<u64(b)+r->size && u64(b)<u64(base)+size)throw std::runtime_error("overlapping guest mappings");
        auto region=std::make_unique<Region>(base,size,permission,name,backing,round_size);auto* result=region.get();regions.emplace(base,std::move(region));return *result;
    }
    Region* region(u32 address,size_t length){
        std::optional<GuestMemoryRead> lock;if(!thread().executing)lock.emplace(memory_mutex);
        auto it=regions.upper_bound(address);if(it==regions.begin())return nullptr;--it;
        auto* r=it->second.get();
        size_t limit=r->base==HeapBase?heap_size:r->size;
        return u64(address)-r->base+length<=limit?r:nullptr;
    }
    bool is_application_pages(u32 base,u32 size){
        const auto* backing=region(base,size);
        return backing && (backing->base==HeapBase ||
            std::any_of(modules.begin(),modules.end(),[&](const Module& m){
                return m.memory==backing && base>=u64(m.base)+m.data_start;
            }));
    }
    void transfer_access(u32 address,size_t length,bool writing){
        for(auto& [destination,a]:stack_aliases)if(u64(address)<u64(a.source)+a.size && u64(address)+length>a.source)throw std::runtime_error("mapped-memory source permission denied at "+hex(address));
        for(auto& [handle,t]:transfers)if(u64(address)<u64(t.base)+t.size && u64(address)+length>t.base)
            if(!(t.permission&(writing?2:1)))throw std::runtime_error("transfer-memory owner permission denied at "+hex(address));
    }
    [[gnu::noinline]] uint8_t* checked_scalar_pointer(ThreadState& t,u32 address,size_t length,bool writing){
        u32 page=address&~4095u,offset=address&4095u;unsigned access=writing?2:1;
        auto& cached=t.scalar_pages[((page>>12)^(page>>18))&scalar_page_mask];
        bool use=scalar_cache && t.executing && length<=4096-offset;
        if(profile_memory){
            ++t.slow_accesses;
            if(!t.executing)++t.host_accesses;
            else if(cached.generation!=t.scalar_generation)++t.epoch_misses;
            else if(cached.page!=page)++t.page_collisions;
            else ++t.new_permissions;
        }
        transfer_access(address,length,writing);auto* mapped=region(address,length);
        if(!mapped || (writing && !loading && !(mapped->permission&2)))throw std::runtime_error(std::string(writing?"invalid guest write at ":"unmapped guest read at ")+hex(address));
        if(writing && !loading)for(auto& m:modules)if(address>=m.base && u64(address)<u64(m.base)+m.data_start)throw std::runtime_error("write to read-only module section at "+hex(address));
        // Permissions/loans are page-aligned. A CPU slice holds the metadata read
        // lock throughout Run. Every completed metadata writer changes its
        // generation, invalidating cached checks before the next CPU slice.
        // Unchanged mappings can reuse successful checks across CPU slices.
        // Partial mapping/module boundary pages use the ordinary checks instead.
        bool whole=page>=mapped->base && u64(page)+4096<=u64(mapped->base)+(mapped->base==HeapBase?heap_size:mapped->size);
        if(writing && !loading)for(auto& m:modules)if(page<m.base+m.data_start && u64(page)+4096>m.base)whole=false;
        if(use && whole){
            if(cached.generation!=t.scalar_generation || cached.page!=page)cached={t.scalar_generation,page,mapped->data+page-mapped->base,0};
            cached.checked|=access;
        }
        return mapped->data+address-mapped->base;
    }
    [[gnu::always_inline]] uint8_t* scalar_pointer(ThreadState& t,u32 address,size_t length,bool writing){
        u32 page=address&~4095u,offset=address&4095u;unsigned access=writing?2:1;
        auto& cached=t.scalar_pages[((page>>12)^(page>>18))&scalar_page_mask];
        if(scalar_cache && t.executing && length<=4096-offset && cached.generation==t.scalar_generation && cached.page==page && (cached.checked&access))return cached.data+offset;
        return checked_scalar_pointer(t,address,length,writing);
    }
    template<class T>[[gnu::always_inline]] T scalar_read(ThreadState& t,u32 a){
        auto* p=scalar_pointer(t,a,sizeof(T),false);
        if(uintptr_t(p)%std::atomic_ref<T>::required_alignment==0)return std::atomic_ref<T>(*reinterpret_cast<T*>(p)).load(std::memory_order_relaxed);
        T value;memcpy(&value,p,sizeof(value));return value;
    }
    template<class T>[[gnu::always_inline]] void scalar_write(ThreadState& t,u32 a,T value){
        auto* p=scalar_pointer(t,a,sizeof(T),true);
        if(uintptr_t(p)%std::atomic_ref<T>::required_alignment==0)std::atomic_ref<T>(*reinterpret_cast<T*>(p)).store(value,std::memory_order_relaxed);
        else memcpy(p,&value,sizeof(value));
    }
    template<class T>T read(u32 a){auto& t=thread();std::optional<GuestMemoryRead> lock;if(!t.executing)lock.emplace(memory_mutex);return scalar_read<T>(t,a);}
    template<class T>void write(u32 a,T value){auto& t=thread();std::optional<GuestMemoryRead> lock;if(!t.executing)lock.emplace(memory_mutex);scalar_write<T>(t,a,value);}
    u32 guest_address(const void* pointer){
        std::optional<GuestMemoryRead> lock;if(!thread().executing)lock.emplace(memory_mutex);
        uintptr_t p=reinterpret_cast<uintptr_t>(pointer);
        for(auto& [base,r]:regions)if(p>=uintptr_t(r->data) && p<uintptr_t(r->data)+r->size){
            u32 address=base+(p-uintptr_t(r->data));
            try{transfer_access(address,1,false);}catch(const std::runtime_error&){continue;}
            if(r->permission&1)return address;
        }
        throw std::runtime_error("host callback pointer is not guest-backed");
    }
    u32 guest_call_at(u32 target,std::array<u32,4> args,std::span<const u32> stack_args={}){
        auto& event=thread().event;
        auto saved=regs();auto ext=extregs();auto cpsr=this->cpsr(),fpscr=this->fpscr();
        if(!target)throw std::runtime_error("null ARM32 callback");
        call(target,args,stack_args);u32 value=regs()[0];regs()=saved;extregs()=ext;
        set_cpsr(cpsr);set_fpscr(fpscr);event=Event::None;return value;
    }
    u32 guest_callback(const char* name,std::array<u32,4> args){
        u32 target=lookup(name);if(!target)throw std::runtime_error(std::string("ARM32 callback export missing: ")+name);
        return guest_call_at(target,args);
    }
    u32 original_export(const char* name){
        auto it=original_exports.find(name);if(it!=original_exports.end())return it->second;
        throw std::runtime_error(std::string("original ARM32 export missing: ")+name);
    }
    static void command_memory_callback(NVNcommandBuffer* buffer,NVNcommandBufferMemoryEvent event,size_t size,void* user){
        auto& runtime=*static_cast<Runtime*>(user);
        if(runtime.thread().executing)throw std::runtime_error("ARM32 inline command unexpectedly invoked guest allocation callback");
        u32 guest=runtime.nvn_guest_object(buffer);
        CommandCallback callback;{std::lock_guard<ObjectMutex> lock(runtime.object_mutex);callback=runtime.command_callbacks.at(guest);}
        if(size>UINT32_MAX)throw std::runtime_error("ARM32 command callback size exceeds ABI");
        runtime.guest_call_at(callback.function,{guest,u32(event),u32(size),callback.data});
    }
    static void foreign_thread_entry(u64 entry,u64 argument,u64 stack){callback_runtime->worker(entry,argument,stack);}
    void worker(u64 entry,u64 argument,u64 stack){
        ThreadState state;state.serial=next_thread.fetch_add(1);state.stack_top=stack;u32 slot;
        {
            std::lock_guard<GuestMemoryMutex> lock(memory_mutex);
            if(free_thread_locals.empty())slot=next_thread_local++;else{slot=free_thread_locals.back();free_thread_locals.pop_back();}
            if(slot>=4096)throw std::runtime_error("ARM32 thread-local region space exhausted");
            state.ro=ThreadLocalBase+slot*4096;map(state.ro,4096,3,"thread local region");
        }
        if(audio_cpu && argument==audio.thread_type){state.core=audio_cpu.get();state.core_index=3;}
        else{u64 native[32]{};if(host.thread_svc && host.thread_svc(0x10,native))state.core_index=native[0];
            if(state.core_index>=3)throw std::runtime_error("invalid ARM32 guest CPU index");
            state.core=state.core_index?worker_cpus[state.core_index-1].get():cpu.get();
            if(!state.core)throw std::runtime_error("ARM32 guest CPU is unavailable");}
        local_thread=&state;
        struct Cleanup{Runtime& runtime;u32 slot;~Cleanup(){
            std::lock_guard<GuestMemoryMutex> lock(runtime.memory_mutex);
            runtime.regions.erase(ThreadLocalBase+slot*4096);runtime.free_thread_locals.push_back(slot);local_thread=nullptr;
        }} cleanup{*this,slot};
        log("ARM32 worker starts: entry="+hex(entry)+" stack="+hex(stack)+" context="+std::to_string(state.serial)+" virtual CPU="+std::to_string(state.core_index));
        try{call(entry,{u32(argument),0,0,0});}
        catch(const std::exception& e){log(std::string("[RED] ARM32 worker failed: ")+e.what());wait_if_paused();std::_Exit(1);}
    }
    static u32 event_create(void* ev,int clear,int signaled){
        return callback_runtime->guest_callback("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb",{callback_runtime->guest_address(ev),u32(clear),u32(signaled),0});
    }
    static u32 event_writable(const void* ev){
        return callback_runtime->guest_callback("_ZN2nn2os30GetWritableHandleOfSystemEventEPKNS0_15SystemEventTypeE",{callback_runtime->guest_address(ev),0,0,0});
    }
    u32 object_token(void* value,const std::string& kind){
        std::lock_guard<ObjectMutex> lock(object_mutex);
        if(!value)return 0;
        auto key=std::make_pair(value,kind);
        if(auto it=tokens_by_native_object.find(key);it!=tokens_by_native_object.end())
            return it->second;
        if(next_object>=NvnCallBase)throw std::runtime_error("ARM32 native-object token space exhausted");
        u32 token=next_object;next_object+=16;
        native_objects.emplace(token,NativeObject{value,kind});
        tokens_by_native_object.emplace(std::move(key),token);
        return token;
    }
    void forget_native_object(u32 token){
        auto it=native_objects.find(token);
        if(it==native_objects.end())return;
        tokens_by_native_object.erase({it->second.pointer,it->second.kind});
        native_objects.erase(it);
    }
    void* native_object(u32 token,const std::string& kind){
        std::lock_guard<ObjectMutex> lock(object_mutex);
        auto it=native_objects.find(token);
        if(it==native_objects.end() || it->second.kind!=kind)throw std::runtime_error("invalid ARM32 native object: "+kind+" "+hex(token));
        return it->second.pointer;
    }
    void* pointer(u32 address,size_t length,bool writable){
        const bool executing=thread().executing;
        std::optional<GuestMemoryRead> lock;if(!executing)lock.emplace(memory_mutex);
        if(!address && !length)return nullptr;
        // The mapping lock protects the direct-page epoch. A deferred host
        // adapter may also reuse an already published epoch under an outer
        // read lock. Nested readers may be inside a metadata writer, so
        // they must use the ordinary checks even if the epoch still matches.
        if(direct_memory && length && length<=4096-(address&4095u) &&
            (executing || (lock->owns && direct_generation.load(std::memory_order_acquire)==memory_mutex.generation()))){
            auto* data=(*(writable?direct_writes:direct_reads))[address>>12];
            if(data)return data+(address&4095u);
        }
        transfer_access(address,length,writable);
        auto* r=region(address,length);
        if(!r || (writable && !(r->permission&2)))throw std::runtime_error("invalid ARM32 host-adapter buffer at "+hex(address));
        if(writable)for(auto& m:modules)if(u64(address)<u64(m.base)+m.data_start && u64(address)+length>m.base)throw std::runtime_error("host-adapter write to read-only module");
        return r->data+(address-r->base);
    }
    std::string string(u32 a){std::string s;for(size_t n=0;n<(1<<20);n++){char c=read<char>(a+n);if(!c)return s;s+=c;}throw std::runtime_error("unterminated guest string");}
    void dump_fault_memory(){
        const char* destination=getenv("DM_ARM32_FAULT_DIR");if(!destination || !*destination)return;
        // Opt-in local RAM snapshots for pointer provenance. These are game data,
        // never source fixtures: keep them beside the user's original inputs.
        GuestMemoryRead metadata(memory_mutex);std::filesystem::create_directories(destination);
        std::set<u32> saved;std::vector<u32> todo;
        auto add=[&](u32 address){u32 page=address&~4095u;if(address>=HeapBase && address<ReturnPC && saved.size()<64 && saved.insert(page).second && region(page,4096))todo.push_back(page);};
        for(auto value:regs())add(value);
        for(size_t i=0;i<todo.size();i++){
            u32 page=todo[i];auto* memory=region(page,4096);std::array<uint8_t,4096> bytes{};memcpy(bytes.data(),memory->data+page-memory->base,4096);
            std::ofstream f(std::filesystem::path(destination)/(hex(page)+".ram"),std::ios::binary);f.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            // Follow the stack's first-level pointers only; bounded local dumps.
            if(page==(regs()[13]&~4095u))for(size_t off=regs()[13]-page;off+4<=bytes.size();off+=4){u32 value;memcpy(&value,bytes.data()+off,4);add(value);}
        }
        log("ARM32 local fault RAM snapshot: "+std::string(destination));
    }
    void fail(const std::string& message){
        auto& fault=thread().fault;
        if(fault.empty()){
            fault=message;
            // Diagnostic stop, like pausing guest threads in a debugger: queued
            // Metal work and the native UI can complete; no failing call resumes.
            if(pause_on_fault && !paused.exchange(true))log("[RED] ARM32 paused on fault: "+message+" (native UI remains available)");
            if(cpu){auto& r=regs();log("ARM32 fault state pc="+hex(r[15])+" lr="+hex(r[14])+" sp="+hex(r[13]));
                for(unsigned i=0;i<13;i++)log("r"+std::to_string(i)+"="+hex(r[i]));
                for(unsigned i=0;i<8;i++)log("s"+std::to_string(i)+"="+hex(extregs()[i]));
                try{dump_fault_memory();}catch(const std::exception& e){log(std::string("ARM32 fault RAM snapshot failed: ")+e.what());}
                unsigned printed=0;
                for(u32 off=0;off<2048 && printed<32;off+=4){
                    auto* stack=region(r[13]+off,4);if(!stack)break;u32 value;memcpy(&value,stack->data+r[13]+off-stack->base,4);
                    for(auto& m:modules)if(value>=m.base && u64(value)<u64(m.base)+m.text){log("ARM32 fault stack +"+hex(off)+": "+m.name+"+"+hex(value-m.base));printed++;break;}
                }}
        }
        if(cpu)halt();
    }
    u32 lookup(const std::string& name,const Module* local=nullptr){
        auto it=globals.find(name);return it==globals.end()?0:it->second;
    }
    void load_modules(){
        std::ifstream npdm_file(root+"/main.npdm",std::ios::binary);
        if(npdm_file){auto npdm=file(root+"/main.npdm");if(npdm.size()<0x20 || memcmp(npdm.data(),"META",4) || (npdm[12]&15)!=4)throw std::runtime_error("runtime supports ARM32 address space without alias only");memcpy(&system_resource,npdm.data()+0x14,4);main_priority=(uint8_t)npdm[14];}

        std::ifstream list(root+"/modules.tsv");if(!list)throw std::runtime_error("missing ARM32 module manifest");
        std::string line;
        while(std::getline(list,line)){
            if(line.empty()||line[0]=='#')continue;
            std::istringstream in(line);Module m{};u64 base,text,data,bss;
            if(!(in>>m.name>>base>>text>>data>>bss>>m.image_hash>>m.object_hash)||m.name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_")!=std::string::npos)throw std::runtime_error("invalid module manifest");
            if(base>UINT32_MAX||text>UINT32_MAX||data>UINT32_MAX)throw std::runtime_error("module layout exceeds ARM32");
            in>>m.expected_blocks;cached_total+=m.expected_blocks;
            m.base=base;m.text=text;m.data_start=data;m.bss=bss;
            if(m.image_hash.size()!=64||m.object_hash.size()!=64||sha256(root+"/"+m.name+".image")!=m.image_hash||sha256(root+"/"+m.name+".a32obj")!=m.object_hash)throw std::runtime_error("ARM32 module/cache hash mismatch: "+m.name);
            auto image=file(root+"/"+m.name+".image");m.image_size=image.size();
            if(m.name=="sdk" && host.sdk_image)host.sdk_image(image.data(),image.size());
            if(m.text>m.data_start||m.data_start>image.size())throw std::runtime_error("invalid module sections");
            m.memory=&map(m.base,image.size()+m.bss,7,m.name);memcpy(m.memory->data,image.data(),image.size());
            u32 mod0=read<u32>(m.base+4);if(read<u32>(m.base+mod0)!=0x30444f4d)throw std::runtime_error("missing MOD0");
            u64 dyn=u64(m.base)+mod0+read<int32_t>(m.base+mod0+4);
            for(size_t i=0;i<4096;i++,dyn+=8){u32 tag=read<u32>(dyn);if(!tag)break;m.dynamic[tag]=read<u32>(dyn+4);if(i==4095)throw std::runtime_error("unterminated dynamic table");}
            if(m.dynamic[11]!=16 || !m.dynamic[4] || !m.dynamic[6] || !m.dynamic[5])throw std::runtime_error("invalid ELF32 dynamic metadata");
            u32 count=read<u32>(m.base+m.dynamic[4]+4);if(count>image.size()/16)throw std::runtime_error("invalid ELF32 symbol count");
            for(u32 i=0;i<count;i++){u32 at=m.base+m.dynamic[6]+16*i;Module::Symbol s;u32 name=read<u32>(at);s.value=read<u32>(at+4);s.size=read<u32>(at+8);s.info=read<uint8_t>(at+12);s.other=read<uint8_t>(at+13);s.section=read<uint16_t>(at+14);s.name=string(m.base+m.dynamic[5]+name);m.symbols.push_back(std::move(s));}
            modules.push_back(std::move(m));
        }
        if(modules.empty())throw std::runtime_error("empty module manifest");
        // The manifest records offline cache addresses, not Horizon's lookup
        // order. In particular the compiler historically put sdk before subsdk0.
        // Preserve all cached addresses but resolve main, subsdks, then sdk,
        // just like the native loader. A subsdk may provide its own codec or
        // allocator implementation with the same exported name as sdk.
        std::stable_sort(modules.begin(),modules.end(),[](const Module& a,const Module& b){
            auto rank=[](const std::string& name){return name=="main"?0:name=="sdk"?2:1;};
            int ra=rank(a.name),rb=rank(b.name);
            if(ra!=rb)return ra<rb;
            if(ra!=1)return false;
            // Match profile_guess.load_order: compare decimal module indices,
            // not their spellings (subsdk2 precedes subsdk10). Compare digit
            // strings without integer overflow, retaining stable equal keys.
            auto index=[](std::string_view name){
                if(!name.starts_with("subsdk"))return std::string_view{};
                name.remove_prefix(6);
                if(name.find_first_not_of("0123456789")!=std::string_view::npos)
                    return std::string_view{};
                auto first=name.find_first_not_of('0');
                return first==std::string_view::npos?std::string_view{}:name.substr(first);
            };
            auto ia=index(a.name),ib=index(b.name);
            return ia.size()!=ib.size()?ia.size()<ib.size():ia<ib;
        });
        std::set<std::string> strong;
        // Match the original linear lookup exactly: first defined symbol in
        // module order, including local/weak definitions. Build before any
        // guest thread runs, and never mutate the index afterwards.
        for(auto& m:modules)for(auto& symbol:m.symbols)if(symbol.section)
            original_exports.try_emplace(symbol.name,m.base+symbol.value);
        for(auto& m:modules)for(auto& symbol:m.symbols)if(symbol.section && (symbol.info>>4)!=0){
            if((symbol.info>>4)==2){globals.emplace(symbol.name,m.base+symbol.value);}
            else if(strong.insert(symbol.name).second)globals[symbol.name]=m.base+symbol.value;
        }
        for(size_t i=0;i<std::size(ServiceBindings);i++) {
            auto& binding=ServiceBindings[i];
            bool original=binding.adapter==ServiceAdapter::AudioWorkSize || binding.adapter==ServiceAdapter::AudioOpen || binding.adapter==ServiceAdapter::AudioInit || binding.adapter==ServiceAdapter::AudioConfig || binding.adapter==ServiceAdapter::AudioClose || binding.adapter==ServiceAdapter::AudioExecute;
            bool memory=binding.adapter>=ServiceAdapter::MemoryCopy;
            if(memory && !native_memory)continue;
            if(binding.adapter==ServiceAdapter::MovieDecoder && !host.movie_backend)continue;
            const bool glslc=binding.adapter==ServiceAdapter::GlslcCompile;
            if(glslc){
                if(!host.glslc_save || !glslc_capture || !*glslc_capture)continue;
                glslc_compile=lookup(binding.name);
                if(!glslc_compile)continue;
                log(std::string("glslc: run-time compile outputs are saved to ")+glslc_capture);
            }
            if(globals.count(binding.name)){
                auto fn=host.forced_symbol?host.forced_symbol(binding.native_name?binding.native_name:binding.name):nullptr;
                if(!fn && !original && !memory && !glslc)continue;
                service_functions[i]=fn;service_active[i]=true;globals[binding.name]=ReturnPC+0x100+8*i;
                log(std::string("ARM32 service adapter: ")+binding.name);
            }
        }
        for(auto& m:modules){u64 count=0;for(auto [start,length]:{std::pair{m.dynamic[17],m.dynamic[18]},std::pair{m.dynamic[23],m.dynamic[2]}}){
            if(length%8)throw std::runtime_error("invalid ELF32 relocation table");
            for(u32 at=start;at<start+length;at+=8){u32 dest=m.base+read<u32>(m.base+at),info=read<u32>(m.base+at+4),type=info&255,index=info>>8,A=read<u32>(dest),value=0;
                if(type==0)continue;
                if(type==23)value=m.base+A;
                else if(type==2||type==21||type==22){if(index>=m.symbols.size())throw std::runtime_error("bad relocation symbol index");auto& s=m.symbols[index];
                    u32 S=(s.section && ((s.info>>4)==0 || (s.other&3)!=0))?m.base+s.value:lookup(s.name);
                    if(!S && (s.info>>4)!=2)throw std::runtime_error("unresolved ARM32 import "+s.name);
                    value=type==2?S+A:S;
                }else throw std::runtime_error("unsupported ARM32 relocation "+std::to_string(type));
                write(dest,value);count++;
            }
        }log(m.name+": applied "+std::to_string(count)+" ELF32 relocations");}
    }
    void make_cpu(){
        log(std::string("ARM32 core scheduler: ")+(targeted_scheduler?(semaphore_handoff?"targeted semaphore FIFO":"targeted condition FIFO"):"broadcast ticket FIFO")+"; instruction quantum="+std::to_string(CpuQuantum));
        auto& stack=map(StackBase,8<<20,3,"main stack");(void)stack;
        map(ThreadLocalBase,4096,3,"main thread local region");
        map(ObjectTokenBase,ObjectTokenSpan,1,"native object tokens");
        map(NvnCallBase,65536,5,"NVN call adapters");
        map(WebEventBase,4096,3,"host applet guest event storage");
        auto& trampoline=map(ReturnPC,4096,5,"host return callbacks");
        for(unsigned i=0;i<6;i++){u32 code[]={0xefffff00u+i,0xe12fff1e};memcpy(trampoline.data+i*16,code,8);}
        for(size_t i=0;i<service_functions.size();i++)if(service_active[i]) {
            u32 code[]={0xefff0100u+u32(i),0xe12fff1e};memcpy(trampoline.data+0x100+8*i,code,8);
        }
        Dynarmic::A32::UserConfig conf{};conf.callbacks=this;conf.global_monitor=&monitor;
        if(direct_memory){
            direct_reads=std::make_unique<DirectPages>();direct_writes=std::make_unique<DirectPages>();
            conf.callback_read_pages=direct_reads.get();conf.callback_write_pages=direct_writes.get();
            log("ARM32 checked direct-memory trampolines enabled; original offline blocks reused");
        }

        conf.coprocessor_mask=(1<<10)|(1<<11)|(1<<15);conf.code_cache_size=128<<20;
        cpu=std::make_unique<Dynarmic::A32::Jit>(conf);main_thread.core=cpu.get();main_thread.rw=0;main_thread.ro=ThreadLocalBase;
        for(auto& m:modules)import(m.name);
        if(host.thread_backend)for(unsigned index=1;index<3;index++){
            conf.processor_id=index;worker_cpus[index-1]=std::make_unique<Dynarmic::A32::Jit>(conf);
            for(auto& m:modules)import(m.name,worker_cpus[index-1].get());
            log("ARM32 guest virtual CPU "+std::to_string(index)+" ready with reused cached blocks");
        }
        if(host.pcm_open){
            conf.processor_id=3;audio_cpu=std::make_unique<Dynarmic::A32::Jit>(conf);
            for(auto& m:modules){if(sha256(root+"/"+m.name+".a32obj")!=m.object_hash)throw std::runtime_error("ARM32 audio core cache hash mismatch");import(m.name,audio_cpu.get());}
            log("ARM32 audio core ready: original cached blocks reused on its own virtual CPU");
        }
        loading=false;
    }
    void import(const std::string& name,Dynarmic::A32::Jit* secondary=nullptr){
        std::ifstream f(root+"/"+name+".a32obj",std::ios::binary);char magic[8];if(!f.read(magic,8)||memcmp(magic,"NXA32OB1",8)||number(f)!=1)throw std::runtime_error("invalid cached ARM32 object");
        u64 n=0;
        while(f.peek()!=EOF){Dynarmic::A32::OfflineBlock block;block.descriptor=number(f);block.end_descriptor=number(f);u64 size=number(f),rels=number(f),links=number(f);
            if(size>4<<20||rels>1<<20||links>1<<20)throw std::runtime_error("oversized cache record");
            block.code.resize(size);if(!f.read((char*)block.code.data(),size))throw std::runtime_error("truncated cached code");
            for(u64 i=0;i<rels;i++){auto off=number(f),target=number(f);if(target>=40)throw std::runtime_error("invalid runtime relocation target");block.relocations.push_back({(int64_t)off,(u32)target});}
            for(u64 i=0;i<links;i++){Dynarmic::A32::OfflineBlock::Link link;link.descriptor=number(f);u64 count=number(f);if(count>1<<20)throw std::runtime_error("invalid block-link count");for(u64 j=0;j<count;j++){auto off=number(f),type=number(f);if(type>1)throw std::runtime_error("invalid block relocation type");link.relocations.push_back({(int64_t)off,(u32)type});}block.links.push_back(std::move(link));}
            (secondary?secondary:cpu.get())->ImportBlock(block);n++;if(!secondary && cached_total && n%8192==0)host.progress("Linking cached ARM32 blocks",imported+n,cached_total);
        }
        for(auto& m:modules)if(m.name==name && m.expected_blocks && m.expected_blocks!=n)throw std::runtime_error("cached block count differs from manifest");
        if(!secondary)imported+=n;log(name+": linked "+std::to_string(n)+" cached blocks"+(secondary?" (secondary CPU)":""));
    }
    void prepare(){load_modules();make_cpu();log("ARM32 runtime ready: "+std::to_string(imported)+" cached blocks, no recompilation");}
    void call(u32 address,std::array<u32,4> args={},std::span<const u32> stack_args={}){
        auto& t=thread();auto& call_depth=t.call_depth;auto& fault=t.fault;auto& event=t.event;
        auto& remaining=t.remaining;auto& pending_service=t.pending_service;auto& pending_nvn=t.pending_nvn;
        u32 stack_top=call_depth?regs()[13]-0x100:t.stack_top;
        struct Depth {unsigned& n;Depth(unsigned& v):n(v){n++;}~Depth(){n--;}} depth(call_depth);
        auto& r=regs();r.fill(0);r[13]=stack_top;r[14]=ReturnPC;r[15]=address&~1u;
        for(int i=0;i<4;i++)r[i]=args[i];set_cpsr(0x10|(address&1?0x20:0));set_fpscr(0);
        if(stack_args.size()>32)throw std::runtime_error("ARM32 callback stack arguments exceed reserved space");
        for(size_t i=0;i<stack_args.size();i++)write<u32>(stack_top+4*i,stack_args[i]);
        event=Event::None;
        for(;;){
            if(!fault.empty())throw std::runtime_error(fault);
            remaining=CpuQuantum;run_slice();
            if(!fault.empty())throw std::runtime_error(fault);
            if(event==Event::Return)return;
            if(event==Event::AudioLoop){event=Event::None;audio_loop();continue;}
            if(event==Event::MovieLoop){event=Event::None;movie_loop();continue;}
            if(event==Event::Kernel){event=Event::None;dispatch_svc(t.pending_kernel);continue;}
            if(event==Event::HostService){event=Event::None;if(pending_nvn)invoke_nvn(pending_service);else invoke_service(pending_service);continue;}
            if(event==Event::Initializers){
                // Horizon initializes dependencies before their consumers.
                for(auto it=modules.rbegin();it!=modules.rend();++it){
                    if(it->dynamic[12]){log(it->name+": DT_INIT");guest_call_at(it->base+it->dynamic[12],{});}
                }
                event=Event::None;
            }
            if(event==Event::Finalizers){
                for(auto& module:modules){
                    if(module.dynamic[13]){log(module.name+": DT_FINI");guest_call_at(module.base+module.dynamic[13],{});}
                }
                event=Event::None;
            }
        }
    }
    void boot(){
        callback_runtime=this;
        if(cached_cpu_maps)log("ARM32 cached CPU-map conversions enabled; native queries and mapping/object invalidation retained");
        if(executor_scheduler){
            for(auto& executor:core_executors)executor=std::make_unique<CoreExecutor<ThreadState>>([this](ThreadState& state){
                auto* previous=local_thread;local_thread=&state;state.remaining=CpuQuantum;
                try{run_cpu_slice(true);}catch(...){state.executing=false;local_thread=previous;throw;}
                local_thread=previous;
                return state.event!=Event::None || !state.fault.empty();
            });
            log("ARM32 CPU execution: cooperative core executors; native services stay on their submitting threads");
        }
        if(host.init_thread){main_handle=host.init_thread();u64 regs[32]={main_handle,main_priority};if(host.thread_svc)host.thread_svc(0x0d,regs);}
        if(host.system_event_backend)host.system_event_backend(event_create,event_writable);
        if(host.thread_backend)host.thread_backend(foreign_thread_entry);
        if(host.movie_backend)movie_init_backend();
        // Newer SDKs take a fifth argument: rtld's finalizer callback, passed on the stack.
        const u32 start_with_finalizers=lookup("_ZN2nn4init5StartEjjPFvvES2_S2_");
        const u32 start=start_with_finalizers ? start_with_finalizers : lookup("_ZN2nn4init5StartEjjPFvvES2_");
        if(!start)throw std::runtime_error("SDK has no supported ARM32 Start ABI");
        log("Entering original ARM32 nn::init::Start");
        const std::array<u32,1> stack_args{CallbackC};
        call(start,{main_handle,0,CallbackA,CallbackB},start_with_finalizers ? std::span<const u32>(stack_args) : std::span<const u32>{});
        log("ARM32 Start returned r0="+hex(regs()[0]));
    }
    std::optional<u32> MemoryReadCode(u32 a)override{
        code_reads++;try{for(auto& m:modules)if(a>=m.base && u64(a)+4<=u64(m.base)+m.text){module_code_reads++;return read<u32>(a);}
            if(a>=NvnCallBase && u64(a)+4<=u64(NvnCallBase)+65536)return read<u32>(a);
            if(a>=ReturnPC && u64(a)+4<=u64(ReturnPC)+4096)return read<u32>(a);
        }catch(const std::exception& e){fail(e.what());}return std::nullopt;
    }
// CPU callbacks already hold the mapping read lock. Keep their hot path
// in the callback and reuse one thread lookup, instead of rebuilding optional
// lock state or looking up TLS again in a second out-of-line function.
#define READ(N,T) T MemoryRead##N(u32 a)override{try{auto& t=thread();if(profile_memory){++t.callback_reads;t.unaligned_reads+=(a&(sizeof(T)-1))!=0;t.cross_page_reads+=(a&4095u)+sizeof(T)>4096;}return inline_scalar_callbacks && t.executing?scalar_read<T>(t,a):read<T>(a);}catch(const std::exception& e){fail(e.what());return 0;}}
    READ(8,uint8_t) READ(16,uint16_t) READ(32,uint32_t) READ(64,uint64_t)
#undef READ
#define WRITE(N,T) void MemoryWrite##N(u32 a,T v)override{try{auto& t=thread();if(profile_memory){++t.callback_writes;t.unaligned_writes+=(a&(sizeof(T)-1))!=0;t.cross_page_writes+=(a&4095u)+sizeof(T)>4096;}if(!t.fault.empty())return;if(inline_scalar_callbacks && t.executing)scalar_write<T>(t,a,v);else write(a,v);}catch(const std::exception& e){fail(e.what());}} \
    bool MemoryWriteExclusive##N(u32 a,T v,T expected)override{try{auto* p=static_cast<T*>(pointer(a,sizeof(T),true));if(uintptr_t(p)%alignof(T))throw std::runtime_error("unaligned ARM32 exclusive access");std::atomic_ref<T> value(*p);return value.compare_exchange_strong(expected,v);}catch(const std::exception& e){fail(e.what());return false;}}
    WRITE(8,uint8_t) WRITE(16,uint16_t) WRITE(32,uint32_t) WRITE(64,uint64_t)
#undef WRITE
    void InterpreterFallback(u32 pc,size_t)override{fail("Interpreter fallback required at "+hex(pc));}
    void ExceptionRaised(u32 pc,Dynarmic::A32::Exception e)override{fail("ARM32 exception "+std::to_string(int(e))+" at "+hex(pc));}
    void AddTicks(u64 n)override{auto& t=thread();t.slice_ticks+=n;t.remaining=n>=t.remaining?0:t.remaining-n;}
    u64 GetTicksRemaining()override{return thread().remaining;}
    u64 GetCNTPCT()override{return host.clock_ns()*12/625;}
    static constexpr u64 nvn_tag(std::string_view name){u64 tag=14695981039346656037ull;for(unsigned char c:name){tag^=c;tag*=1099511628211ull;}return tag;}
    static bool nvn_inline_state(std::string_view name){
        // These native implementations only read/write CPU state records. They
        // neither change guest mappings, wait for GPU work nor call guest code.
        // Command-buffer operations retain deferred dispatch: recording can call
        // the game's memory callback and must be allowed to reenter the CPU.
        for(auto prefix:{"nvnVertexAttribState","nvnVertexStreamState","nvnBlendState","nvnColorState","nvnChannelMaskState","nvnPolygonState","nvnDepthStencilState","nvnMultisampleState","nvnTextureView"})if(name.starts_with(prefix))return true;
        // Pure handle and memory-usage queries do not record commands.
        // BufferGetAddress may mark a virtual pool's address as taken, but
        // neither remaps guest CPU memory nor invokes a guest callback.
        for(auto query:{"nvnBufferGetAddress","nvnDeviceGetTextureHandle","nvnDeviceGetImageHandle","nvnDeviceGetTexelFetchHandle",
            "nvnCommandBufferGetCommandMemorySize","nvnCommandBufferGetCommandMemoryUsed","nvnCommandBufferGetCommandMemoryFree",
            "nvnCommandBufferGetControlMemorySize","nvnCommandBufferGetControlMemoryUsed","nvnCommandBufferGetControlMemoryFree"})
            if(name==query)return true;
        return false;
    }
    static bool nvn_single_record(std::string_view name){
        // Each listed native implementation emits at most one record, at
        // most 256 bytes (including header/alignment). No other path invokes
        // a callback. Variable-count recording and EndRecording stay deferred.
        for(auto n:{"nvnCommandBufferBindBlendState","nvnCommandBufferBindColorState",
            "nvnCommandBufferBindChannelMaskState","nvnCommandBufferBindMultisampleState",
            "nvnCommandBufferBindPolygonState","nvnCommandBufferBindDepthStencilState",
            "nvnCommandBufferBindVertexAttribState","nvnCommandBufferBindVertexStreamState",
            "nvnCommandBufferBindVertexBuffer","nvnCommandBufferBindUniformBuffer",
            "nvnCommandBufferBindTexture","nvnCommandBufferSetBlendColor",
            "nvnCommandBufferSetPolygonOffsetClamp","nvnCommandBufferDrawElementsInstanced",
            "nvnCommandBufferDrawArrays","nvnCommandBufferDrawArraysInstanced"})
            if(name==n)return true;
        return false;
    }
    static bool nvn_callback_free_lifecycle(std::string_view name){
        // These native operations only initialize/retire CPU metadata or
        // configure recording storage. Installing a callback does not call it.
        // EndRecording, AddCommandMemory and arbitrary recording stay deferred.
        for(auto n:{"nvnCommandBufferInitialize","nvnCommandBufferFinalize",
            "nvnCommandBufferSetMemoryCallback","nvnCommandBufferSetMemoryCallbackData",
            "nvnCommandBufferBeginRecording","nvnCommandBufferAddControlMemory"})
            if(name==n)return true;
        return false;
    }
    u32 nvn_function(const std::string& name,void* function){
        std::lock_guard<GuestMemoryMutex> memory_lock(memory_mutex);std::lock_guard<ObjectMutex> lock(object_mutex);
        if(!function)return 0;
        for(size_t i=0;i<nvn_functions.size();i++)if(nvn_functions[i].name==name)return NvnCallBase+8*i;
        if(nvn_functions.size()>=8192)throw std::runtime_error("ARM32 NVN function table exhausted");
        u32 index=nvn_functions.size();unsigned cpu_map=name=="nvnMemoryPoolMap"?1:name=="nvnBufferMap"?2:0;
        // BufferMap/MemoryPoolMap return existing CPU-accessible backing; neither
        // maps guest memory, synchronizes the GPU, or invokes guest callbacks.
        nvn_functions.push_back({name,function,false,nvn_tag(name),nvn_inline_state(name)||(inline_buffer_map && cpu_map)||(inline_lifecycle && nvn_callback_free_lifecycle(name)),cpu_map,index,nvn_single_record(name)});
        if(cpu_map && profile_buffer_map)log("ARM32 CPU map name="+name+" trampoline="+hex(NvnCallBase+8*index)+" inline="+std::to_string(inline_buffer_map));
        u32 code[]={0xeffe0000u+index,0xe12fff1e};
        memcpy(regions.at(NvnCallBase)->data+8*index,code,8);
        // Entries never move or disappear; publish only after the trampoline and
        // immutable binding are complete. The map fast path need not inspect a
        // concurrently growing deque or acquire its lookup lock on every SVC.
        nvn_entries[index].store(&nvn_functions.back(),std::memory_order_release);
        return NvnCallBase+8*index;
    }
    void* nvn_object(u32 guest,std::string_view kind,size_t size,bool create=false){
        if(!guest)return nullptr;
        // The host's tex_t fits the smallest NVNtexture (0x80). Keep its opaque
        // representation in guest backing: games copy and compare whole texture
        // objects by value, including a zero-initialized destination before use.
        if(kind=="texture")return pointer(guest,0x80,true);
        if(kind=="sampler")return pointer(guest,0x30,true);
        pointer(guest,4,true);std::lock_guard<ObjectMutex> lock(object_mutex);auto it=nvn_objects.find(guest);
        if(create)++nvn_object_generation;
        if(it==nvn_objects.end()){
            if(!create)throw std::runtime_error("ARM32 NVN object not initialized: "+std::string(kind));
            it=nvn_objects.emplace(guest,NvnObject{std::string(kind),std::vector<uint64_t>((size+7)/8)}).first;
            nvn_object_addresses.emplace(it->second.memory.data(),guest);
        }
        // Initialize/SetDefaults starts a new opaque object's lifetime. Stack and
        // allocator storage can have held any finalized NVN object before it.
        if(it->second.kind!=kind && create){
            NvnObject replacement{std::string(kind),std::vector<uint64_t>((size+7)/8)};
            nvn_object_addresses.erase(it->second.memory.data());
            it->second=std::move(replacement);
            nvn_object_addresses.emplace(it->second.memory.data(),guest);
        }
        if(it->second.kind!=kind)throw std::runtime_error("ARM32 NVN object type mismatch: expected "+std::string(kind)+", found "+it->second.kind);
        return it->second.memory.data();
    }
    template<class T>T* nvn_typed(u32 address,const char* kind,bool create=false){return static_cast<T*>(nvn_object(address,kind,sizeof(T),create));}
    struct CpuMapMutation {
        // Pool/buffer Initialize, Finalize and MapVirtual cannot change native
        // backing while a cached map query uses it. These adapters do not call
        // guest code. Acquire metadata before the registry, as CPU readers do.
        std::optional<GuestMemoryRead> metadata;
        std::unique_lock<ObjectMutex> objects;
        CpuMapMutation(Runtime& r):objects(r.object_mutex,std::defer_lock){
            if(r.cached_cpu_maps){if(!r.thread().executing)metadata.emplace(r.memory_mutex);objects.lock();}
        }
    };
    void profile_cpu_map(unsigned kind){
        auto& t=thread();
        if(profile_buffer_map && ++t.cpu_map_calls[kind-1]%65536==0)
            log(std::string("ARM32 CPU map profile function=")+(kind==1?"nvnMemoryPoolMap":"nvnBufferMap")+" context="+std::to_string(t.serial)+" calls="+std::to_string(t.cpu_map_calls[kind-1])+" time_ns="+std::to_string(host.clock_ns())+" lr="+hex(regs()[14]));
    }
    void report_nvn(NvnFunction& entry){
        std::atomic_ref<bool> printed(entry.printed);
        if(verbose_trace || (!printed.load(std::memory_order_relaxed) && !printed.exchange(true,std::memory_order_relaxed)))
            log("ARM32 NVN -> Metal "+entry.name);
    }
    void invoke_cached_cpu_map(NvnFunction& entry){
        auto& t=thread();auto& r=regs();auto& cache=t.cpu_maps.at(entry.cpu_map-1);
        // This entry is only used inside Run, with its metadata read lock held.
        // Keep the registry guard through the native query and reverse lookup:
        // a Finalize/reinitialize cannot retire cached object storage in use.
        std::lock_guard<ObjectMutex> objects(object_mutex);
        report_nvn(entry);
        u64 mappings=memory_mutex.generation();
        if(cache.mappings!=mappings || cache.objects!=nvn_object_generation || cache.guest!=r[0]){
            const char* kind=entry.cpu_map==1?"memory pool":"buffer";
            void* object=nvn_object(r[0],kind,entry.cpu_map==1?sizeof(NVNmemoryPool):sizeof(NVNbuffer));
            cache={mappings,nvn_object_generation,0,r[0],0,object,nullptr};
            if(profile_buffer_map)++t.cpu_map_misses;
        }else if(profile_buffer_map)++t.cpu_map_hits;
        // The native query is never cached: CPU_NO_ACCESS, changed storage and
        // NULL still take effect immediately. Only validated conversions repeat.
        void* value=entry.cpu_map==1
            ?reinterpret_cast<NVNT_nvnMemoryPoolMap>(entry.pointer)(static_cast<NVNmemoryPool*>(cache.object))
            :reinterpret_cast<NVNT_nvnBufferMap>(entry.pointer)(static_cast<NVNbuffer*>(cache.object));
        if(!value){r[0]=0;return;}
        if(cache.reverse_mappings!=mappings || cache.reverse_native!=value){
            u32 guest=guest_address(value); // retains readable/loan/transfer checks
            cache.reverse_native=value;cache.reverse_guest=guest;cache.reverse_mappings=mappings;
        }
        r[0]=cache.reverse_guest;
    }
    // Called under object_mutex, including when retiring a re-used guest address.
    void retire_nvn_object(u32 guest){
        auto it=nvn_objects.find(guest);
        if(it!=nvn_objects.end()){
            nvn_object_addresses.erase(it->second.memory.data());
            nvn_objects.erase(it);
        }
        ++nvn_object_generation;
    }
    u32 nvn_guest_object(const void* pointer){
        std::lock_guard<ObjectMutex> lock(object_mutex);
        if(!pointer)return 0;
        auto it=nvn_object_addresses.find(pointer);
        if(it!=nvn_object_addresses.end())return it->second;
        throw std::runtime_error("NVN returned an unregistered native object");
    }
    void invoke_nvn(size_t index){
        auto* entry=nvn_entries.at(index).load(std::memory_order_acquire);
        if(!entry){fail("unpublished ARM32 NVN trampoline");return;}
        invoke_nvn(*entry);
    }
    void invoke_nvn(NvnFunction& binding,NVNcommandBuffer* checked_buffer=nullptr){
        auto& r=regs();auto* entry=&binding;
        // Only the bounded inline-record caller supplies this pointer. The
        // allocation guard already resolved this same r0 object; no callback
        // or guest code can intervene before the selected adapter records it.
        auto record_buffer=[&]{return checked_buffer?checked_buffer:nvn_typed<NVNcommandBuffer>(r[0],"command buffer");};
        auto fn=entry->pointer;std::string_view name=entry->name;u64 tag=entry->tag;
        report_nvn(*entry);
        try{
#include "nvn_adapters.inc"
            throw std::runtime_error("ARM32 NVN adapter not implemented: "+entry->name);
        }catch(const std::exception& e){fail(e.what());}
    }
    // Native callbacks run with the translation core stopped, so a later host
    // allocator callback can enter guest code without recursively calling Jit::Run.
    #include "audio_adapters.inc"
    #include "audio_out_adapters.inc"
    #include "movie_adapters.inc"
    void capture_glslc(u32 obj){
        try{
            GuestMemoryRead memory(memory_mutex);
            const auto results=read<u32>(obj);
            if(!results)return;
            const auto status=read<u32>(results);
            // AArch32 GLSLC's result uses 32-bit pointers and stores the compiled
            // output at +8. The success and allocation-error bytes are unchanged.
            const auto output=read<u32>(results+8);
            if(!status || !output || !read<uint8_t>(status+0xc) || read<uint8_t>(status+0xd))return;
            const auto* header=static_cast<const uint8_t*>(pointer(output,0x48,false));
            u32 size;
            memcpy(&size,header+0x44,sizeof(size));
            const auto* data=size>=0x48 && size<=64u<<20
                ? static_cast<const uint8_t*>(pointer(output,size,false)) : header;
            host.glslc_save(glslc_capture,data,size);
        }catch(const std::runtime_error& e){
            log(std::string("[RED] glslc: cannot read ARM32 compile output: ")+e.what());
        }
    }
    bool memory_service(size_t i){
        auto& r=regs();auto kind=ServiceBindings[i].adapter;
        // AEABI set orders its length before its fill byte; C memset orders
        // them oppositely. Keep the guest destination in r0, never a host pointer.
        bool copy=kind==ServiceAdapter::MemoryCopy || kind==ServiceAdapter::MemoryMove;
        u32 size=(copy || kind==ServiceAdapter::MemorySet)?r[2]:r[1];
        if(!size)return true;
        int value=kind==ServiceAdapter::MemoryClear?0:kind==ServiceAdapter::AeabiSet?r[2]:r[1];
        std::optional<GuestMemoryRead> metadata;if(!thread().executing)metadata.emplace(memory_mutex);
        void* dst;void* src=nullptr;
        try{dst=pointer(r[0],size,true);if(copy)src=pointer(r[1],size,false);}
        catch(const std::runtime_error&){return false;}
        // Only contiguous, fully checked ranges use libc. A rejected range has
        // changed no bytes: defer to the original routine outside Jit::Run so
        // split mappings and faults retain their ordinary execution semantics.
        if(copy)memmove(dst,src,size);else memset(dst,value,size);
        return true;
    }
    void write_user_handle(u32 out,const std::array<u64,3>& handle){
        u32 token;
        {
            std::lock_guard<ObjectMutex> lock(object_mutex);
            if(next_object>=NvnCallBase)throw std::runtime_error("ARM32 handle token space exhausted");
            token=next_object;next_object+=16;
            user_handles.emplace(token,handle);
        }
        // Preserve the 16-byte UID and return a guest token for the native session.
        write<u64>(out,handle[0]);
        write<u64>(out+8,handle[1]);
        write<u32>(out+16,token);
    }
    void* vulkan_object(u64 token,const char* kind){
        if(!token)return nullptr;
        if(token>UINT32_MAX)throw std::runtime_error("invalid ARM32 Vulkan handle");
        return native_object(static_cast<u32>(token),kind);
    }
    std::vector<const char*> read_vulkan_names(u32 address,u32 count,std::vector<std::string>& names){
        if(count)pointer(address,size_t(count)*sizeof(u32),false);
        names.reserve(count);
        for(u32 i=0;i<count;i++)names.push_back(string(read<u32>(address+4*i)));
        std::vector<const char*> pointers;
        pointers.reserve(count);
        for(const auto& name:names)pointers.push_back(name.c_str());
        return pointers;
    }
    u32 create_vulkan_instance(void* fn,u32 create_info,u32 out){
        // Both guest structures are arrays of AAPCS32 words. The LP64
        // host renderer consumes host strings and returns a host handle.
        struct GuestInstanceInfo {
            u32 type,next,flags,application,layer_count,layers,extension_count,extensions;
        };
        struct GuestApplicationInfo {
            u32 type,next,name,version,engine,engine_version,api_version;
        };
        GuestInstanceInfo guest;
        memcpy(&guest,pointer(create_info,sizeof(guest),false),sizeof(guest));
        pointer(out,4,true);
        VkApplicationInfo app{};
        std::string app_name,engine_name;
        if(guest.application){
            GuestApplicationInfo info;
            memcpy(&info,pointer(guest.application,sizeof(info),false),sizeof(info));
            if(info.name)app_name=string(info.name);
            if(info.engine)engine_name=string(info.engine);
            app={static_cast<VkStructureType>(info.type),nullptr,info.name?app_name.c_str():nullptr,
                 info.version,info.engine?engine_name.c_str():nullptr,info.engine_version,info.api_version};
        }
        std::vector<std::string> layer_names,extension_names;
        auto layers=read_vulkan_names(guest.layers,guest.layer_count,layer_names);
        auto extensions=read_vulkan_names(guest.extensions,guest.extension_count,extension_names);
        // The current host ignores instance extension chains and allocators.
        VkInstanceCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,
                                  guest.application?&app:nullptr,guest.layer_count,layers.data(),
                                  guest.extension_count,extensions.data()};
        VkInstance instance=nullptr;
        VkResult result=reinterpret_cast<PFN_vkCreateInstance>(fn)(&info,nullptr,&instance);
        if(result==VK_SUCCESS)write<u32>(out,object_token(instance,"Vulkan instance"));
        return static_cast<u32>(result);
    }
    u32 create_vulkan_device(void* fn,u32 physical,u32 create_info,u32 out){
        struct GuestDeviceInfo {
            u32 type,next,flags,queue_count,queues,layer_count,layers,extension_count,extensions,features;
        };
        struct GuestQueueInfo {
            u32 type,next,flags,family,count,priorities;
        };
        GuestDeviceInfo guest;
        memcpy(&guest,pointer(create_info,sizeof(guest),false),sizeof(guest));
        pointer(out,4,true);
        auto device=static_cast<VkPhysicalDevice>(native_object(physical,"Vulkan physical device"));
        if(guest.queue_count)pointer(guest.queues,size_t(guest.queue_count)*sizeof(GuestQueueInfo),false);
        std::vector<VkDeviceQueueCreateInfo> queues;
        queues.reserve(guest.queue_count);
        for(u32 i=0;i<guest.queue_count;i++){
            GuestQueueInfo queue;
            memcpy(&queue,pointer(guest.queues+i*sizeof(queue),sizeof(queue),false),sizeof(queue));
            auto* priorities=queue.count?static_cast<const float*>(
                pointer(queue.priorities,size_t(queue.count)*sizeof(float),false)):nullptr;
            queues.push_back({static_cast<VkStructureType>(queue.type),nullptr,queue.flags,
                              queue.family,queue.count,priorities});
        }
        std::vector<std::string> layer_names,extension_names;
        auto layers=read_vulkan_names(guest.layers,guest.layer_count,layer_names);
        auto extensions=read_vulkan_names(guest.extensions,guest.extension_count,extension_names);
        const auto* features=guest.features?static_cast<const VkPhysicalDeviceFeatures*>(
            pointer(guest.features,sizeof(VkPhysicalDeviceFeatures),false)):nullptr;
        // As for instances, the host does not use allocation callbacks or pNext.
        VkDeviceCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,guest.queue_count,queues.data(),
                                guest.layer_count,layers.data(),guest.extension_count,extensions.data(),features};
        VkDevice logical=nullptr;
        VkResult result=reinterpret_cast<PFN_vkCreateDevice>(fn)(device,&info,nullptr,&logical);
        if(result==VK_SUCCESS)write<u32>(out,object_token(logical,"Vulkan device"));
        return static_cast<u32>(result);
    }
    u32 create_vulkan_render_pass(void* fn,u32 logical,u32 create_info,u32 out){
        struct GuestRenderPassInfo {
            u32 type,next,flags,attachment_count,attachments,subpass_count,subpasses,dependency_count,dependencies;
        };
        struct GuestSubpass {
            u32 flags,bind_point,input_count,inputs,color_count,colors,resolves,depth,preserve_count,preserve;
        };
        GuestRenderPassInfo guest;
        memcpy(&guest,pointer(create_info,sizeof(guest),false),sizeof(guest));
        pointer(out,sizeof(u64),true);
        auto device=static_cast<VkDevice>(native_object(logical,"Vulkan device"));
        static_assert(sizeof(VkAttachmentDescription)==36 && sizeof(VkAttachmentReference)==8 &&
                      sizeof(VkSubpassDependency)==28);
        auto refs=[&](u32 address,u32 count){
            return count?static_cast<const VkAttachmentReference*>(
                pointer(address,size_t(count)*sizeof(VkAttachmentReference),false)):nullptr;
        };
        if(guest.subpass_count)pointer(guest.subpasses,size_t(guest.subpass_count)*sizeof(GuestSubpass),false);
        std::vector<VkSubpassDescription> subpasses;
        subpasses.reserve(guest.subpass_count);
        for(u32 i=0;i<guest.subpass_count;i++){
            GuestSubpass sub;
            memcpy(&sub,pointer(guest.subpasses+i*sizeof(sub),sizeof(sub),false),sizeof(sub));
            auto* preserve=sub.preserve_count?static_cast<const u32*>(
                pointer(sub.preserve,size_t(sub.preserve_count)*sizeof(u32),false)):nullptr;
            subpasses.push_back({sub.flags,static_cast<VkPipelineBindPoint>(sub.bind_point),sub.input_count,
                                 refs(sub.inputs,sub.input_count),sub.color_count,refs(sub.colors,sub.color_count),
                                 sub.resolves?refs(sub.resolves,sub.color_count):nullptr,
                                 sub.depth?refs(sub.depth,1):nullptr,sub.preserve_count,preserve});
        }
        auto* attachments=guest.attachment_count?static_cast<const VkAttachmentDescription*>(
            pointer(guest.attachments,size_t(guest.attachment_count)*sizeof(VkAttachmentDescription),false)):nullptr;
        auto* dependencies=guest.dependency_count?static_cast<const VkSubpassDependency*>(
            pointer(guest.dependencies,size_t(guest.dependency_count)*sizeof(VkSubpassDependency),false)):nullptr;
        VkRenderPassCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,guest.attachment_count,
                                    attachments,guest.subpass_count,subpasses.data(),guest.dependency_count,dependencies};
        VkRenderPass pass=VK_NULL_HANDLE;
        VkResult result=reinterpret_cast<PFN_vkCreateRenderPass>(fn)(device,&info,nullptr,&pass);
        if(result==VK_SUCCESS)write<u64>(out,object_token(pass,"Vulkan render pass"));
        return static_cast<u32>(result);
    }
    u32 create_vulkan_swapchain(void* fn,u32 logical,u32 create_info,u32 out){
        struct GuestSwapchainInfo {
            u32 type,next,flags;
            alignas(8) u64 surface;
            u32 min_images,format,color_space,width,height,layers,usage,sharing,family_count,families;
            u32 transform,alpha,present_mode,clipped;
            u64 old_swapchain;
        };
        static_assert(sizeof(GuestSwapchainInfo)==88 && offsetof(GuestSwapchainInfo,surface)==16 &&
                      offsetof(GuestSwapchainInfo,old_swapchain)==80);
        GuestSwapchainInfo guest;
        memcpy(&guest,pointer(create_info,sizeof(guest),false),sizeof(guest));
        pointer(out,sizeof(u64),true);
        auto device=static_cast<VkDevice>(native_object(logical,"Vulkan device"));
        auto surface=static_cast<VkSurfaceKHR>(vulkan_object(guest.surface,"Vulkan surface"));
        auto old_swapchain=static_cast<VkSwapchainKHR>(vulkan_object(guest.old_swapchain,"Vulkan swapchain"));
        const bool concurrent=guest.sharing==VK_SHARING_MODE_CONCURRENT;
        auto* families=concurrent && guest.family_count?static_cast<const u32*>(
            pointer(guest.families,size_t(guest.family_count)*sizeof(u32),false)):nullptr;
        VkSwapchainCreateInfoKHR info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,surface,guest.min_images,
                                     static_cast<VkFormat>(guest.format),static_cast<VkColorSpaceKHR>(guest.color_space),
                                     {guest.width,guest.height},guest.layers,guest.usage,static_cast<VkSharingMode>(guest.sharing),
                                     concurrent?guest.family_count:0,families,static_cast<VkSurfaceTransformFlagBitsKHR>(guest.transform),
                                     static_cast<VkCompositeAlphaFlagBitsKHR>(guest.alpha),static_cast<VkPresentModeKHR>(guest.present_mode),
                                     guest.clipped,old_swapchain};
        VkSwapchainKHR swapchain=VK_NULL_HANDLE;
        VkResult result=reinterpret_cast<PFN_vkCreateSwapchainKHR>(fn)(device,&info,nullptr,&swapchain);
        if(result==VK_SUCCESS)write<u64>(out,object_token(swapchain,"Vulkan swapchain"));
        return static_cast<u32>(result);
    }
    u32 create_vulkan_descriptor_layout(void* fn,u32 logical,u32 create_info,u32 out){
        struct GuestLayoutInfo {u32 type,next,flags,count,bindings;};
        struct GuestLayoutBinding {u32 binding,type,count,stages,samplers;};
        GuestLayoutInfo guest;
        memcpy(&guest,pointer(create_info,sizeof(guest),false),sizeof(guest));
        pointer(out,sizeof(u64),true);
        auto device=static_cast<VkDevice>(native_object(logical,"Vulkan device"));
        if(guest.count)pointer(guest.bindings,size_t(guest.count)*sizeof(GuestLayoutBinding),false);
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        bindings.reserve(guest.count);
        std::vector<std::vector<VkSampler>> samplers(guest.count);
        for(u32 i=0;i<guest.count;i++){
            GuestLayoutBinding binding;
            memcpy(&binding,pointer(guest.bindings+i*sizeof(binding),sizeof(binding),false),sizeof(binding));
            auto type=static_cast<VkDescriptorType>(binding.type);
            if(binding.samplers && (type==VK_DESCRIPTOR_TYPE_SAMPLER || type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)){
                if(binding.count)pointer(binding.samplers,size_t(binding.count)*sizeof(u64),false);
                samplers[i].reserve(binding.count);
                for(u32 j=0;j<binding.count;j++)
                    samplers[i].push_back(static_cast<VkSampler>(vulkan_object(read<u64>(binding.samplers+8*j),"Vulkan sampler")));
            }
            bindings.push_back({binding.binding,type,binding.count,binding.stages,
                                samplers[i].empty()?nullptr:samplers[i].data()});
        }
        VkDescriptorSetLayoutCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,
                                             guest.count,bindings.data()};
        VkDescriptorSetLayout layout=VK_NULL_HANDLE;
        VkResult result=reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(fn)(device,&info,nullptr,&layout);
        if(result==VK_SUCCESS)write<u64>(out,object_token(layout,"Vulkan descriptor set layout"));
        return static_cast<u32>(result);
    }
    template<class Handle,class Destroy>
    void destroy_vulkan_device_object(void* fn,u32 logical,u64 token,const char* kind){
        if(!token)return;
        auto device=static_cast<VkDevice>(native_object(logical,"Vulkan device"));
        auto object=static_cast<Handle>(vulkan_object(token,kind));
        reinterpret_cast<Destroy>(fn)(device,object,nullptr);
        std::lock_guard<ObjectMutex> lock(object_mutex);
        forget_native_object(static_cast<u32>(token));
    }
    u32 vulkan_mapping_address(u64 size){
        // Search the gaps outside the heap, thread locals, callbacks and stack.
        // Modules and existing mappings further constrain each range.
        auto search=[&](u64 candidate,u64 limit){
            for(const auto& [base,existing]:regions){
                if(base>=limit)break;
                if(u64(base)+existing->size<=candidate)continue;
                if(base>=candidate && size<=base-candidate)return static_cast<u32>(candidate);
                candidate=(u64(base)+existing->size+4095)&~4095ull;
                if(candidate>=limit)return 0u;
            }
            return size<=limit-candidate?static_cast<u32>(candidate):0u;
        };
        u32 address=search(NvnCallBase+65536,StackBase);
        return address?address:search(65536,HeapBase);
    }
    u32 map_vulkan_memory(void* fn,u32 logical,u64 handle,u64 offset,u64 requested,u32 flags,u32 out){
        pointer(out,4,true);
        auto device=static_cast<VkDevice>(native_object(logical,"Vulkan device"));
        auto memory=static_cast<VkDeviceMemory>(vulkan_object(handle,"Vulkan memory"));
        std::lock_guard<GuestMemoryMutex> lock(memory_mutex);
        auto allocation=vulkan_memory.find(static_cast<u32>(handle));
        if(allocation==vulkan_memory.end() || allocation->second.mapped_address || offset>=allocation->second.size)
            return static_cast<u32>(VK_ERROR_MEMORY_MAP_FAILED);
        const u64 remaining=allocation->second.size-offset;
        const u64 size=requested==VK_WHOLE_SIZE?remaining:requested;
        if(!size || size>remaining)return static_cast<u32>(VK_ERROR_MEMORY_MAP_FAILED);
        const u32 address=vulkan_mapping_address(size);
        if(!address)return static_cast<u32>(VK_ERROR_MEMORY_MAP_FAILED);

        void* data=nullptr;
        VkResult result=reinterpret_cast<PFN_vkMapMemory>(fn)(device,memory,offset,size,flags,&data);
        if(result!=VK_SUCCESS)return static_cast<u32>(result);
        if(!data)throw std::runtime_error("Vulkan memory map returned no backing");
        // An external buffer may end in a partial page. Only publish the
        // bytes Vulkan mapped, leaving trailing bytes inaccessible to the guest.
        map(address,size,3,"Vulkan mapped memory",static_cast<uint8_t*>(data),false);
        allocation->second.mapped_address=address;
        write<u32>(out,address);
        return static_cast<u32>(VK_SUCCESS);
    }
    void invoke_service(size_t i){
        auto& r=regs();
            try{
                auto& binding=ServiceBindings[i];auto fn=service_functions[i];
                bool report;{std::lock_guard<ObjectMutex> lock(object_mutex);report=verbose_trace||!service_printed[i];service_printed[i]=true;}
                if(report)log(std::string("ARM32 -> NXNative ")+binding.name);
                switch(binding.adapter){
                case ServiceAdapter::OeExecuteProgram:{
                    // AArch32 oe::ExecuteProgram(int, const void*, uint32_t) has
                    // a 32-bit size_t. The existing Mac HLE receives the same
                    // parameter bytes, performs the program handoff, and never
                    // returns to the guest's trap after ExecuteProgram.
                    if(r[2]>16*1024*1024)
                        throw std::runtime_error("ARM32 ExecuteProgram parameters exceed 16 MiB");
                    const void* data=r[2]?pointer(r[1],r[2],false):nullptr;
                    reinterpret_cast<void(*)(int,const void*,size_t)>(fn)(
                        static_cast<int32_t>(r[0]),data,r[2]);
                    throw std::runtime_error("ARM32 ExecuteProgram returned unexpectedly");
                }
                case ServiceAdapter::MemoryCopy:case ServiceAdapter::MemoryMove:
                case ServiceAdapter::MemorySet:case ServiceAdapter::AeabiSet:case ServiceAdapter::MemoryClear:{
                    auto args=r;
                    if(!memory_service(i))r[0]=guest_call_at(original_export(binding.name),{args[0],args[1],args[2],args[3]});
                    break;
                }
                case ServiceAdapter::SystemDataSize:{
                    u32 out=r[0];pointer(out,4,true);size_t size=0;
                    u32 rc=reinterpret_cast<u32(*)(size_t*,u64)>(fn)(&size,u64(r[2])|(u64(r[3])<<32));
                    if(!rc){if(size>UINT32_MAX)throw std::runtime_error("ARM32 system data cache size exceeds ABI");write<u32>(out,size);}r[0]=rc;break;
                }
                case ServiceAdapter::SystemDataMount:{
                    auto name=string(r[0]);u32 cache=read<u32>(r[13]),size=read<u32>(r[13]+4);
                    r[0]=reinterpret_cast<u32(*)(const char*,u64,void*,size_t)>(fn)(name.c_str(),u64(r[2])|(u64(r[3])<<32),pointer(cache,size,true),size);break;
                }

                case ServiceAdapter::WebInitialize:
                    reinterpret_cast<void(*)(void*,void*,size_t)>(fn)(pointer(r[0],4,false),pointer(r[1],r[2],true),r[2]);break;
                case ServiceAdapter::WebStart:{
                    u32 out=r[1];if(out)pointer(out,4,true);
                    auto* self=pointer(r[0],4,false);auto* arg=pointer(r[2],0x2000,false);
                    r[0]=reinterpret_cast<u32(*)(void*,void*,const void*)>(fn)(self,pointer(WebEventBase,0x100,true),arg);
                    if(!r[0] && out)write<u32>(out,WebEventBase);
                    break;
                }
                case ServiceAdapter::WebSend:
                    r[0]=reinterpret_cast<u32(*)(void*,const char*,size_t)>(fn)(pointer(r[0],4,false),static_cast<const char*>(pointer(r[1],r[2],false)),r[2]);break;
                case ServiceAdapter::WebReceive:{
                    u32 out=r[1];if(out)pointer(out,4,true);size_t received=0;
                    r[0]=reinterpret_cast<u32(*)(void*,size_t*,char*,size_t)>(fn)(pointer(r[0],4,false),out?&received:nullptr,static_cast<char*>(pointer(r[2],r[3],true)),r[3]);
                    if(r[0] && out){if(received>UINT32_MAX)throw std::runtime_error("ARM32 web message size exceeds ABI");write<u32>(out,received);}break;
                }
                case ServiceAdapter::WebWait:{
                    auto* out=r[1]?pointer(r[1],0x1010,true):nullptr;
                    r[0]=reinterpret_cast<u32(*)(void*,void*)>(fn)(pointer(r[0],4,false),out);break;
                }
                case ServiceAdapter::Self:
                    if(binding.returns_result)r[0]=reinterpret_cast<u32(*)(void*)>(fn)(pointer(r[0],4,false));
                    else reinterpret_cast<void(*)(void*)>(fn)(pointer(r[0],4,false));break;
                case ServiceAdapter::SelfInt:{
                    auto* self=pointer(r[0],4,false);
                    if(binding.returns_result)r[0]=reinterpret_cast<u32(*)(void*,int)>(fn)(self,r[1]);
                    else reinterpret_cast<void(*)(const void*,u32)>(fn)(self,r[1]);
                    break;
                }
                case ServiceAdapter::SelfUid:r[0]=reinterpret_cast<u32(*)(void*,const void*)>(fn)(pointer(r[0],4,false),pointer(r[1],16,false));break;
                case ServiceAdapter::MiiGet:{
                    int count=int32_t(r[3]);if(count<0 || count>1024)throw std::runtime_error("invalid ARM32 Mii count");
                    size_t stride=std::string(binding.name).find("15CharInfoElement")!=std::string::npos?92:88;
                    r[0]=reinterpret_cast<u32(*)(void*,void*,void*,int,int)>(fn)(pointer(r[0],4,false),pointer(r[1],4,true),pointer(r[2],count*stride,true),count,read<u32>(r[13]));break;
                }
                case ServiceAdapter::MiiDefault:r[0]=reinterpret_cast<u32(*)(void*,void*,int)>(fn)(pointer(r[0],4,false),pointer(r[1],88,true),r[2]);break;
                case ServiceAdapter::MiiRandom:r[0]=reinterpret_cast<u32(*)(void*,void*,const void*)>(fn)(pointer(r[0],4,false),pointer(r[1],88,true),pointer(r[2],12,false));break;
                case ServiceAdapter::MiiIndex:r[0]=reinterpret_cast<u32(*)(void*,void*,const void*)>(fn)(pointer(r[0],4,false),pointer(r[1],4,true),pointer(r[2],88,false));break;

                case ServiceAdapter::Float2:reinterpret_cast<void(*)(float,float)>(fn)(float_arg(0),float_arg(1));break;
                case ServiceAdapter::MovieDecoder:movie_service(binding,fn,r);break;
                case ServiceAdapter::GlslcCompile:{
                    const auto obj=r[0];
                    r[0]=guest_call_at(glslc_compile,{obj});
                    if(r[0])capture_glslc(obj);
                    break;
                }
                case ServiceAdapter::OpusWorkSize:{
                    size_t size=reinterpret_cast<size_t(*)(int,int,int)>(fn)(r[0],r[1],r[2]);
                    if(size>UINT32_MAX)throw std::runtime_error("ARM32 Opus work size exceeds ABI");
                    r[0]=size;break;
                }
                case ServiceAdapter::OpusInit:{
                    GuestMemoryRead memory(memory_mutex);
                    u32 size=read<u32>(r[13]),option=read<u32>(r[13]+4);
                    void* decoder=pointer(r[0],8,true);
                    void* work=pointer(r[3],size,true);
                    r[0]=reinterpret_cast<int(*)(void*,int,int,void*,size_t,int)>(fn)(decoder,r[1],r[2],work,size,option);
                    break;
                }
                case ServiceAdapter::OpusDecode:{
                    GuestMemoryRead memory(memory_mutex);
                    u32 out_size=read<u32>(r[13]),in=read<u32>(r[13]+4),in_size=read<u32>(r[13]+8);
                    void* decoder=pointer(r[0],8,false);
                    auto* samples=r[2]?static_cast<int*>(pointer(r[2],4,true)):nullptr;
                    auto* out=r[3]?static_cast<int16_t*>(pointer(r[3],out_size,true)):nullptr;
                    auto* packet=in?pointer(in,in_size,false):nullptr;
                    const u32 count=r[1];
                    if(count)pointer(count,4,true);
                    size_t consumed=0;
                    r[0]=reinterpret_cast<int(*)(void*,size_t*,int*,int16_t*,size_t,const void*,size_t)>(fn)(
                        decoder,count?&consumed:nullptr,samples,out,out_size,packet,in_size);
                    if(!r[0] && count)write<u32>(count,consumed);
                    break;
                }
                case ServiceAdapter::OpusObject:{
                    GuestMemoryRead memory(memory_mutex);
                    void* decoder=pointer(r[0],8,!binding.returns_result);
                    if(binding.returns_result)r[0]=reinterpret_cast<int(*)(const void*)>(fn)(decoder);
                    else reinterpret_cast<void(*)(void*)>(fn)(decoder);
                    break;
                }
                case ServiceAdapter::AudioOutOpen:case ServiceAdapter::AudioOutList:
                case ServiceAdapter::AudioOutOp:case ServiceAdapter::AudioOutAppend:
                case ServiceAdapter::AudioOutRelease:
                    audio_out_service(binding,fn,r);break;
                case ServiceAdapter::AudioClose:audio_close(r[0],r[1]);break;
                case ServiceAdapter::AudioExecute:r[0]=audio_execute(r[0]);break;
                case ServiceAdapter::VibrationBatch:{
                    int count=int32_t(r[2]);if(count<0)throw std::runtime_error("negative ARM32 vibration batch count");
                    auto* handles=pointer(r[0],size_t(count)*4,false);auto* values=pointer(r[1],size_t(count)*16,false);
                    r[0]=reinterpret_cast<u32(*)(const void*,const void*,int)>(fn)(handles,values,count);break;
                }
                case ServiceAdapter::AudioDeviceEvent:
                    r[0]=reinterpret_cast<u32(*)(void*)>(fn)(pointer(r[0],0x40,true));break;
                case ServiceAdapter::AudioDeviceNames:{
                    int count=int32_t(r[1]);if(count>1024)throw std::runtime_error("invalid ARM32 audio device count");
                    auto* names=r[0] && count>0?pointer(r[0],size_t(count)*0x100,true):nullptr;
                    r[0]=reinterpret_cast<int(*)(void*,int)>(fn)(names,count);break;
                }
                case ServiceAdapter::AudioDeviceName:
                    reinterpret_cast<void(*)(void*)>(fn)(pointer(r[0],0x100,true));break;
                case ServiceAdapter::AudioDeviceVolume:
                    reinterpret_cast<void(*)(const char*,float)>(fn)(static_cast<const char*>(pointer(r[0],256,false)),float_arg(0));break;
                case ServiceAdapter::AudioInit:{
                    u32 out=r[0];guest_call_at(original_export(binding.name),{out,0,0,0});write<u32>(out+0x2c,1);write<u32>(out+0x30,1);break;
                }
                case ServiceAdapter::AudioWorkSize:case ServiceAdapter::AudioOpen:case ServiceAdapter::AudioConfig:{
                    bool opening=binding.adapter==ServiceAdapter::AudioOpen,config=binding.adapter==ServiceAdapter::AudioConfig;auto args=r;
                    u32 source=opening?r[2]:config?r[1]:r[0],saved_sp=r[13],temporary=(saved_sp-0x80)&~7u;
                    auto* input=pointer(source,0x40,false);auto* output=pointer(temporary,0x40,true);memcpy(output,input,0x40);
                    // The original SDK provides a local CPU/DFC renderer when
                    // renderingDevice is CPU and executionMode is manual, the
                    // same local-server mode used by the native audio backend.
                    // No fictitious Horizon audio service session is created.
                    write<u32>(temporary+0x2c,1);write<u32>(temporary+0x30,1);r[13]=temporary;
                    if(opening){u32 size=read<u32>(saved_sp);std::array<u32,1> tail{size};
                        r[0]=guest_call_at(original_export(binding.name),{args[0],args[1],temporary,args[3]},tail);
                    }else if(config)r[0]=guest_call_at(original_export(binding.name),{args[0],temporary,args[2],args[3]});
                    else r[0]=guest_call_at(original_export(binding.name),{temporary,0,0,0});
                    r[13]=saved_sp;if(opening && !r[0])audio_start(args[0]);break;
                }
                case ServiceAdapter::TimePosixOut:
                    r[0]=reinterpret_cast<u32(*)(void*)>(fn)(pointer(r[0],8,true));break;
                case ServiceAdapter::TimeCalendar:{
                    auto* cal=r[0]?pointer(r[0],8,true):nullptr;auto* info=r[1]?pointer(r[1],24,true):nullptr;
                    r[0]=reinterpret_cast<u32(*)(void*,void*,const void*)>(fn)(cal,info,pointer(r[2],8,false));break;
                }
                case ServiceAdapter::TimeCalendarUtc:{
                    // CalendarTime is an eight-byte aggregate returned through hidden r0 on AAPCS32.
                    u32 out=r[0];pointer(out,8,true);
                    u64 value=reinterpret_cast<u64(*)(const void*)>(fn)(pointer(r[1],8,false));write<u64>(out,value);break;
                }
                case ServiceAdapter::TimeSnapshot:case ServiceAdapter::TimeUserDiff:{
                    // The SDK snapshot is 0xd0 bytes on both architectures.
                    constexpr size_t snapshot_size=0xd0;
                    GuestMemoryRead memory(memory_mutex);
                    if(binding.adapter==ServiceAdapter::TimeSnapshot){
                        r[0]=reinterpret_cast<u32(*)(void*)>(fn)(pointer(r[0],snapshot_size,true));
                    }else{
                        // TimeSpan returns through a hidden pointer in r0 on AArch32.
                        u32 out=r[0];
                        pointer(out,sizeof(int64_t),true);
                        auto* before=pointer(r[1],snapshot_size,false);
                        auto* after=pointer(r[2],snapshot_size,false);
                        write<int64_t>(out,reinterpret_cast<int64_t(*)(const void*,const void*)>(fn)(before,after));
                    }
                    break;
                }
                case ServiceAdapter::LanguageCompare:case ServiceAdapter::LanguageCompareReverse:{
                    bool reverse=binding.adapter==ServiceAdapter::LanguageCompareReverse;
                    auto* first=pointer(r[0],reverse?8:4,false);auto* second=pointer(r[1],reverse?4:8,false);
                    r[0]=reinterpret_cast<u32(*)(const void*,const void*)>(fn)(first,second);break;
                }
                case ServiceAdapter::HidControllerSupport:{
                    // Both SDKs start the argument with signed min/max player
                    // counts. Native controller support consumes only those.
                    // ResultInfo is two 32-bit words, including in AAPCS32.
                    bool info=std::string_view(binding.name).find("ResultInfo")!=std::string_view::npos;
                    if(info)r[0]=reinterpret_cast<u32(*)(void*,const void*)>(fn)(r[0]?pointer(r[0],8,true):nullptr,pointer(r[1],2,false));
                    else r[0]=reinterpret_cast<u32(*)(const void*)>(fn)(pointer(r[0],2,false));
                    break;
                }
                case ServiceAdapter::HidBindStyle:{
                    auto* id=pointer(r[0],4,false);auto* event=pointer(r[1],0x40,true);
                    reinterpret_cast<void(*)(const void*,void*,int)>(fn)(id,event,int(r[2]));break;
                }
                case ServiceAdapter::HidStateSingle:case ServiceAdapter::MotionStateSingle:{
                    size_t size=binding.adapter==ServiceAdapter::HidStateSingle?0x28:0x60;
                    reinterpret_cast<void(*)(void*,const void*)>(fn)(pointer(r[0],size,true),pointer(r[1],4,false));break;
                }
                case ServiceAdapter::Ref32Pair:
                    reinterpret_cast<void(*)(const void*,const void*)>(fn)(pointer(r[0],4,false),pointer(r[1],4,false));break;
                case ServiceAdapter::DebugPadState:case ServiceAdapter::KeyboardState:{
                    size_t size=binding.adapter==ServiceAdapter::DebugPadState?0x20:0x30;
                    reinterpret_cast<void(*)(void*)>(fn)(pointer(r[0],size,true));break;
                }
                case ServiceAdapter::MouseStates:{
                    int count=int32_t(r[1]);if(count>1024)throw std::runtime_error("invalid ARM32 mouse state count");
                    r[0]=reinterpret_cast<int(*)(void*,int)>(fn)(pointer(r[0],count>0?size_t(count)*0x28:0,true),count);break;
                }
                case ServiceAdapter::TouchState:
                    reinterpret_cast<void(*)(void*)>(fn)(pointer(r[0],0x38,true));break;
                case ServiceAdapter::TouchStates16:{
                    int count=std::clamp(int32_t(r[1]),0,16);
                    r[0]=count?reinterpret_cast<int(*)(void*,int)>(fn)(pointer(r[0],size_t(count)*0x290,true),count):0;
                    break;
                }
                case ServiceAdapter::VibrationInfo:{
                    auto* info=static_cast<u32*>(pointer(r[0],8,true));
                    const auto* handle=static_cast<const u32*>(pointer(r[1],4,false));
                    reinterpret_cast<void(*)(u32*,const u32*)>(fn)(info,handle);
                    break;
                }
                case ServiceAdapter::VibrationValue:
                    reinterpret_cast<void(*)(const void*,const void*)>(fn)(pointer(r[0],4,false),pointer(r[1],16,false));break;
                case ServiceAdapter::HidHandles:{
                    int count=int32_t(r[1]);if(count>1024)throw std::runtime_error("invalid ARM32 controller handle count");
                    r[0]=reinterpret_cast<int(*)(void*,int,const void*,u32)>(fn)(pointer(r[0],count>0?size_t(count)*4:0,true),count,pointer(r[2],4,false),r[3]);break;
                }
                case ServiceAdapter::HidStates:case ServiceAdapter::MotionStates:{
                    int count=int32_t(r[1]);if(count>1024)throw std::runtime_error("invalid ARM32 controller state count");
                    size_t stride=binding.adapter==ServiceAdapter::HidStates?0x28:0x60;
                    auto* data=pointer(r[0],count>0?size_t(count)*stride:0,true);auto* id=pointer(r[2],4,false);
                    r[0]=reinterpret_cast<int(*)(void*,int,const void*)>(fn)(data,count,id);break;
                }
                case ServiceAdapter::String1:{
                    auto text=string(r[0]);if(binding.returns_result)r[0]=reinterpret_cast<u32(*)(const char*)>(fn)(text.c_str());
                    else reinterpret_cast<void(*)(const char*)>(fn)(text.c_str());break;
                }
                case ServiceAdapter::UidRef:
                    r[0]=reinterpret_cast<u32(*)(const void*)>(fn)(pointer(r[0],16,false));break;
                case ServiceAdapter::UidOut:{
                    GuestMemoryRead memory(memory_mutex);
                    void* out=pointer(r[0],16,true);
                    std::array<u64,2> uid{};
                    r[0]=reinterpret_cast<u32(*)(void*)>(fn)(uid.data());
                    if(!r[0])memcpy(out,uid.data(),sizeof(uid));
                    break;
                }
                case ServiceAdapter::AppUid:{
                    u64 app=u64(r[0])|(u64(r[1])<<32);
                    r[0]=reinterpret_cast<u32(*)(u64,const void*)>(fn)(app,pointer(r[2],16,false));break;
                }
                case ServiceAdapter::MountAppUid:{
                    // The 64-bit ApplicationId aligns to r2/r3, leaving UID on the stack.
                    auto name=string(r[0]);u64 app=u64(r[2])|(u64(r[3])<<32);
                    r[0]=reinterpret_cast<u32(*)(const char*,u64,const void*)>(fn)(name.c_str(),app,pointer(read<u32>(r[13]),16,false));break;
                }
                case ServiceAdapter::StringUid:{
                    auto text=string(r[0]);r[0]=reinterpret_cast<u32(*)(const char*,const void*)>(fn)(text.c_str(),pointer(r[1],16,false));break;
                }
                case ServiceAdapter::Out32:
                    r[0]=reinterpret_cast<u32(*)(void*)>(fn)(pointer(r[0],4,true));break;
                case ServiceAdapter::UserOpen:case ServiceAdapter::UserTryOpen:case ServiceAdapter::UserOpenUid:{
                    // A32 UserHandle is a 16-byte UID followed by a 32-bit session word.
                    // Preserve the UID for inline SDK accessors and copies; only the session is tokenized.
                    u32 out=r[0];pointer(out,20,true);std::array<u64,3> handle{};
                    bool attempt=binding.adapter==ServiceAdapter::UserTryOpen;
                    u32 rc=binding.adapter==ServiceAdapter::UserOpenUid?
                        reinterpret_cast<u32(*)(void*,const void*)>(fn)(handle.data(),pointer(r[1],16,false)):
                        reinterpret_cast<u32(*)(void*)>(fn)(handle.data());
                    if(attempt?rc!=0:rc==0)write_user_handle(out,handle);
                    r[0]=rc;break;
                }
                case ServiceAdapter::UserPop:{
                    // The account service can hand over eight users. Guest handles have
                    // a 24-byte array stride, including padding after the session word.
                    std::array<std::array<u64,3>,8> handles{};
                    const u32 out=r[0],users=r[1];
                    const int capacity=users?std::clamp<int>(int32_t(r[2]),0,int(handles.size())):0;
                    if(out)pointer(out,4,true);
                    if(capacity)pointer(users,24*size_t(capacity),true);
                    int count=0;
                    reinterpret_cast<void(*)(int*,void*,int)>(fn)(&count,handles.data(),capacity);
                    if(count<0 || count>capacity)throw std::runtime_error("invalid popped ARM32 user count");
                    for(int i=0;i<count;i++)write_user_handle(users+24*u32(i),handles[i]);
                    if(out)write<int>(out,count);
                    break;
                }
                case ServiceAdapter::UserId:{
                    auto* out=pointer(r[0],16,true);pointer(r[1],16,false);
                    std::array<u64,3> handle{read<u64>(r[1]),read<u64>(r[1]+8),0};
                    r[0]=reinterpret_cast<u32(*)(void*,const void*)>(fn)(out,handle.data());break;
                }
                case ServiceAdapter::Nickname:{
                    auto* out=static_cast<char*>(pointer(r[0],33,true));
                    r[0]=reinterpret_cast<u32(*)(char*,const void*)>(fn)(out,pointer(r[1],16,false));
                    break;
                }
                case ServiceAdapter::UserClose:{
                    pointer(r[0],20,false);u32 token=read<u32>(r[0]+16);
                    std::array<u64,3> handle{};bool found=false;
                    {std::lock_guard<ObjectMutex> lock(object_mutex);auto it=user_handles.find(token);
                     if(it!=user_handles.end() && it->second[0]==read<u64>(r[0]) && it->second[1]==read<u64>(r[0]+8)){
                        handle=it->second;user_handles.erase(it);found=true;}}
                    if(found)reinterpret_cast<void(*)(const void*)>(fn)(handle.data());break;
                }
                case ServiceAdapter::IdArray:{
                    auto* data=pointer(r[0],size_t(r[1])*4,false);
                    reinterpret_cast<void(*)(const void*,u64)>(fn)(data,r[1]);break;
                }
                case ServiceAdapter::Ref32:{
                    auto* data=pointer(r[0],4,false);
                    if(binding.returns_result)r[0]=reinterpret_cast<u32(*)(const void*)>(fn)(data);
                    else reinterpret_cast<void(*)(const void*)>(fn)(data);break;
                }
                case ServiceAdapter::FileOpen:{
                    u32 out=r[0];pointer(out,4,true);auto path=string(r[1]);u64 handle=0;
                    u32 rc=reinterpret_cast<u32(*)(u64*,const char*,int)>(fn)(&handle,path.c_str(),r[2]);
                    if(!rc){u32 token;{std::lock_guard<ObjectMutex> lock(object_mutex);
                        if(next_object>=NvnCallBase)throw std::runtime_error("ARM32 handle token space exhausted");
                        token=next_object;next_object+=16;file_handles.emplace(token,handle);}write<u32>(out,token);}
                    r[0]=rc;break;
                }
                case ServiceAdapter::FileCreate:{
                    auto path=string(r[0]);int64_t size=u64(r[2])|(u64(r[3])<<32);
                    r[0]=reinterpret_cast<u32(*)(const char*,int64_t)>(fn)(path.c_str(),size);break;
                }
                case ServiceAdapter::FileSize:case ServiceAdapter::FileRead:case ServiceAdapter::FileReadExact:case ServiceAdapter::FileWrite:case ServiceAdapter::FileSetSize:case ServiceAdapter::FileFlush:case ServiceAdapter::FileClose:{
                    bool exact=binding.adapter==ServiceAdapter::FileReadExact,close=binding.adapter==ServiceAdapter::FileClose;
                    bool first=exact||close||binding.adapter==ServiceAdapter::FileWrite||binding.adapter==ServiceAdapter::FileSetSize||binding.adapter==ServiceAdapter::FileFlush;
                    u32 token=r[first?0:1];u64 handle;
                    {std::lock_guard<ObjectMutex> lock(object_mutex);auto it=file_handles.find(token);
                        if(it==file_handles.end())throw std::runtime_error("invalid ARM32 file handle "+hex(token));handle=it->second;}
                    if(close){reinterpret_cast<void(*)(u64)>(fn)(handle);std::lock_guard<ObjectMutex> lock(object_mutex);file_handles.erase(token);}
                    else if(binding.adapter==ServiceAdapter::FileFlush)r[0]=reinterpret_cast<u32(*)(u64)>(fn)(handle);
                    else if(binding.adapter==ServiceAdapter::FileSetSize)r[0]=reinterpret_cast<u32(*)(u64,int64_t)>(fn)(handle,u64(r[2])|(u64(r[3])<<32));
                    else if(binding.adapter==ServiceAdapter::FileWrite){
                        int64_t offset=u64(r[2])|(u64(r[3])<<32);u32 buffer=read<u32>(r[13]),size=read<u32>(r[13]+4),option=read<u32>(r[13]+8);
                        r[0]=reinterpret_cast<u32(*)(u64,int64_t,const void*,size_t,const void*)>(fn)(handle,offset,pointer(buffer,size,false),size,pointer(option,4,false));
                    }else if(binding.adapter==ServiceAdapter::FileSize){
                        auto* out=pointer(r[0],8,true);r[0]=reinterpret_cast<u32(*)(void*,u64)>(fn)(out,handle);
                    }else{
                        // AAPCS32 aligns the signed 64-bit offset to r2/r3 in both overloads.
                        int64_t offset=u64(r[2])|(u64(r[3])<<32);u32 buffer=read<u32>(r[13]),size=read<u32>(r[13]+4);
                        auto* data=pointer(buffer,size,true);
                        if(exact)r[0]=reinterpret_cast<u32(*)(u64,int64_t,void*,size_t)>(fn)(handle,offset,data,size);
                        else{u32 out=r[0];pointer(out,4,true);size_t count=0;
                            u32 rc=reinterpret_cast<u32(*)(size_t*,u64,int64_t,void*,size_t)>(fn)(&count,handle,offset,data,size);
                            if(!rc){if(count>size)throw std::runtime_error("native file read exceeds guest buffer");write<u32>(out,count);}r[0]=rc;}
                    }break;
                }
                case ServiceAdapter::DirectoryOpen:{
                    u32 out=r[0];pointer(out,4,true);auto path=string(r[1]);u64 handle=0;
                    u32 rc=reinterpret_cast<u32(*)(u64*,const char*,int)>(fn)(&handle,path.c_str(),r[2]);
                    if(!rc){u32 token;{std::lock_guard<ObjectMutex> lock(object_mutex);
                        if(next_object>=NvnCallBase)throw std::runtime_error("ARM32 handle token space exhausted");
                        token=next_object;next_object+=16;directory_handles.emplace(token,handle);}write<u32>(out,token);}
                    r[0]=rc;break;
                }
                case ServiceAdapter::DirectoryRead:case ServiceAdapter::DirectoryCount:case ServiceAdapter::DirectoryClose:{
                    bool close=binding.adapter==ServiceAdapter::DirectoryClose;
                    bool count=binding.adapter==ServiceAdapter::DirectoryCount;
                    u32 token=r[close?0:count?1:2];u64 handle=0;
                    if(close && !token)break;
                    {std::lock_guard<ObjectMutex> lock(object_mutex);auto it=directory_handles.find(token);
                        if(it==directory_handles.end())throw std::runtime_error("invalid ARM32 directory handle "+hex(token));handle=it->second;}
                    if(close){reinterpret_cast<void(*)(u64)>(fn)(handle);std::lock_guard<ObjectMutex> lock(object_mutex);directory_handles.erase(token);}
                    else if(count){auto* out=pointer(r[0],8,true);r[0]=reinterpret_cast<u32(*)(void*,u64)>(fn)(out,handle);}
                    else{
                        // DirectoryEntry has the same 0x310-byte ABI on A32 and A64;
                        // the signed 64-bit maximum is aligned to the stack after r2.
                        constexpr size_t EntrySize=0x310;
                        int64_t max=std::bit_cast<int64_t>(u64(read<u32>(r[13]))|(u64(read<u32>(r[13]+4))<<32));
                        if(max<0 || u64(max)>UINT32_MAX/EntrySize)throw std::runtime_error("invalid ARM32 directory entry count");
                        auto* out=pointer(r[0],8,true);auto* entries=pointer(r[1],size_t(max)*EntrySize,true);
                        r[0]=reinterpret_cast<u32(*)(void*,void*,u64,int64_t)>(fn)(out,entries,handle,max);
                    }break;
                }
                case ServiceAdapter::EntryType:{
                    auto* out=pointer(r[0],4,true);auto path=string(r[1]);
                    r[0]=reinterpret_cast<u32(*)(void*,const char*)>(fn)(out,path.c_str());break;
                }
                case ServiceAdapter::NoArgs:
                    if(binding.returns_result)r[0]=reinterpret_cast<u32(*)()>(fn)();
                    else reinterpret_cast<void(*)()>(fn)();
                    break;
                case ServiceAdapter::U64Result0:{u64 value=reinterpret_cast<u64(*)()>(fn)();r[0]=value;r[1]=value>>32;break;}
                case ServiceAdapter::Struct8Result0:case ServiceAdapter::Struct8Result1:{
                    // AAPCS32 returns this aggregate through hidden r0, unlike a scalar u64.
                    u32 out=r[0];pointer(out,8,true);
                    u64 value=binding.adapter==ServiceAdapter::Struct8Result0?reinterpret_cast<u64(*)()>(fn)():reinterpret_cast<u64(*)(u32)>(fn)(r[1]);
                    write<u64>(out,value);break;
                }
                case ServiceAdapter::Int1:
                    if(binding.returns_result)r[0]=reinterpret_cast<u32(*)(u32)>(fn)(r[0]);
                    else reinterpret_cast<void(*)(u32)>(fn)(r[0]);
                    break;
                case ServiceAdapter::Int2:
                    if(binding.returns_result)r[0]=reinterpret_cast<u32(*)(u32,u32)>(fn)(r[0],r[1]);
                    else reinterpret_cast<void(*)(u32,u32)>(fn)(r[0],r[1]);
                    break;
                case ServiceAdapter::NvnBootstrap:{
                    auto name=string(r[0]);r[0]=nvn_function(name,reinterpret_cast<void*(*)(const char*)>(fn)(name.c_str()));break;
                }
                case ServiceAdapter::ViVsync:{
                    auto* event=pointer(r[0],0x40,true);auto* display=native_object(r[1],"display");
                    r[0]=reinterpret_cast<u32(*)(void*,void*)>(fn)(event,display);break;
                }
                case ServiceAdapter::ViDisplay:{
                    u32 out=r[0];pointer(out,4,true);void* display=nullptr;
                    u32 rc=reinterpret_cast<u32(*)(void**)>(fn)(&display);
                    if(!rc)write<u32>(out,object_token(display,"display"));r[0]=rc;break;
                }
                case ServiceAdapter::ViLayer:case ServiceAdapter::ViWindow:{
                    bool layer=binding.adapter==ServiceAdapter::ViLayer;u32 out=r[0];pointer(out,4,true);
                    void* object=native_object(r[1],layer?"display":"layer"),*result=nullptr;
                    u32 rc=reinterpret_cast<u32(*)(void**,void*)>(fn)(&result,object);
                    if(!rc)write<u32>(out,object_token(result,layer?"layer":"native window"));r[0]=rc;break;
                }
                case ServiceAdapter::ViScaling:
                    r[0]=reinterpret_cast<u32(*)(void*,int)>(fn)(native_object(r[0],"layer"),r[1]);break;
                case ServiceAdapter::ViCrop:
                    r[0]=reinterpret_cast<u32(*)(void*,int,int,int,int)>(fn)(
                        native_object(r[0],"layer"),int32_t(r[1]),int32_t(r[2]),
                        int32_t(r[3]),int32_t(read<u32>(r[13])));break;
                case ServiceAdapter::ViReleaseLayer:case ServiceAdapter::ViReleaseDisplay:{
                    u32 token=r[0];auto* object=native_object(token,binding.adapter==ServiceAdapter::ViReleaseLayer?"layer":"display");
                    reinterpret_cast<void(*)(void*)>(fn)(object);{std::lock_guard<ObjectMutex> lock(object_mutex);forget_native_object(token);}break;
                }
                case ServiceAdapter::BufferSize2:{
                    auto* memory=pointer(r[0],r[1],true);
                    reinterpret_cast<void(*)(void*,size_t)>(fn)(memory,r[1]);break;
                }
                case ServiceAdapter::VkCreateInstance:
                    r[0]=create_vulkan_instance(fn,r[0],r[2]);
                    break;
                case ServiceAdapter::VkEnumeratePhysicalDevices:{
                    auto instance=static_cast<VkInstance>(native_object(r[0],"Vulkan instance"));
                    const u32 count_out=r[1],devices_out=r[2];
                    pointer(count_out,4,true);
                    const u32 capacity=devices_out?read<u32>(count_out):0;
                    if(capacity)pointer(devices_out,size_t(capacity)*sizeof(u32),true);
                    std::vector<VkPhysicalDevice> devices(devices_out?std::max(1u,capacity):0);
                    u32 count=capacity;
                    VkResult result=reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(fn)(instance,&count,devices_out?devices.data():nullptr);
                    if(result>=0){
                        if(devices_out){
                            if(count>capacity)throw std::runtime_error("host Vulkan device count exceeds ARM32 capacity");
                            for(u32 i=0;i<count;i++)write<u32>(devices_out+4*i,object_token(devices[i],"Vulkan physical device"));
                        }
                        write<u32>(count_out,count);
                    }
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkPhysicalProperties:{
                    // AAPCS32 removes the padding and upper word of size_t
                    // minMemoryMapAlignment. All other fields keep their sizes and alignment.
                    constexpr size_t limits=offsetof(VkPhysicalDeviceProperties,limits);
                    constexpr size_t host_size_offset=limits+offsetof(VkPhysicalDeviceLimits,minMemoryMapAlignment);
                    constexpr size_t host_tail=limits+offsetof(VkPhysicalDeviceLimits,minTexelBufferOffsetAlignment);
                    constexpr size_t guest_size_offset=596,guest_tail=600,guest_size=816;
                    static_assert(host_size_offset==600 && host_tail==608 && sizeof(VkPhysicalDeviceProperties)==824);
                    auto device=static_cast<VkPhysicalDevice>(native_object(r[0],"Vulkan physical device"));
                    auto* out=static_cast<uint8_t*>(pointer(r[1],guest_size,true));
                    VkPhysicalDeviceProperties properties{};
                    reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(fn)(device,&properties);
                    if(properties.limits.minMemoryMapAlignment>UINT32_MAX)
                        throw std::runtime_error("host Vulkan alignment exceeds ARM32 width");
                    const auto* bytes=reinterpret_cast<const uint8_t*>(&properties);
                    const u32 alignment=static_cast<u32>(properties.limits.minMemoryMapAlignment);
                    memcpy(out,bytes,guest_size_offset);
                    memcpy(out+guest_size_offset,&alignment,sizeof(alignment));
                    memcpy(out+guest_tail,bytes+host_tail,guest_size-guest_tail);
                    break;
                }
                case ServiceAdapter::VkPhysicalMemory:{
                    // Counts, memory types and 8-byte aligned heaps have the same layout.
                    static_assert(sizeof(VkPhysicalDeviceMemoryProperties)==520 &&
                                  offsetof(VkPhysicalDeviceMemoryProperties,memoryHeaps)==264);
                    auto device=static_cast<VkPhysicalDevice>(native_object(r[0],"Vulkan physical device"));
                    VkPhysicalDeviceMemoryProperties properties{};
                    auto* out=pointer(r[1],sizeof(properties),true);
                    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(fn)(device,&properties);
                    memcpy(out,&properties,sizeof(properties));
                    break;
                }
                case ServiceAdapter::VkQueueFamilyProperties:{
                    static_assert(sizeof(VkQueueFamilyProperties)==24 && alignof(VkQueueFamilyProperties)==4);
                    auto device=static_cast<VkPhysicalDevice>(native_object(r[0],"Vulkan physical device"));
                    const u32 count_out=r[1],families_out=r[2];
                    pointer(count_out,4,true);
                    u32 count=families_out?read<u32>(count_out):0;
                    auto* families=families_out?static_cast<VkQueueFamilyProperties*>(
                        pointer(families_out,size_t(count)*sizeof(VkQueueFamilyProperties),true)):nullptr;
                    reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(fn)(device,&count,families);
                    write<u32>(count_out,count);
                    break;
                }
                case ServiceAdapter::VkPhysicalFeatures:{
                    static_assert(sizeof(VkPhysicalDeviceFeatures)==220 && alignof(VkPhysicalDeviceFeatures)==4);
                    auto device=static_cast<VkPhysicalDevice>(native_object(r[0],"Vulkan physical device"));
                    auto* features=static_cast<VkPhysicalDeviceFeatures*>(pointer(r[1],sizeof(VkPhysicalDeviceFeatures),true));
                    reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(fn)(device,features);
                    break;
                }
                case ServiceAdapter::VkCreateDevice:
                    r[0]=create_vulkan_device(fn,r[0],r[1],r[3]);
                    break;
                case ServiceAdapter::VkGetDeviceQueue:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    const u32 out=r[3];
                    pointer(out,4,true);
                    VkQueue queue=nullptr;
                    reinterpret_cast<PFN_vkGetDeviceQueue>(fn)(device,r[1],r[2],&queue);
                    write<u32>(out,object_token(queue,"Vulkan queue"));
                    break;
                }
                case ServiceAdapter::VkDescriptorPoolCreate:{
                    struct GuestPoolInfo {u32 type,next,flags,max_sets,size_count,sizes;};
                    GuestPoolInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    static_assert(sizeof(VkDescriptorPoolSize)==8 && alignof(VkDescriptorPoolSize)==4);
                    auto* sizes=guest.size_count?static_cast<const VkDescriptorPoolSize*>(
                        pointer(guest.sizes,size_t(guest.size_count)*sizeof(VkDescriptorPoolSize),false)):nullptr;
                    VkDescriptorPoolCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,
                                                    guest.max_sets,guest.size_count,sizes};
                    VkDescriptorPool pool=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateDescriptorPool>(fn)(device,&info,nullptr,&pool);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(pool,"Vulkan descriptor pool"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkCommandPoolCreate:{
                    struct GuestPoolInfo {u32 type,next,flags,family;};
                    GuestPoolInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    VkCommandPoolCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,guest.family};
                    VkCommandPool pool=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateCommandPool>(fn)(device,&info,nullptr,&pool);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(pool,"Vulkan command pool"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkCommandBuffersAllocate:{
                    struct GuestAllocateInfo {u32 type,next;u64 pool;u32 level,count;};
                    GuestAllocateInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[2];
                    if(guest.count)pointer(out,size_t(guest.count)*sizeof(u32),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto pool=static_cast<VkCommandPool>(vulkan_object(guest.pool,"Vulkan command pool"));
                    VkCommandBufferAllocateInfo info{static_cast<VkStructureType>(guest.type),nullptr,pool,
                                                       static_cast<VkCommandBufferLevel>(guest.level),guest.count};
                    std::vector<VkCommandBuffer> buffers(guest.count);
                    VkResult result=reinterpret_cast<PFN_vkAllocateCommandBuffers>(fn)(device,&info,buffers.data());
                    if(result==VK_SUCCESS)
                        for(u32 i=0;i<guest.count;i++)write<u32>(out+4*i,object_token(buffers[i],"Vulkan command buffer"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkFenceCreate:{
                    struct GuestFenceInfo {u32 type,next,flags;};
                    GuestFenceInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    VkFenceCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags};
                    VkFence fence=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateFence>(fn)(device,&info,nullptr,&fence);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(fence,"Vulkan fence"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkFenceDestroy:
                    destroy_vulkan_device_object<VkFence,PFN_vkDestroyFence>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan fence");
                    break;
                case ServiceAdapter::VkFenceStatus:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto fence=static_cast<VkFence>(vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan fence"));
                    r[0]=static_cast<u32>(reinterpret_cast<PFN_vkGetFenceStatus>(fn)(device,fence));break;
                }
                case ServiceAdapter::VkFenceReset:case ServiceAdapter::VkFenceWait:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    const u32 count=r[1],handles=r[2];
                    if(count)pointer(handles,size_t(count)*sizeof(u64),false);
                    std::vector<VkFence> fences;
                    fences.reserve(count);
                    for(u32 i=0;i<count;i++)
                        fences.push_back(static_cast<VkFence>(vulkan_object(read<u64>(handles+8*i),"Vulkan fence")));
                    VkResult result=binding.adapter==ServiceAdapter::VkFenceWait?
                        reinterpret_cast<PFN_vkWaitForFences>(fn)(device,count,fences.data(),r[3],read<u64>(r[13])):
                        reinterpret_cast<PFN_vkResetFences>(fn)(device,count,fences.data());
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkRenderPassCreate:
                    r[0]=create_vulkan_render_pass(fn,r[0],r[1],r[3]);
                    break;
                case ServiceAdapter::VkShaderModuleCreate:{
                    struct GuestShaderInfo {u32 type,next,flags,code_size,code;};
                    GuestShaderInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto* code=static_cast<const u32*>(pointer(guest.code,guest.code_size,false));
                    VkShaderModuleCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,
                                                  guest.code_size,code};
                    VkShaderModule shader=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateShaderModule>(fn)(device,&info,nullptr,&shader);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(shader,"Vulkan shader module"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkShaderModuleDestroy:
                    destroy_vulkan_device_object<VkShaderModule,PFN_vkDestroyShaderModule>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan shader module");
                    break;
                case ServiceAdapter::VkSurfaceCreate:{
                    struct GuestSurfaceInfo {u32 type,next,flags,window;};
                    GuestSurfaceInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto instance=static_cast<VkInstance>(native_object(r[0],"Vulkan instance"));
                    auto* window=guest.window?native_object(guest.window,"native window"):nullptr;
                    VkViSurfaceCreateInfoNN info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,window};
                    VkSurfaceKHR surface=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateViSurfaceNN>(fn)(instance,&info,nullptr,&surface);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(surface,"Vulkan surface"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkSurfaceSupport:case ServiceAdapter::VkSurfaceCapabilities:{
                    auto physical=static_cast<VkPhysicalDevice>(native_object(r[0],"Vulkan physical device"));
                    const u64 token=u64(r[2])|(u64(r[3])<<32);
                    auto surface=static_cast<VkSurfaceKHR>(vulkan_object(token,"Vulkan surface"));
                    u32 out=read<u32>(r[13]);
                    if(binding.adapter==ServiceAdapter::VkSurfaceSupport){
                        auto* supported=static_cast<VkBool32*>(pointer(out,sizeof(VkBool32),true));
                        r[0]=static_cast<u32>(reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(fn)(
                                                       physical,r[1],surface,supported));
                    }else{
                        static_assert(sizeof(VkSurfaceCapabilitiesKHR)==52 && alignof(VkSurfaceCapabilitiesKHR)==4);
                        auto* caps=static_cast<VkSurfaceCapabilitiesKHR*>(pointer(out,sizeof(VkSurfaceCapabilitiesKHR),true));
                        r[0]=static_cast<u32>(reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(fn)(physical,surface,caps));
                    }
                    break;
                }
                case ServiceAdapter::VkSurfaceFormats:case ServiceAdapter::VkSurfacePresentModes:{
                    auto physical=static_cast<VkPhysicalDevice>(native_object(r[0],"Vulkan physical device"));
                    const u64 token=u64(r[2])|(u64(r[3])<<32);
                    auto surface=static_cast<VkSurfaceKHR>(vulkan_object(token,"Vulkan surface"));
                    u32 count_out=read<u32>(r[13]),values_out=read<u32>(r[13]+4);
                    pointer(count_out,4,true);
                    u32 count=values_out?read<u32>(count_out):0;
                    VkResult result;
                    if(binding.adapter==ServiceAdapter::VkSurfaceFormats){
                        static_assert(sizeof(VkSurfaceFormatKHR)==8 && alignof(VkSurfaceFormatKHR)==4);
                        auto* values=values_out?static_cast<VkSurfaceFormatKHR*>(
                            pointer(values_out,size_t(count)*sizeof(VkSurfaceFormatKHR),true)):nullptr;
                        result=reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(fn)(physical,surface,&count,values);
                    }else{
                        static_assert(sizeof(VkPresentModeKHR)==4);
                        auto* values=values_out?static_cast<VkPresentModeKHR*>(
                            pointer(values_out,size_t(count)*sizeof(VkPresentModeKHR),true)):nullptr;
                        result=reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(fn)(physical,surface,&count,values);
                    }
                    if(result>=0)write<u32>(count_out,count);
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkSemaphoreCreate:{
                    struct GuestSemaphoreInfo {u32 type,next,flags;};
                    GuestSemaphoreInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    VkSemaphoreCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags};
                    VkSemaphore semaphore=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateSemaphore>(fn)(device,&info,nullptr,&semaphore);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(semaphore,"Vulkan semaphore"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkSwapchainCreate:
                    r[0]=create_vulkan_swapchain(fn,r[0],r[1],r[3]);
                    break;
                case ServiceAdapter::VkSwapchainAcquire:{
                    // AAPCS32: VkSwapchainKHR occupies r2/r3; all following
                    // 64-bit handles and the final result pointer are stacked.
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto swapchain=static_cast<VkSwapchainKHR>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan swapchain"));
                    const u32 stack=r[13],out=read<u32>(stack+24);
                    pointer(out,sizeof(u32),true);
                    const u64 timeout=read<u64>(stack);
                    const auto semaphore=static_cast<VkSemaphore>(
                        vulkan_object(read<u64>(stack+8),"Vulkan semaphore"));
                    const auto fence=static_cast<VkFence>(
                        vulkan_object(read<u64>(stack+16),"Vulkan fence"));
                    u32 index=0;
                    VkResult result=reinterpret_cast<PFN_vkAcquireNextImageKHR>(fn)(
                        device,swapchain,timeout,semaphore,fence,&index);
                    if(result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR)write<u32>(out,index);
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkSwapchainPresent:{
                    struct GuestPresentInfo {
                        u32 type,next,wait_count,wait_semaphores,swap_count,swapchains,indices,results;
                    };
                    auto guest=read<GuestPresentInfo>(r[1]);
                    if(guest.next)throw std::runtime_error("ARM32 swapchain presentation has unsupported pNext");
                    if(guest.wait_count>256 || guest.swap_count>64)
                        throw std::runtime_error("ARM32 swapchain presentation batch exceeds limit");
                    std::vector<VkSemaphore> waits;
                    std::vector<VkSwapchainKHR> swaps;
                    std::vector<u32> indices;
                    std::vector<VkResult> results;
                    waits.reserve(guest.wait_count);
                    swaps.reserve(guest.swap_count);
                    indices.reserve(guest.swap_count);
                    results.resize(guest.results?guest.swap_count:0,VK_SUCCESS);
                    for(u32 i=0;i<guest.wait_count;i++)
                        waits.push_back(static_cast<VkSemaphore>(vulkan_object(
                            read<u64>(guest.wait_semaphores+size_t(i)*sizeof(u64)),
                            "Vulkan semaphore")));
                    for(u32 i=0;i<guest.swap_count;i++){
                        swaps.push_back(static_cast<VkSwapchainKHR>(vulkan_object(
                            read<u64>(guest.swapchains+size_t(i)*sizeof(u64)),
                            "Vulkan swapchain")));
                        indices.push_back(read<u32>(guest.indices+size_t(i)*sizeof(u32)));
                    }
                    if(guest.swap_count && guest.results)
                        pointer(guest.results,guest.swap_count*sizeof(u32),true);
                    VkPresentInfoKHR info{
                        static_cast<VkStructureType>(guest.type),nullptr,
                        guest.wait_count,waits.data(),guest.swap_count,swaps.data(),indices.data(),
                        results.empty()?nullptr:results.data()
                    };
                    auto queue=static_cast<VkQueue>(native_object(r[0],"Vulkan queue"));
                    VkResult status=reinterpret_cast<PFN_vkQueuePresentKHR>(fn)(queue,&info);
                    for(u32 i=0;i<results.size();i++)
                        write<u32>(guest.results+size_t(i)*sizeof(u32),static_cast<u32>(results[i]));
                    r[0]=static_cast<u32>(status);
                    break;
                }
                case ServiceAdapter::VkSwapchainDestroy:{
                    destroy_vulkan_device_object<VkSwapchainKHR,PFN_vkDestroySwapchainKHR>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan swapchain");
                    break;
                }
                case ServiceAdapter::VkSwapchainImages:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    const u64 token=u64(r[2])|(u64(r[3])<<32);
                    auto swapchain=static_cast<VkSwapchainKHR>(vulkan_object(token,"Vulkan swapchain"));
                    const u32 count_out=read<u32>(r[13]),images_out=read<u32>(r[13]+4);
                    pointer(count_out,4,true);
                    const u32 capacity=images_out?read<u32>(count_out):0;
                    if(capacity)pointer(images_out,size_t(capacity)*sizeof(u64),true);
                    std::vector<VkImage> images(images_out?std::max(1u,capacity):0);
                    u32 count=capacity;
                    VkResult result=reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(fn)(device,swapchain,&count,images_out?images.data():nullptr);
                    if(result>=0){
                        if(images_out){
                            if(count>capacity)throw std::runtime_error("host Vulkan image count exceeds ARM32 capacity");
                            for(u32 i=0;i<count;i++)write<u64>(images_out+8*i,object_token(images[i],"Vulkan image"));
                        }
                        write<u32>(count_out,count);
                    }
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkSamplerCreate:{
                    // From flags onward, the native and guest structs have the same scalar fields.
                    constexpr size_t guest_flags_offset=8,guest_size=72;
                    constexpr size_t native_flags_offset=offsetof(VkSamplerCreateInfo,flags);
                    static_assert(native_flags_offset==16 && sizeof(VkSamplerCreateInfo)==80);
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto* source=static_cast<const uint8_t*>(pointer(r[1],guest_size,false));
                    VkSamplerCreateInfo info{};
                    info.sType=static_cast<VkStructureType>(read<u32>(r[1]));
                    memcpy(reinterpret_cast<uint8_t*>(&info)+native_flags_offset,source+guest_flags_offset,
                           guest_size-guest_flags_offset);
                    VkSampler sampler=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateSampler>(fn)(device,&info,nullptr,&sampler);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(sampler,"Vulkan sampler"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkDescriptorLayoutCreate:
                    r[0]=create_vulkan_descriptor_layout(fn,r[0],r[1],r[3]);
                    break;
                case ServiceAdapter::VkImageViewCreate:{
                    struct GuestViewInfo {
                        u32 type,next,flags;
                        alignas(8) u64 image;
                        u32 view_type,format;
                        VkComponentMapping components;
                        VkImageSubresourceRange range;
                    };
                    static_assert(sizeof(GuestViewInfo)==72 && offsetof(GuestViewInfo,image)==16 &&
                                  offsetof(GuestViewInfo,range)==48);
                    GuestViewInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto image=static_cast<VkImage>(vulkan_object(guest.image,"Vulkan image"));
                    VkImageViewCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,image,
                                              static_cast<VkImageViewType>(guest.view_type),static_cast<VkFormat>(guest.format),
                                              guest.components,guest.range};
                    VkImageView view=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateImageView>(fn)(device,&info,nullptr,&view);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(view,"Vulkan image view"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkImageViewDestroy:
                    destroy_vulkan_device_object<VkImageView,PFN_vkDestroyImageView>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan image view");
                    break;
                case ServiceAdapter::VkFramebufferCreate:{
                    struct GuestFramebufferInfo {
                        u32 type,next,flags;
                        alignas(8) u64 pass;
                        u32 attachment_count,attachments,width,height,layers;
                    };
                    static_assert(offsetof(GuestFramebufferInfo,pass)==16 && offsetof(GuestFramebufferInfo,attachments)==28);
                    GuestFramebufferInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto pass=static_cast<VkRenderPass>(vulkan_object(guest.pass,"Vulkan render pass"));
                    if(guest.attachment_count)pointer(guest.attachments,size_t(guest.attachment_count)*sizeof(u64),false);
                    std::vector<VkImageView> attachments;
                    attachments.reserve(guest.attachment_count);
                    for(u32 i=0;i<guest.attachment_count;i++)
                        attachments.push_back(static_cast<VkImageView>(vulkan_object(read<u64>(guest.attachments+8*i),"Vulkan image view")));
                    VkFramebufferCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,pass,
                                                 guest.attachment_count,attachments.data(),guest.width,guest.height,guest.layers};
                    VkFramebuffer framebuffer=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateFramebuffer>(fn)(device,&info,nullptr,&framebuffer);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(framebuffer,"Vulkan framebuffer"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkBufferCreate:{
                    struct GuestBufferInfo {
                        u32 type,next,flags;
                        alignas(8) u64 size;
                        u32 usage,sharing,family_count,families;
                    };
                    static_assert(sizeof(GuestBufferInfo)==40 && offsetof(GuestBufferInfo,size)==16);
                    GuestBufferInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    const bool concurrent=guest.sharing==VK_SHARING_MODE_CONCURRENT;
                    auto* families=concurrent && guest.family_count?static_cast<const u32*>(
                        pointer(guest.families,size_t(guest.family_count)*sizeof(u32),false)):nullptr;
                    VkBufferCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,guest.size,guest.usage,
                                            static_cast<VkSharingMode>(guest.sharing),concurrent?guest.family_count:0,families};
                    VkBuffer buffer=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateBuffer>(fn)(device,&info,nullptr,&buffer);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(buffer,"Vulkan buffer"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkBufferRequirements:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto buffer=static_cast<VkBuffer>(vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan buffer"));
                    const u32 out=read<u32>(r[13]);
                    pointer(out,20,true);
                    VkMemoryRequirements requirements{};
                    reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(fn)(device,buffer,&requirements);
                    write<u64>(out,requirements.size);
                    write<u64>(out+8,requirements.alignment);
                    write<u32>(out+16,requirements.memoryTypeBits);
                    break;
                }
                case ServiceAdapter::VkMemoryAllocate:{
                    struct GuestMemoryInfo {u32 type,next;u64 size;u32 memory_type;};
                    static_assert(sizeof(GuestMemoryInfo)==24 && offsetof(GuestMemoryInfo,size)==8);
                    GuestMemoryInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    VkMemoryAllocateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.size,guest.memory_type};
                    VkDeviceMemory memory=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkAllocateMemory>(fn)(device,&info,nullptr,&memory);
                    if(result==VK_SUCCESS){
                        u32 token=object_token(memory,"Vulkan memory");
                        std::lock_guard<GuestMemoryMutex> lock(memory_mutex);
                        vulkan_memory.emplace(token,VulkanMemory{guest.size});
                        write<u64>(out,token);
                    }
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkBufferBind:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto buffer=static_cast<VkBuffer>(vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan buffer"));
                    auto memory=static_cast<VkDeviceMemory>(vulkan_object(read<u64>(r[13]),"Vulkan memory"));
                    const u64 offset=read<u64>(r[13]+8);
                    r[0]=static_cast<u32>(reinterpret_cast<PFN_vkBindBufferMemory>(fn)(device,buffer,memory,offset));
                    break;
                }
                case ServiceAdapter::VkMemoryMap:{
                    const u32 stack=regs()[13];
                    r[0]=map_vulkan_memory(fn,r[0],u64(r[2])|(u64(r[3])<<32),read<u64>(stack),
                                             read<u64>(stack+8),read<u32>(stack+16),read<u32>(stack+20));
                    break;
                }
                case ServiceAdapter::VkMemoryUnmap:case ServiceAdapter::VkMemoryFree:{
                    const u64 token=u64(r[2])|(u64(r[3])<<32);
                    if(!token)break;
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto memory=static_cast<VkDeviceMemory>(vulkan_object(token,"Vulkan memory"));
                    const bool freeing=binding.adapter==ServiceAdapter::VkMemoryFree;
                    {
                        std::lock_guard<GuestMemoryMutex> lock(memory_mutex);
                        auto allocation=vulkan_memory.find(static_cast<u32>(token));
                        if(allocation==vulkan_memory.end())throw std::runtime_error("unknown ARM32 Vulkan memory allocation");
                        if(allocation->second.mapped_address)regions.erase(allocation->second.mapped_address);
                        if(freeing)vulkan_memory.erase(allocation);
                        else allocation->second.mapped_address=0;
                    }
                    if(freeing){
                        reinterpret_cast<PFN_vkFreeMemory>(fn)(device,memory,nullptr);
                        std::lock_guard<ObjectMutex> lock(object_mutex);
                        forget_native_object(static_cast<u32>(token));
                    }else reinterpret_cast<PFN_vkUnmapMemory>(fn)(device,memory);
                    break;
                }
                case ServiceAdapter::VkPipelineLayoutCreate:{
                    struct GuestPipelineLayoutInfo {u32 type,next,flags,set_count,sets,range_count,ranges;};
                    GuestPipelineLayoutInfo guest;
                    memcpy(&guest,pointer(r[1],sizeof(guest),false),sizeof(guest));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    if(guest.set_count)pointer(guest.sets,size_t(guest.set_count)*sizeof(u64),false);
                    std::vector<VkDescriptorSetLayout> sets;
                    sets.reserve(guest.set_count);
                    for(u32 i=0;i<guest.set_count;i++)
                        sets.push_back(static_cast<VkDescriptorSetLayout>(
                            vulkan_object(read<u64>(guest.sets+8*i),"Vulkan descriptor set layout")));
                    static_assert(sizeof(VkPushConstantRange)==12 && alignof(VkPushConstantRange)==4);
                    auto* ranges=guest.range_count?static_cast<const VkPushConstantRange*>(
                        pointer(guest.ranges,size_t(guest.range_count)*sizeof(VkPushConstantRange),false)):nullptr;
                    VkPipelineLayoutCreateInfo info{static_cast<VkStructureType>(guest.type),nullptr,guest.flags,
                                                    guest.set_count,sets.data(),guest.range_count,ranges};
                    VkPipelineLayout layout=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreatePipelineLayout>(fn)(device,&info,nullptr,&layout);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(layout,"Vulkan pipeline layout"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkCmdBeginRenderPass:{
                    struct GuestRenderPassBeginInfo {
                        u32 type,next;
                        alignas(8) u64 pass,framebuffer;
                        VkRect2D area;
                        u32 clear_count,clear_values;
                    };
                    static_assert(sizeof(GuestRenderPassBeginInfo)==48 &&
                                  offsetof(GuestRenderPassBeginInfo,pass)==8 &&
                                  offsetof(GuestRenderPassBeginInfo,area)==24);
                    auto guest=read<GuestRenderPassBeginInfo>(r[1]);
                    if(guest.type!=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO || guest.next)
                        throw std::runtime_error("ARM32 Vulkan render-pass begin has unsupported sType or pNext");
                    if(guest.clear_count>256)
                        throw std::runtime_error("ARM32 render-pass clear value count exceeds limit");
                    std::vector<VkClearValue> clears;
                    if(guest.clear_count){
                        auto* first=static_cast<const VkClearValue*>(pointer(
                            guest.clear_values,size_t(guest.clear_count)*sizeof(VkClearValue),false));
                        clears.assign(first,first+guest.clear_count);
                    }
                    VkRenderPassBeginInfo info{
                        VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,
                        static_cast<VkRenderPass>(vulkan_object(guest.pass,"Vulkan render pass")),
                        static_cast<VkFramebuffer>(vulkan_object(guest.framebuffer,"Vulkan framebuffer")),
                        guest.area,guest.clear_count,clears.data()
                    };
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdBeginRenderPass>(fn)(
                        command,&info,static_cast<VkSubpassContents>(r[2]));
                    break;
                }
                case ServiceAdapter::VkCmdNextSubpass:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdNextSubpass>(fn)(
                        command,static_cast<VkSubpassContents>(r[1]));
                    break;
                }
                case ServiceAdapter::VkCmdEndRenderPass:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdEndRenderPass>(fn)(command);
                    break;
                }
                case ServiceAdapter::VkCmdCopyBuffer:{
                    // AAPCS32: the first 64-bit buffer skips r1, uses r2/r3;
                    // subsequent handles and arguments are on the stack.
                    static_assert(sizeof(VkBufferCopy)==24);
                    const u32 stack=r[13],count=read<u32>(stack+8);
                    if(count>65536)throw std::runtime_error("ARM32 Vulkan buffer copy count exceeds limit");
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto src=static_cast<VkBuffer>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan buffer"));
                    auto dst=static_cast<VkBuffer>(vulkan_object(
                        read<u64>(stack),"Vulkan buffer"));
                    const u32 addr=read<u32>(stack+12);
                    const auto* regions=count?static_cast<const VkBufferCopy*>(
                        pointer(addr,size_t(count)*sizeof(VkBufferCopy),false)):nullptr;
                    reinterpret_cast<PFN_vkCmdCopyBuffer>(fn)(
                        command,src,dst,count,regions);
                    break;
                }
                case ServiceAdapter::VkCmdCopyBufferToImage:{
                    static_assert(sizeof(VkBufferImageCopy)==56);
                    const u32 stack=r[13],count=read<u32>(stack+12);
                    if(count>65536)throw std::runtime_error("ARM32 Vulkan buffer-to-image region count exceeds limit");
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto src=static_cast<VkBuffer>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan buffer"));
                    auto dst=static_cast<VkImage>(vulkan_object(
                        read<u64>(stack),"Vulkan image"));
                    const u32 addr=read<u32>(stack+16);
                    const auto* regions=count?static_cast<const VkBufferImageCopy*>(
                        pointer(addr,size_t(count)*sizeof(VkBufferImageCopy),false)):nullptr;
                    reinterpret_cast<PFN_vkCmdCopyBufferToImage>(fn)(
                        command,src,dst,static_cast<VkImageLayout>(read<u32>(stack+8)),
                        count,regions);
                    break;
                }
                case ServiceAdapter::VkCmdCopyImageToBuffer:{
                    static_assert(sizeof(VkBufferImageCopy)==56);
                    const u32 stack=r[13],count=read<u32>(stack+16);
                    if(count>65536)throw std::runtime_error("ARM32 Vulkan image-to-buffer region count exceeds limit");
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto src=static_cast<VkImage>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan image"));
                    auto dst=static_cast<VkBuffer>(vulkan_object(
                        read<u64>(stack+8),"Vulkan buffer"));
                    const u32 addr=read<u32>(stack+20);
                    const auto* regions=count?static_cast<const VkBufferImageCopy*>(
                        pointer(addr,size_t(count)*sizeof(VkBufferImageCopy),false)):nullptr;
                    reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(fn)(
                        command,src,static_cast<VkImageLayout>(read<u32>(stack)),
                        dst,count,regions);
                    break;
                }
                case ServiceAdapter::VkCmdCopyImage:
                case ServiceAdapter::VkCmdBlitImage:{
                    static_assert(sizeof(VkImageCopy)==68 && sizeof(VkImageBlit)==80);
                    const u32 stack=r[13],count=read<u32>(stack+20),addr=read<u32>(stack+24);
                    if(count>65536)throw std::runtime_error("ARM32 Vulkan image copy region count exceeds limit");
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto src=static_cast<VkImage>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan image"));
                    auto dst=static_cast<VkImage>(vulkan_object(
                        read<u64>(stack+8),"Vulkan image"));
                    const auto src_layout=static_cast<VkImageLayout>(read<u32>(stack));
                    const auto dst_layout=static_cast<VkImageLayout>(read<u32>(stack+16));
                    if(binding.adapter==ServiceAdapter::VkCmdBlitImage){
                        const auto* regions=count?static_cast<const VkImageBlit*>(
                            pointer(addr,size_t(count)*sizeof(VkImageBlit),false)):nullptr;
                        reinterpret_cast<PFN_vkCmdBlitImage>(fn)(
                            command,src,src_layout,dst,dst_layout,count,regions,
                            static_cast<VkFilter>(read<u32>(stack+28)));
                    }else{
                        const auto* regions=count?static_cast<const VkImageCopy*>(
                            pointer(addr,size_t(count)*sizeof(VkImageCopy),false)):nullptr;
                        reinterpret_cast<PFN_vkCmdCopyImage>(fn)(
                            command,src,src_layout,dst,dst_layout,count,regions);
                    }
                    break;
                }
                case ServiceAdapter::VkCmdPipelineBarrier:{
                    struct GuestMemoryBarrier {u32 type,next,src,dst;};
                    struct GuestBufferBarrier {
                        u32 type,next,src,dst,src_family,dst_family;
                        alignas(8) u64 buffer,offset,size;
                    };
                    struct GuestImageBarrier {
                        u32 type,next,src,dst,old_layout,new_layout,src_family,dst_family;
                        alignas(8) u64 image;
                        VkImageSubresourceRange range;
                    };
                    static_assert(sizeof(GuestMemoryBarrier)==16);
                    static_assert(sizeof(GuestBufferBarrier)==48 && offsetof(GuestBufferBarrier,buffer)==24);
                    static_assert(sizeof(GuestImageBarrier)==64 && offsetof(GuestImageBarrier,image)==32);
                    const u32 stack=r[13];
                    const u32 mem_count=read<u32>(stack),mem_addr=read<u32>(stack+4);
                    const u32 buffer_count=read<u32>(stack+8),buffer_addr=read<u32>(stack+12);
                    const u32 image_count=read<u32>(stack+16),image_addr=read<u32>(stack+20);
                    if(mem_count>1024 || buffer_count>1024 || image_count>1024)
                        throw std::runtime_error("ARM32 Vulkan barrier count exceeds limit");
                    std::vector<VkMemoryBarrier> memory;
                    std::vector<VkBufferMemoryBarrier> buffers;
                    std::vector<VkImageMemoryBarrier> images;
                    memory.reserve(mem_count);buffers.reserve(buffer_count);images.reserve(image_count);
                    for(u32 i=0;i<mem_count;i++){
                        auto g=read<GuestMemoryBarrier>(mem_addr+size_t(i)*sizeof(GuestMemoryBarrier));
                        if(g.next)throw std::runtime_error("ARM32 memory barrier has unsupported pNext");
                        memory.push_back({static_cast<VkStructureType>(g.type),nullptr,g.src,g.dst});
                    }
                    for(u32 i=0;i<buffer_count;i++){
                        auto g=read<GuestBufferBarrier>(buffer_addr+size_t(i)*sizeof(GuestBufferBarrier));
                        if(g.next)throw std::runtime_error("ARM32 buffer barrier has unsupported pNext");
                        buffers.push_back({static_cast<VkStructureType>(g.type),nullptr,g.src,g.dst,
                            g.src_family,g.dst_family,static_cast<VkBuffer>(vulkan_object(g.buffer,"Vulkan buffer")),
                            g.offset,g.size});
                    }
                    for(u32 i=0;i<image_count;i++){
                        auto g=read<GuestImageBarrier>(image_addr+size_t(i)*sizeof(GuestImageBarrier));
                        if(g.next)throw std::runtime_error("ARM32 image barrier has unsupported pNext");
                        images.push_back({static_cast<VkStructureType>(g.type),nullptr,g.src,g.dst,
                            static_cast<VkImageLayout>(g.old_layout),static_cast<VkImageLayout>(g.new_layout),
                            g.src_family,g.dst_family,static_cast<VkImage>(vulkan_object(g.image,"Vulkan image")),
                            g.range});
                    }
                    auto command=static_cast<VkCommandBuffer>(native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdPipelineBarrier>(fn)(
                        command,r[1],r[2],r[3],mem_count,memory.data(),
                        buffer_count,buffers.data(),image_count,images.data());
                    break;
                }
                case ServiceAdapter::VkCmdWriteTimestamp:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto pool=static_cast<VkQueryPool>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan query pool"));
                    reinterpret_cast<PFN_vkCmdWriteTimestamp>(fn)(
                        command,static_cast<VkPipelineStageFlagBits>(r[1]),pool,read<u32>(r[13]));
                    break;
                }
                case ServiceAdapter::VkCmdResetQueryPool:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto pool=static_cast<VkQueryPool>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan query pool"));
                    reinterpret_cast<PFN_vkCmdResetQueryPool>(fn)(
                        command,pool,read<u32>(r[13]),read<u32>(r[13]+4));
                    break;
                }
                case ServiceAdapter::VkCmdBeginQuery:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto pool=static_cast<VkQueryPool>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan query pool"));
                    reinterpret_cast<PFN_vkCmdBeginQuery>(fn)(
                        command,pool,read<u32>(r[13]),read<u32>(r[13]+4));
                    break;
                }
                case ServiceAdapter::VkCmdEndQuery:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto pool=static_cast<VkQueryPool>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan query pool"));
                    reinterpret_cast<PFN_vkCmdEndQuery>(fn)(command,pool,read<u32>(r[13]));
                    break;
                }
                case ServiceAdapter::VkCmdCopyQueryPoolResults:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto pool=static_cast<VkQueryPool>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan query pool"));
                    const u32 stack=r[13];
                    auto buffer=static_cast<VkBuffer>(vulkan_object(
                        read<u64>(stack+8),"Vulkan buffer"));
                    reinterpret_cast<PFN_vkCmdCopyQueryPoolResults>(fn)(
                        command,pool,read<u32>(stack),read<u32>(stack+4),buffer,
                        read<u64>(stack+16),read<u64>(stack+24),read<u32>(stack+32));
                    break;
                }
                case ServiceAdapter::VkCmdPushConstants:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto layout=static_cast<VkPipelineLayout>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline layout"));
                    const u32 stack=r[13];
                    const u32 size=read<u32>(stack+8),value=read<u32>(stack+12);
                    if(size>256)throw std::runtime_error("ARM32 Vulkan push constants exceed 256 bytes");
                    reinterpret_cast<PFN_vkCmdPushConstants>(fn)(
                        command,layout,read<u32>(stack),read<u32>(stack+4),size,
                        size?pointer(value,size,false):nullptr);
                    break;
                }
                case ServiceAdapter::VkCommandBufferReset:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    r[0]=static_cast<u32>(
                        reinterpret_cast<PFN_vkResetCommandBuffer>(fn)(command,r[1]));
                    break;
                }
                case ServiceAdapter::VkCommandBufferBegin:{
                    struct GuestCommandBufferBeginInfo {u32 type,next,flags,inheritance;};
                    struct GuestCommandBufferInheritanceInfo {
                        u32 type,next;
                        alignas(8) u64 pass;
                        u32 subpass;
                        alignas(8) u64 framebuffer;
                        u32 occlusion,query_flags,statistics;
                    };
                    static_assert(sizeof(GuestCommandBufferInheritanceInfo)==48);
                    auto g=read<GuestCommandBufferBeginInfo>(r[1]);
                    if(g.next)throw std::runtime_error("ARM32 command buffer begin has unsupported pNext");
                    VkCommandBufferInheritanceInfo inheritance{};
                    if(g.inheritance){
                        auto h=read<GuestCommandBufferInheritanceInfo>(g.inheritance);
                        if(h.next)throw std::runtime_error("ARM32 command buffer inheritance has unsupported pNext");
                        inheritance.sType=static_cast<VkStructureType>(h.type);
                        inheritance.renderPass=h.pass?static_cast<VkRenderPass>(
                            vulkan_object(h.pass,"Vulkan render pass")):VK_NULL_HANDLE;
                        inheritance.subpass=h.subpass;
                        inheritance.framebuffer=h.framebuffer?static_cast<VkFramebuffer>(
                            vulkan_object(h.framebuffer,"Vulkan framebuffer")):VK_NULL_HANDLE;
                        inheritance.occlusionQueryEnable=h.occlusion;
                        inheritance.queryFlags=h.query_flags;
                        inheritance.pipelineStatistics=h.statistics;
                    }
                    VkCommandBufferBeginInfo info{
                        static_cast<VkStructureType>(g.type),nullptr,g.flags,
                        g.inheritance?&inheritance:nullptr
                    };
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    r[0]=static_cast<u32>(
                        reinterpret_cast<PFN_vkBeginCommandBuffer>(fn)(command,&info));
                    break;
                }
                case ServiceAdapter::VkCommandBufferEnd:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    r[0]=static_cast<u32>(reinterpret_cast<PFN_vkEndCommandBuffer>(fn)(command));
                    break;
                }
                case ServiceAdapter::VkCmdBindDescriptorSets:{
                    // AAPCS32 aligns the 64-bit pipeline layout in r2/r3.
                    // The set range, handle array and dynamic offsets follow
                    // on the guest stack (with four-byte pointers).
                    const u32 stack=r[13],first=read<u32>(stack),
                              count=read<u32>(stack+4),sets_addr=read<u32>(stack+8),
                              dynamic_count=read<u32>(stack+12),
                              dynamic_addr=read<u32>(stack+16);
                    if(count>4096 || dynamic_count>4096)
                        throw std::runtime_error("ARM32 Vulkan bound descriptor count exceeds limit");
                    std::vector<VkDescriptorSet> sets;
                    std::vector<u32> offsets;
                    sets.reserve(count);
                    offsets.reserve(dynamic_count);
                    for(u32 i=0;i<count;i++)
                        sets.push_back(static_cast<VkDescriptorSet>(
                            vulkan_object(read<u64>(sets_addr+size_t(i)*sizeof(u64)),
                                          "Vulkan descriptor set")));
                    for(u32 i=0;i<dynamic_count;i++)
                        offsets.push_back(read<u32>(dynamic_addr+size_t(i)*sizeof(u32)));
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto layout=static_cast<VkPipelineLayout>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline layout"));
                    reinterpret_cast<PFN_vkCmdBindDescriptorSets>(fn)(
                        command,static_cast<VkPipelineBindPoint>(r[1]),layout,
                        first,count,sets.data(),dynamic_count,offsets.data());
                    break;
                }
                case ServiceAdapter::VkCmdBindVertexBuffers:{
                    if(r[2]>256)
                        throw std::runtime_error("ARM32 Vulkan vertex buffer count exceeds limit");
                    std::vector<VkBuffer> buffers;
                    std::vector<VkDeviceSize> offsets;
                    buffers.reserve(r[2]);
                    offsets.reserve(r[2]);
                    const u32 offsets_addr=read<u32>(r[13]);
                    for(u32 i=0;i<r[2];i++){
                        buffers.push_back(static_cast<VkBuffer>(
                            vulkan_object(read<u64>(r[3]+size_t(i)*sizeof(u64)),
                                          "Vulkan buffer")));
                        offsets.push_back(read<u64>(
                            offsets_addr+size_t(i)*sizeof(VkDeviceSize)));
                    }
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdBindVertexBuffers>(fn)(
                        command,r[1],r[2],buffers.data(),offsets.data());
                    break;
                }
                case ServiceAdapter::VkCmdBindIndexBuffer:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto buffer=static_cast<VkBuffer>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan buffer"));
                    reinterpret_cast<PFN_vkCmdBindIndexBuffer>(fn)(
                        command,buffer,read<u64>(r[13]),
                        static_cast<VkIndexType>(read<u32>(r[13]+8)));
                    break;
                }
                case ServiceAdapter::VkCmdDraw:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdDraw>(fn)(
                        command,r[1],r[2],r[3],read<u32>(r[13]));
                    break;
                }
                case ServiceAdapter::VkCmdDrawIndexed:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdDrawIndexed>(fn)(
                        command,r[1],r[2],r[3],
                        static_cast<int32_t>(read<u32>(r[13])),read<u32>(r[13]+4));
                    break;
                }
                case ServiceAdapter::VkCmdDispatch:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    reinterpret_cast<PFN_vkCmdDispatch>(fn)(
                        command,r[1],r[2],r[3]);
                    break;
                }
                case ServiceAdapter::VkCmdBindPipeline:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    auto pipeline=static_cast<VkPipeline>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline"));
                    reinterpret_cast<PFN_vkCmdBindPipeline>(fn)(
                        command,static_cast<VkPipelineBindPoint>(r[1]),pipeline);
                    break;
                }
                case ServiceAdapter::VkCmdSetViewport:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    if(r[2]>16)throw std::runtime_error("ARM32 viewport count exceeds limit");
                    auto* viewports=r[2]?static_cast<const VkViewport*>(
                        pointer(r[3],size_t(r[2])*sizeof(VkViewport),false)):nullptr;
                    reinterpret_cast<PFN_vkCmdSetViewport>(fn)(command,r[1],r[2],viewports);
                    break;
                }
                case ServiceAdapter::VkCmdSetScissor:{
                    auto command=static_cast<VkCommandBuffer>(
                        native_object(r[0],"Vulkan command buffer"));
                    if(r[2]>16)throw std::runtime_error("ARM32 scissor count exceeds limit");
                    auto* scissors=r[2]?static_cast<const VkRect2D*>(
                        pointer(r[3],size_t(r[2])*sizeof(VkRect2D),false)):nullptr;
                    reinterpret_cast<PFN_vkCmdSetScissor>(fn)(command,r[1],r[2],scissors);
                    break;
                }
                case ServiceAdapter::VkPipelineCacheMerge:{
                    // AAPCS32 aligns the first 64-bit handle to r2/r3; the
                    // count and pointer therefore follow on the guest stack.
                    const u32 count=read<u32>(r[13]),sources=read<u32>(r[13]+4);
                    if(count>4096)throw std::runtime_error("ARM32 Vulkan cache merge count exceeds 4096");
                    std::vector<VkPipelineCache> caches;
                    caches.reserve(count);
                    for(u32 i=0;i<count;i++)
                        caches.push_back(static_cast<VkPipelineCache>(
                            vulkan_object(read<u64>(sources+size_t(i)*sizeof(u64)),
                                          "Vulkan pipeline cache")));
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto destination=static_cast<VkPipelineCache>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline cache"));
                    r[0]=static_cast<u32>(
                        reinterpret_cast<PFN_vkMergePipelineCaches>(fn)(
                            device,destination,count,caches.data()));
                    break;
                }
                case ServiceAdapter::VkPipelineCacheCreate:{
                    struct GuestPipelineCacheInfo {u32 type,next,flags,data_size,data;};
                    static_assert(sizeof(GuestPipelineCacheInfo)==20);
                    auto g=read<GuestPipelineCacheInfo>(r[1]);
                    if(g.next)throw std::runtime_error("ARM32 Vulkan pipeline cache has unsupported pNext");
                    if(r[2])throw std::runtime_error("ARM32 Vulkan cache allocation callbacks require a bridge");
                    if(g.data_size>16*1024*1024)
                        throw std::runtime_error("ARM32 Vulkan pipeline cache initial data exceeds limit");
                    VkPipelineCacheCreateInfo info{
                        static_cast<VkStructureType>(g.type),nullptr,g.flags,g.data_size,
                        g.data_size?pointer(g.data,g.data_size,false):nullptr
                    };
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    VkPipelineCache cache=VK_NULL_HANDLE;
                    auto result=reinterpret_cast<PFN_vkCreatePipelineCache>(fn)(
                        device,&info,nullptr,&cache);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(cache,"Vulkan pipeline cache"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkPipelineCacheDestroy:{
                    destroy_vulkan_device_object<VkPipelineCache,PFN_vkDestroyPipelineCache>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline cache");
                    break;
                }
                case ServiceAdapter::VkPipelineCacheData:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto cache=static_cast<VkPipelineCache>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline cache"));
                    const u32 stack=r[13],size_addr=read<u32>(stack),data_addr=read<u32>(stack+4);
                    pointer(size_addr,sizeof(u32),true);
                    const u32 capacity=data_addr?read<u32>(size_addr):0;
                    if(capacity>16*1024*1024)
                        throw std::runtime_error("ARM32 Vulkan cache data buffer exceeds limit");
                    size_t size=capacity;
                    auto* data=data_addr?pointer(data_addr,capacity,true):nullptr;
                    auto result=reinterpret_cast<PFN_vkGetPipelineCacheData>(fn)(
                        device,cache,&size,data);
                    if(size>UINT32_MAX)
                        throw std::runtime_error("ARM32 Vulkan cache size exceeds guest size_t");
                    write<u32>(size_addr,static_cast<u32>(size));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkQueueSubmit:{
                    struct GuestSubmitInfo {
                        u32 type,next,wait_count,wait_semaphores,wait_stages,
                            command_count,commands,signal_count,signal_semaphores;
                    };
                    static_assert(sizeof(GuestSubmitInfo)==36);
                    struct SubmitStorage {
                        VkSubmitInfo info{};
                        std::vector<VkSemaphore> waits,signals;
                        std::vector<VkPipelineStageFlags> stages;
                        std::vector<VkCommandBuffer> commands;
                    };
                    if(r[1]>256)throw std::runtime_error("ARM32 Vulkan submission count exceeds limit");
                    auto queue=static_cast<VkQueue>(native_object(r[0],"Vulkan queue"));
                    std::vector<SubmitStorage> storage(r[1]);
                    std::vector<VkSubmitInfo> infos(r[1]);
                    for(u32 i=0;i<r[1];i++){
                        auto g=read<GuestSubmitInfo>(r[2]+size_t(i)*sizeof(GuestSubmitInfo));
                        if(g.next)throw std::runtime_error("ARM32 Vulkan submission has unsupported pNext");
                        if(g.wait_count>4096 || g.command_count>4096 || g.signal_count>4096)
                            throw std::runtime_error("ARM32 Vulkan submission component exceeds limit");
                        auto& st=storage[i];
                        st.waits.reserve(g.wait_count);
                        st.stages.reserve(g.wait_count);
                        st.commands.reserve(g.command_count);
                        st.signals.reserve(g.signal_count);
                        for(u32 j=0;j<g.wait_count;j++){
                            st.waits.push_back(static_cast<VkSemaphore>(
                                vulkan_object(read<u64>(g.wait_semaphores+size_t(j)*8),"Vulkan semaphore")));
                            st.stages.push_back(read<u32>(g.wait_stages+size_t(j)*4));
                        }
                        for(u32 j=0;j<g.command_count;j++)
                            st.commands.push_back(static_cast<VkCommandBuffer>(
                                native_object(read<u32>(g.commands+size_t(j)*4),"Vulkan command buffer")));
                        for(u32 j=0;j<g.signal_count;j++)
                            st.signals.push_back(static_cast<VkSemaphore>(
                                vulkan_object(read<u64>(g.signal_semaphores+size_t(j)*8),"Vulkan semaphore")));
                        st.info={static_cast<VkStructureType>(g.type),nullptr,
                                 g.wait_count,st.waits.data(),st.stages.data(),
                                 g.command_count,st.commands.data(),
                                 g.signal_count,st.signals.data()};
                        infos[i]=st.info;
                    }
                    auto fence=static_cast<VkFence>(
                        vulkan_object(read<u64>(r[13]),"Vulkan fence"));
                    r[0]=static_cast<u32>(
                        reinterpret_cast<PFN_vkQueueSubmit>(fn)(queue,r[1],infos.data(),fence));
                    break;
                }
                case ServiceAdapter::VkQueueWaitIdle:{
                    auto queue=static_cast<VkQueue>(native_object(r[0],"Vulkan queue"));
                    r[0]=static_cast<u32>(reinterpret_cast<PFN_vkQueueWaitIdle>(fn)(queue));
                    break;
                }
                case ServiceAdapter::VkDeviceWaitIdle:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    r[0]=static_cast<u32>(reinterpret_cast<PFN_vkDeviceWaitIdle>(fn)(device));
                    break;
                }
                case ServiceAdapter::VkMappedRangesSync:{
                    struct GuestMappedRange {
                        u32 type,next;
                        alignas(8) u64 memory,offset,size;
                    };
                    static_assert(sizeof(GuestMappedRange)==32);
                    if(r[1]>1024)throw std::runtime_error("ARM32 Vulkan mapped range count exceeds limit");
                    std::vector<VkMappedMemoryRange> ranges;
                    ranges.reserve(r[1]);
                    for(u32 i=0;i<r[1];i++){
                        auto g=read<GuestMappedRange>(r[2]+size_t(i)*sizeof(GuestMappedRange));
                        if(g.next)throw std::runtime_error("ARM32 mapped range has unsupported pNext");
                        ranges.push_back({static_cast<VkStructureType>(g.type),nullptr,
                            static_cast<VkDeviceMemory>(vulkan_object(g.memory,"Vulkan memory")),
                            g.offset,g.size});
                    }
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    using Fn=VkResult(*)(VkDevice,u32,const VkMappedMemoryRange*);
                    r[0]=static_cast<u32>(
                        reinterpret_cast<Fn>(fn)(device,r[1],ranges.data()));
                    break;
                }
                case ServiceAdapter::VkImageSubresourceLayout:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto image=static_cast<VkImage>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan image"));
                    const u32 stack=r[13],subresource=read<u32>(stack),output=read<u32>(stack+4);
                    const VkImageSubresource sub=read<VkImageSubresource>(subresource);
                    pointer(output,sizeof(VkSubresourceLayout),true);
                    VkSubresourceLayout layout{};
                    reinterpret_cast<PFN_vkGetImageSubresourceLayout>(fn)(
                        device,image,&sub,&layout);
                    memcpy(pointer(output,sizeof(layout),true),&layout,sizeof(layout));
                    break;
                }
                case ServiceAdapter::VkImageRequirements2:
                case ServiceAdapter::VkBufferRequirements2:{
                    // VkMemoryRequirements2 carries 64-bit sizes but its
                    // pNext pointer occupies one word in the AArch32 guest.
                    struct GuestRequirementsInfo2 {
                        u32 type,next;
                        alignas(8) u64 object;
                    };
                    struct GuestRequirements2 {
                        u32 type,next;
                        alignas(8) u64 size,alignment;
                        u32 bits,reserved;
                    };
                    struct GuestDedicatedRequirements {
                        u32 type,next,prefers,required;
                    };
                    static_assert(sizeof(GuestRequirementsInfo2)==16 &&
                                  offsetof(GuestRequirementsInfo2,object)==8);
                    static_assert(sizeof(GuestRequirements2)==32 &&
                                  offsetof(GuestRequirements2,size)==8);
                    auto guest=read<GuestRequirementsInfo2>(r[1]);
                    if(guest.next)
                        throw std::runtime_error("ARM32 Vulkan memory requirements input pNext unsupported");
                    const bool image=binding.adapter==ServiceAdapter::VkImageRequirements2;
                    if(guest.type!=(image?VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2:
                                          VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2))
                        throw std::runtime_error("ARM32 Vulkan memory requirements input sType mismatch");
                    const u32 out=r[2];
                    auto guest_out=read<GuestRequirements2>(out);
                    if(guest_out.type!=VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2)
                        throw std::runtime_error("ARM32 Vulkan memory requirements output sType mismatch");
                    VkMemoryDedicatedRequirements dedicated{
                        VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS,nullptr,VK_FALSE,VK_FALSE
                    };
                    if(guest_out.next){
                        auto ext=read<GuestDedicatedRequirements>(guest_out.next);
                        if(ext.type!=VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS || ext.next)
                            throw std::runtime_error("ARM32 Vulkan memory requirements output pNext unsupported");
                    }
                    VkMemoryRequirements2 requirements{
                        VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
                        guest_out.next?&dedicated:nullptr,{}
                    };
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    if(image){
                        VkImageMemoryRequirementsInfo2 info{
                            VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,nullptr,
                            static_cast<VkImage>(vulkan_object(guest.object,"Vulkan image"))
                        };
                        reinterpret_cast<PFN_vkGetImageMemoryRequirements2>(fn)(
                            device,&info,&requirements);
                    }else{
                        VkBufferMemoryRequirementsInfo2 info{
                            VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2,nullptr,
                            static_cast<VkBuffer>(vulkan_object(guest.object,"Vulkan buffer"))
                        };
                        reinterpret_cast<PFN_vkGetBufferMemoryRequirements2>(fn)(
                            device,&info,&requirements);
                    }
                    guest_out.size=requirements.memoryRequirements.size;
                    guest_out.alignment=requirements.memoryRequirements.alignment;
                    guest_out.bits=requirements.memoryRequirements.memoryTypeBits;
                    write<GuestRequirements2>(out,guest_out);
                    if(guest_out.next){
                        auto ext=read<GuestDedicatedRequirements>(guest_out.next);
                        ext.prefers=dedicated.prefersDedicatedAllocation;
                        ext.required=dedicated.requiresDedicatedAllocation;
                        write<GuestDedicatedRequirements>(guest_out.next,ext);
                    }
                    break;
                }
                case ServiceAdapter::VkImageBind2:
                case ServiceAdapter::VkBufferBind2:{
                    struct GuestBindMemoryInfo {
                        u32 type,next;
                        alignas(8) u64 object,memory,offset;
                    };
                    static_assert(sizeof(GuestBindMemoryInfo)==32 &&
                                  offsetof(GuestBindMemoryInfo,memory)==16);
                    if(r[1]>4096)throw std::runtime_error("ARM32 Vulkan memory bind count exceeds limit");
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    const bool image=binding.adapter==ServiceAdapter::VkImageBind2;
                    if(image){
                        std::vector<VkBindImageMemoryInfo> infos;
                        infos.reserve(r[1]);
                        for(u32 i=0;i<r[1];i++){
                            auto g=read<GuestBindMemoryInfo>(
                                r[2]+size_t(i)*sizeof(GuestBindMemoryInfo));
                            if(g.type!=VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO || g.next)
                                throw std::runtime_error("ARM32 Vulkan image memory binding has unsupported pNext or sType");
                            infos.push_back({VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,nullptr,
                                static_cast<VkImage>(vulkan_object(g.object,"Vulkan image")),
                                static_cast<VkDeviceMemory>(vulkan_object(g.memory,"Vulkan memory")),g.offset});
                        }
                        r[0]=static_cast<u32>(
                            reinterpret_cast<PFN_vkBindImageMemory2>(fn)(device,r[1],infos.data()));
                    }else{
                        std::vector<VkBindBufferMemoryInfo> infos;
                        infos.reserve(r[1]);
                        for(u32 i=0;i<r[1];i++){
                            auto g=read<GuestBindMemoryInfo>(
                                r[2]+size_t(i)*sizeof(GuestBindMemoryInfo));
                            if(g.type!=VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO || g.next)
                                throw std::runtime_error("ARM32 Vulkan buffer memory binding has unsupported pNext or sType");
                            infos.push_back({VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO,nullptr,
                                static_cast<VkBuffer>(vulkan_object(g.object,"Vulkan buffer")),
                                static_cast<VkDeviceMemory>(vulkan_object(g.memory,"Vulkan memory")),g.offset});
                        }
                        r[0]=static_cast<u32>(
                            reinterpret_cast<PFN_vkBindBufferMemory2>(fn)(device,r[1],infos.data()));
                    }
                    break;
                }
                case ServiceAdapter::VkImageRequirements:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto image=static_cast<VkImage>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan image"));
                    const u32 out=read<u32>(r[13]);
                    pointer(out,20,true);
                    VkMemoryRequirements requirements{};
                    reinterpret_cast<PFN_vkGetImageMemoryRequirements>(fn)(device,image,&requirements);
                    write<u64>(out,requirements.size);
                    write<u64>(out+8,requirements.alignment);
                    write<u32>(out+16,requirements.memoryTypeBits);
                    break;
                }
                case ServiceAdapter::VkImageBind:{
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto image=static_cast<VkImage>(
                        vulkan_object(u64(r[2])|(u64(r[3])<<32),"Vulkan image"));
                    auto memory=static_cast<VkDeviceMemory>(
                        vulkan_object(read<u64>(r[13]),"Vulkan memory"));
                    const u64 offset=read<u64>(r[13]+8);
                    r[0]=static_cast<u32>(
                        reinterpret_cast<PFN_vkBindImageMemory>(fn)(device,image,memory,offset));
                    break;
                }
                case ServiceAdapter::VkImageCreate:{
                    struct GuestImageInfo {
                        u32 type,next,flags,image_type,format,width,height,depth,mip_levels,
                            array_layers,samples,tiling,usage,sharing,family_count,families,layout;
                    };
                    static_assert(sizeof(GuestImageInfo)==68);
                    auto g=read<GuestImageInfo>(r[1]);
                    if(g.next)throw std::runtime_error("ARM32 image creation has unsupported pNext");
                    if(r[2])throw std::runtime_error("ARM32 image allocation callbacks require a bridge");
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    std::vector<u32> families;
                    if(g.sharing==VK_SHARING_MODE_CONCURRENT && g.family_count){
                        if(g.family_count>64)throw std::runtime_error("ARM32 image queue-family count exceeds limit");
                        auto* p=static_cast<const u32*>(pointer(g.families,g.family_count*sizeof(u32),false));
                        families.assign(p,p+g.family_count);
                    }
                    VkImageCreateInfo info{
                        static_cast<VkStructureType>(g.type),nullptr,g.flags,
                        static_cast<VkImageType>(g.image_type),static_cast<VkFormat>(g.format),
                        {g.width,g.height,g.depth},g.mip_levels,g.array_layers,
                        static_cast<VkSampleCountFlagBits>(g.samples),static_cast<VkImageTiling>(g.tiling),
                        g.usage,static_cast<VkSharingMode>(g.sharing),
                        static_cast<u32>(families.size()),families.data(),
                        static_cast<VkImageLayout>(g.layout)
                    };
                    VkImage image=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateImage>(fn)(device,&info,nullptr,&image);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(image,"Vulkan image"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkQueryPoolResults:{
                    // AAPCS32 after the aligned VkQueryPool r2/r3:
                    // first,count,size_t,data,stride(u64),flags are stacked.
                    const u32 stack=r[13];
                    const u32 first=read<u32>(stack),count=read<u32>(stack+4),
                              size=read<u32>(stack+8),addr=read<u32>(stack+12);
                    if(size>128*1024*1024)
                        throw std::runtime_error("ARM32 Vulkan query result buffer exceeds 128 MiB");
                    if(count>65536)
                        throw std::runtime_error("ARM32 Vulkan query result count exceeds limit");
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    auto pool=static_cast<VkQueryPool>(vulkan_object(
                        u64(r[2])|(u64(r[3])<<32),"Vulkan query pool"));
                    auto* data=addr?pointer(addr,size,true):nullptr;
                    r[0]=static_cast<u32>(reinterpret_cast<PFN_vkGetQueryPoolResults>(fn)(
                        device,pool,first,count,size,data,
                        read<u64>(stack+16),read<u32>(stack+24)));
                    break;
                }
                case ServiceAdapter::VkQueryPoolDestroy:{
                    destroy_vulkan_device_object<VkQueryPool,PFN_vkDestroyQueryPool>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan query pool");
                    break;
                }
                case ServiceAdapter::VkQueryPoolCreate:{
                    struct GuestQueryPoolInfo {
                        u32 type,next,flags,query_type,count,statistics;
                    };
                    auto g=read<GuestQueryPoolInfo>(r[1]);
                    if(g.next)throw std::runtime_error("ARM32 query pool has unsupported pNext");
                    if(g.count>65536)throw std::runtime_error("ARM32 query pool count exceeds limit");
                    const u32 out=r[3];
                    pointer(out,sizeof(u64),true);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    VkQueryPoolCreateInfo info{
                        static_cast<VkStructureType>(g.type),nullptr,g.flags,
                        static_cast<VkQueryType>(g.query_type),g.count,g.statistics
                    };
                    VkQueryPool pool=VK_NULL_HANDLE;
                    VkResult result=reinterpret_cast<PFN_vkCreateQueryPool>(fn)(device,&info,nullptr,&pool);
                    if(result==VK_SUCCESS)write<u64>(out,object_token(pool,"Vulkan query pool"));
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkDescriptorSetsUpdate:{
                    struct GuestWriteDescriptor {
                        u32 type,next;
                        alignas(8) u64 set;
                        u32 binding,element,count,descriptor_type;
                        u32 image_info,buffer_info,texel_views;
                    };
                    struct GuestCopyDescriptor {
                        u32 type,next;
                        alignas(8) u64 source_set;
                        u32 source_binding,source_element;
                        alignas(8) u64 destination_set;
                        u32 destination_binding,destination_element,count;
                    };
                    struct GuestImageDescriptor {
                        u64 sampler,view;
                        u32 layout,padding;
                    };
                    struct GuestBufferDescriptor {
                        u64 buffer,offset,range;
                    };
                    static_assert(sizeof(GuestWriteDescriptor)==48 &&
                                  offsetof(GuestWriteDescriptor,set)==8 &&
                                  offsetof(GuestWriteDescriptor,image_info)==32);
                    static_assert(sizeof(GuestCopyDescriptor)==48 &&
                                  offsetof(GuestCopyDescriptor,destination_set)==24);
                    static_assert(sizeof(VkDescriptorImageInfo)==24 &&
                                  sizeof(VkDescriptorBufferInfo)==24);
                    static_assert(sizeof(GuestImageDescriptor)==24 &&
                                  sizeof(GuestBufferDescriptor)==24);
                    const u32 write_count=r[1],copy_count=r[3],
                              copy_addr=read<u32>(r[13]);
                    if(write_count>4096 || copy_count>4096)
                        throw std::runtime_error("ARM32 Vulkan descriptor update batch exceeds limit");
                    struct WriteStorage {
                        std::vector<VkDescriptorImageInfo> images;
                        std::vector<VkDescriptorBufferInfo> buffers;
                        std::vector<VkBufferView> views;
                    };
                    std::vector<WriteStorage> storage(write_count);
                    std::vector<VkWriteDescriptorSet> writes(write_count);
                    std::vector<VkCopyDescriptorSet> copies(copy_count);
                    for(u32 i=0;i<write_count;i++){
                        auto guest=read<GuestWriteDescriptor>(
                            r[2]+size_t(i)*sizeof(GuestWriteDescriptor));
                        if(guest.type!=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET || guest.next)
                            throw std::runtime_error("ARM32 Vulkan descriptor write has unsupported sType or pNext");
                        if(guest.count>65536)
                            throw std::runtime_error("ARM32 Vulkan descriptor write size exceeds limit");
                        auto& out=writes[i];
                        auto& scratch=storage[i];
                        out.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                        out.dstSet=static_cast<VkDescriptorSet>(
                            vulkan_object(guest.set,"Vulkan descriptor set"));
                        out.dstBinding=guest.binding;
                        out.dstArrayElement=guest.element;
                        out.descriptorCount=guest.count;
                        out.descriptorType=static_cast<VkDescriptorType>(guest.descriptor_type);
                        switch(out.descriptorType){
                            case VK_DESCRIPTOR_TYPE_SAMPLER:
                            case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
                            case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
                            case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
                            case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:{
                                if(guest.count && !guest.image_info)
                                    throw std::runtime_error("ARM32 Vulkan descriptor image info is null");
                                scratch.images.reserve(guest.count);
                                for(u32 j=0;j<guest.count;j++){
                                    auto image=read<GuestImageDescriptor>(
                                        guest.image_info+size_t(j)*sizeof(GuestImageDescriptor));
                                    scratch.images.push_back({
                                        static_cast<VkSampler>(
                                            vulkan_object(image.sampler,"Vulkan sampler")),
                                        static_cast<VkImageView>(
                                            vulkan_object(image.view,"Vulkan image view")),
                                        static_cast<VkImageLayout>(image.layout)
                                    });
                                }
                                out.pImageInfo=scratch.images.data();
                                break;
                            }
                            case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
                            case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
                            case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
                            case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:{
                                if(guest.count && !guest.buffer_info)
                                    throw std::runtime_error("ARM32 Vulkan descriptor buffer info is null");
                                scratch.buffers.reserve(guest.count);
                                for(u32 j=0;j<guest.count;j++){
                                    auto buffer=read<GuestBufferDescriptor>(
                                        guest.buffer_info+size_t(j)*sizeof(GuestBufferDescriptor));
                                    scratch.buffers.push_back({
                                        static_cast<VkBuffer>(
                                            vulkan_object(buffer.buffer,"Vulkan buffer")),
                                        buffer.offset,buffer.range
                                    });
                                }
                                out.pBufferInfo=scratch.buffers.data();
                                break;
                            }
                            case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
                            case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:{
                                if(guest.count && !guest.texel_views)
                                    throw std::runtime_error("ARM32 Vulkan texel-buffer views are null");
                                scratch.views.reserve(guest.count);
                                for(u32 j=0;j<guest.count;j++)
                                    scratch.views.push_back(static_cast<VkBufferView>(
                                        vulkan_object(read<u64>(
                                            guest.texel_views+size_t(j)*sizeof(u64)),
                                            "Vulkan buffer view")));
                                out.pTexelBufferView=scratch.views.data();
                                break;
                            }
                            default:
                                throw std::runtime_error("unsupported ARM32 Vulkan descriptor write type "+
                                    std::to_string(guest.descriptor_type));
                        }
                    }
                    for(u32 i=0;i<copy_count;i++){
                        auto guest=read<GuestCopyDescriptor>(
                            copy_addr+size_t(i)*sizeof(GuestCopyDescriptor));
                        if(guest.type!=VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET || guest.next)
                            throw std::runtime_error("ARM32 Vulkan descriptor copy has unsupported sType or pNext");
                        copies[i]={
                            VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,
                            static_cast<VkDescriptorSet>(
                                vulkan_object(guest.source_set,"Vulkan descriptor set")),
                            guest.source_binding,guest.source_element,
                            static_cast<VkDescriptorSet>(
                                vulkan_object(guest.destination_set,"Vulkan descriptor set")),
                            guest.destination_binding,guest.destination_element,guest.count
                        };
                    }
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    reinterpret_cast<PFN_vkUpdateDescriptorSets>(fn)(
                        device,write_count,writes.data(),copy_count,copies.data());
                    break;
                }
                case ServiceAdapter::VkDescriptorSetsAllocate:{
                    struct GuestDescriptorSetInfo {
                        u32 type,next;
                        alignas(8) u64 pool;
                        u32 count,layouts;
                    };
                    static_assert(sizeof(GuestDescriptorSetInfo)==24 && offsetof(GuestDescriptorSetInfo,pool)==8);
                    auto guest=read<GuestDescriptorSetInfo>(r[1]);
                    if(guest.next)throw std::runtime_error("ARM32 descriptor set allocation has unsupported pNext");
                    if(guest.count>16384)
                        throw std::runtime_error("ARM32 descriptor set count exceeds 16384: count="+
                            std::to_string(guest.count)+", type="+std::to_string(guest.type)+
                            ", info="+std::to_string(r[1]));
                    const u32 output=r[2];
                    if(guest.count)pointer(output,size_t(guest.count)*sizeof(u64),true);
                    std::vector<VkDescriptorSetLayout> layouts;
                    layouts.reserve(guest.count);
                    for(u32 i=0;i<guest.count;i++)
                        layouts.push_back(static_cast<VkDescriptorSetLayout>(
                            vulkan_object(read<u64>(guest.layouts+size_t(i)*sizeof(u64)),
                                          "Vulkan descriptor set layout")));
                    VkDescriptorSetAllocateInfo info{
                        static_cast<VkStructureType>(guest.type),nullptr,
                        static_cast<VkDescriptorPool>(vulkan_object(guest.pool,"Vulkan descriptor pool")),
                        guest.count,layouts.data()
                    };
                    std::vector<VkDescriptorSet> created(guest.count,VK_NULL_HANDLE);
                    auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    VkResult result=reinterpret_cast<PFN_vkAllocateDescriptorSets>(fn)(
                        device,&info,created.data());
                    if(result==VK_SUCCESS)
                        for(u32 i=0;i<guest.count;i++)
                            write<u64>(output+size_t(i)*sizeof(u64),
                                       created[i]?object_token(created[i],"Vulkan descriptor set"):0);
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::VkImageDestroy:{
                    destroy_vulkan_device_object<VkImage,PFN_vkDestroyImage>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan image");
                    break;
                }
                case ServiceAdapter::VkBufferDestroy:{
                    destroy_vulkan_device_object<VkBuffer,PFN_vkDestroyBuffer>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan buffer");
                    break;
                }
                case ServiceAdapter::VkFramebufferDestroy:{
                    destroy_vulkan_device_object<VkFramebuffer,PFN_vkDestroyFramebuffer>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan framebuffer");
                    break;
                }
                case ServiceAdapter::VkRenderPassDestroy:{
                    destroy_vulkan_device_object<VkRenderPass,PFN_vkDestroyRenderPass>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan render pass");
                    break;
                }
                case ServiceAdapter::VkSamplerDestroy:{
                    destroy_vulkan_device_object<VkSampler,PFN_vkDestroySampler>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan sampler");
                    break;
                }
                case ServiceAdapter::VkSemaphoreDestroy:{
                    destroy_vulkan_device_object<VkSemaphore,PFN_vkDestroySemaphore>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan semaphore");
                    break;
                }
                case ServiceAdapter::VkDescriptorLayoutDestroy:{
                    destroy_vulkan_device_object<VkDescriptorSetLayout,PFN_vkDestroyDescriptorSetLayout>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan descriptor set layout");
                    break;
                }
                case ServiceAdapter::VkPipelineLayoutDestroy:{
                    destroy_vulkan_device_object<VkPipelineLayout,PFN_vkDestroyPipelineLayout>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline layout");
                    break;
                }
                case ServiceAdapter::VkPipelineDestroy:{
                    destroy_vulkan_device_object<VkPipeline,PFN_vkDestroyPipeline>(
                        fn,r[0],u64(r[2])|(u64(r[3])<<32),"Vulkan pipeline");
                    break;
                }
                case ServiceAdapter::VkGraphicsPipelinesCreate:{
                    // Vulkan non-dispatchable handles are 64-bit even for AArch32.
                    // All pointers, size_t fields and nested create-info records are 32-bit.
                    struct GuestPipelineInfo {
                        u32 type,next,flags,stage_count,stages,vertex,input,tess,viewport,raster,multisample,depth,blend,dynamic;
                        alignas(8) u64 layout,pass;
                        u32 subpass,padding;
                        u64 base;
                        int32_t base_index,pad_end;
                    };
                    struct GuestStageInfo {u32 type,next,flags,stage;alignas(8) u64 module;u32 name,specialization;};
                    struct GuestSpecialization {u32 count,entries,data_size,data;};
                    struct GuestSpecializationEntry {u32 constant_id,offset,size;};
                    struct GuestVertexInput {u32 type,next,flags,binding_count,bindings,attribute_count,attributes;};
                    struct GuestInputAssembly {u32 type,next,flags,topology,restart;};
                    struct GuestTessellation {u32 type,next,flags,points;};
                    struct GuestViewportState {u32 type,next,flags,viewport_count,viewports,scissor_count,scissors;};
                    struct GuestRaster {u32 type,next,flags,depth_clamp,discard,polygon,cull,front,depth_bias;float bias_constant,bias_clamp,bias_slope,line_width;};
                    struct GuestMultisample {u32 type,next,flags,samples,shading;float min_shading;u32 masks,alpha_cover,alpha_one;};
                    struct GuestDepthStencil {
                        u32 type,next,flags,depth_test,depth_write,depth_compare,depth_bounds,stencil_test;
                        VkStencilOpState front,back;float min_depth,max_depth;
                    };
                    struct GuestColorBlend {u32 type,next,flags,logic_enable,logic,attachment_count,attachments;float constants[4];};
                    struct GuestDynamicState {u32 type,next,flags,count,states;};
                    static_assert(sizeof(GuestPipelineInfo)==96 && offsetof(GuestPipelineInfo,layout)==56 &&
                                  offsetof(GuestPipelineInfo,base)==80);
                    static_assert(sizeof(GuestStageInfo)==32 && offsetof(GuestStageInfo,module)==16);
                    static_assert(sizeof(GuestRaster)==52 && sizeof(GuestMultisample)==36);
                    static_assert(sizeof(GuestDepthStencil)==96 && sizeof(GuestColorBlend)==44);
                    struct StageStorage {
                        std::string entry;
                        std::vector<VkSpecializationMapEntry> entries;
                        VkSpecializationInfo spec{};
                    };
                    struct PipelineStorage {
                        VkGraphicsPipelineCreateInfo info{};
                        std::vector<StageStorage> stage_storage;
                        std::vector<VkPipelineShaderStageCreateInfo> stages;
                        VkPipelineVertexInputStateCreateInfo vertex{};
                        std::vector<VkVertexInputBindingDescription> bindings;
                        std::vector<VkVertexInputAttributeDescription> attributes;
                        VkPipelineInputAssemblyStateCreateInfo input{};
                        VkPipelineTessellationStateCreateInfo tess{};
                        VkPipelineViewportStateCreateInfo viewport{};
                        std::vector<VkViewport> viewports;
                        std::vector<VkRect2D> scissors;
                        VkPipelineRasterizationStateCreateInfo raster{};
                        VkPipelineMultisampleStateCreateInfo multisample{};
                        std::vector<VkSampleMask> masks;
                        VkPipelineDepthStencilStateCreateInfo depth{};
                        VkPipelineColorBlendStateCreateInfo blend{};
                        std::vector<VkPipelineColorBlendAttachmentState> attachments;
                        VkPipelineDynamicStateCreateInfo dynamic{};
                        std::vector<VkDynamicState> dynamic_states;
                    };
                    const u32 stack=regs()[13];
                    const u32 count=read<u32>(stack),infos_addr=read<u32>(stack+4),allocator=read<u32>(stack+8),
                              output=read<u32>(stack+12);
                    if(allocator)throw std::runtime_error("ARM32 Vulkan allocation callbacks require an ABI bridge");
                    if(count>8192)
                        throw std::runtime_error("ARM32 graphics pipeline batch exceeds 8192: "+
                            std::to_string(count));
                    if(count)pointer(output,size_t(count)*sizeof(u64),true);
                    const auto device=static_cast<VkDevice>(native_object(r[0],"Vulkan device"));
                    const u64 cache_token=u64(r[2])|(u64(r[3])<<32);
                    const auto cache=cache_token?static_cast<VkPipelineCache>(
                        vulkan_object(cache_token,"Vulkan pipeline cache")):VK_NULL_HANDLE;
                    auto no_next=[](u32 next,const char* what){
                        if(next)throw std::runtime_error(std::string("unsupported ARM32 Vulkan pNext in ")+what);
                    };
                    std::vector<PipelineStorage> storage(count);
                    std::vector<VkGraphicsPipelineCreateInfo> infos(count);
                    for(u32 i=0;i<count;i++){
                        auto& st=storage[i];
                        const auto g=read<GuestPipelineInfo>(infos_addr+size_t(i)*sizeof(GuestPipelineInfo));
                        no_next(g.next,"graphics pipeline");
                        st.info.sType=static_cast<VkStructureType>(g.type);
                        st.info.flags=g.flags;
                        st.info.stageCount=g.stage_count;
                        st.info.layout=static_cast<VkPipelineLayout>(vulkan_object(g.layout,"Vulkan pipeline layout"));
                        st.info.renderPass=static_cast<VkRenderPass>(vulkan_object(g.pass,"Vulkan render pass"));
                        st.info.subpass=g.subpass;
                        st.info.basePipelineHandle=g.base?static_cast<VkPipeline>(
                            vulkan_object(g.base,"Vulkan pipeline")):VK_NULL_HANDLE;
                        st.info.basePipelineIndex=g.base_index;
                        if(g.stage_count>32)throw std::runtime_error("ARM32 graphics pipeline has too many shader stages");
                        st.stages.resize(g.stage_count);
                        st.stage_storage.resize(g.stage_count);
                        for(u32 j=0;j<g.stage_count;j++){
                            auto s=read<GuestStageInfo>(g.stages+size_t(j)*sizeof(GuestStageInfo));
                            no_next(s.next,"shader stage");
                            auto& d=st.stages[j];
                            auto& scratch=st.stage_storage[j];
                            d.sType=static_cast<VkStructureType>(s.type);
                            d.flags=s.flags;
                            d.stage=static_cast<VkShaderStageFlagBits>(s.stage);
                            d.module=static_cast<VkShaderModule>(vulkan_object(s.module,"Vulkan shader module"));
                            scratch.entry=string(s.name);
                            d.pName=scratch.entry.c_str();
                            if(s.specialization){
                                auto sp=read<GuestSpecialization>(s.specialization);
                                if(sp.count>4096)throw std::runtime_error("ARM32 Vulkan specialization entry count exceeds limit");
                                scratch.entries.reserve(sp.count);
                                for(u32 k=0;k<sp.count;k++){
                                    auto e=read<GuestSpecializationEntry>(sp.entries+size_t(k)*sizeof(GuestSpecializationEntry));
                                    scratch.entries.push_back({e.constant_id,e.offset,e.size});
                                }
                                scratch.spec={sp.count,scratch.entries.data(),sp.data_size,
                                              sp.data?pointer(sp.data,sp.data_size,false):nullptr};
                                d.pSpecializationInfo=&scratch.spec;
                            }
                        }
                        st.info.pStages=st.stages.data();
                        if(g.vertex){
                            auto v=read<GuestVertexInput>(g.vertex);no_next(v.next,"vertex input");
                            st.vertex.sType=static_cast<VkStructureType>(v.type);st.vertex.flags=v.flags;
                            st.vertex.vertexBindingDescriptionCount=v.binding_count;
                            st.vertex.vertexAttributeDescriptionCount=v.attribute_count;
                            if(v.binding_count>256 || v.attribute_count>256)throw std::runtime_error("ARM32 vertex input exceeds limit");
                            if(v.binding_count){
                                auto* p=static_cast<const VkVertexInputBindingDescription*>(
                                    pointer(v.bindings,size_t(v.binding_count)*sizeof(VkVertexInputBindingDescription),false));
                                st.bindings.assign(p,p+v.binding_count);
                            }
                            if(v.attribute_count){
                                auto* p=static_cast<const VkVertexInputAttributeDescription*>(
                                    pointer(v.attributes,size_t(v.attribute_count)*sizeof(VkVertexInputAttributeDescription),false));
                                st.attributes.assign(p,p+v.attribute_count);
                            }
                            st.vertex.pVertexBindingDescriptions=st.bindings.data();
                            st.vertex.pVertexAttributeDescriptions=st.attributes.data();
                            st.info.pVertexInputState=&st.vertex;
                        }
                        if(g.input){
                            auto a=read<GuestInputAssembly>(g.input);no_next(a.next,"input assembly");
                            st.input.sType=static_cast<VkStructureType>(a.type);st.input.flags=a.flags;
                            st.input.topology=static_cast<VkPrimitiveTopology>(a.topology);
                            st.input.primitiveRestartEnable=a.restart;
                            st.info.pInputAssemblyState=&st.input;
                        }
                        if(g.tess){
                            auto a=read<GuestTessellation>(g.tess);no_next(a.next,"tessellation");
                            st.tess.sType=static_cast<VkStructureType>(a.type);st.tess.flags=a.flags;
                            st.tess.patchControlPoints=a.points;st.info.pTessellationState=&st.tess;
                        }
                        if(g.viewport){
                            auto a=read<GuestViewportState>(g.viewport);no_next(a.next,"viewport");
                            st.viewport.sType=static_cast<VkStructureType>(a.type);st.viewport.flags=a.flags;
                            st.viewport.viewportCount=a.viewport_count;st.viewport.scissorCount=a.scissor_count;
                            if(a.viewport_count>16 || a.scissor_count>16)throw std::runtime_error("ARM32 viewport count exceeds limit");
                            if(a.viewports && a.viewport_count){
                                auto* p=static_cast<const VkViewport*>(pointer(a.viewports,
                                    size_t(a.viewport_count)*sizeof(VkViewport),false));
                                st.viewports.assign(p,p+a.viewport_count);
                            }
                            if(a.scissors && a.scissor_count){
                                auto* p=static_cast<const VkRect2D*>(pointer(a.scissors,
                                    size_t(a.scissor_count)*sizeof(VkRect2D),false));
                                st.scissors.assign(p,p+a.scissor_count);
                            }
                            st.viewport.pViewports=st.viewports.empty()?nullptr:st.viewports.data();
                            st.viewport.pScissors=st.scissors.empty()?nullptr:st.scissors.data();
                            st.info.pViewportState=&st.viewport;
                        }
                        if(g.raster){
                            auto a=read<GuestRaster>(g.raster);no_next(a.next,"rasterization");
                            st.raster.sType=static_cast<VkStructureType>(a.type);st.raster.flags=a.flags;
                            st.raster.depthClampEnable=a.depth_clamp;st.raster.rasterizerDiscardEnable=a.discard;
                            st.raster.polygonMode=static_cast<VkPolygonMode>(a.polygon);
                            st.raster.cullMode=a.cull;st.raster.frontFace=static_cast<VkFrontFace>(a.front);
                            st.raster.depthBiasEnable=a.depth_bias;st.raster.depthBiasConstantFactor=a.bias_constant;
                            st.raster.depthBiasClamp=a.bias_clamp;st.raster.depthBiasSlopeFactor=a.bias_slope;
                            st.raster.lineWidth=a.line_width;st.info.pRasterizationState=&st.raster;
                        }
                        if(g.multisample){
                            auto a=read<GuestMultisample>(g.multisample);no_next(a.next,"multisampling");
                            st.multisample.sType=static_cast<VkStructureType>(a.type);st.multisample.flags=a.flags;
                            st.multisample.rasterizationSamples=static_cast<VkSampleCountFlagBits>(a.samples);
                            st.multisample.sampleShadingEnable=a.shading;st.multisample.minSampleShading=a.min_shading;
                            st.multisample.alphaToCoverageEnable=a.alpha_cover;st.multisample.alphaToOneEnable=a.alpha_one;
                            if(a.masks){
                                if(!a.samples || a.samples>64 || (a.samples&(a.samples-1)))
                                    throw std::runtime_error("unsupported ARM32 Vulkan sample count");
                                size_t n=(a.samples+31)/32;
                                auto* p=static_cast<const VkSampleMask*>(pointer(a.masks,n*sizeof(VkSampleMask),false));
                                st.masks.assign(p,p+n);st.multisample.pSampleMask=st.masks.data();
                            }
                            st.info.pMultisampleState=&st.multisample;
                        }
                        if(g.depth){
                            auto a=read<GuestDepthStencil>(g.depth);no_next(a.next,"depth-stencil");
                            st.depth.sType=static_cast<VkStructureType>(a.type);st.depth.flags=a.flags;
                            st.depth.depthTestEnable=a.depth_test;st.depth.depthWriteEnable=a.depth_write;
                            st.depth.depthCompareOp=static_cast<VkCompareOp>(a.depth_compare);
                            st.depth.depthBoundsTestEnable=a.depth_bounds;st.depth.stencilTestEnable=a.stencil_test;
                            st.depth.front=a.front;st.depth.back=a.back;
                            st.depth.minDepthBounds=a.min_depth;st.depth.maxDepthBounds=a.max_depth;
                            st.info.pDepthStencilState=&st.depth;
                        }
                        if(g.blend){
                            auto a=read<GuestColorBlend>(g.blend);no_next(a.next,"color blending");
                            st.blend.sType=static_cast<VkStructureType>(a.type);st.blend.flags=a.flags;
                            st.blend.logicOpEnable=a.logic_enable;st.blend.logicOp=static_cast<VkLogicOp>(a.logic);
                            st.blend.attachmentCount=a.attachment_count;
                            if(a.attachment_count>32)throw std::runtime_error("ARM32 color attachments exceed limit");
                            if(a.attachment_count){
                                auto* p=static_cast<const VkPipelineColorBlendAttachmentState*>(
                                    pointer(a.attachments,size_t(a.attachment_count)*sizeof(VkPipelineColorBlendAttachmentState),false));
                                st.attachments.assign(p,p+a.attachment_count);
                            }
                            st.blend.pAttachments=st.attachments.data();
                            memcpy(st.blend.blendConstants,a.constants,sizeof(a.constants));
                            st.info.pColorBlendState=&st.blend;
                        }
                        if(g.dynamic){
                            auto a=read<GuestDynamicState>(g.dynamic);no_next(a.next,"dynamic pipeline state");
                            st.dynamic.sType=static_cast<VkStructureType>(a.type);st.dynamic.flags=a.flags;
                            st.dynamic.dynamicStateCount=a.count;
                            if(a.count>256)throw std::runtime_error("ARM32 dynamic states exceed limit");
                            for(u32 j=0;j<a.count;j++)
                                st.dynamic_states.push_back(static_cast<VkDynamicState>(read<u32>(a.states+j*4)));
                            st.dynamic.pDynamicStates=st.dynamic_states.data();
                            st.info.pDynamicState=&st.dynamic;
                        }
                        infos[i]=st.info;
                    }
                    std::vector<VkPipeline> created(count,VK_NULL_HANDLE);
                    VkResult result=reinterpret_cast<PFN_vkCreateGraphicsPipelines>(fn)(
                        device,cache,count,infos.data(),nullptr,created.data());
                    if(result==VK_SUCCESS)
                        for(u32 i=0;i<count;i++)
                            write<u64>(output+size_t(i)*sizeof(u64),
                                       created[i]?object_token(created[i],"Vulkan pipeline"):0);
                    r[0]=static_cast<u32>(result);
                    break;
                }
                case ServiceAdapter::LaunchParameter:{
                    const u32 out=r[0],capacity=r[2];
                    pointer(out,4,true);
                    auto* data=capacity?static_cast<uint8_t*>(pointer(r[1],capacity,true)):nullptr;
                    size_t size=0;
                    r[0]=reinterpret_cast<u32(*)(size_t*,uint8_t*,size_t)>(fn)(&size,data,capacity);
                    if(r[0]){
                        if(size>UINT32_MAX)throw std::runtime_error("launch parameter size exceeds ARM32");
                        write<u32>(out,size);
                    }
                    break;
                }
                case ServiceAdapter::OutMemoryInfo:{
                    auto* memory=pointer(r[0],64,true);
                    reinterpret_cast<void(*)(void*)>(fn)(memory);break;
                }
                case ServiceAdapter::OutSize32:{
                    u32 out=r[0];pointer(out,4,true);size_t value=0;
                    u32 rc=reinterpret_cast<u32(*)(size_t*)>(fn)(&value);
                    if(!rc){if(value>UINT32_MAX)throw std::runtime_error("native service size exceeds ARM32");write<u32>(out,value);}
                    r[0]=rc;break;
                }
                case ServiceAdapter::MountRom:{
                    auto name=string(r[0]);auto* cache=pointer(r[1],r[2],true);
                    r[0]=reinterpret_cast<u32(*)(const char*,void*,size_t)>(fn)(name.c_str(),cache,r[2]);break;
                }
                }
            }catch(const std::exception& e){fail(e.what());}
    }
    bool kernel_service(u32 svc){
        switch(svc){
        case 0x08:case 0x09:case 0x0a:case 0x0b:case 0x0c:case 0x0d:case 0x0e:case 0x0f:case 0x10:
        case 0x11:case 0x12:case 0x17:case 0x18:case 0x19:case 0x1a:case 0x1b:case 0x1c:case 0x1d:case 0x25:case 0x34:case 0x35:case 0x45:return true;
        case 0x16:return !transfers.count(regs()[0]);
        default:return false;
        }
    }
    void invoke_kernel(u32 svc){
        auto& r=regs();try{
        if(getenv("DM_ARM32_WAIT_TRACE") && (svc==0x18 || svc==0x1a || svc==0x1c || svc==0x34)){
            auto key=std::array<u32,3>{svc,r[1],r[14]};
            if(thread().traced_waits.insert(key).second){
                log("ARM32 wait context="+std::to_string(thread().serial)+" svc="+hex(svc)+" pc="+hex(r[15])+" lr="+hex(r[14])+" sp="+hex(r[13])+" r0="+hex(r[0])+" r1="+hex(r[1])+" r2="+hex(r[2])+" r3="+hex(r[3]));
                unsigned n=0;for(u32 off=0;off<1536 && n<18;off+=4){
                    if(!region(r[13]+off,4))break;u32 v=read<u32>(r[13]+off);
                    for(auto& m:modules)if(v>=m.base && u64(v)<u64(m.base)+m.text){log("ARM32 wait stack context="+std::to_string(thread().serial)+" +"+hex(off)+": "+m.name+"+"+hex(v-m.base));n++;break;}
                }
            }
        }
        if(host.thread_svc){
                u64 native[32]{};for(unsigned i=0;i<13;i++)native[i]=r[i];native[30]=r[14];
                bool handled=false;
                switch(svc){
                case 0x08:
                    native[4]=r[0];native[5]=r[4];handled=true;break;
                case 0x09:case 0x0a:case 0x45:case 0x11:case 0x12:case 0x17:case 0x19:
                case 0x0c:case 0x0d:case 0x10:case 0x25:handled=true;break;
                case 0x0e:handled=true;break;
                case 0x0f:native[2]=u64(r[2])|(u64(r[3])<<32);handled=true;break;
                case 0x18:
                    if(r[2]>64)throw std::runtime_error("ARM32 wait handle count exceeds kernel limit");
                    native[1]=reinterpret_cast<uintptr_t>(pointer(r[1],size_t(r[2])*4,false));
                    native[3]=u64(r[0])|(u64(r[3])<<32);handled=true;break;
                case 0x1a:native[1]=reinterpret_cast<uintptr_t>(pointer(r[1],4,true));handled=true;break;
                case 0x1b:case 0x1d:native[0]=reinterpret_cast<uintptr_t>(pointer(r[0]&~3u,4,true));handled=true;break;
                case 0x1c:
                    native[0]=reinterpret_cast<uintptr_t>(pointer(r[0],4,true));native[1]=reinterpret_cast<uintptr_t>(pointer(r[1]&~3u,4,true));
                    native[3]=u64(r[3])|(u64(r[4])<<32);handled=true;break;
                case 0x34:case 0x35:{
                    // The ILP32 address-arbiter ABI has a 32-bit comparison
                    // value; WaitForAddress splits its timeout across r3/r4.
                    // Run the actual native wait outside the CPU/metadata lock.
                    if(r[0]&3){r[0]=0xcc01;return;}
                    if(r[1]>2)throw std::runtime_error("ARM32 address-arbiter type not implemented: "+std::to_string(r[1]));
                    bool writing=svc==0x34?r[1]==1:r[1]!=0;
                    try{native[0]=reinterpret_cast<uintptr_t>(pointer(r[0],4,writing));}
                    catch(const std::runtime_error&){r[0]=0xd401;return;}
                    if(svc==0x34)native[3]=u64(r[3])|(u64(r[4])<<32);
                    handled=true;break;
                }
                case 0x0b:native[0]=u64(r[0])|(u64(r[1])<<32);handled=true;break;
                case 0x16:{GuestMemoryRead metadata(memory_mutex);handled=!transfers.count(r[0]);break;}
                }
                if(handled){
                    if(!host.thread_svc(svc,native))throw std::runtime_error("native thread backend rejected ARM32 SVC");
                    if(svc==0x0b)return;
                    r[0]=native[0];r[1]=native[1];
                    if(svc==0x45)r[2]=native[2];
                    if(svc==0x25){r[1]=native[1];r[2]=native[1]>>32;}
                    if(svc==0x0e){r[2]=native[2];r[3]=native[2]>>32;}
                    return;
                }
            }
            throw std::runtime_error("unhandled native ARM32 kernel dispatch");
        }catch(const std::exception& e){fail(e.what());}
    }
    void CallSVC(u32 svc)override{
        auto& t=thread();auto& event=t.event;auto& pending_service=t.pending_service;auto& pending_nvn=t.pending_nvn;
        auto& r=regs();u32 pc=r[15] - (this->cpsr()&0x20 ? 2 : 4);
        if(svc>=0xffff00 && svc<=0xffff05 && pc==ReturnPC+(svc-0xffff00)*16){
            if(svc==0xffff00){event=Event::Return;halt();}
            else if(svc==0xffff01){rtld_initialized=true;log("rtld initialization callback");}
            else if(svc==0xffff02){event=Event::Initializers;halt();}
            else if(svc==0xffff03){event=Event::AudioLoop;halt();}
            else if(svc==0xffff04){event=Event::MovieLoop;halt();}
            else{event=Event::Finalizers;halt();}
            return;
        }
        if(svc>=0xfe0000 && svc<0xfe2000){
            size_t i=svc-0xfe0000;auto* entry=nvn_entries[i].load(std::memory_order_acquire);
            if(entry){
                if(pc!=NvnCallBase+8*i){fail("invalid ARM32 NVN trampoline");return;}
                if(entry->cpu_map){
                    profile_cpu_map(entry->cpu_map);
                    if(cached_cpu_maps && inline_nvn && inline_buffer_map){
                        try{invoke_cached_cpu_map(*entry);}catch(const std::exception& e){fail(e.what());}
                        return;
                    }
                }
                if(inline_nvn && entry->inline_state){invoke_nvn(*entry);return;}
                if(inline_nvn && inline_record && entry->inline_record && host.nvn_record_inline){
                    try{
                        auto* cb=nvn_typed<NVNcommandBuffer>(r[0],"command buffer");
                        if(host.nvn_record_inline(cb)){invoke_nvn(*entry,cb);return;}
                    }catch(const std::exception& e){fail(e.what());return;}
                }
                pending_service=i;pending_nvn=true;event=Event::HostService;halt();return;
            }
        }
        if(svc>=0xff0100 && svc<0xff0100+service_functions.size()) {
            size_t i=svc-0xff0100;
            if(pc!=ReturnPC+0x100+8*i || !service_active[i]){fail("invalid ARM32 service trampoline");return;}
            if(inline_memory && ServiceBindings[i].adapter>=ServiceAdapter::MemoryCopy){
                try{if(memory_service(i))return;}catch(const std::exception& e){fail(e.what());return;}
            }
            pending_service=i;pending_nvn=false;event=Event::HostService;halt();
            return;
        }
        // Reading time has no mapping side effects. Like the counter-register
        // callback, it can finish in the current core without yielding a turn.
        if(svc==0x1e && inline_tick){u64 value=GetCNTPCT();auto& r=regs();r[0]=value;r[1]=value>>32;return;}
        t.pending_kernel=svc;event=Event::Kernel;halt();
    }
    void dispatch_svc(u32 svc){
        auto& t=thread();auto& r=regs();u32 pc=r[15]-(cpsr()&0x20?2:4);
        if(profile_memory){if(svc==0x06)++t.query_memory_calls;if(svc==0x29)++t.get_info_calls;}
        try{
            // The deferred diagnostic path also must not invalidate mappings
            // or block all readers for a read-only clock query.
            if(svc==0x1e){u64 value=GetCNTPCT();r[0]=value;r[1]=value>>32;return;}
            bool native=false;{GuestMemoryRead metadata(memory_mutex);native=host.thread_svc && kernel_service(svc);}
            if(native){invoke_kernel(svc);return;}
            if(svc==0x5f){ // Cache maintenance reads mappings; it must not stop all CPUs as a metadata writer.
                GuestMemoryRead metadata(memory_mutex);
                // FlushProcessDataCache: ILP32 address r2/r3, size r1/r4.
                u64 address=u64(r[2])|(u64(r[3])<<32),size=u64(r[1])|(u64(r[4])<<32);
                if(!size){r[0]=0xca01;return;}
                if(address>UINT32_MAX || size>UINT32_MAX || address+size>0x100000000ull){r[0]=0xd401;return;}
                if(r[0]!=0xffff8001u){r[0]=0xe401;return;}
                void* data=nullptr;try{data=pointer(u32(address),size,false);}catch(const std::runtime_error&){r[0]=0xd401;return;}
                if(sys_cache_control(kCacheFunctionFlushDcache,data,size))throw std::runtime_error("native ARM32 data cache flush failed");
                std::atomic_thread_fence(std::memory_order_seq_cst);r[0]=0;return;
            }
        }catch(const std::exception& e){fail(e.what());return;}
        std::lock_guard<GuestMemoryMutex> memory_lock(memory_mutex);
        try{
            if(verbose_trace||svc_printed.insert(svc).second)log("ARM32 SVC "+hex(svc)+" pc="+hex(pc)+" r0="+hex(r[0])+" r1="+hex(r[1])+" r2="+hex(r[2])+" r3="+hex(r[3]));
            switch(svc){
            case 0x04:{ // MapMemory borrows heap or writable module pages as a stack.
                u32 destination=r[0],source=r[1],size=r[2];
                if((destination|source)&4095){r[0]=0xcc01;return;}
                if(!size || size&4095){r[0]=0xca01;return;}
                if(destination<StackBase || u64(destination)+size>ReturnPC){r[0]=0xd401;return;}
                if(!is_application_pages(source,size)){r[0]=0xd401;return;}
                for(auto& [base,region]:regions)if(u64(destination)<u64(base)+region->size && u64(destination)+size>base){r[0]=0xd401;return;}
                for(auto& [h,t]:transfers)if(u64(source)<u64(t.base)+t.size && u64(source)+size>t.base){r[0]=0xd401;return;}
                uint8_t* memory;
                try{memory=static_cast<uint8_t*>(pointer(source,size,true));}
                catch(const std::runtime_error&){r[0]=0xd401;return;}
                map(destination,size,3,"mapped stack",memory);stack_aliases.emplace(destination,StackAlias{source,size});r[0]=0;return;
            }
            case 0x05:{
                auto it=stack_aliases.find(r[0]);
                if(it==stack_aliases.end() || it->second.source!=r[1] || it->second.size!=r[2]){r[0]=0xd401;return;}
                regions.erase(r[0]);stack_aliases.erase(it);r[0]=0;return;
            }
            case 0x15: { // CreateTransferMemory: keep ownership/protection until the last handle closes.
                u32 base=r[1],size=r[2],perm=r[3];
                if(base&4095){r[0]=0xcc01;return;}
                if(!size || (size&4095)){r[0]=0xca01;return;}
                if(perm!=0 && perm!=1 && perm!=3){r[0]=0xd801;return;}
                if(!is_application_pages(base,size)){r[0]=0xd401;return;}
                for(auto& [h,t]:transfers)if(u64(base)<u64(t.base)+t.size && u64(base)+size>t.base){r[0]=0xd401;return;}
                u32 handle=0x2001;while(transfers.count(handle))handle++;
                if(handle>=0x10000){r[0]=0xce01;return;}
                for(auto& [destination,a]:stack_aliases)if(u64(base)<u64(a.source)+a.size && u64(base)+size>a.source){r[0]=0xd401;return;}
                transfers.emplace(handle,TransferMemory{base,size,perm});r[0]=0;r[1]=handle;return;
            }
            case 0x16: { // Closing the only reference restores the owner's original RW mapping.
                if(transfers.erase(r[0])){r[0]=0;return;}
                r[0]=0xe401;return;
            }
            case 0x1d: { // SignalProcessWideKey: the kernel clears a key with no remaining waiters.
                // This bootstrap currently has one thread and rejects guest wait/thread creation.
                // There can be no waiter to wake until the scheduler bridge is introduced.
                write<u32>(r[0]&~3u,0);return;
            }
            case 0x06: { // QueryMemory keeps 64-bit address/size fields even in the ILP32 ABI.
                u64 address=r[2],lo=0,hi=0x100000000ull;u32 state=0,permission=0,attribute=0;
                for(auto& [base,owned]:regions){auto& region=*owned;u64 end=u64(base)+(base==HeapBase?heap_size:region.size);if(end==base)continue;
                    if(address>=base && address<end){lo=base;hi=end;permission=region.permission;state=base==HeapBase?5:base==ThreadLocalBase?12:(base==StackBase || region.name=="mapped stack")?11:3;
                        for(auto& m:modules)if(base==m.base){if(address<u64(base)+m.text){hi=u64(base)+m.text;permission=5;}
                            else if(address<u64(base)+m.data_start){lo=u64(base)+m.text;hi=u64(base)+m.data_start;permission=1;}
                            else{lo=u64(base)+m.data_start;permission=3;state=4;}break;}
                        break;
                    }
                    if(end<=address)lo=std::max(lo,end);else if(base>address)hi=std::min(hi,u64(base));
                }
                for(auto& [h,t]:transfers){u64 end=u64(t.base)+t.size;
                    if(address>=t.base && address<end){lo=t.base;hi=end;permission=t.permission;attribute=1;break;}
                    if(end<=address)lo=std::max(lo,end);else if(t.base>address)hi=std::min(hi,u64(t.base));
                }
                for(auto& [destination,a]:stack_aliases){u64 end=u64(a.source)+a.size;
                    if(address>=a.source && address<end){lo=a.source;hi=end;permission=0;attribute=1;break;}
                    if(end<=address)lo=std::max(lo,end);else if(a.source>address)hi=std::min(hi,u64(a.source));
                }
                u32 output=r[0];write<u64>(output,lo);write<u64>(output+8,hi-lo);
                write<u32>(output+16,state);write<u32>(output+20,attribute);write<u32>(output+24,permission);
                write<u32>(output+28,0);write<u32>(output+32,0);write<u32>(output+36,0);
                r[0]=0;r[1]=0;return;
            }
            case 0x0d: { // SetThreadPriority, reflected by GetThreadPriority.
                if(r[0]!=0x1001 && r[0]!=0xffff8000){r[0]=0xe401;return;}
                if(r[1]>63)throw std::runtime_error("invalid ARM32 thread priority");
                main_priority=r[1];r[0]=0;return;
            }
            case 0x0e: { // GetThreadCoreMask: result r0, core r1, 64-bit mask r2/r3.
                if(r[2]!=0x1001 && r[2]!=0xffff8000){r[0]=0xe401;return;}
                r[0]=0;r[1]=main_core;r[2]=main_core_mask;r[3]=main_core_mask>>32;return;
            }
            case 0x0f: { // The same affinity bookkeeping as the native Mac thread backend.
                if(r[0]!=0x1001 && r[0]!=0xffff8000){r[0]=0xe401;return;}
                int core=int32_t(r[1]);u64 mask=u64(r[2])|(u64(r[3])<<32);
                if(core==-2){core=0;mask=1;}
                if(core==-3)core=main_core;
                if((mask&~7ull)||!mask||core < -1||core>2||(core>=0 && !(mask&(1ull<<core))))throw std::runtime_error("invalid ARM32 thread core mask");
                main_core_mask=mask;if(core>=0)main_core=core;r[0]=0;return;
            }
            case 0x10:r[0]=main_core;return;
            case 0x0c: {
                if(r[1]!=0x1001 && r[1]!=0xffff8000)throw std::runtime_error("unknown ARM32 thread handle");
                r[0]=0;r[1]=main_priority;return;
            }
            case 0x25: { // GetThreadId: the only live thread until guest-thread creation is implemented.
                if(r[1]!=0x1001 && r[1]!=0xffff8000)throw std::runtime_error("unknown ARM32 thread handle");
                r[0]=0;r[1]=0x1001;r[2]=0;return;
            }
            case 0x29: { // A32: r1=info type, r2=handle, r0/r3=sub-ID; result r0, value r1/r2.
                u32 type=r[1];u64 value=0,sub=u64(r[0])|(u64(r[3])<<32);
                switch(type){
                case 0:value=7;break;
                case 2:case 3:value=0;break; // NPDM 32-bit address space without an alias region.
                case 4:value=HeapBase;break;case 5:value=HeapCapacity;break;
                // The non-system queries use the same application-pool accounting
                // as the original total/used queries; system resources are separate.
                case 6:case 21:value=HeapCapacity;break;
                case 7:case 22:for(auto& m:modules)value+=m.memory->size;value+=heap_size;break;
                case 8:value=0;break;
                case 11:if(sub>=entropy.size())throw std::runtime_error("invalid entropy sub-ID");value=entropy[sub];break;
                case 12:value=0x200000;break;case 13:value=0xffe00000;break;
                case 14:value=StackBase;break;case 15:value=0x07e00000;break;
                case 16:value=system_resource;break;case 17:value=0;break;
                default:throw std::runtime_error("ARM32 GetInfo type not implemented: "+std::to_string(type));
                }
                r[0]=0;r[1]=value;r[2]=value>>32;return;
            }
            case 0x01: { // SetHeapSize(out*, size): r1=size, result r0 and heap base r1.
                u32 size=r[1];if(size>HeapCapacity){r[0]=0xd001;return;}if(size&0x1fffff)throw std::runtime_error("invalid ARM32 heap alignment");
                if(!regions.count(HeapBase))map(HeapBase,HeapCapacity,3,"application heap");
                for(auto& [h,t]:transfers)if(t.base>=HeapBase && u64(t.base)+t.size>u64(HeapBase)+size){r[0]=0xd401;return;}
                for(auto& [destination,a]:stack_aliases)if(a.source>=HeapBase && u64(a.source)+a.size>u64(HeapBase)+size){r[0]=0xd401;return;}
                // Decommitting reclaimed pages also guarantees zero-filled regrowth.
                if(size<heap_size){auto& region=*regions.at(HeapBase);if(mmap(region.data+size,heap_size-size,PROT_READ|PROT_WRITE,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0)==MAP_FAILED)throw std::runtime_error("heap decommit failed");}
                heap_size=size;r[0]=0;r[1]=HeapBase;return;
            }
            case 0x27:{if(r[1]>1<<20)throw std::runtime_error("debug string too long");std::string s;for(u32 i=0;i<r[1];i++)s+=read<char>(r[0]+i);log("[guest] "+s);r[0]=0;return;}
            case 0x26:{
                // The SDK passes a Result word for fatal aborts. Treat it as
                // diagnostic data, not a prerequisite for reporting the break.
                std::string detail;
                if(r[1] && r[2]>=4){
                    try{detail=" Result="+hex(read<u32>(r[1]));}
                    catch(const std::exception&){detail=" Result=<unreadable>";}
                }
                unsigned printed=0;
                for(u32 off=0;off<4096 && printed<48;off+=4){
                    if(!region(r[13]+off,4))break;u32 value=read<u32>(r[13]+off);
                    for(auto& m:modules)if(value>=m.base && u64(value)<u64(m.base)+m.text){
                        log("ARM32 guest stack +"+hex(off)+": "+m.name+"+"+hex(value-m.base));printed++;break;}
                }
                throw std::runtime_error("Guest Break reason="+hex(r[0])+detail+" pc="+hex(pc));
            }
            default:throw std::runtime_error("ARM32 Horizon service not implemented: SVC "+hex(svc)+" at "+hex(pc));
            }
        }catch(const std::exception& e){fail(e.what());}
    }
    void finish(){if(profile_buffer_map)log("ARM32 cached CPU-map summary enabled="+std::to_string(cached_cpu_maps)+" context=0 hits="+std::to_string(main_thread.cpu_map_hits)+" misses="+std::to_string(main_thread.cpu_map_misses));if(direct_memory || profile_memory)log("ARM32 direct-memory summary enabled="+std::to_string(direct_memory)+" table_rebuilds="+std::to_string(direct_rebuilds.load())+" main_callback_reads="+std::to_string(main_thread.callback_reads)+" main_callback_writes="+std::to_string(main_thread.callback_writes));log("ARM32 runtime: "+std::to_string(imported)+" imported blocks; "+std::to_string(code_reads)+" dynamic code reads; module reads="+std::to_string(module_code_reads)+"; ticks="+std::to_string(ticks));}
};
thread_local Runtime::ThreadState* Runtime::local_thread=nullptr;
static std::string directory;static const dm_arm32_host* active_host;static int result;
// One engine per game process. Native worker threads can outlive the main guest
// function; the OS reclaims this process-lifetime engine after every thread stops.
static void run_guest(){try{Runtime& runtime=*new Runtime(directory,*active_host);runtime.prepare();active_host->progress(nullptr,0,0);try{runtime.boot();}catch(...){runtime.finish();runtime.wait_if_paused();throw;}runtime.finish();}
    catch(const std::exception& e){std::string s="[RED] "+std::string(e.what());active_host->log(s.c_str());active_host->progress(s.c_str(),0,1);result=1;}active_host->finish(result);}
}
extern "C" int dm_arm32_run(const char* path,const dm_arm32_host* host,int validate_only){
    try{if(!path||!host||!host->clock_ns||!host->log||!host->progress||!host->front_run||!host->finish)return 2;
        if(validate_only){Runtime runtime(path,*host);runtime.prepare();runtime.finish();return 0;}
        directory=path;active_host=host;result=0;host->front_run(run_guest);return result;
    }catch(const std::exception& e){host->log(e.what());return 1;}
}
