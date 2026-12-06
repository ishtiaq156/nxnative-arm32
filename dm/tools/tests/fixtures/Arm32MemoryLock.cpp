// Authored concurrency checks; no game data or runtime dependencies.
#include "guest_memory_lock.h"
#include <atomic>
#include <barrier>
#include <chrono>
#include <latch>
#include <mutex>
#include <thread>
#include <cstdio>
int main(){
    GuestMemoryMutex memory;
    uint64_t initial;
    {GuestMemoryRead read(memory);initial=memory.generation();}
    {std::lock_guard outer(memory);
        {std::lock_guard inner(memory);GuestMemoryRead read(memory);if(memory.generation()!=initial)return 2;}
        if(memory.generation()!=initial)return 3;
    }
    {GuestMemoryRead read(memory);if(memory.generation()!=initial+1)return 4;}
    {GuestMemoryRead read(memory);if(memory.generation()!=initial+1)return 5;}
    std::barrier overlap(2);
    auto reader=[&]{GuestMemoryRead read(memory);overlap.arrive_and_wait();};
    std::thread a(reader),b(reader);a.join();b.join();
    std::latch attempting(1);std::thread waiting;
    {GuestMemoryRead outer(memory);
        waiting=std::thread([&]{attempting.count_down();std::lock_guard writer(memory);});
        attempting.wait();std::this_thread::sleep_for(std::chrono::milliseconds(10));
        // A pending writer must not block a recursive reader that already holds
        // this same lock; Darwin's raw rwlock can otherwise deadlock here.
        GuestMemoryRead nested(memory);
    }
    waiting.join();
    {GuestMemoryRead read(memory);if(memory.generation()!=initial+2)return 6;}
    std::atomic<int> active_readers{0},active_writers{0},errors{0};
    auto readers=[&]{for(int i=0;i<10000;i++){GuestMemoryRead read(memory);active_readers++;if(active_writers.load())errors++;active_readers--;}};
    std::thread c(readers),d(readers);
    std::thread writer([&]{for(int i=0;i<1000;i++){std::lock_guard lock(memory);active_writers++;if(active_readers.load())errors++;{GuestMemoryRead read(memory);}active_writers--;}});
    c.join();d.join();writer.join();
    {GuestMemoryRead read(memory);if(memory.generation()!=initial+1002)return 7;}
    if(errors)return 1;
    puts("recursive metadata writer, overlapping readers and exclusive mutation passed");
}
