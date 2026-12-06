// Authored tests of registry mutex recursion, exclusivity and thread turnover.
#include "object_mutex.h"
#include <atomic>
#include <barrier>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

static void require(bool ok){if(!ok)std::abort();}
static void test(bool fast){
    ObjectMutex lock(fast),other(fast);
    std::atomic<unsigned> active{0};
    unsigned count=0;
    auto critical=[&]{
        std::lock_guard outer(lock);
        require(active.fetch_add(1)==0);
        {
            std::lock_guard inner(lock);
            std::lock_guard independent(other);
            std::lock_guard recursive(lock);
            ++count;
        }
        require(active.fetch_sub(1)==1);
    };
    for(int round=0;round<8;++round){
        std::barrier start(8);
        std::vector<std::thread> workers;
        for(int i=0;i<8;++i) workers.emplace_back([&]{
            start.arrive_and_wait();
            for(int j=0;j<10000;++j)critical();
        });
        for(auto& worker:workers)worker.join();
    }
    require(count==640000);
    // std::unique_lock with deferred acquisition is used by map mutations.
    std::unique_lock deferred(lock,std::defer_lock);
    deferred.lock();
    {std::lock_guard nested(lock);}
    deferred.unlock();
    critical();
    require(count==640001);
}
int main(){
    test(false);test(true);
    puts("Recursive registry mutex and concurrent reuse passed in both modes");
}
