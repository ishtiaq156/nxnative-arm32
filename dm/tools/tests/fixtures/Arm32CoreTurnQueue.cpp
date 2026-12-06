// Authored FIFO/exclusion/liveness checks, without game code or a JIT.
#include "core_turn_queue.h"
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <thread>
#include <vector>
using namespace std::chrono_literals;
static void require(bool ok){if(!ok)std::abort();}
static void wait_pending(CoreTurnQueue& queue,std::size_t count){
    auto until=std::chrono::steady_clock::now()+2s;
    while(queue.pending()!=count){require(std::chrono::steady_clock::now()<until);std::this_thread::yield();}
}
static void exercise(bool semaphore){
    CoreTurnQueue queue;CoreTurnQueue::Waiter owner;
    for(int i=0;i<10000;i++){queue.acquire(owner,semaphore);require(queue.pending()==0);queue.release();}
    queue.acquire(owner,semaphore);
    std::vector<int> order;
    std::latch first_entered(1),release_first(1);
    std::thread first([&]{CoreTurnQueue::Waiter node;queue.acquire(node,semaphore);order.push_back(1);first_entered.count_down();release_first.wait();queue.release();});
    wait_pending(queue,1);
    std::thread second([&]{CoreTurnQueue::Waiter node;queue.acquire(node,semaphore);order.push_back(2);queue.release();});
    wait_pending(queue,2);queue.release();first_entered.wait();
    // A later arrival must stay behind a successor already in the FIFO.
    std::thread third([&]{CoreTurnQueue::Waiter node;queue.acquire(node,semaphore);order.push_back(3);queue.release();});
    wait_pending(queue,2);release_first.count_down();
    first.join();second.join();third.join();require(order==std::vector<int>({1,2,3}));
    // Independent virtual CPUs must be able to own their turns concurrently.
    CoreTurnQueue other;std::barrier overlap(2);
    std::thread parallel([&]{CoreTurnQueue::Waiter node;other.acquire(node,semaphore);overlap.arrive_and_wait();other.release();});
    queue.acquire(owner,semaphore);overlap.arrive_and_wait();queue.release();parallel.join();
    std::atomic<int> active{0},errors{0};int total=0;std::barrier start(8);
    std::vector<std::thread> workers;
    for(int k=0;k<8;k++)workers.emplace_back([&]{
        CoreTurnQueue::Waiter node;start.arrive_and_wait();
        for(int i=0;i<2000;i++){
            queue.acquire(node,semaphore);if(active.fetch_add(1)!=0)errors++;
            total++;if(active.fetch_sub(1)!=1)errors++;queue.release();
        }
    });
    for(auto& worker:workers)worker.join();
    require(total==16000 && errors==0 && queue.pending()==0);
}
int main(){
    exercise(false);exercise(true);
    puts("FIFO handoff, no barging, independent cores and contended waiter reuse passed");
}
