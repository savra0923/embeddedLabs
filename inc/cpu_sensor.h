#ifndef CPU_SENSOR_H
#define CPU_SENSOR_H

#define CPU_SENSOR_NAME "cpu_sensor"
#define PROC_CPUINFO "/proc/loadavg"
#define CPU_INTERVAL 1

int read_mem_info(CpuData *info);

#endif