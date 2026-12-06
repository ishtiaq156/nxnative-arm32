// Foreign guest ABI callbacks for the shared movie decoder.
// Object arguments are opaque guest addresses, never dereferenced by the host.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct dm_movie_foreign_ops {
    void (*signal)(void *);
    void (*set_data)(void *, void *, size_t);
    void (*set_range)(void *, int, int);
    void *(*data)(const void *);
    size_t (*cap)(const void *);
    void (*set_i32)(void *, const char *, int);
    void (*set_str)(void *, const char *, const char *);
    void (*set_rect)(void *, const char *, int, int, int, int);
    int (*find_i32)(const void *, const char *, int *);
    int (*find_buf)(const void *, const char *, void **);
    size_t (*size)(const void *);
    void *(*nvn_sync)(const void *);
    void *(*allocate_input)(size_t);
    void (*free_input)(void *);
    void *(*event_at)(const void *, int);
    void (*spawn)(void (*)(void *), void *, int, size_t);
    int native_color_keys;
} dm_movie_foreign_ops;
void dm_movie_foreign_backend(const dm_movie_foreign_ops *);
#ifdef __cplusplus
}
#endif
