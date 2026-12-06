#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <os/lock.h>

// Preserve the registry's recursive locking contract, including nested
// adapter lookups. The opt-in unfair lock reduces contention overhead on
// Apple hosts without changing the protected data or lock scope.
class ObjectMutex {
    const bool fast;
    std::recursive_mutex standard;
    os_unfair_lock gate=OS_UNFAIR_LOCK_INIT;
    std::atomic<uint64_t> owner{0};
    unsigned depth=0; // touched only by the owning host thread
    // Never confuse a new thread with a terminated thread whose pthread_t
    // has been recycled. Tokens are assigned once per host thread.
    static uint64_t thread_token(){
        static std::atomic<uint64_t> next{1};
        thread_local const uint64_t token=next.fetch_add(1,std::memory_order_relaxed);
        return token;
    }
public:
    explicit ObjectMutex(bool enabled=false):fast(enabled){}
    ObjectMutex(const ObjectMutex&)=delete;
    ObjectMutex& operator=(const ObjectMutex&)=delete;
    void lock(){
        if(!fast){standard.lock();return;}
        uint64_t self=thread_token();
        if(owner.load(std::memory_order_relaxed)==self){++depth;return;}
        os_unfair_lock_lock(&gate);
        depth=1;
        owner.store(self,std::memory_order_relaxed);
    }
    void unlock(){
        if(!fast){standard.unlock();return;}
        if(--depth==0){
            owner.store(0,std::memory_order_relaxed);
            os_unfair_lock_unlock(&gate);
        }
    }
};
