#ifndef MEM_SENSOR_H
#define MEM_SENSOR_H

#define MEM_SENSOR_NAME "/sysmon_mem_mq"
#define PROC_MEMINFO "/proc/meminfo"
#define MEM_INTERVAL 1

int read_mem_info(MemData *info);

#endif