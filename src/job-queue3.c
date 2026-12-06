#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <string.h>
#include <stdatomic.h>

#define WORKER_COUNT 4

struct job {
  /* Link field for linked list.  */
  struct job* next;

  /* Other fields describing work to be done... */
  int job_id;
  int job_runtime;

  unsigned int delay_ms;
  struct timespec due_time;
  atomic_int run_count;
};

/* A linked list of pending jobs.  */
struct job* job_queue;
struct job* delta_queue;
struct job* job_queue_tail;
struct timespec last_update;

static int shutdown = 0;
static int id_count = 0;
static int producer_done = 0;
static unsigned int pending_jobs = 0;

/* A mutex protecting job_queue.  */
pthread_mutex_t job_queue_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t timer_cond;

/* A semaphore counting the number of jobs in the queue.  */
sem_t job_queue_count;

struct job* create_test_job(int id, unsigned int delay_ms)
{
    struct job* new_job = malloc(sizeof(struct job));

    if (new_job == NULL)
        return NULL;

    new_job->next = NULL;
    new_job->job_id = id;
    new_job->job_runtime = 1;
    new_job->delay_ms = delay_ms;

    atomic_init(&new_job->run_count, 0);

    clock_gettime(CLOCK_MONOTONIC, &new_job->due_time);
    new_job->due_time.tv_sec += delay_ms / 1000;
    new_job->due_time.tv_nsec += (delay_ms % 1000) * 1000000;

    if (new_job->due_time.tv_nsec >= 1000000000)
    {
        new_job->due_time.tv_sec++;
        new_job->due_time.tv_nsec -= 1000000000;
    }

    return new_job;
}

void request_shutdown(void)
{
    int i;

    pthread_mutex_lock(&job_queue_mutex);
    shutdown = 1;
    pthread_cond_signal(&timer_cond);
    pthread_mutex_unlock(&job_queue_mutex);

    for (i = 0; i < WORKER_COUNT; i++)
        sem_post(&job_queue_count);
}

void* signal_thread_function(void* arg)
{
    sigset_t* signal_set = arg;
    struct timespec timeout = {0, 100000000};
    int signal_number;

    while (1)
    {
        signal_number = sigtimedwait(signal_set, NULL, &timeout);

        if (signal_number == SIGINT || signal_number == SIGTERM)
        {
            printf("\nReceived signal %d. Shutting down...\n", signal_number);
            request_shutdown();
            return NULL;
        }

        if (signal_number == -1 && errno != EAGAIN && errno != EINTR)
        {
            perror("sigtimedwait");
            request_shutdown();
            return NULL;
        }

        pthread_mutex_lock(&job_queue_mutex);

        if (shutdown)
        {
            pthread_mutex_unlock(&job_queue_mutex);
            return NULL;
        }

        pthread_mutex_unlock(&job_queue_mutex);
    }
}

unsigned int get_elapsed_ms(struct timespec start, struct timespec end)
{
    time_t elapsed_sec;
    unsigned int elapsed_ms;

    elapsed_sec = end.tv_sec - start.tv_sec;

    if (end.tv_nsec < start.tv_nsec)
    {
        elapsed_sec--;
        elapsed_ms = (unsigned int)
            ((1000000000 + end.tv_nsec - start.tv_nsec) / 1000000);
    }
    else
    {
        elapsed_ms = (unsigned int)
            ((end.tv_nsec - start.tv_nsec) / 1000000);
    }

    return (unsigned int)elapsed_sec * 1000 + elapsed_ms;
}

void enqueue_ready_job(struct job* new_job)
{
  new_job->next = NULL;

  if (job_queue_tail == NULL)
    job_queue = new_job;
  else
    job_queue_tail->next = new_job;
  
  job_queue_tail = new_job;

  sem_post(&job_queue_count);
}

void advance_delta_queue_locked(unsigned int elapsed_ms)
{
    while (delta_queue != NULL &&
           elapsed_ms >= delta_queue->delay_ms) {
        struct job* expired_job = delta_queue;

        elapsed_ms -= expired_job->delay_ms;
        delta_queue = expired_job->next;

        enqueue_ready_job(expired_job);
    }

    if (delta_queue != NULL)
        delta_queue->delay_ms -= elapsed_ms;
}

void update_time_locked(void)
{
    struct timespec now;
    unsigned int elapsed;

    clock_gettime(CLOCK_MONOTONIC, &now);
    elapsed = get_elapsed_ms(last_update, now);

    last_update.tv_sec += elapsed / 1000;
    last_update.tv_nsec += (elapsed % 1000) * 1000000L;

    if (last_update.tv_nsec >= 1000000000L) {
        last_update.tv_sec++;
        last_update.tv_nsec -= 1000000000L;
    }

    advance_delta_queue_locked(elapsed);
}

void* timer_thread_function(void* arg)
{
    struct timespec deadline;

    (void)arg;

    pthread_mutex_lock(&job_queue_mutex);

    while (!shutdown)
    {
        update_time_locked();

        if (shutdown)
            break;

        if (delta_queue == NULL)
        {
          int rc = pthread_cond_wait(&timer_cond, &job_queue_mutex);

          if (rc != 0)
          {
              fprintf(stderr, "pthread_cond_wait: %s\n", strerror(rc));
              shutdown = 1;
              break;
          }
          continue;
        }

        deadline = last_update;

        deadline.tv_sec += delta_queue->delay_ms / 1000;
        deadline.tv_nsec += (delta_queue->delay_ms % 1000) * 1000000L;

        if (deadline.tv_nsec >= 1000000000L)
        {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
      
        int rc = pthread_cond_timedwait(&timer_cond, &job_queue_mutex, &deadline);

        if (rc != 0 && rc != ETIMEDOUT)
        {
            fprintf(stderr, "pthread_cond_timedwait: %s\n", strerror(rc));
            shutdown = 1;
            break;
        }
    }

    pthread_mutex_unlock(&job_queue_mutex);

    return NULL;
}

int initialize_job_queue(void)
{
    pthread_condattr_t attr;
    int rc;

    job_queue = NULL;
    delta_queue = NULL;
    job_queue_tail = NULL;

    if (clock_gettime(CLOCK_MONOTONIC, &last_update) == -1)
    {
        perror("clock_gettime");
        return -1;
    }

    if (sem_init(&job_queue_count, 0, 0) == -1)
    {
        perror("sem_init");
        return -1;
    }

    rc = pthread_condattr_init(&attr);
    if (rc != 0)
    {
        fprintf(stderr, "pthread_condattr_init: %s\n", strerror(rc));
        sem_destroy(&job_queue_count);
        return -1;
    }

    rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (rc != 0)
    {
        fprintf(stderr, "pthread_condattr_setclock: %s\n", strerror(rc));
        pthread_condattr_destroy(&attr);
        sem_destroy(&job_queue_count);
        return -1;
    }

    rc = pthread_cond_init(&timer_cond, &attr);
    pthread_condattr_destroy(&attr);

    if (rc != 0)
    {
        fprintf(stderr, "pthread_cond_init: %s\n", strerror(rc));
        sem_destroy(&job_queue_count);
        return -1;
    }

    return 0;
}

void insert_delta_job(struct job* new_job)
{
  struct job* current = delta_queue;
  struct job* previous = NULL;

  unsigned int remaining = new_job->delay_ms;

  while(current != NULL && remaining >= current->delay_ms)
  {
    remaining -= current->delay_ms;
    previous = current;
    current = current->next;
  }

  new_job->delay_ms = remaining;
  new_job->next = current;

  if(current != NULL)
    current->delay_ms -= remaining;

  if(previous == NULL)
    delta_queue = new_job;
  else
    previous->next = new_job;
}

void print_ready_queue(void)
{
  struct job* current = job_queue;

  printf("Ready queue: ");

  while (current != NULL)
  {
    printf("J%d -> ", current->job_id);
    current = current->next;
  }

  printf("NULL\n");
}

void print_delta_queue(void)
{
  struct job* current = delta_queue;

  printf("Delta queue: ");

  while (current != NULL)
  {
    printf("J%d(%u ms) -> ", current->job_id, current->delay_ms);
    current = current->next;
  }

  printf("NULL\n");
}

void process_job(struct job* b)
{
  printf ("Processing job %d for %d ms\n", b->job_id, b->job_runtime);
}

void* thread_function(void* arg)
{
    struct job* next_job;

    (void)arg;

    while (1)
    {
        while (sem_wait(&job_queue_count) == -1)
        {
            if (errno != EINTR)
                return NULL;
        }

        pthread_mutex_lock(&job_queue_mutex);

        if (shutdown && job_queue == NULL)
        {
            pthread_mutex_unlock(&job_queue_mutex);
            break;
        }

        next_job = job_queue;

        if (next_job != NULL)
        {
            job_queue = next_job->next;

            if (job_queue == NULL)
                job_queue_tail = NULL;
        }

        pthread_mutex_unlock(&job_queue_mutex);

        if (next_job != NULL)
        {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);

            int runs = atomic_fetch_add(&next_job->run_count, 1) + 1;

            int early = (now.tv_sec < next_job->due_time.tv_sec) ||
                        (now.tv_sec == next_job->due_time.tv_sec &&
                        now.tv_nsec < next_job->due_time.tv_nsec);

            printf("Job %d: runs=%d, %s\n",
                  next_job->job_id,
                  runs,
                  early ? "EARLY - FAIL" : "ON TIME");

            if (runs != 1 || early)
                printf("TEST FAILED for job %d\n", next_job->job_id);

            process_job(next_job);
            free(next_job);

            pthread_mutex_lock(&job_queue_mutex);

            pending_jobs--;

            if (producer_done && pending_jobs == 0)
            {
                shutdown = 1;
                pthread_cond_signal(&timer_cond);

                for (int i = 0; i < WORKER_COUNT; i++)
                    sem_post(&job_queue_count);
            }

            pthread_mutex_unlock(&job_queue_mutex);
        }
    }

    return NULL;
}

int add_to_delta_queue(unsigned int delay_ms)
{
    struct job* new_job = malloc(sizeof(struct job));

    if (new_job == NULL)
    {
        perror("malloc");
        return -1;
    }

    new_job->job_runtime = 1;
    new_job->delay_ms = delay_ms;
    new_job->next = NULL;

    atomic_init(&new_job->run_count, 0);

    pthread_mutex_lock(&job_queue_mutex);

    if (shutdown)
    {
        pthread_mutex_unlock(&job_queue_mutex);
        free(new_job);
        return -1;
    }

    update_time_locked();

    new_job->job_id = id_count++;

    clock_gettime(CLOCK_MONOTONIC, &new_job->due_time);
    new_job->due_time.tv_sec += delay_ms / 1000;
    new_job->due_time.tv_nsec += (delay_ms % 1000) * 1000000L;

    if (new_job->due_time.tv_nsec >= 1000000000L)
    {
        new_job->due_time.tv_sec++;
        new_job->due_time.tv_nsec -= 1000000000L;
    }

    insert_delta_job(new_job);
    pending_jobs++;

    print_delta_queue();

    pthread_cond_signal(&timer_cond);

    pthread_mutex_unlock(&job_queue_mutex);

    return 0;
}

void cleanup_queues(void)
{
    struct job* current;

    while (delta_queue != NULL)
    {
        current = delta_queue;
        delta_queue = delta_queue->next;
        free(current);
    }

    while (job_queue != NULL)
    {
        current = job_queue;
        job_queue = job_queue->next;
        free(current);
    }

    job_queue_tail = NULL;
}


int main(void)
{
    pthread_t timer_thread;
    pthread_t signal_thread;
    pthread_t workers[WORKER_COUNT];

    sigset_t signal_set;
    int i;
    int rc;
    int workers_created = 0;
    int timer_created = 0;
    int signal_created = 0;

    sigemptyset(&signal_set);
    sigaddset(&signal_set, SIGINT);
    sigaddset(&signal_set, SIGTERM);

    rc = pthread_sigmask(SIG_BLOCK, &signal_set, NULL);
    if (rc != 0)
    {
        fprintf(stderr, "pthread_sigmask: %s\n", strerror(rc));
        return EXIT_FAILURE;
    }

    if (initialize_job_queue() != 0)
        return EXIT_FAILURE;

    rc = pthread_create(&timer_thread, NULL, timer_thread_function, NULL);
    if (rc != 0)
    {
        fprintf(stderr, "Timer thread creation failed: %s\n", strerror(rc));
        goto startup_failure;
    }

    timer_created = 1;

    for (i = 0; i < WORKER_COUNT; i++)
    {
        rc = pthread_create(&workers[i], NULL, thread_function, NULL);

        if (rc != 0)
        {
            fprintf(stderr, "Worker thread creation failed: %s\n", strerror(rc));
            goto startup_failure;
        }

        workers_created++;
    }

    printf("Workers started. Waiting 2 seconds before submitting jobs...\n");
    sleep(2);

    rc = pthread_create(&signal_thread, NULL, signal_thread_function, &signal_set);
    if (rc != 0)
    {
        fprintf(stderr, "Signal thread creation failed: %s\n", strerror(rc));
        goto startup_failure;
    }

    signal_created = 1;

    add_to_delta_queue(10000);
    add_to_delta_queue(12000);
    add_to_delta_queue(15000);

    pthread_mutex_lock(&job_queue_mutex);
    print_delta_queue();
    pthread_mutex_unlock(&job_queue_mutex);

    pthread_mutex_lock(&job_queue_mutex);
    producer_done = 1;

    if (pending_jobs == 0)
    {
        shutdown = 1;
        pthread_cond_signal(&timer_cond);

        for (i = 0; i < WORKER_COUNT; i++)
            sem_post(&job_queue_count);
    }

    pthread_mutex_unlock(&job_queue_mutex);

    rc = pthread_join(signal_thread, NULL);
    if (rc != 0)
        fprintf(stderr, "Signal thread join failed: %s\n", strerror(rc));

    rc = pthread_join(timer_thread, NULL);
    if (rc != 0)
        fprintf(stderr, "Timer thread join failed: %s\n", strerror(rc));

    for (i = 0; i < workers_created; i++)
    {
        rc = pthread_join(workers[i], NULL);
        if (rc != 0)
            fprintf(stderr, "Worker thread join failed: %s\n", strerror(rc));
    }

    pthread_mutex_lock(&job_queue_mutex);
    cleanup_queues();
    pthread_mutex_unlock(&job_queue_mutex);

    sem_destroy(&job_queue_count);
    pthread_cond_destroy(&timer_cond);
    pthread_mutex_destroy(&job_queue_mutex);

    return EXIT_SUCCESS;

startup_failure:

    pthread_mutex_lock(&job_queue_mutex);
    shutdown = 1;

    if (timer_created)
        pthread_cond_signal(&timer_cond);

    pthread_mutex_unlock(&job_queue_mutex);

    for (i = 0; i < workers_created; i++)
        sem_post(&job_queue_count);

    if (signal_created)
        pthread_join(signal_thread, NULL);

    if (timer_created)
        pthread_join(timer_thread, NULL);

    for (i = 0; i < workers_created; i++)
        pthread_join(workers[i], NULL);

    pthread_mutex_lock(&job_queue_mutex);
    cleanup_queues();
    pthread_mutex_unlock(&job_queue_mutex);

    sem_destroy(&job_queue_count);
    pthread_cond_destroy(&timer_cond);
    pthread_mutex_destroy(&job_queue_mutex);

    return EXIT_FAILURE;
}