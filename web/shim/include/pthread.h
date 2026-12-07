#ifndef _PTHREAD_H
#define _PTHREAD_H
/* No threads on this target: creation always fails, so callers run the work inline. */
typedef unsigned long pthread_t;
typedef struct { int unused; } pthread_attr_t;
static inline int pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) { (void)t; (void)a; (void)fn; (void)arg; return 11; }
static inline int pthread_join(pthread_t t, void **ret) { (void)t; (void)ret; return 3; }
/* The software renderer's pool is never started (creation fails), so these only have to compile. */
typedef struct { int unused; } pthread_mutex_t;
typedef struct { int unused; } pthread_cond_t;
static inline int pthread_mutex_init(pthread_mutex_t *m, const void *a) { (void)m; (void)a; return 0; }
static inline int pthread_mutex_destroy(pthread_mutex_t *m) { (void)m; return 0; }
static inline int pthread_mutex_lock(pthread_mutex_t *m) { (void)m; return 0; }
static inline int pthread_mutex_unlock(pthread_mutex_t *m) { (void)m; return 0; }
static inline int pthread_cond_init(pthread_cond_t *c, const void *a) { (void)c; (void)a; return 0; }
static inline int pthread_cond_destroy(pthread_cond_t *c) { (void)c; return 0; }
static inline int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { (void)c; (void)m; return 0; }
static inline int pthread_cond_signal(pthread_cond_t *c) { (void)c; return 0; }
static inline int pthread_cond_broadcast(pthread_cond_t *c) { (void)c; return 0; }
#endif
