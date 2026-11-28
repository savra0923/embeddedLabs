#include <dirent.h>
#include <stdio.h>
#include <ctype.h>
#include <unistd.h>
#include <stddef.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <mqueue.h>
#include <sysmon_ipc.h>
#include "proc_sensor.h"


static volatile sig_atomic_t stop_requested = 0;

static void handle_sigterm(int signum)
{
    (void)signum;
    stop_requested = 1;
}

int read_pid_count(void) 
{
    DIR *proc = opendir(PROC_INFO);
    if (proc == NULL) 
    {
        perror("opendir /proc");
        return -1;
    }

    size_t pid_count = 0;
    struct dirent *entry;

    while ((entry = readdir(proc)) != NULL) 
    {
        // Check if the directory name contains only digits
        int is_pid = 1;

        for (int i = 0; entry->d_name[i] != '\0'; i++) 
        {
            if (!isdigit((unsigned char)entry->d_name[i])) 
            {
                is_pid = 0;
                break;
            }
        }

        if (is_pid && entry->d_name[0] != '\0')
            pid_count++;
    }

    closedir(proc);
    return pid_count;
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

    mqd_t mq = mq_open(PROC_QUEUE_NAME, O_WRONLY);

    if (mq == (mqd_t)-1)
    {
        perror("mq_open");
        return 1;
    }

    ProcData info;

    while (!stop_requested)
    {
        info.total_procs = read_pid_count();

        
        if (mq_send(mq, (const char *)&info, sizeof(info), 1) == -1)
        {
            if (errno == EINTR && stop_requested)
                break;

            perror("mq_send");
        }

        sleep(PROC_INTERVAL);
    }

    if (mq_close(mq) == -1)
        perror("mq_close");
    

    
    return 0;
}
