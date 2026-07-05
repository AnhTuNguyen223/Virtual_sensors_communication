#ifndef SENSOR_IOCTL_H
#define SENSOR_IOCTL_H

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <sys/ioctl.h>
#include <stdint.h>
#endif

#define SENSOR_MAGIC 'S'

#define SENSOR_SELECT        _IOW(SENSOR_MAGIC, 1, int)
#define SENSOR_READ_SAMPLE   _IOR(SENSOR_MAGIC, 2, struct sensor_sample)
#define SENSOR_SET_RATE      _IOW(SENSOR_MAGIC, 3, int)
#define SENSOR_GET_STATS     _IOWR(SENSOR_MAGIC, 4, struct sensor_stats)
#define SENSOR_RESET         _IO(SENSOR_MAGIC, 5)

#define SENSOR_TYPE_TEMPERATURE 0
#define SENSOR_TYPE_HUMIDITY    1
#define SENSOR_TYPE_PRESSURE    2
#define SENSOR_COUNT            3

struct sensor_sample {
    int sensor_id;
    int32_t value;  
    int64_t timestamp_us; // dau thoi gian tu luc kernel duoc khoi dong den khi mau duoc lay ra
};

struct sensor_stats {
    int sensor_id;
    uint32_t read_count; // so lan doc du lieu thanh cong
    uint32_t error_count  ; // so lan loi khi doc du lieu khi day ring buffer roi ma timer van sinh du lieu moi 
    uint32_t sampling_rate;
    int32_t last_value;  // gia tri cuoi cung duoc sinh ra boi timer
};

#endif // SENSOR_IOCTL_H