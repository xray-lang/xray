#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

/* Gives each thread that calls it a token of its own, and counts the
 * threads holding one that have not ended. */
static pthread_key_t key;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static atomic_llong live;
static atomic_llong next = 1;

static void ended(void *token) {
    (void)token;
    atomic_fetch_sub(&live, 1);
}

static void make_key(void) {
    (void)pthread_key_create(&key, ended);
}

int64_t thread_token(int64_t query) {
    if (query) return atomic_load(&live);
    (void)pthread_once(&once, make_key);
    void *token = pthread_getspecific(key);
    if (!token) {
        token = (void *)(intptr_t)atomic_fetch_add(&next, 1);
        if (pthread_setspecific(key, token) != 0) return -1;
        atomic_fetch_add(&live, 1);
    }
    return (int64_t)(intptr_t)token;
}
