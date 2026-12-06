// Authored software-context dispatch checks. No game/JIT inputs.
#include "core_executor.h"
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace std::chrono_literals;
static thread_local int native_identity=0;
static void require(bool ok){if(!ok)std::abort();}
struct Context {int id=0,pc=0,end=0;};
int main(){
    std::vector<int> order;std::latch entered(1),proceed(1);
    std::thread::id execution_thread;bool foreign_context=false;
    CoreExecutor<Context> cpu([&](Context& c){
        require(native_identity==1 || native_identity==2);
        if(c.id!=native_identity)foreign_context=true;
        if(execution_thread==std::thread::id{})execution_thread=std::this_thread::get_id();
        require(execution_thread==std::this_thread::get_id());
        if(c.id==1 && c.pc==0){entered.count_down();proceed.wait();}
        order.push_back(c.id*10+c.pc++);return c.pc==c.end;
    });
    Context a{1,0,3},b{2,0,2};
    std::thread first([&]{native_identity=1;cpu.execute(a);require(native_identity==1 && a.pc==3);});
    entered.wait();
    std::thread second([&]{native_identity=2;cpu.execute(b);require(native_identity==2 && b.pc==2);});
    auto deadline=std::chrono::steady_clock::now()+2s;
    while(cpu.pending()!=1){require(std::chrono::steady_clock::now()<deadline);std::this_thread::yield();}
    proceed.count_down();first.join();second.join();
    require(order==std::vector<int>({10,20,11,21,12}) && foreign_context);
    auto stats=cpu.statistics();require(stats.slices==5 && stats.completed==2);
    // Completion of the pumping caller transfers ownership to a queued caller,
    // rather than leaving ready work behind or adding another native thread.
    std::latch pumping(1),release_owner(1);std::atomic<int> identities{0};
    CoreExecutor<Context> transfer([&](Context& c){
        require(native_identity==c.id);identities.fetch_or(1<<c.id);
        if(c.id==1){pumping.count_down();release_owner.wait();}
        return ++c.pc==c.end;
    });
    std::thread retiring([&]{native_identity=1;Context c{1,0,1};transfer.execute(c);});
    pumping.wait();
    std::thread successor([&]{native_identity=2;Context c{2,0,2};transfer.execute(c);});
    deadline=std::chrono::steady_clock::now()+2s;
    while(transfer.pending()!=1){require(std::chrono::steady_clock::now()<deadline);std::this_thread::yield();}
    release_owner.count_down();retiring.join();successor.join();require(identities==6);
    // A service boundary returns to its original native identity and frees the
    // virtual CPU while that service is blocked outside the executor.
    std::latch service_waiting(1),other_done(1);
    CoreExecutor<Context> services([](Context& c){++c.pc;return true;});
    std::thread service([&]{native_identity=7;Context c;services.execute(c);
        require(native_identity==7);service_waiting.count_down();other_done.wait();
        services.execute(c);require(c.pc==2 && native_identity==7);});
    service_waiting.wait();Context other;services.execute(other);other_done.count_down();service.join();
    // Exceptions cross back to the submitter without killing the executor.
    CoreExecutor<Context> errors([](Context& c){if(c.id==9)throw std::runtime_error("authored");++c.pc;return true;});
    Context bad{9};bool caught=false;try{errors.execute(bad);}catch(const std::runtime_error&){caught=true;}
    Context good;errors.execute(good);require(caught && good.pc==1);
    // Multiple virtual CPUs can execute at the same time.
    std::barrier overlap(2);auto parallel=[&](Context&){overlap.arrive_and_wait();return true;};
    CoreExecutor<Context> c0(parallel),c1(parallel);Context p0,p1;
    std::thread partner([&]{c0.execute(p0);});c1.execute(p1);partner.join();
    std::atomic<int> active{0},failures{0};int total=0;
    CoreExecutor<Context> stress([&](Context& c){if(active.fetch_add(1))failures++;++total;
        if(active.fetch_sub(1)!=1)failures++;return ++c.pc==c.end;});
    std::vector<std::thread> submitters;
    for(int i=0;i<8;i++)submitters.emplace_back([&,i]{native_identity=i+1;
        for(int j=0;j<64;j++){Context c{i,0,16};stress.execute(c);require(c.pc==16 && native_identity==i+1);}});
    for(auto& t:submitters)t.join();
    stats=stress.statistics();require(!failures && total==8192 && stats.slices==8192 && stats.completed==512);
    puts("Software FIFO, native service identity, independent cores, errors and concurrent reuse passed");
}
