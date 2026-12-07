#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WORKER_COUNT 4

struct job {
    struct job *next;
    int job_id;
    unsigned int requested_delay_ms;
    unsigned int delay_ms; /* Relative delay to the preceding delta-queue entry. */
    unsigned int runtime_ms; /* Optional simulated work duration; zero by default. */
    struct timespec submitted_at;
    struct timespec due_time;
    atomic_uint run_count;
};

static struct job *ready_head;
static struct job *ready_tail;
static struct job *delta_head;
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready_cond;
static pthread_cond_t timer_cond;
static struct timespec last_update;
static struct timespec report_start;
static int stopping;
static int producer_done;
static unsigned int pending_jobs;
static int next_job_id;
static unsigned int completed_jobs;
static unsigned int early_jobs;
static unsigned int active_jobs;
static int quiet_workers;

static int timespec_compare(struct timespec a, struct timespec b)
{
    if (a.tv_sec != b.tv_sec)
        return a.tv_sec < b.tv_sec ? -1 : 1;
    if (a.tv_nsec != b.tv_nsec)
        return a.tv_nsec < b.tv_nsec ? -1 : 1;
    return 0;
}

static int64_t timespec_ms(struct timespec value)
{
    int64_t value_ms = (int64_t)value.tv_sec * 1000 + value.tv_nsec / 1000000;
    int64_t start_ms = (int64_t)report_start.tv_sec * 1000 + report_start.tv_nsec / 1000000;
    return value_ms - start_ms;
}

/* Return elapsed whole milliseconds, retaining the sub-millisecond remainder
 * by advancing last_update only by the amount actually consumed. */
static unsigned int elapsed_ms(struct timespec *last_update, struct timespec now)
{
    int64_t sec = (int64_t)now.tv_sec - (int64_t)last_update->tv_sec;
    int64_t nsec = (int64_t)now.tv_nsec - (int64_t)last_update->tv_nsec;
    int64_t total_ns;
    unsigned int ms;

    if (nsec < 0) {
        sec--;
        nsec += 1000000000;
    }
    total_ns = sec * 1000000000 + nsec;
    if (total_ns <= 0)
        return 0;
    ms = (unsigned int)(total_ns / 1000000);
    last_update->tv_sec += (time_t)(ms / 1000);
    last_update->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (last_update->tv_nsec >= 1000000000L) {
        last_update->tv_sec++;
        last_update->tv_nsec -= 1000000000L;
    }
    return ms;
}

static void enqueue_ready_locked(struct job *job)
{
    job->next = NULL;
    if (ready_tail == NULL)
        ready_head = job;
    else
        ready_tail->next = job;
    ready_tail = job;
    pthread_cond_signal(&ready_cond);
}

static void advance_delta_locked(unsigned int ms)
{
    while (delta_head != NULL && ms >= delta_head->delay_ms) {
        struct job *expired = delta_head;
        ms -= expired->delay_ms;
        delta_head = expired->next;
        enqueue_ready_locked(expired);
    }
    if (delta_head != NULL)
        delta_head->delay_ms -= ms;
}

static void update_clock_locked(struct timespec *last_update)
{
    struct timespec now;
    unsigned int ms;
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    ms = elapsed_ms(last_update, now);
    advance_delta_locked(ms);
}

static void insert_delta_locked(struct job *job)
{
    struct job *cur = delta_head;
    struct job *prev = NULL;
    unsigned int remaining = job->delay_ms;

    while (cur != NULL && remaining >= cur->delay_ms) {
        remaining -= cur->delay_ms;
        prev = cur;
        cur = cur->next;
    }
    job->delay_ms = remaining;
    job->next = cur;
    if (cur != NULL)
        cur->delay_ms -= remaining;
    if (prev == NULL)
        delta_head = job;
    else
        prev->next = job;
}

static void *timer_thread(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&queue_mutex);
    while (!stopping) {
        int rc;
        update_clock_locked(&last_update);
        if (delta_head == NULL) {
            rc = pthread_cond_wait(&timer_cond, &queue_mutex);
        } else {
            struct timespec deadline = last_update;
            deadline.tv_sec += (time_t)(delta_head->delay_ms / 1000);
            deadline.tv_nsec += (long)(delta_head->delay_ms % 1000) * 1000000L;
            if (deadline.tv_nsec >= 1000000000L) {
                deadline.tv_sec++;
                deadline.tv_nsec -= 1000000000L;
            }
            rc = pthread_cond_timedwait(&timer_cond, &queue_mutex, &deadline);
        }
        if (rc != 0 && rc != ETIMEDOUT) {
            fprintf(stderr, "timer condition wait: %s\n", strerror(rc));
            stopping = 1;
            pthread_cond_broadcast(&ready_cond);
            break;
        }
    }
    pthread_mutex_unlock(&queue_mutex);
    return NULL;
}

static void *worker_thread(void *unused)
{
    (void)unused;
    for (;;) {
        struct job *job;
        struct timespec now;
        unsigned int runs;
        pthread_mutex_lock(&queue_mutex);
        while (ready_head == NULL && !stopping)
            pthread_cond_wait(&ready_cond, &queue_mutex);
        if (ready_head == NULL && stopping) {
            pthread_mutex_unlock(&queue_mutex);
            return NULL;
        }
        job = ready_head;
        ready_head = job->next;
        if (ready_head == NULL)
            ready_tail = NULL;
        active_jobs++;
        pthread_cond_broadcast(&ready_cond);
        pthread_mutex_unlock(&queue_mutex);

        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        runs = atomic_fetch_add(&job->run_count, 1) + 1;
        pthread_mutex_lock(&queue_mutex);
        if (timespec_compare(now, job->due_time) < 0 || runs != 1)
            early_jobs++;
        completed_jobs++;
        pthread_mutex_unlock(&queue_mutex);
        if (!quiet_workers) {
            printf("Job %d submitted=%lldms delay=%ums due=%lldms started=%lldms "
                   "lateness=%lldms runs=%u %s\n",
                   job->job_id,
                   (long long)timespec_ms(job->submitted_at), job->requested_delay_ms,
                   (long long)timespec_ms(job->due_time),
                   (long long)timespec_ms(now),
                   (long long)(timespec_ms(now) - timespec_ms(job->due_time)),
                   runs,
                   (timespec_compare(now, job->due_time) < 0 || runs != 1)
                       ? "FAIL" : "PASS");
        }
        if (job->runtime_ms != 0) {
            struct timespec work = {
                (time_t)(job->runtime_ms / 1000),
                (long)(job->runtime_ms % 1000) * 1000000L
            };
            while (nanosleep(&work, &work) == -1 && errno == EINTR)
                ;
        }
        free(job);

        pthread_mutex_lock(&queue_mutex);
        active_jobs--;
        pending_jobs--;
        if (producer_done && pending_jobs == 0) {
            stopping = 1;
            pthread_cond_broadcast(&timer_cond);
            pthread_cond_broadcast(&ready_cond);
        }
        pthread_mutex_unlock(&queue_mutex);
    }
}

#ifndef JOB_QUEUE3_NO_MAIN
static void *signal_thread(void *unused)
{
    sigset_t signals;
    struct timespec timeout = {0, 100000000L};
    (void)unused;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    for (;;) {
        int sig = sigtimedwait(&signals, NULL, &timeout);
        if (sig == SIGINT || sig == SIGTERM) {
            pthread_mutex_lock(&queue_mutex);
            stopping = 1;
            pthread_cond_broadcast(&ready_cond);
            pthread_cond_broadcast(&timer_cond);
            pthread_mutex_unlock(&queue_mutex);
            return NULL;
        }
        if (sig == -1 && errno != EAGAIN && errno != EINTR) {
            perror("sigtimedwait");
            pthread_mutex_lock(&queue_mutex);
            stopping = 1;
            pthread_cond_broadcast(&ready_cond);
            pthread_cond_broadcast(&timer_cond);
            pthread_mutex_unlock(&queue_mutex);
            return NULL;
        }
        pthread_mutex_lock(&queue_mutex);
        if (stopping) {
            pthread_mutex_unlock(&queue_mutex);
            return NULL;
        }
        pthread_mutex_unlock(&queue_mutex);
    }
}
#endif

static int submit_job(unsigned int delay_ms)
{
    struct job *job = malloc(sizeof(*job));
    struct timespec now;
    if (job == NULL)
        return -1;
    job->next = NULL;
    job->delay_ms = delay_ms;
    job->requested_delay_ms = delay_ms;
    atomic_init(&job->run_count, 0);
    pthread_mutex_lock(&queue_mutex);
    if (stopping) {
        pthread_mutex_unlock(&queue_mutex);
        free(job);
        return -1;
    }
    update_clock_locked(&last_update);
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    /* Start this job's delay at its insertion instant. */
    last_update = now;
    job->submitted_at = now;
    job->due_time = now;
    job->due_time.tv_sec += (time_t)(delay_ms / 1000);
    job->due_time.tv_nsec += (long)(delay_ms % 1000) * 1000000L;
    if (job->due_time.tv_nsec >= 1000000000L) {
        job->due_time.tv_sec++;
        job->due_time.tv_nsec -= 1000000000L;
    }
    job->job_id = next_job_id++;
    /* Account for time since the timer's last wake before adding a new delay. */
    insert_delta_locked(job);
    pending_jobs++;
    pthread_cond_signal(&timer_cond);
    pthread_mutex_unlock(&queue_mutex);
    return 0;
}

static void free_queues_locked(void)
{
    struct job *job;
    while ((job = delta_head) != NULL) {
        delta_head = job->next;
        free(job);
    }
    while ((job = ready_head) != NULL) {
        ready_head = job->next;
        free(job);
    }
    ready_tail = NULL;
}

#ifndef JOB_QUEUE3_NO_MAIN
int main(void)
{
    pthread_t timer;
    pthread_t signals_thread;
    pthread_t workers[WORKER_COUNT];
    pthread_condattr_t attr;
    sigset_t signals;
    int made_workers = 0;
    int timer_started = 0;
    int signals_started = 0;
    int rc;
    int i;

    (void)clock_gettime(CLOCK_MONOTONIC, &report_start);
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    rc = pthread_sigmask(SIG_BLOCK, &signals, NULL);
    if (rc != 0) {
        fprintf(stderr, "pthread_sigmask: %s\n", strerror(rc));
        return EXIT_FAILURE;
    }
    rc = pthread_condattr_init(&attr);
    if (rc != 0)
        return EXIT_FAILURE;
    rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (rc == 0)
        rc = pthread_cond_init(&timer_cond, &attr);
    pthread_condattr_destroy(&attr);
    if (rc == 0)
        rc = pthread_cond_init(&ready_cond, NULL);
    if (rc != 0) {
        fprintf(stderr, "condition initialization: %s\n", strerror(rc));
        return EXIT_FAILURE;
    }
    (void)clock_gettime(CLOCK_MONOTONIC, &last_update);
    rc = pthread_create(&timer, NULL, timer_thread, NULL);
    if (rc != 0) {
        fprintf(stderr, "timer thread: %s\n", strerror(rc));
        goto fail;
    }
    timer_started = 1;
    rc = pthread_create(&signals_thread, NULL, signal_thread, NULL);
    if (rc != 0) {
        fprintf(stderr, "signal thread: %s\n", strerror(rc));
        goto fail;
    }
    signals_started = 1;
    for (i = 0; i < WORKER_COUNT; i++) {
        rc = pthread_create(&workers[i], NULL, worker_thread, NULL);
        if (rc != 0) {
            fprintf(stderr, "worker thread: %s\n", strerror(rc));
            goto fail;
        }
        made_workers++;
    }

    /* Example producer: delays are deliberately submitted out of order. */
    if (submit_job(12000) != 0 || submit_job(3000) != 0 || submit_job(7000) != 0) {
        fprintf(stderr, "could not submit jobs\n");
        goto fail;
    }
    pthread_mutex_lock(&queue_mutex);
    producer_done = 1;
    pthread_mutex_unlock(&queue_mutex);

    for (i = 0; i < made_workers; i++)
        pthread_join(workers[i], NULL);
    pthread_mutex_lock(&queue_mutex);
    stopping = 1;
    pthread_cond_broadcast(&timer_cond);
    pthread_mutex_unlock(&queue_mutex);
    if (timer_started)
        pthread_join(timer, NULL);
    if (signals_started)
        pthread_join(signals_thread, NULL);
    pthread_mutex_lock(&queue_mutex);
    free_queues_locked();
    pthread_mutex_unlock(&queue_mutex);
    pthread_cond_destroy(&ready_cond);
    pthread_cond_destroy(&timer_cond);
    pthread_mutex_destroy(&queue_mutex);
    return EXIT_SUCCESS;

fail:
    pthread_mutex_lock(&queue_mutex);
    stopping = 1;
    pthread_cond_broadcast(&timer_cond);
    pthread_cond_broadcast(&ready_cond);
    pthread_mutex_unlock(&queue_mutex);
    for (i = 0; i < made_workers; i++)
        pthread_join(workers[i], NULL);
    if (timer_started)
        pthread_join(timer, NULL);
    if (signals_started)
        pthread_join(signals_thread, NULL);
    pthread_mutex_lock(&queue_mutex);
    free_queues_locked();
    pthread_mutex_unlock(&queue_mutex);
    pthread_cond_destroy(&ready_cond);
    pthread_cond_destroy(&timer_cond);
    pthread_mutex_destroy(&queue_mutex);
    return EXIT_FAILURE;
}
#endif
