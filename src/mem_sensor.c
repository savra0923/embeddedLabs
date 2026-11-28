#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <signal.h>
#include <fcntl.h>
#include <mqueue.h>

#include <sysmon_ipc.h>
#include "mem_sensor.h"

static volatile sig_atomic_t stop_requested = 0;

static void handle_sigterm(int signum)
{
    (void)signum;
    stop_requested = 1;
}

int read_mem_info(MemData *info)
{
    FILE *fp = fopen(PROC_MEMINFO, "r");

    if (fp == NULL)
    {
        perror("fopen /proc/meminfo");
        return -1;
    }

    char line[256];
    memset(info, 0, sizeof(MemData));

    while (fgets(line, sizeof(line), fp) != NULL)
    {
        if (sscanf(line, "MemTotal: %ld", &info->mem_total) == 1)
            continue;

        if (sscanf(line, "MemFree: %ld", &info->mem_free) == 1)
            continue;

        if (sscanf(line, "MemAvailable: %ld", &info->mem_avail) == 1)
            continue;

        if (sscanf(line, "SwapTotal: %ld", &info->swap_total) == 1)
            continue;

        if (sscanf(line, "SwapFree: %ld", &info->swap_free) == 1)
            continue;
    }

    fclose(fp);
    return 0;
}

int main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sigterm;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGTERM, &sa, NULL) == -1)
    {
        perror("sigaction");
        return 1;
    }

    mqd_t mq = mq_open(MEM_QUEUE_NAME, O_WRONLY);

    if (mq == (mqd_t)-1)
    {
        perror("mq_open");
        return 1;
    }

    MemData info;

    while (!stop_requested)
    {
        if (read_mem_info(&info) == 0)
        {
            if (mq_send(mq, (const char *)&info, sizeof(info), 1) == -1)
            {
                if (errno == EINTR && stop_requested)
                    break;

                perror("mq_send");
            }
        }

        sleep(MEM_INTERVAL);
    }

    if (mq_close(mq) == -1)
        perror("mq_close");

    return 0;
}
