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

void advance_time(unsigned int elapsed_sec)
{
  struct job* expired_job;

  pthread_mutex_lock(&job_queue_mutex);

  while (delta_queue != NULL && elapsed_sec >= delta_queue->delay_sec)
  {
    elapsed_sec -= delta_queue->delay_sec;

    expired_job = delta_queue;
    delta_queue = delta_queue->next;

    enqueue_ready_job(expired_job);
  }

  if(delta_queue != NULL)
    delta_queue->delay_sec -= elapsed_sec;

  pthread_mutex_unlock(&job_queue_mutex);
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

void* thread_function(void)
{
  while (1) {
    struct job* next_job;

    /* Wait on the job queue semaphore.  If its value is positive,
       indicating that the queue is not empty, decrement the count by
       one.  If the queue is empty, block until a new job is enqueued.  */
    sem_wait (&job_queue_count);

    /* Lock the mutex on the job queue.  */
    pthread_mutex_lock (&job_queue_mutex);
    /* Because of the semaphore, we know the queue is not empty.  Get
       the next available job.  */
    next_job = job_queue;
    /* Remove this job from the list.  */
    job_queue = job_queue->next;
    /* Unlock the mutex on the job queue, since we're done with the
       queue for now.  */
    pthread_mutex_unlock (&job_queue_mutex);

    /* Carry out the work.  */
    process_job (next_job);
    /* Clean up.  */
    free (next_job);
  }
  return NULL;
}

/* Add a new job to the front of the job queue.  */

void enqueue_job(/* Pass job-specific data here...  */)
{
  struct job* new_job;

  /* Allocate a new job object.  */
  new_job = (struct job*) malloc (sizeof (struct job));
  /* Set the other fields of the job struct here...  */
  new_job->job_id = id_count++;
  new_job->job_runtime = 5;

  /* Lock the mutex on the job queue before accessing it.  */
  pthread_mutex_lock (&job_queue_mutex);
  /* Place the new job at the head of the queue.  */
  new_job->next = job_queue;
  job_queue = new_job;

  /* Post to the semaphore to indicate another job is available.  If
     threads are blocked, waiting on the semaphore, one will become
     unblocked so it can process the job.  */
  sem_post (&job_queue_count);

  /* Unlock the job queue mutex.  */
  pthread_mutex_unlock (&job_queue_mutex);
}

void add_to_delta_queue(unsigned int delay_sec)
{
    struct job* new_job;

    new_job = malloc(sizeof(struct job));

    if (new_job == NULL)
        return;

    new_job->job_runtime = 5;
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

int main(void)
{
  pthread_t timer_thread;

    initialize_job_queue();

    pthread_create(&timer_thread, NULL, timer_thread_function, NULL);

    add_to_delta_queue(3);
    add_to_delta_queue(1);
    add_to_delta_queue(2);
    add_to_delta_queue(1);

    sleep(1);

    pthread_mutex_lock(&job_queue_mutex);

    print_delta_queue();
    print_ready_queue();

    shutdown = 1;
    pthread_cond_signal(&timer_cond);

    pthread_mutex_unlock(&job_queue_mutex);

    pthread_join(timer_thread, NULL);

    return 0;
}