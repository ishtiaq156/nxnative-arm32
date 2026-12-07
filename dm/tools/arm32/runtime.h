// Optional ARM32 execution entry of the existing NXNative Mac host.
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
struct dm_movie_foreign_ops;
struct dm_arm32_host {
    uint64_t (*clock_ns)(void);
    void (*log)(const char*);
    void (*progress)(const char*, long, long);
    void (*front_run)(void (*)(void));
    void (*finish)(int);
    void *(*forced_symbol)(const char*); // Optional existing NXNative service implementations.
    uint32_t (*init_thread)(void);
    int (*thread_svc)(int, uint64_t*);
    void (*system_event_backend)(uint32_t (*)(void*,int,int),uint32_t (*)(const void*));
    void (*sdk_image)(const void*,size_t);
    void (*thread_backend)(void (*)(uint64_t,uint64_t,uint64_t));
    int (*format_block)(int,int*,int*); // Native graphics format's bytes/block and dimensions.
    void *(*pcm_open)(void);
    void (*pcm_write)(void*,const int16_t*,size_t); // Stereo frames; paced by actual output releases.
    void (*pcm_close)(void*);
    void (*mark_host_thread)(void);
    void (*movie_backend)(const struct dm_movie_foreign_ops *);
    int (*nvn_record_inline)(const void*); // Proves one bounded record cannot call guest memory allocation.
    void (*glslc_save)(const char*,const uint8_t*,uint32_t);
};
int dm_arm32_run(const char *directory, const struct dm_arm32_host *host, int validate_only);
#ifdef __cplusplus
}
#endif
