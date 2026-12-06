#pragma once
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <semaphore>
#include <utility>

// A submitting native thread pumps the ready guest CPU contexts. A step is one
// unchanged instruction quantum; false requeues in software, true returns to the
// original submitter for services. When the owner's own request completes, the
// next submitter takes the pump. There is no additional native execution thread.
template<class Context> class CoreExecutor {
    struct Request {
        Context& context;
        Request* next=nullptr;
        std::binary_semaphore wake{0};
        bool complete=false,owner=false;
        std::exception_ptr error;
        explicit Request(Context& c):context(c){}
    };
public:
    struct Statistics {std::uint64_t slices=0,completed=0;};
private:
    std::function<bool(Context&)> step;
    mutable std::mutex mutex;
    Request* head=nullptr;
    Request* tail=nullptr;
    bool owned=false;
    Statistics counts;
    void append(Request& request){
        request.next=nullptr;
        if(tail)tail->next=&request;else head=&request;
        tail=&request;
    }
    void pump(Request& owner){
        for(;;){
            Request* request;
            {
                std::lock_guard lock(mutex);
                // Until owner completes it is either in this ready FIFO or is
                // the step being executed, so the pump never waits for work.
                request=head;head=head->next;if(!head)tail=nullptr;
            }
            bool complete=true;std::exception_ptr error;
            try{complete=step(request->context);}catch(...){error=std::current_exception();}
            {
                std::lock_guard lock(mutex);++counts.slices;
                if(complete){
                    ++counts.completed;request->error=error;request->complete=true;
                    if(request==&owner){
                        owner.owner=false;
                        if(head){head->owner=true;head->wake.release();}
                        else owned=false;
                        return;
                    }
                    // The receiver takes mutex after acquire, protecting this
                    // stack request through completion of the notification.
                    request->wake.release();
                }else append(*request);
            }
        }
    }
public:
    explicit CoreExecutor(std::function<bool(Context&)> callback):step(std::move(callback)){}
    CoreExecutor(const CoreExecutor&)=delete;
    void execute(Context& context){
        Request request(context);
        {
            std::lock_guard lock(mutex);append(request);
            if(!owned){owned=true;request.owner=true;}
        }
        for(;;){
            bool owner;
            {
                std::lock_guard lock(mutex);
                if(request.complete){if(request.error)std::rethrow_exception(request.error);return;}
                owner=request.owner;
            }
            if(owner)pump(request);else request.wake.acquire();
        }
    }
    Statistics statistics()const{std::lock_guard lock(mutex);return counts;}
    std::size_t pending()const{
        std::lock_guard lock(mutex);std::size_t n=0;
        for(auto* request=head;request;request=request->next)++n;
        return n;
    }
};
