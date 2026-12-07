#define JOB_QUEUE3_NO_MAIN
#include "../src/job-queue3.c"

#define TEST_WORKERS 4
#define PRODUCERS 4
#define JOBS_PER_PRODUCER 10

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
        job->requested_delay_ms = delay_ms;
        job->runtime_ms = 0;
        (void)clock_gettime(CLOCK_MONOTONIC, &job->submitted_at);
        job->due_time = job->submitted_at;
        job->due_time.tv_sec += (time_t)(delay_ms / 1000);
        job->due_time.tv_nsec += (long)(delay_ms % 1000) * 1000000L;
        if (job->due_time.tv_nsec >= 1000000000L) {
            job->due_time.tv_sec++;
            job->due_time.tv_nsec -= 1000000000L;
        }
        atomic_init(&job->run_count, 0);
    }
    return job;
}

static void show_delta(const char *test_id)
{
    struct job *job = delta_head;
    printf("%s delta chain: ", test_id);
    while (job != NULL) {
        printf("J%d(+%ums)%s", job->job_id, job->delay_ms,
               job->next == NULL ? "\n" : " -> ");
        job = job->next;
    }
    if (delta_head == NULL)
        puts("empty");
}

static void show_ready(const char *test_id, unsigned int elapsed)
{
    struct job *job = ready_head;
    printf("%s after +%ums ready: ", test_id, elapsed);
    while (job != NULL) {
        printf("J%d%s", job->job_id, job->next == NULL ? "\n" : " -> ");
        job = job->next;
    }
    if (ready_head == NULL)
        puts("none");
}

static void clear_test_queues(void)
{
    pthread_mutex_lock(&queue_mutex);
    free_queues_locked();
    pthread_mutex_unlock(&queue_mutex);
}

static void test_order_and_partial_expiry(void)
{
    puts("\nTC-1.1 ascending delays: 100, 250, 500 ms");
    clear_test_queues();
    insert_delta_locked(make_job(1, 100));
    insert_delta_locked(make_job(2, 250));
    insert_delta_locked(make_job(3, 500));
    show_delta("TC-1.1");
    check(delta_head != NULL && delta_head->job_id == 1 && delta_head->delay_ms == 100 &&
          delta_head->next->job_id == 2 && delta_head->next->delay_ms == 150 &&
          delta_head->next->next->job_id == 3 && delta_head->next->next->delay_ms == 250,
          "ascending schedule produces 100/150/250 ms deltas");
    clear_test_queues();
}

static void test_batch_expiry_and_leftover(void)
{
    puts("\nTC-1.2 out-of-order tied delays: 400, 100, 250, 100 ms");
    clear_test_queues();
    insert_delta_locked(make_job(1, 400));
    insert_delta_locked(make_job(2, 100));
    insert_delta_locked(make_job(3, 250));
    insert_delta_locked(make_job(4, 100));
    show_delta("TC-1.2");
    check(delta_head->job_id == 2 && delta_head->delay_ms == 100 &&
          delta_head->next->job_id == 4 && delta_head->next->delay_ms == 0 &&
          delta_head->next->next->job_id == 3 && delta_head->next->next->delay_ms == 150 &&
          delta_head->next->next->next->job_id == 1 &&
          delta_head->next->next->next->delay_ms == 150,
          "tied and out-of-order schedule has expected deltas");
    advance_delta_locked(100);
    show_ready("TC-1.2", 100);
    check(ready_head->job_id == 2 && ready_head->next->job_id == 4,
          "both tied 100 ms jobs release first in stable order");
    clear_test_queues();
}

static void test_zero_delay(void)
{
    puts("\nTC-1.3 zero delay while a job is pending");
    clear_test_queues();
    insert_delta_locked(make_job(1, 100));
    insert_delta_locked(make_job(2, 0));
    show_delta("TC-1.3");
    advance_delta_locked(0);
    show_ready("TC-1.3", 0);
    check(ready_head != NULL && ready_head->job_id == 2 &&
          delta_head != NULL && delta_head->job_id == 1 && delta_head->delay_ms == 100,
          "zero delay is released promptly without changing later timer");
    clear_test_queues();
}

static void test_expiration_cases(void)
{
    puts("\nTC-2.1 advance 250 ms over jobs due at 100/150/200/600 ms");
    clear_test_queues();
    insert_delta_locked(make_job(1, 100));
    insert_delta_locked(make_job(2, 150));
    insert_delta_locked(make_job(3, 200));
    insert_delta_locked(make_job(4, 600));
    show_delta("TC-2.1 before");
    advance_delta_locked(250);
    show_ready("TC-2.1", 250);
    show_delta("TC-2.1 remaining");
    check(delta_head != NULL && delta_head->job_id == 4 && delta_head->delay_ms == 350,
          "first three jobs release and last job retains 350 ms");
    clear_test_queues();

    puts("\nTC-2.2 small ticks for jobs due at 120/300/500 ms");
    insert_delta_locked(make_job(1, 120));
    insert_delta_locked(make_job(2, 300));
    insert_delta_locked(make_job(3, 500));
    show_delta("TC-2.2 initial");
    advance_delta_locked(50);
    show_ready("TC-2.2", 50);
    advance_delta_locked(50);
    show_ready("TC-2.2", 100);
    check(ready_head == NULL, "no job fires during first 100 ms");
    advance_delta_locked(20);
    show_ready("TC-2.2", 120);
    check(ready_head != NULL && ready_head->job_id == 1,
          "120 ms job fires exactly when accumulated ticks reach deadline");
    advance_delta_locked(180);
    show_ready("TC-2.2", 300);
    check(ready_tail->job_id == 2, "300 ms job fires at its accumulated deadline");
    check(delta_head != NULL && delta_head->job_id == 3 && delta_head->delay_ms == 200,
          "500 ms job retains 200 ms after 300 ms elapsed");
    clear_test_queues();

    puts("\nTC-2.3 advance time with an empty delta queue");
    advance_delta_locked(1000);
    check(delta_head == NULL && ready_head == NULL,
          "empty queue remains empty after time advancement");
    puts("TC-2.3 no job released; queues remain empty");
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
    active_jobs = 0;
    quiet_workers = 0;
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
    puts("\nTC-3.1 four workers and four concurrent producers; times below are monotonic ms from test start:");
    puts("job submitted delay due actual_start lateness runs result");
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

static void test_workers_block(void)
{
    pthread_t worker;
    struct timespec pause = {0, 30000000L};
    int rc;
    puts("\nTC-3.2 start worker before any job is ready");
    rc = setup_conditions();
    check(rc == 0, "TC-3.2 initialize conditions");
    if (rc != 0)
        return;
    stopping = 0;
    completed_jobs = 0;
    rc = pthread_create(&worker, NULL, worker_thread, NULL);
    check(rc == 0, "TC-3.2 start waiting worker");
    if (rc == 0) {
        (void)nanosleep(&pause, NULL);
        check(completed_jobs == 0, "TC-3.2 worker blocks without executing or spinning");
        puts("TC-3.2 no job became ready during 30 ms wait; worker remained blocked");
        pthread_mutex_lock(&queue_mutex);
        stopping = 1;
        pthread_cond_broadcast(&ready_cond);
        pthread_mutex_unlock(&queue_mutex);
        pthread_join(worker, NULL);
    }
    pthread_cond_destroy(&ready_cond);
    pthread_cond_destroy(&timer_cond);
}

static void test_shutdown_with_ready_and_pending_jobs(void)
{
    pthread_t worker;
    struct job *ready;
    int rc;
    puts("\nTC-3.3 shutdown with one ready job, one pending job, and one job in flight");
    rc = setup_conditions();
    check(rc == 0, "TC-3.3 initialize conditions");
    if (rc != 0)
        return;
    clear_test_queues();
    stopping = 0;
    completed_jobs = 0;
    active_jobs = 0;
    pending_jobs = 0;
    ready = make_job(900, 0);
    ready->runtime_ms = 30;
    enqueue_ready_locked(ready);
    insert_delta_locked(make_job(901, 5000));
    pending_jobs = 2;
    rc = pthread_create(&worker, NULL, worker_thread, NULL);
    check(rc == 0, "TC-3.3 start worker for ready job");
    if (rc == 0) {
        pthread_mutex_lock(&queue_mutex);
        while (active_jobs == 0)
            pthread_cond_wait(&ready_cond, &queue_mutex);
        stopping = 1;
        pthread_cond_broadcast(&ready_cond);
        pthread_cond_broadcast(&timer_cond);
        pthread_mutex_unlock(&queue_mutex);
        pthread_join(worker, NULL);
        check(completed_jobs == 1, "TC-3.3 in-flight ready job completes once");
        check(delta_head != NULL && delta_head->job_id == 901,
              "TC-3.3 pending delayed job remains available for orderly cleanup");
        puts("TC-3.3 worker joined; ready job completed once; pending job reclaimed at cleanup");
    }
    clear_test_queues();
    pthread_cond_destroy(&ready_cond);
    pthread_cond_destroy(&timer_cond);
}

int main(void)
{
    (void)clock_gettime(CLOCK_MONOTONIC, &report_start);
    test_order_and_partial_expiry();
    test_batch_expiry_and_leftover();
    test_zero_delay();
    test_expiration_cases();
    test_concurrent_submission_and_execution();
    test_workers_block();
    test_shutdown_with_ready_and_pending_jobs();
    if (failures != 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    puts("All job queue tests passed.");
    return EXIT_SUCCESS;
}
