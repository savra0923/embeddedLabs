#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <signal.h>
#include <fcntl.h>
#include <mqueue.h>

#include <sysmon_ipc.h>
#include "cpu_sensor.h"

static volatile sig_atomic_t stop_requested = 0;

static void handle_sigterm(int signum)
{
    (void)signum;
    stop_requested = 1;
}

int read_mem_info(CpuData *info)
{
    FILE *fp = fopen(PROC_CPUINFO, "r");

    if (fp == NULL)
    {
        perror("fopen /proc/loadavg");
        return -1;
    }

    char line[256];
    memset(info, 0, sizeof(CpuData));

    while (fgets(line, sizeof(line), fp) != NULL)
    {
        if (sscanf(line, "%le %le %le", &info->load1, &info->load5, &info->load15) == 1)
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

    mqd_t mq = mq_open(CPU_SENSOR_NAME, O_WRONLY);

    if (mq == (mqd_t)-1)
    {
        perror("mq_open");
        return 1;
    }

    CpuData info;
    int priority = 1;

    while (!stop_requested)
    {
        if (info.load1 > 1.5)
            priority = 10;
        else
            priority = 1;

        if (read_mem_info(&info) == 0)
        {
            if (mq_send(mq, (const char *)&info, sizeof(info), priority) == -1)
            {
                if (errno == EINTR && stop_requested)
                    break;

                perror("mq_send");
            }
        }

        sleep(CPU_INTERVAL);
    }

    if (mq_close(mq) == -1)
        perror("mq_close");

    return 0;
}