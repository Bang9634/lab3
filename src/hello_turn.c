#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum turn { CHILD = 0, PARENT = 1 };

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn_changed = PTHREAD_COND_INITIALIZER;
static enum turn turn = CHILD;
static long rounds = 5;
static struct timespec started;

static double elapsed(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - started.tv_sec) + (now.tv_nsec - started.tv_nsec) / 1e9;
}

static void take_turns(enum turn me, const char *message)
{
    for (long i = 1; rounds == 0 || i <= rounds; i++) {
        pthread_mutex_lock(&mutex);
        while (turn != me)
            pthread_cond_wait(&turn_changed, &mutex);
        printf("[%5.2fs] %s (%ld)\n", elapsed(), message, i);
        pthread_mutex_unlock(&mutex);

        sleep(1);

        pthread_mutex_lock(&mutex);
        turn = (me == CHILD) ? PARENT : CHILD;
        pthread_cond_signal(&turn_changed);
        pthread_mutex_unlock(&mutex);
    }
}

static void *child_main(void *arg)
{
    (void)arg;
    take_turns(CHILD, "hello child");
    return NULL;
}

int main(int argc, char *argv[])
{
    pthread_t child;
    int status;

    if (argc > 1) {
        char *end;
        rounds = strtol(argv[1], &end, 10);
        if (*argv[1] == '\0' || *end != '\0' || rounds < 0) {
            fprintf(stderr, "usage: %s [rounds (0 = forever)]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    clock_gettime(CLOCK_MONOTONIC, &started);

    if ((status = pthread_create(&child, NULL, child_main, NULL)) != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(status));
        return EXIT_FAILURE;
    }
    take_turns(PARENT, "hello parent");
    pthread_join(child, NULL);
    return EXIT_SUCCESS;
}
