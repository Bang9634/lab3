#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int *items;
    int capacity;
    int count;
    int in, out;
    int max_count;
    bool closed;
    pthread_mutex_t mutex;
    pthread_cond_t not_full;
    pthread_cond_t not_empty;
} bounded_buffer_t;

static int bb_init(bounded_buffer_t *bb, int capacity)
{
    memset(bb, 0, sizeof(*bb));
    bb->items = calloc((size_t)capacity, sizeof(int));
    if (bb->items == NULL)
        return -1;
    bb->capacity = capacity;
    pthread_mutex_init(&bb->mutex, NULL);
    pthread_cond_init(&bb->not_full, NULL);
    pthread_cond_init(&bb->not_empty, NULL);
    return 0;
}

static void bb_destroy(bounded_buffer_t *bb)
{
    pthread_cond_destroy(&bb->not_empty);
    pthread_cond_destroy(&bb->not_full);
    pthread_mutex_destroy(&bb->mutex);
    free(bb->items);
}

static void bb_put(bounded_buffer_t *bb, int item, int producer_id)
{
    pthread_mutex_lock(&bb->mutex);
    while (bb->count == bb->capacity)
        pthread_cond_wait(&bb->not_full, &bb->mutex);
    bb->items[bb->in] = item;
    bb->in = (bb->in + 1) % bb->capacity;
    if (++bb->count > bb->max_count)
        bb->max_count = bb->count;
    printf("P%d put %5d   [%d/%d]\n", producer_id, item, bb->count, bb->capacity);
    pthread_cond_signal(&bb->not_empty);
    pthread_mutex_unlock(&bb->mutex);
}

static bool bb_get(bounded_buffer_t *bb, int *item, int consumer_id)
{
    pthread_mutex_lock(&bb->mutex);
    while (bb->count == 0 && !bb->closed)
        pthread_cond_wait(&bb->not_empty, &bb->mutex);
    if (bb->count == 0) {
        pthread_mutex_unlock(&bb->mutex);
        return false;
    }
    *item = bb->items[bb->out];
    bb->out = (bb->out + 1) % bb->capacity;
    bb->count--;
    printf("\t\t\tC%d got %5d   [%d/%d]\n", consumer_id, *item, bb->count, bb->capacity);
    pthread_cond_signal(&bb->not_full);
    pthread_mutex_unlock(&bb->mutex);
    return true;
}

static void bb_close(bounded_buffer_t *bb)
{
    pthread_mutex_lock(&bb->mutex);
    bb->closed = true;
    pthread_cond_broadcast(&bb->not_empty);
    pthread_mutex_unlock(&bb->mutex);
}

#define ITEM_BASE 1000

static bounded_buffer_t buffer;
static int num_producers = 3, num_consumers = 2, items_per_producer = 10;
static int capacity = 5, max_delay_ms = 200;

typedef struct {
    int id;
    unsigned int seed;
    long consumed, sum;
    int *last_seq;
    bool order_ok;
} worker_t;

static void random_delay(unsigned int *seed)
{
    if (max_delay_ms <= 0)
        return;
    long ms = rand_r(seed) % (max_delay_ms + 1);
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

static void *producer(void *arg)
{
    worker_t *w = arg;

    for (int seq = 1; seq <= items_per_producer; seq++) {
        int item = w->id * ITEM_BASE + seq;
        random_delay(&w->seed);
        bb_put(&buffer, item, w->id);
        w->sum += item;
    }
    return NULL;
}

static void *consumer(void *arg)
{
    worker_t *w = arg;
    int item;

    while (bb_get(&buffer, &item, w->id)) {
        int pid = item / ITEM_BASE, seq = item % ITEM_BASE;
        if (pid >= 1 && pid <= num_producers) {
            if (seq <= w->last_seq[pid])
                w->order_ok = false;
            w->last_seq[pid] = seq;
        }
        w->consumed++;
        w->sum += item;
        random_delay(&w->seed);
    }
    return NULL;
}

static int parse_positive(const char *s, const char *what, int min, int max)
{
    char *end;
    long v;

    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || *s == '\0' || *end != '\0' || v < min || v > max) {
        fprintf(stderr, "bounded_buffer: %s must be %d..%d\n", what, min, max);
        exit(EXIT_FAILURE);
    }
    return (int)v;
}

int main(int argc, char *argv[])
{
    int opt;

    while ((opt = getopt(argc, argv, "p:c:n:b:d:h")) != -1) {
        switch (opt) {
        case 'p': num_producers = parse_positive(optarg, "producers", 1, 64); break;
        case 'c': num_consumers = parse_positive(optarg, "consumers", 1, 64); break;
        case 'n': items_per_producer = parse_positive(optarg, "items", 1, ITEM_BASE - 1); break;
        case 'b': capacity = parse_positive(optarg, "buffer size", 1, 100000); break;
        case 'd': max_delay_ms = parse_positive(optarg, "delay", 0, 10000); break;
        default:
            fprintf(stderr, "usage: %s [-p producers] [-c consumers] [-n items] "
                    "[-b buffer] [-d max_delay_ms]\n", argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (bb_init(&buffer, capacity) != 0) {
        perror("bb_init");
        return EXIT_FAILURE;
    }
    printf("producers=%d consumers=%d items/producer=%d buffer=%d max_delay=%dms\n",
           num_producers, num_consumers, items_per_producer, capacity, max_delay_ms);

    pthread_t *ptid = calloc((size_t)num_producers, sizeof(pthread_t));
    pthread_t *ctid = calloc((size_t)num_consumers, sizeof(pthread_t));
    worker_t *pw = calloc((size_t)num_producers, sizeof(worker_t));
    worker_t *cw = calloc((size_t)num_consumers, sizeof(worker_t));
    if (!ptid || !ctid || !pw || !cw) {
        perror("calloc");
        return EXIT_FAILURE;
    }
    unsigned int base_seed = (unsigned int)time(NULL);
    for (int i = 0; i < num_consumers; i++) {
        cw[i].id = i + 1;
        cw[i].seed = base_seed ^ (0x9e3779b9u * (unsigned)(i + 101));
        cw[i].order_ok = true;
        cw[i].last_seq = calloc((size_t)num_producers + 1, sizeof(int));
        if (cw[i].last_seq == NULL || pthread_create(&ctid[i], NULL, consumer, &cw[i]) != 0) {
            fprintf(stderr, "cannot start consumer %d\n", i + 1);
            return EXIT_FAILURE;
        }
    }
    for (int i = 0; i < num_producers; i++) {
        pw[i].id = i + 1;
        pw[i].seed = base_seed ^ (0x9e3779b9u * (unsigned)(i + 1));
        if (pthread_create(&ptid[i], NULL, producer, &pw[i]) != 0) {
            fprintf(stderr, "cannot start producer %d\n", i + 1);
            return EXIT_FAILURE;
        }
    }

    for (int i = 0; i < num_producers; i++)
        pthread_join(ptid[i], NULL);
    bb_close(&buffer);
    for (int i = 0; i < num_consumers; i++)
        pthread_join(ctid[i], NULL);

    long produced = (long)num_producers * items_per_producer, consumed = 0;
    long produced_sum = 0, consumed_sum = 0;
    bool order_ok = true;
    for (int i = 0; i < num_producers; i++)
        produced_sum += pw[i].sum;
    printf("\n--- summary ---\n");
    for (int i = 0; i < num_consumers; i++) {
        printf("consumer C%d consumed %ld items\n", cw[i].id, cw[i].consumed);
        consumed += cw[i].consumed;
        consumed_sum += cw[i].sum;
        order_ok = order_ok && cw[i].order_ok;
        free(cw[i].last_seq);
    }
    printf("produced %ld items (sum %ld), consumed %ld items (sum %ld)\n",
           produced, produced_sum, consumed, consumed_sum);
    printf("max items in buffer: %d / %d\n", buffer.max_count, capacity);
    printf("per-producer FIFO order seen by each consumer: %s\n", order_ok ? "OK" : "BROKEN");
    bool ok = produced == consumed && produced_sum == consumed_sum &&
          buffer.max_count <= capacity && order_ok;
    printf("result: %s\n", ok ? "PASS" : "FAIL");

    bb_destroy(&buffer);
    free(ptid);
    free(ctid);
    free(pw);
    free(cw);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
