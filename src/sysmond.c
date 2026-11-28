#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <mqueue.h>
#include <sysmon_ipc.h>
#include "sysmond.h"

static mqd_t mem_mq = (mqd_t)-1;
static mqd_t cpu_mq = (mqd_t)-1;
static mqd_t proc_mq = (mqd_t)-1;

static volatile sig_atomic_t stop_requested = 0;

static SensorLifecycle sensors[LIFE_COUNT] = {
    [LIFE_MEM]  = {.name = "mem_sensor", .pid = -1},
    [LIFE_CPU]  = {.name = "cpu_sensor", .pid = -1},
    [LIFE_PROC] = {.name = "proc_sensor", .pid = -1}
};

/* Private function declarations */
static void sensor_started(SensorLifecycleType type, pid_t pid);
static int install_signal_handlers(void);
static int start_sensors(void);
static void monitor_loop(void);
static void get_receive_timeout(struct timespec *ts);


static int initialize_queues(void)
{
    struct mq_attr mem_attr = {0};
    struct mq_attr cpu_attr = {0};
    struct mq_attr proc_attr = {0};

    mem_attr.mq_maxmsg = MAX_MESSAGES;
    mem_attr.mq_msgsize = sizeof(MemData);

    cpu_attr.mq_maxmsg = MAX_MESSAGES;
    cpu_attr.mq_msgsize = sizeof(CpuData);

    proc_attr.mq_maxmsg = MAX_MESSAGES;
    proc_attr.mq_msgsize = sizeof(ProcData);

    /* Remove queues left over from previous executions. */
    mq_unlink(MEM_QUEUE_NAME);
    mq_unlink(CPU_QUEUE_NAME);
    mq_unlink(PROC_QUEUE_NAME);

    /* Create and open the memory queue. */
    mem_mq = mq_open(MEM_QUEUE_NAME, O_CREAT | O_RDONLY, 0666, &mem_attr);

    if (mem_mq == (mqd_t)-1)
    {
        perror("mq_open MEM_QUEUE_NAME");
        goto error;
    }

    /* Create and open the CPU queue. */
    cpu_mq = mq_open(CPU_QUEUE_NAME, O_CREAT | O_RDONLY, 0666, &cpu_attr);

    if (cpu_mq == (mqd_t)-1)
    {
        perror("mq_open CPU_QUEUE_NAME");
        goto error;
    }

    /* Create and open the process queue. */
    proc_mq = mq_open(PROC_QUEUE_NAME, O_CREAT | O_RDONLY, 0666, &proc_attr);

    if (proc_mq == (mqd_t)-1)
    {
        perror("mq_open PROC_QUEUE_NAME");
        goto error;
    }

    printf("All message queues initialized successfully.\n");

    return 0;

error:
    if (mem_mq != (mqd_t)-1)
    {
        mq_close(mem_mq);
        mem_mq = (mqd_t)-1;
    }

    if (cpu_mq != (mqd_t)-1)
    {
        mq_close(cpu_mq);
        cpu_mq = (mqd_t)-1;
    }

    if (proc_mq != (mqd_t)-1)
    {
        mq_close(proc_mq);
        proc_mq = (mqd_t)-1;
    }

    mq_unlink(MEM_QUEUE_NAME);
    mq_unlink(CPU_QUEUE_NAME);
    mq_unlink(PROC_QUEUE_NAME);

    return -1;
}

void signal_handler(int signum)
{
    (void)signum;
    stop_requested = 1;
}

static int install_signal_handlers(void)
{
    struct sigaction sa = {0};

    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGINT, &sa, NULL) == -1 ||
        sigaction(SIGTERM, &sa, NULL) == -1)
    {
        perror("sigaction");
        return -1;
    }

    return 0;
}

static int start_sensors(void)
{
    const char *sensor_paths[LIFE_COUNT] = {
        "./bin/mem_sensor",
        "./bin/cpu_sensor",
        "./bin/proc_sensor"
    };

    for (int i = 0; i < LIFE_COUNT; i++)
    {
        pid_t pid = fork();

        if (pid == -1)
        {
            perror("fork");
            return -1;
        }

        if (pid == 0)
        {
            /* Close inherited message queue descriptors. */
            if (mem_mq != (mqd_t)-1)
                mq_close(mem_mq);

            if (cpu_mq != (mqd_t)-1)
                mq_close(cpu_mq);

            if (proc_mq != (mqd_t)-1)
                mq_close(proc_mq);

            char *args[] = {(char *)sensor_paths[i], NULL};

            execve(sensor_paths[i], args, NULL);

            perror("execve");
            _exit(EXIT_FAILURE);
        }

        /* Parent records the child PID. */
        sensor_started((SensorLifecycleType)i, pid);
    }

    return 0;
}

static void monitor_loop(void)
{
    MemData mem_data = {0};
    CpuData cpu_data = {0};
    ProcData proc_data = {0};

    unsigned int priority;
    struct timespec timeout;

    while (!stop_requested)
    {
        /* Memory queue */
        get_receive_timeout(&timeout);

        if (mq_timedreceive(mem_mq, (char *)&mem_data, sizeof(mem_data), &priority, &timeout) >= 0)
        {
            printf("-----MemData-----\n");
            printf("PID: %d | Priority: %u\n", sensors[LIFE_MEM].pid, priority);
            printf("MemTotal: %ld\n", mem_data.mem_total);
            printf("MemFree: %ld\n", mem_data.mem_free);
            printf("MemAvailable: %ld\n", mem_data.mem_avail);
            printf("SwapTotal: %ld\n", mem_data.swap_total);
            printf("SwapFree: %ld\n", mem_data.swap_free);
        }
        else if (errno != ETIMEDOUT && errno != EINTR)
            perror("mq_timedreceive (memory)");

        if (stop_requested)
            break;

        /* CPU queue */
        get_receive_timeout(&timeout);

        if (mq_timedreceive(cpu_mq, (char *)&cpu_data, sizeof(cpu_data), &priority, &timeout) >= 0)
        {
            printf("-----CpuData-----\n");
            printf("PID: %d | Priority: %u\n", sensors[LIFE_CPU].pid, priority);
            printf("Load1: %.2f\n", cpu_data.load1);
            printf("Load5: %.2f\n", cpu_data.load5);
            printf("Load15: %.2f\n", cpu_data.load15);
        }
        else if (errno != ETIMEDOUT && errno != EINTR)
            perror("mq_timedreceive (CPU)");

        if (stop_requested)
            break;

        /* Process queue */
        get_receive_timeout(&timeout);

        if (mq_timedreceive(proc_mq, (char *)&proc_data, sizeof(proc_data), &priority, &timeout) >= 0)
        {
            printf("-----ProcData-----\n");
            printf("PID: %d | Priority: %u\n", sensors[LIFE_PROC].pid, priority);
            printf("Total processes: %d\n\n", proc_data.total_procs);
        }
        else if (errno != ETIMEDOUT && errno != EINTR)
            perror("mq_timedreceive (process)");

        fflush(stdout);
    }
}

static void cleanup(void)
{
    /* Ask all active sensors to terminate. */
    for (int i = 0; i < LIFE_COUNT; i++)
    {
        if (sensors[i].active && sensors[i].pid > 0)
        {
            if (kill(sensors[i].pid, SIGTERM) == -1 && errno != ESRCH)
                perror("kill");
        }
    }

    /* Reap all child processes. */
    for (int i = 0; i < LIFE_COUNT; i++)
    {
        if (sensors[i].active && sensors[i].pid > 0)
        {
            while (waitpid(sensors[i].pid, NULL, 0) == -1)
            {
                if (errno == EINTR)
                    continue;

                if (errno != ECHILD)
                    perror("waitpid");

                break;
            }

            sensors[i].active = false;
            sensors[i].pid = -1;
        }
    }

    /* Close the queue descriptors. */
    if (mem_mq != (mqd_t)-1)
    {
        mq_close(mem_mq);
        mem_mq = (mqd_t)-1;
    }

    if (cpu_mq != (mqd_t)-1)
    {
        mq_close(cpu_mq);
        cpu_mq = (mqd_t)-1;
    }

    if (proc_mq != (mqd_t)-1)
    {
        mq_close(proc_mq);
        proc_mq = (mqd_t)-1;
    }

    /* Remove the queues from the kernel. */
    mq_unlink(MEM_QUEUE_NAME);
    mq_unlink(CPU_QUEUE_NAME);
    mq_unlink(PROC_QUEUE_NAME);
}

static void sensor_started(SensorLifecycleType type, pid_t pid)
{
    SensorLifecycle *sensor = &sensors[type];

    sensor->pid = pid;
    sensor->active = true;

    printf("%s started: PID=%d\n", sensor->name, pid);
}

static void get_receive_timeout(struct timespec *ts)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_nsec += 100 * 1000 * 1000; /* 100 ms */

    if (ts->tv_nsec >= 1000000000L)
    {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

int main(void)
{
    if (install_signal_handlers() == -1)
        return EXIT_FAILURE;

    if (initialize_queues() == -1)
        return EXIT_FAILURE;

    if (start_sensors() == -1)
    {
        cleanup();
        return EXIT_FAILURE;
    }

    monitor_loop();

    cleanup();

    return EXIT_SUCCESS;
}