#include <linux/module.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/random.h>
#include <linux/spinlock.h>
#include "sensor_ioctl.h"

#define RING_BUF_SIZE 8

// cau truc du lieu cho moi sensor
struct sensor_state {
    int id;
    struct sensor_stats stats;
    
    struct sensor_sample ring_buf[RING_BUF_SIZE];
    int head; // vi tri doc
    int tail; // vi tri ghi
    int count; // so luong phan tu hien co trong buffer
    spinlock_t lock; // bao ve truy cap buffer va stats
    struct hrtimer timer;
};

struct file_context {
    int sensor_id; 
};

static struct sensor_state sensors[SENSOR_COUNT];

static int32_t random_data(int id) {  
    uint32_t rand_val = get_random_u32();
    switch (id) {
        case SENSOR_TYPE_TEMPERATURE: return 2000 + (rand_val % 6001); // 20.00 -80.00
        case SENSOR_TYPE_HUMIDITY:    return 1000 + (rand_val % 8501); // 10.00 - 95.00
        case SENSOR_TYPE_PRESSURE:    return 90000 + (rand_val % 20001); // 900.00 - 1100.00
        default: return 0;
    }
}

// Ham sinh du lieu ngau nhien cho moi sensor
static enum hrtimer_restart sensor_timer_callback(struct hrtimer *timer) {
    struct sensor_state *sensor = container_of(timer, struct sensor_state, timer);
    struct sensor_sample sample;
    unsigned long flags;
    ktime_t now = ktime_get();

    sample.sensor_id = sensor->id;
    sample.value = random_data(sensor->id);
    sample.timestamp_us = ktime_to_us(now);

    spin_lock_irqsave(&sensor->lock, flags);
    sensor->stats.last_value = sample.value;
    if (sensor->count == RING_BUF_SIZE) {
        sensor->tail = (sensor->tail + 1) % RING_BUF_SIZE;
        sensor->stats.error_count++;
    } else {
        sensor->count++;
    }
    sensor->ring_buf[sensor->head] = sample;
    sensor->head = (sensor->head + 1) % RING_BUF_SIZE;
    spin_unlock_irqrestore(&sensor->lock, flags);

    hrtimer_forward_now(timer, ns_to_ktime(1000000000ULL / sensor->stats.sampling_rate));
    return HRTIMER_RESTART;
}

// Ham lay mot mau tu buffer cua sensor
static int consume_sample(struct sensor_state *sensor, struct sensor_sample *out_sample) {
    unsigned long flags;
    int ret = 0;

    spin_lock_irqsave(&sensor->lock, flags);
    if (sensor->count > 0) {
        *out_sample = sensor->ring_buf[sensor->tail];
        sensor->tail = (sensor->tail + 1) % RING_BUF_SIZE;
        sensor->count--;
        sensor->stats.read_count++;
        ret = 1;
    }
    spin_unlock_irqrestore(&sensor->lock, flags);
    
    return ret;
}

// file_operations
static int sensor_open(struct inode *inode, struct file *file) {
    struct file_context *ctx = kmalloc(sizeof(*ctx), GFP_KERNEL);  // cap phat bo nho cho context cua file
    if (!ctx) return -ENOMEM;
    
    ctx->sensor_id = SENSOR_TYPE_TEMPERATURE; // mac dinh = 0
    file->private_data = ctx;
    return 0;
}

static int sensor_release(struct inode *inode, struct file *file) {
    struct file_context *ctx = file->private_data;
    kfree(ctx); // giai phong bo nho context cua file
    return 0;
}

static ssize_t sensor_read(struct file *file, char __user *buf, size_t count, loff_t *ppos) {
    struct file_context *ctx = file->private_data;
    struct sensor_state *sensor = &sensors[ctx->sensor_id];
    struct sensor_sample sample;
    
    if (count < sizeof(struct sensor_sample)){
        return -EINVAL;
    }
    // lay du lieu tu buffer cua sensor
    if (consume_sample(sensor, &sample) == 0) {
        return -EAGAIN; // khong co mau de doc
    }
    if (copy_to_user(buf, &sample, sizeof(struct sensor_sample))) {
        return -EFAULT;
    }
    return sizeof(sample);
}

static long sensor_ioctl(struct file *file, unsigned int cmd, unsigned long arg) {
    struct file_context *ctx = file->private_data;
    struct sensor_state *sensor;
    struct sensor_sample sample;
    struct sensor_stats stats;
    int new_rate;
    unsigned long flags;

    switch (cmd) {
        case SENSOR_SELECT:

            if (get_user(ctx->sensor_id, (int __user *)arg)) return -EFAULT; 
            if (ctx->sensor_id < 0 || ctx->sensor_id >= SENSOR_COUNT) return -EINVAL;
            break;

        case SENSOR_READ_SAMPLE:
            sensor = &sensors[ctx->sensor_id];
            if (consume_sample(sensor, &sample) == 0) 
            return -EAGAIN;
            if (copy_to_user((struct sensor_sample __user *)arg, &sample, sizeof(sample))) return -EFAULT;
            break;

        case SENSOR_SET_RATE:
            if (get_user(new_rate, (int __user *)arg)) return -EFAULT;
            if (new_rate <= 0) return -EINVAL;
            sensor = &sensors[ctx->sensor_id];
            
            spin_lock_irqsave(&sensor->lock, flags);
            sensor->stats.sampling_rate = new_rate;
            spin_unlock_irqrestore(&sensor->lock, flags);
            break;

        case SENSOR_GET_STATS:
            if (copy_from_user(&stats, (struct sensor_stats __user *)arg, sizeof(stats))) return -EFAULT;
            if (stats.sensor_id < 0 || stats.sensor_id >= SENSOR_COUNT) return -EINVAL;
            
            sensor = &sensors[stats.sensor_id];
            spin_lock_irqsave(&sensor->lock, flags);
            stats = sensor->stats; // Copy an toàn toàn bộ stats hiện tại
            spin_unlock_irqrestore(&sensor->lock, flags);
            
            if (copy_to_user((struct sensor_stats __user *)arg, &stats, sizeof(stats))) return -EFAULT;
            break;

        case SENSOR_RESET:
            sensor = &sensors[ctx->sensor_id];
            spin_lock_irqsave(&sensor->lock, flags);
            sensor->stats.read_count = 0;
            sensor->stats.error_count = 0;
            spin_unlock_irqrestore(&sensor->lock, flags);
            break;

        default:
            return -ENOTTY;
    }
    return 0;
}

static const struct file_operations sensor_fops = {
    .owner = THIS_MODULE,
    .open = sensor_open,
    .release = sensor_release,
    .read = sensor_read,
    .unlocked_ioctl = sensor_ioctl,
};

static struct miscdevice sensor_misc_dev = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = "sensor0",
    .fops = &sensor_fops,
    .mode = 0644,
};


static int __init sensor_driver_init(void) {
    int i, ret;
    for (i = 0; i < SENSOR_COUNT; i++) {
        sensors[i].id = i;
        sensors[i].head = 0;
        sensors[i].tail = 0;
        sensors[i].count = 0;
        
        sensors[i].stats.sensor_id = i;
        sensors[i].stats.read_count = 0;
        sensors[i].stats.error_count = 0;
        sensors[i].stats.sampling_rate = 1; 
        sensors[i].stats.last_value = 0;
        
        spin_lock_init(&sensors[i].lock);
        
        hrtimer_init(&sensors[i].timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
        sensors[i].timer.function = sensor_timer_callback;
        hrtimer_start(&sensors[i].timer, ns_to_ktime(1000000000ULL), HRTIMER_MODE_REL);
    }
    ret = misc_register(&sensor_misc_dev);
    if (ret) pr_err("Loi dang ki device\n");
    return ret;
}

static void __exit sensor_driver_exit(void) {
    int i;
    misc_deregister(&sensor_misc_dev);
    for (i = 0; i < SENSOR_COUNT; i++) {
        hrtimer_cancel(&sensors[i].timer);
    }
}

module_init(sensor_driver_init);
module_exit(sensor_driver_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Tu");
MODULE_DESCRIPTION("Multi-sensor character device driver");