#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>

struct job {
  /* Link field for linked list.  */
  struct job* next;

  /* Other fields describing work to be done... */
  int job_id;
  int job_runtime;

  unsigned int delay_sec;
};

/* A linked list of pending jobs.  */
struct job* job_queue;
struct job* delta_queue;
struct job* job_queue_tail;
struct timespec last_update;

static int shutdown = 0;
static int id_count = 0;

/* A mutex protecting job_queue.  */
pthread_mutex_t job_queue_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t timer_cond;

/* A semaphore counting the number of jobs in the queue.  */
sem_t job_queue_count;

unsigned int get_elapsed_sec(struct timespec start, struct timespec end)
{
    time_t elapsed;

    elapsed = end.tv_sec - start.tv_sec;

    if (end.tv_nsec < start.tv_nsec && elapsed > 0)
        elapsed--;

    return (unsigned int)elapsed;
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

void update_time_locked(void)
{
    struct timespec now;
    unsigned int elapsed;

    clock_gettime(CLOCK_MONOTONIC, &now);

    elapsed = get_elapsed_sec(last_update, now);

    last_update.tv_sec += elapsed;

    while (delta_queue != NULL && elapsed >= delta_queue->delay_sec)
    {
        struct job* expired_job = delta_queue;

        elapsed -= expired_job->delay_sec;
        delta_queue = expired_job->next;

        enqueue_ready_job(expired_job);
    }

    if (delta_queue != NULL)
        delta_queue->delay_sec -= elapsed;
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
          pthread_cond_wait(&timer_cond, &job_queue_mutex);
          continue;
        }

        deadline = last_update;
        deadline.tv_sec += delta_queue->delay_sec;
        pthread_cond_timedwait(&timer_cond, &job_queue_mutex, &deadline);
    }

    pthread_mutex_unlock(&job_queue_mutex);

    return NULL;
}

void initialize_job_queue(void)
{
  job_queue = NULL;
  delta_queue = NULL;
  job_queue_tail = NULL;

  sem_init(&job_queue_count, 0, 0);
  clock_gettime(CLOCK_MONOTONIC, &last_update);
  pthread_condattr_t attr;

  pthread_condattr_init(&attr);
  pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
  pthread_cond_init(&timer_cond, &attr);
  pthread_condattr_destroy(&attr);
}

void insert_delta_job(struct job* new_job)
{
  struct job* current = delta_queue;
  struct job* previous = NULL;

  unsigned int remaining = new_job->delay_sec;

  while(current != NULL && remaining >= current->delay_sec)
  {
    remaining -= current->delay_sec;
    previous = current;
    current = current->next;
  }

  new_job->delay_sec = remaining;
  new_job->next = current;

  if(current != NULL)
    current->delay_sec -= remaining;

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
    printf("J%d(%u seconds) -> ", current->job_id, current->delay_sec);
    current = current->next;
  }

  printf("NULL\n");
}

void process_job(struct job* b)
{
  printf ("Processing job %d for %d seconds\n", b->job_id, b->job_runtime);
}

/* Perform one-time initialization of the job queue.  */

// void initialize_job_queue()
// {
//   /* The queue is initially empty.  */
//   job_queue = NULL;
//   /* Initialize the semaphore which counts jobs in the queue.  Its
//      initial value should be zero.  */
//   sem_init(&job_queue_count, 0, 0);
// }

/* Process queued jobs until the queue is empty.  */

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
            process_job(next_job);
            free(next_job);
        }
    }

    return NULL;
}

void add_to_delta_queue(unsigned int delay_sec)
{
    struct job* new_job;

    new_job = malloc(sizeof(struct job));

    if (new_job == NULL)
        return;

    new_job->job_runtime = delay_sec;
    new_job->delay_sec = delay_sec;
    new_job->next = NULL;

    pthread_mutex_lock(&job_queue_mutex);

    if (!shutdown)
    {
        update_time_locked();

        new_job->job_id = id_count++;

        insert_delta_job(new_job);
        pthread_cond_signal(&timer_cond);
    }
    else
        free(new_job);

    pthread_mutex_unlock(&job_queue_mutex);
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
    pthread_t workers[2];
    int i;

    initialize_job_queue();

    pthread_create(&timer_thread, NULL, timer_thread_function, NULL);

    for (i = 0; i < 2; i++)
      pthread_create(&workers[i], NULL, thread_function, NULL);

    add_to_delta_queue(3);
    add_to_delta_queue(1);
    add_to_delta_queue(2);
    add_to_delta_queue(1);

    sleep(5);

    pthread_mutex_lock(&job_queue_mutex);

    shutdown = 1;

    pthread_cond_signal(&timer_cond);

    pthread_mutex_unlock(&job_queue_mutex);

    pthread_join(timer_thread, NULL);

    /* Wake workers so they can check the shutdown flag. */
    for (i = 0; i < 2; i++)
        sem_post(&job_queue_count);

    for (i = 0; i < 2; i++)
        pthread_join(workers[i], NULL);

    pthread_mutex_lock(&job_queue_mutex);
    cleanup_queues();
    pthread_mutex_unlock(&job_queue_mutex);

    sem_destroy(&job_queue_count);
    pthread_cond_destroy(&timer_cond);
    pthread_mutex_destroy(&job_queue_mutex);

    return 0;
}