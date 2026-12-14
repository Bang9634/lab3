#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(call)                                                   \
    do {                                                              \
        int status_ = (call);                                         \
        if (status_ != 0) {                                           \
            fprintf(stderr, "%s: %s\n", #call, strerror(status_));    \
            exit(EXIT_FAILURE);                                       \
        }                                                             \
    } while (0)

static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

typedef struct {
    int id;
    long from, to;
} range_arg_t;

static pthread_t main_tid;

static void *sum_range(void *arg)
{
    range_arg_t *r = arg;
    long *result = malloc(sizeof(*result));

    if (result == NULL)
        return NULL;
    *result = 0;
    for (long i = r->from; i <= r->to; i++)
        *result += i;
    printf("  worker %d: sum(%ld..%ld) = %ld, is main thread? %s\n", r->id, r->from, r->to,
           *result, pthread_equal(pthread_self(), main_tid) ? "yes" : "no");
    return result;
}

static void demo_create_join(void)
{
    enum { N = 4 };
    pthread_t tids[N];
    range_arg_t args[N];
    long total = 0;

    printf("[1] pthread_create / pthread_join: 1..1000을 쓰레드 %d개로 나누어 합산\n", N);
    main_tid = pthread_self();
    for (int i = 0; i < N; i++) {
        args[i].id = i;
        args[i].from = i * 250L + 1;
        args[i].to = (i + 1) * 250L;
        CHECK(pthread_create(&tids[i], NULL, sum_range, &args[i]));
    }
    for (int i = 0; i < N; i++) {
        void *ret;
        CHECK(pthread_join(tids[i], &ret));
        if (ret != NULL) {
            total += *(long *)ret;
            free(ret);
        }
    }
    printf("  main: total = %ld (expected %ld)\n\n", total, 1000L * 1001 / 2);
}

static pthread_mutex_t done_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t done_cond = PTHREAD_COND_INITIALIZER;
static int done_count;

static void *detached_worker(void *arg)
{
    int id = (int)(intptr_t)arg;

    sleep_ms(100L * (id + 1));
    printf("  detached worker %d finished\n", id);
    pthread_mutex_lock(&done_mutex);
    done_count++;
    pthread_cond_signal(&done_cond);
    pthread_mutex_unlock(&done_mutex);
    return NULL;
}

static void demo_detach(void)
{
    enum { N = 3 };
    pthread_attr_t attr;
    int state;

    printf("[2] 분리된 쓰레드: join 대신 조건변수로 완료를 기다린다\n");
    CHECK(pthread_attr_init(&attr));
    CHECK(pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED));
    CHECK(pthread_attr_getdetachstate(&attr, &state));
    printf("  detach state = %s\n",
           state == PTHREAD_CREATE_DETACHED ? "PTHREAD_CREATE_DETACHED" : "JOINABLE");
    for (int i = 0; i < N; i++) {
        pthread_t tid;
        CHECK(pthread_create(&tid, &attr, detached_worker, (void *)(intptr_t)i));
    }
    pthread_attr_destroy(&attr);

    pthread_mutex_lock(&done_mutex);
    while (done_count < N)
        pthread_cond_wait(&done_cond, &done_mutex);
    pthread_mutex_unlock(&done_mutex);
    printf("  main: all %d detached workers reported\n\n", N);
}

static void cleanup_handler(void *arg)
{
    printf("  cleanup handler: free(%s)\n", (char *)arg);
    free(arg);
}

static void *cancellable_worker(void *arg)
{
    char *resource = strdup("work buffer");

    (void)arg;
    pthread_cleanup_push(cleanup_handler, resource);
    for (int i = 1;; i++) {
        int old;
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
        printf("  worker tick %d\n", i);
        pthread_setcancelstate(old, &old);
        sleep_ms(200);
        pthread_testcancel();
    }
    pthread_cleanup_pop(1);
    return NULL;
}

static void demo_cancel(void)
{
    pthread_t tid;
    void *ret;

    printf("[3] pthread_cancel: 0.7초 뒤 작업 쓰레드를 취소\n");
    CHECK(pthread_create(&tid, NULL, cancellable_worker, NULL));
    sleep_ms(700);
    CHECK(pthread_cancel(tid));
    CHECK(pthread_join(tid, &ret));
    printf("  main: join result is %s\n\n",
           ret == PTHREAD_CANCELED ? "PTHREAD_CANCELED" : "normal exit");
}

#define INCREMENTS 1000000
static volatile long racy_counter;
static long safe_counter;
static pthread_mutex_t counter_mutex = PTHREAD_MUTEX_INITIALIZER;

static void *racy_increment(void *arg)
{
    (void)arg;
    for (int i = 0; i < INCREMENTS; i++)
        racy_counter = racy_counter + 1;
    return NULL;
}

static void *safe_increment(void *arg)
{
    (void)arg;
    for (int i = 0; i < INCREMENTS; i++) {
        pthread_mutex_lock(&counter_mutex);
        safe_counter++;
        pthread_mutex_unlock(&counter_mutex);
    }
    return NULL;
}

static void demo_mutex(void)
{
    pthread_t a, b;

    printf("[4] 쓰레드 2개가 각각 %d번 증가\n", INCREMENTS);
    CHECK(pthread_create(&a, NULL, racy_increment, NULL));
    CHECK(pthread_create(&b, NULL, racy_increment, NULL));
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    CHECK(pthread_create(&a, NULL, safe_increment, NULL));
    CHECK(pthread_create(&b, NULL, safe_increment, NULL));
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    printf("  without mutex: %ld\n", racy_counter);
    printf("  with mutex   : %ld (expected %d)\n\n", safe_counter, 2 * INCREMENTS);
}

static pthread_rwlock_t config_lock = PTHREAD_RWLOCK_INITIALIZER;
static int config_version = 1;

static void *reader(void *arg)
{
    int id = (int)(intptr_t)arg;

    for (int i = 0; i < 2; i++) {
        pthread_rwlock_rdlock(&config_lock);
        printf("  reader %d: version %d (reading)\n", id, config_version);
        sleep_ms(150);
        pthread_rwlock_unlock(&config_lock);
        sleep_ms(50);
    }
    return NULL;
}

static void *writer(void *arg)
{
    (void)arg;
    sleep_ms(100);
    pthread_rwlock_wrlock(&config_lock);
    config_version++;
    printf("  writer  : version -> %d (exclusive)\n", config_version);
    sleep_ms(100);
    pthread_rwlock_unlock(&config_lock);
    return NULL;
}

static void demo_rwlock(void)
{
    pthread_t r[3], w;

    printf("[5] pthread_rwlock: reader 3개와 writer 1개\n");
    for (int i = 0; i < 3; i++)
        CHECK(pthread_create(&r[i], NULL, reader, (void *)(intptr_t)i));
    CHECK(pthread_create(&w, NULL, writer, NULL));
    for (int i = 0; i < 3; i++)
        pthread_join(r[i], NULL);
    pthread_join(w, NULL);
    printf("  main: final version %d\n", config_version);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    demo_create_join();
    demo_detach();
    demo_cancel();
    demo_mutex();
    demo_rwlock();
    return 0;
}
