#ifndef MEM_SENSOR_H
#define MEM_SENSOR_H

#define MEM_SENSOR_NAME "mem_sensor"
#define PROC_MEMINFO "/proc/meminfo"
#define MEM_INTERVAL 1

int read_mem_info(MemData *info);

#endif