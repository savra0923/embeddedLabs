#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <stddef.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <sysmon_ipc.h>
//#include "mem_sensor.h"
#include "cpu_sensor.h"
#include "proc_sensor.h"
#include "sysmond.h"

static volatile sig_atomic_t stop_requested = 0;
static SensorLifecycle sensors[LIFE_COUNT] = {
    [LIFE_MEM] = {
        .name = "mem_sensor",
        .pid = -1,
        .read_fd = -1,
        .restart_count = 0,
        .active = false
    },
    [LIFE_CPU] = {
        .name = "cpu_sensor",
        .pid = -1,
        .read_fd = -1,
        .restart_count = 0,
        .active = false
    },
    [LIFE_PROC] = {
        .name = "proc_sensor",
        .pid = -1,
        .read_fd = -1,
        .restart_count = 0,
        .active = false
    }
};
static volatile sig_atomic_t sensor_eof[LIFE_COUNT] = {0};
static RestartArgs restart_args[LIFE_COUNT];

void signal_handler(int signum)
{
    (void)signum;
    stop_requested = 1;
}

static int set_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);

    if (flags == -1)
        return -1;

    return fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

int print_system_info(MemData *mem_info, CpuData *cpu_info, ProcData *proc_info)
{
    fprintf(stdout, "\nSystem Information:\n");
    fprintf(stdout, "MemTotal:     %lu kB\n", mem_info->mem_total);
    fprintf(stdout, "MemFree:      %lu kB\n", mem_info->mem_free);
    fprintf(stdout, "MemAvailable: %lu kB\n", mem_info->mem_avail);
    fprintf(stdout, "SwapTotal:    %lu kB\n", mem_info->swap_total);
    fprintf(stdout, "SwapFree:     %lu kB\n", mem_info->swap_free);
    fprintf(stdout, "1 min:  %.2f\n", cpu_info->load1);
    fprintf(stdout, "5 min:  %.2f\n", cpu_info->load5);
    fprintf(stdout, "15 min: %.2f\n", cpu_info->load15); 
    fprintf(stdout, "Number of running processes: %d\n", proc_info->total_procs);

    return 0;
}

pid_t spawn_sensor(const char *path, const char *fifo_path, int *fd)
{
    if (mkfifo(fifo_path, 0666) == -1 && errno != EEXIST)
    {
        perror("mkfifo");
        return -1;
    }

    pid_t pid = fork();

    if (pid == -1)
    {
        perror("fork");
        return -1;
    }

    if (pid == 0)
    {
        char *args[] = {(char *)path, NULL};

        execve(path, args, NULL);

        perror("execve");
        _exit(EXIT_FAILURE);
    }

    *fd = open(fifo_path, O_RDONLY);

    if (*fd == -1)
    {
        perror("open FIFO");
        return -1;
    }

    if (set_cloexec(*fd) == -1)
    {
        perror("fcntl FD_CLOEXEC");
        close(*fd);
        *fd = -1;
        return -1;
    }

    return pid;
}

void anonymous_pipe(int fds1)
{
    char fd_arg[20];
    snprintf(fd_arg, sizeof(fd_arg), "%d", fds1);
        
    char *args[] = {
        "mem_sensor",
        fd_arg,
        NULL};

    execve("./bin/mem_sensor", args, NULL);

    perror("execve");
}

static int read_full(int fd, void *buffer, size_t size)
{
    size_t total = 0;
    char *ptr = buffer;

    while (total < size)
    {
        ssize_t bytes = read(fd, ptr + total, size - total);

        if (bytes == -1)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (bytes == 0)
            return total == 0 ? 0 : -1;

        total += bytes;
    }

    return 1;
}

static void check_sensor_termination(SharedData *shared, pthread_t threads[])
{
    for (int i = 0; i < LIFE_COUNT; i++)
    {
        pthread_mutex_lock(&shared->mutex);
        int eof_detected = sensor_eof[i];
        pthread_mutex_unlock(&shared->mutex);

        if (!eof_detected || !sensors[i].active)
            continue;

        int status;
        pid_t result = waitpid(sensors[i].pid, &status, WNOHANG);

        if (result == 0)
            continue;

        if (result == -1)
        {
            if (errno == EINTR)
                continue;

            perror("waitpid");
            continue;
        }

        if (WIFSIGNALED(status))
            printf("\n[RECOVERY] %s terminated by signal %d.\n", sensors[i].name, WTERMSIG(status));
        else if (WIFEXITED(status))
            printf("\n[RECOVERY] %s exited with status %d.\n", sensors[i].name, WEXITSTATUS(status));

        /*
         * Wait for the old reader thread to finish before
         * reusing its thread slot or replacing its descriptor.
         */
        pthread_join(threads[i], NULL);

        sensor_stopped((SensorLifecycleType)i);

        restart_args[i].type = (SensorLifecycleType)i;
        restart_args[i].shared = shared;

        int ret = pthread_create(&threads[i], NULL, restart_reader_thread, &restart_args[i]);

        if (ret != 0)
            fprintf(stderr, "Failed to restart %s: %s\n", sensors[i].name, strerror(ret));
    }
}

void *reader_thread(void *arg)
{
    ThreadArgs *args = (ThreadArgs *)arg;
    SharedData *shared = args->shared;

    if (args->sensor_type == SENSOR_MEM)
    {
        FILE *stream = fdopen(args->fd, "r");

        if (stream == NULL)
        {
            perror("fdopen");
            close(args->fd);
            sensor_eof[LIFE_MEM] = 1;
            return NULL;
        }

        char buffer[1024];

        while (fgets(buffer, sizeof(buffer), stream) != NULL)
        {
            MemData data;

            if (sscanf(buffer, "%ld %ld %ld %ld %ld",
                       &data.mem_total,
                       &data.mem_free,
                       &data.mem_avail,
                       &data.swap_total,
                       &data.swap_free) != 5)
            {
                fprintf(stderr, "Invalid memory sensor data\n");
                continue;
            }

            pthread_mutex_lock(&shared->mutex);

            shared->mem = data;
            shared->mem_valid = 1;

            pthread_mutex_unlock(&shared->mutex);
        }

        fclose(stream);
        sensor_eof[LIFE_MEM] = 1;
    }
    else if (args->sensor_type == SENSOR_CPU)
    {
        while (1)
        {
            CpuData data;

            int result = read_full(args->fd, &data, sizeof(data));

            if (result <= 0)
                break;

            pthread_mutex_lock(&shared->mutex);

            shared->cpu = data;
            shared->cpu_valid = 1;

            pthread_mutex_unlock(&shared->mutex);
        }
        close(args->fd);
        sensor_eof[LIFE_CPU] = 1;
    }
    else if (args->sensor_type == SENSOR_PROC)
    {
        while (1)
        {
            ProcData data;

            int result = read_full(args->fd, &data, sizeof(data));

            if (result <= 0)
                break;

            pthread_mutex_lock(&shared->mutex);

            shared->proc = data;
            shared->proc_valid = 1;

            pthread_mutex_unlock(&shared->mutex);
        }
        close(args->fd);
    sensor_eof[LIFE_PROC] = 1;
    }

    return NULL;
}

void reap_child(pid_t pid)
{
    if (pid <= 0)
        return;

    while (waitpid(pid, NULL, 0) == -1)
    {
        if (errno == EINTR)
            continue;

        perror("waitpid");
        break;
    }
}

void cleanup(pthread_t threads[], SharedData *shared)
{
    printf("\nShutting down sysmon...\n");

    for (int i = 0; i < LIFE_COUNT; i++) {
        if (sensors[i].active && sensors[i].pid > 0)
            kill(sensors[i].pid, SIGTERM);
    }

    for (int i = 0; i < LIFE_COUNT; i++) {
        if (sensors[i].active && sensors[i].pid > 0) {
            reap_child(sensors[i].pid);
            sensor_stopped((SensorLifecycleType)i);
        }
    }

    for (int i = 0; i < LIFE_COUNT; i++)
        pthread_join(threads[i], NULL);

    unlink(CPU_FIFO_PATH);
    unlink(PROC_FIFO_PATH);

    pthread_mutex_destroy(&shared->mutex);

    printf("Sysmon terminated.\n");
}

static void sensor_started(SensorLifecycleType type, pid_t pid, int read_fd)
{
    SensorLifecycle *sensor = &sensors[type];

    sensor->pid = pid;
    sensor->read_fd = read_fd;
    sensor->active = true;

    printf("%s started: PID=%d, FD=%d\n", sensor->name, pid, read_fd);
}

static void sensor_stopped(SensorLifecycleType type)
{
    SensorLifecycle *sensor = &sensors[type];

    sensor->pid = -1;
    sensor->read_fd = -1;
    sensor->active = false;

    printf("%s stopped\n", sensor->name);
}

static void *restart_reader_thread(void *arg)
{
    RestartArgs *restart = arg;
    SensorLifecycleType type = restart->type;

    int fds[2] = {-1, -1};
    int fd = -1;
    pid_t pid = -1;

    if (type == LIFE_MEM)
    {
        /* Create a new anonymous pipe. */
        if (pipe(fds) == -1)
        {
            perror("pipe");
            return NULL;
        }

        if (set_cloexec(fds[0]) == -1)
        {
            perror("fcntl");
            close(fds[0]);
            close(fds[1]);
            return NULL;
        }

        pid = fork();

        if (pid == -1)
        {
            perror("fork");
            close(fds[0]);
            close(fds[1]);
            return NULL;
        }

        if (pid == 0)
        {
            close(fds[0]);

            anonymous_pipe(fds[1]);
            _exit(EXIT_FAILURE);
        }

        /* Parent keeps only the read end. */
        close(fds[1]);
        fd = fds[0];
    }
    else
    {
        const char *path;
        const char *fifo_path;

        if (type == LIFE_CPU)
        {
            path = "./bin/cpu_sensor";
            fifo_path = CPU_FIFO_PATH;
        }
        else
        {
            path = "./bin/proc_sensor";
            fifo_path = PROC_FIFO_PATH;
        }

        pid = fork();

        if (pid == -1)
        {
            perror("fork");
            return NULL;
        }

        if (pid == 0)
        {
            char *args[] = {(char *)path, NULL};

            execve(path, args, NULL);

            perror("execve");
            _exit(EXIT_FAILURE);
        }

        /*
         * This open may block until the replacement sensor
         * opens its FIFO for writing. It runs in this worker
         * thread, not in the main telemetry loop.
         */
        fd = open(fifo_path, O_RDONLY);

        if (fd == -1)
        {
            perror("open FIFO");
            kill(pid, SIGTERM);
            reap_child(pid);
            return NULL;
        }

        if (set_cloexec(fd) == -1)
        {
            perror("fcntl");
            close(fd);
            kill(pid, SIGTERM);
            reap_child(pid);
            return NULL;
        }
    }

    /* Register the replacement sensor. */
    sensor_started(type, pid, fd);

    sensors[type].restart_count++;

    printf("[RECOVERY] %s successfully restarted. Restart count: %u\n", sensors[type].name, sensors[type].restart_count);

    /* Prepare and run its reader. */
    restart->reader_args.fd = fd;
    restart->reader_args.sensor_type =
        (type == LIFE_MEM) ? SENSOR_MEM :
        (type == LIFE_CPU) ? SENSOR_CPU : SENSOR_PROC;
    restart->reader_args.shared = restart->shared;

    pthread_mutex_lock(&restart->shared->mutex);
    sensor_eof[type] = 0;
    pthread_mutex_unlock(&restart->shared->mutex);

    reader_thread(&restart->reader_args);

    return NULL;
}

int main(void)
{
    int fds[2];

    if (pipe(fds) == -1) {
        perror("pipe");
        return 1;
    }

    if (set_cloexec(fds[0]) == -1)
    {
        perror("fcntl FD_CLOEXEC");
        return 1;
    }

    pid_t mem_pid = fork();

    if (mem_pid == -1) {
        perror("fork");
        close(fds[0]);
        close(fds[1]);
        return 1;
    }

    if (mem_pid == 0) {
        close(fds[0]);
        anonymous_pipe(fds[1]);
        _exit(EXIT_FAILURE);
    }

    /* Parent */
    close(fds[1]);

    int cpu_fd;
    pid_t cpu_pid = spawn_sensor(
        "./bin/cpu_sensor", CPU_FIFO_PATH, &cpu_fd);

    if (cpu_pid == -1) {
        /* Startup failure handling will be improved in the next step. */
        return 1;
    }

    int proc_fd;
    pid_t proc_pid = spawn_sensor(
        "./bin/proc_sensor", PROC_FIFO_PATH, &proc_fd);

    if (proc_pid == -1) {
        return 1;
    }

    sensor_started(LIFE_MEM, mem_pid, fds[0]);
    sensor_started(LIFE_CPU, cpu_pid, cpu_fd);
    sensor_started(LIFE_PROC, proc_pid, proc_fd);

    /* Initialize shared data */
    SharedData shared = {0};

    pthread_mutex_init(&shared.mutex, NULL);

    /* Prepare thread arguments */
    ThreadArgs args[LIFE_COUNT] = {
        {sensors[LIFE_MEM].read_fd, SENSOR_MEM, &shared},
        {sensors[LIFE_CPU].read_fd, SENSOR_CPU, &shared},
        {sensors[LIFE_PROC].read_fd, SENSOR_PROC, &shared}
    };

    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));

    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, NULL) == -1)
    {
        perror("sigaction SIGINT");
        return 1;
    }

    if (sigaction(SIGTERM, &sa, NULL) == -1)
    {
        perror("sigaction SIGTERM");
        return 1;
    }

    pthread_t threads[LIFE_COUNT];

    /* Create reader threads */

    for (int i = 0; i < LIFE_COUNT; i++)
    {
        int ret = pthread_create(&threads[i], NULL, reader_thread, &args[i]);

        if (ret != 0)
        {
            fprintf(stderr, "pthread_create: %s\n", strerror(ret));
            return 1;
        }
    }

    /* Main thread prints the latest sensor data */

    while (!stop_requested)
    {
        MemData mem;
        CpuData cpu;
        ProcData proc;

        int ready = 0;
        check_sensor_termination(&shared, threads);

        pthread_mutex_lock(&shared.mutex);

        if (shared.mem_valid && shared.cpu_valid && shared.proc_valid)
        {
            mem = shared.mem;
            cpu = shared.cpu;
            proc = shared.proc;

            ready = 1;
        }

        pthread_mutex_unlock(&shared.mutex);

        if (ready)
            print_system_info(&mem, &cpu, &proc);

        sleep(1);
    }

    cleanup(threads, &shared);

    return 0;
}
