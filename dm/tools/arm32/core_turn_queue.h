#pragma once
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <semaphore>

// One logical owner per virtual CPU. Waiters are persistent execution-context
// objects, so a CPU slice neither allocates nor constructs a condition variable.
// Each release wakes only the FIFO successor; arrivals cannot steal its turn.
class CoreTurnQueue {
public:
    struct Waiter {
        std::condition_variable changed;
        std::binary_semaphore permit{0};
        bool semaphore=false;
        Waiter* next=nullptr;
        bool granted=false;
    };
private:
    mutable std::mutex mutex;
    Waiter* head=nullptr;
    Waiter* tail=nullptr;
    bool occupied=false;
    std::size_t waiting=0;
public:
    void acquire(Waiter& waiter,bool semaphore=false){
        std::unique_lock lock(mutex);
        if(!occupied){occupied=true;return;}
        waiter.next=nullptr;waiter.granted=false;waiter.semaphore=semaphore;
        if(tail)tail->next=&waiter;else head=&waiter;
        tail=&waiter;++waiting;
        if(semaphore){lock.unlock();waiter.permit.acquire();}
        else waiter.changed.wait(lock,[&]{return waiter.granted;});
    }
    void release(){
        std::lock_guard lock(mutex);
        if(!head){occupied=false;return;}
        Waiter* next=head;head=next->next;
        if(!head)tail=nullptr;
        --waiting;next->next=nullptr;next->granted=true;
        // Signal while locked. A CV waiter cannot return before this finishes.
        // A semaphore waiter may resume immediately, but cannot finish its own
        // matching release (and retire its persistent Waiter) before this mutex
        // is unlocked. Both paths preserve the notified object's lifetime.
        if(next->semaphore)next->permit.release();
        else next->changed.notify_one();
    }
    // Diagnostic observation, not part of the acquire/release hot path.
    std::size_t pending()const{std::lock_guard lock(mutex);return waiting;}
};
