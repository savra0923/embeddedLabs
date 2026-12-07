#define JOB_QUEUE3_NO_MAIN
#include "../src/job-queue3.c"

#define TEST_WORKERS 4
#define PRODUCERS 4
#define JOBS_PER_PRODUCER 30

static int failures;

static void check(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        failures++;
    }
}

static struct job *make_job(int id, unsigned int delay_ms)
{
    struct job *job = calloc(1, sizeof(*job));
    if (job != NULL) {
        job->job_id = id;
        job->delay_ms = delay_ms;
    }
    return job;
}

static void clear_test_queues(void)
{
    pthread_mutex_lock(&queue_mutex);
    free_queues_locked();
    pthread_mutex_unlock(&queue_mutex);
}

static void test_order_and_partial_expiry(void)
{
    clear_test_queues();
    insert_delta_locked(make_job(1, 30));
    insert_delta_locked(make_job(2, 10));
    insert_delta_locked(make_job(3, 20));
    check(delta_head != NULL && delta_head->job_id == 2 && delta_head->delay_ms == 10,
          "out-of-order insertion puts earliest job first");
    check(delta_head->next != NULL && delta_head->next->job_id == 3 &&
          delta_head->next->delay_ms == 10, "delta values are relative intervals");
    advance_delta_locked(25);
    check(ready_head != NULL && ready_head->job_id == 2,
          "first expired job enters ready queue first");
    check(ready_head->next != NULL && ready_head->next->job_id == 3,
          "second expired job follows in due-time order");
    check(delta_head != NULL && delta_head->job_id == 1 && delta_head->delay_ms == 5,
          "partial expiration preserves later job remaining time");
    clear_test_queues();
}

static void test_batch_expiry_and_leftover(void)
{
    struct job *job;
    clear_test_queues();
    insert_delta_locked(make_job(10, 10));
    insert_delta_locked(make_job(20, 20));
    insert_delta_locked(make_job(30, 100));
    advance_delta_locked(55);
    check(ready_head != NULL && ready_head->job_id == 10 &&
          ready_head->next != NULL && ready_head->next->job_id == 20,
          "one time step releases every expired job in order");
    check(delta_head != NULL && delta_head->job_id == 30 && delta_head->delay_ms == 45,
          "time left after batch expiration is applied to next timer");
    advance_delta_locked(45);
    check(delta_head == NULL && ready_tail != NULL && ready_tail->job_id == 30,
          "remaining job expires at its adjusted deadline");
    job = ready_head;
    while (job != NULL) {
        struct job *next = job->next;
        free(job);
        job = next;
    }
    ready_head = NULL;
    ready_tail = NULL;
}

struct producer_arg {
    unsigned int seed;
};

static void *producer_thread(void *arg)
{
    struct producer_arg *producer = arg;
    unsigned int i;
    for (i = 0; i < JOBS_PER_PRODUCER; i++) {
        unsigned int delay = (producer->seed * 17U + i * 13U) % 35U + 1U;
        if (submit_job(delay) != 0)
            return (void *)1;
    }
    return NULL;
}

static int setup_conditions(void)
{
    pthread_condattr_t attr;
    int rc = pthread_condattr_init(&attr);
    if (rc != 0)
        return rc;
    rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (rc == 0)
        rc = pthread_cond_init(&timer_cond, &attr);
    pthread_condattr_destroy(&attr);
    if (rc == 0)
        rc = pthread_cond_init(&ready_cond, NULL);
    return rc;
}

static void test_concurrent_submission_and_execution(void)
{
    pthread_t timer;
    pthread_t workers[TEST_WORKERS];
    pthread_t producers[PRODUCERS];
    struct producer_arg args[PRODUCERS];
    unsigned int i;
    int made_workers = 0;
    int made_producers = 0;
    void *result;
    int rc;

    rc = setup_conditions();
    check(rc == 0, "initialize condition variables");
    if (rc != 0)
        return;
    (void)clock_gettime(CLOCK_MONOTONIC, &last_update);
    stopping = 0;
    producer_done = 0;
    pending_jobs = 0;
    completed_jobs = 0;
    early_jobs = 0;
    quiet_workers = 1;
    rc = pthread_create(&timer, NULL, timer_thread, NULL);
    check(rc == 0, "start timer thread");
    if (rc != 0)
        goto cleanup;
    for (i = 0; i < TEST_WORKERS; i++) {
        rc = pthread_create(&workers[i], NULL, worker_thread, NULL);
        check(rc == 0, "start worker thread");
        if (rc != 0)
            goto stop_threads;
        made_workers++;
    }
    for (i = 0; i < PRODUCERS; i++) {
        args[i].seed = i + 1;
        rc = pthread_create(&producers[i], NULL, producer_thread, &args[i]);
        check(rc == 0, "start producer thread");
        if (rc != 0)
            goto stop_threads;
        made_producers++;
    }
    for (i = 0; i < (unsigned int)made_producers; i++) {
        pthread_join(producers[i], &result);
        check(result == NULL, "producer submitted every job");
    }
    pthread_mutex_lock(&queue_mutex);
    producer_done = 1;
    if (pending_jobs == 0) {
        stopping = 1;
        pthread_cond_broadcast(&timer_cond);
        pthread_cond_broadcast(&ready_cond);
    }
    pthread_mutex_unlock(&queue_mutex);
    for (i = 0; i < (unsigned int)made_workers; i++)
        pthread_join(workers[i], NULL);
    pthread_join(timer, NULL);
    check(completed_jobs == PRODUCERS * JOBS_PER_PRODUCER,
          "each concurrently submitted job executes once");
    check(early_jobs == 0, "workers never execute a job before its deadline");
    check(pending_jobs == 0 && delta_head == NULL && ready_head == NULL,
          "all jobs complete and queues drain without leaks");
    quiet_workers = 0;
    goto cleanup;

stop_threads:
    pthread_mutex_lock(&queue_mutex);
    stopping = 1;
    pthread_cond_broadcast(&timer_cond);
    pthread_cond_broadcast(&ready_cond);
    pthread_mutex_unlock(&queue_mutex);
    for (i = 0; i < (unsigned int)made_producers; i++)
        pthread_join(producers[i], NULL);
    for (i = 0; i < (unsigned int)made_workers; i++)
        pthread_join(workers[i], NULL);
    pthread_join(timer, NULL);
    clear_test_queues();
cleanup:
    pthread_cond_destroy(&ready_cond);
    pthread_cond_destroy(&timer_cond);
}

int main(void)
{
    test_order_and_partial_expiry();
    test_batch_expiry_and_leftover();
    test_concurrent_submission_and_execution();
    if (failures != 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    puts("All job queue tests passed.");
    return EXIT_SUCCESS;
}
