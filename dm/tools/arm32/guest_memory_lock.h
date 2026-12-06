#pragma once
#include <pthread.h>
#include <cstdint>
#include <system_error>
#include <unordered_map>
// Protect mapping/permission metadata, not unrelated guest data words. Readers
// may run on separate virtual CPUs. Metadata writes are recursive on one host
// thread; a writer can use the ordinary checked read helpers without upgrading.
class GuestMemoryMutex {
    pthread_rwlock_t mutex=PTHREAD_RWLOCK_INITIALIZER;
    uint64_t mapping_generation=1;
    struct Depth{unsigned writes=0,reads=0;};
    inline static thread_local std::unordered_map<GuestMemoryMutex*,Depth> depths;
public:
    ~GuestMemoryMutex(){pthread_rwlock_destroy(&mutex);}
    void lock(){auto& d=depths[this];if(d.writes){d.writes++;return;}if(d.reads)throw std::logic_error("ARM32 metadata lock cannot upgrade a reader");int rc=pthread_rwlock_wrlock(&mutex);if(rc)throw std::system_error(rc,std::generic_category(),"ARM32 memory metadata write lock");d.writes=1;}
    void unlock(){if(--depths.at(this).writes==0){++mapping_generation;pthread_rwlock_unlock(&mutex);}}
    // Call only while holding this lock for reading or writing. A completed
    // outer writer invalidates cached mapping checks before another CPU runs.
    uint64_t generation()const{return mapping_generation;}
    bool read_lock(){auto& d=depths[this];if(d.writes || d.reads){d.reads++;return false;}int rc=pthread_rwlock_rdlock(&mutex);if(rc)throw std::system_error(rc,std::generic_category(),"ARM32 memory metadata read lock");d.reads=1;return true;}
    void read_unlock(bool owns){depths.at(this).reads--;if(owns)pthread_rwlock_unlock(&mutex);}
};
struct GuestMemoryRead {
    GuestMemoryMutex& mutex;bool owns;
    explicit GuestMemoryRead(GuestMemoryMutex& m):mutex(m),owns(m.read_lock()){}
    ~GuestMemoryRead(){mutex.read_unlock(owns);}
    GuestMemoryRead(const GuestMemoryRead&)=delete;
};
