#ifndef SYSMOND_H
#define SYSMOND_H

#include <stdbool.h>

#define SYSMOND_NAME "sysmond"

typedef enum {
    LIFE_MEM = 0,
    LIFE_CPU,
    LIFE_PROC,
    LIFE_COUNT
} SensorLifecycleType;

typedef struct {
    const char *name;
    pid_t pid;
    unsigned int restart_count;
    bool active;
} SensorLifecycle;

void signal_handler(int signum);

#endif