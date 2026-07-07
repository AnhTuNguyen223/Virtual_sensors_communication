#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include "sensor_ioctl.h" 
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <time.h>
#include <sys/select.h>
#include <sys/types.h>
#include <ctype.h>
#define RING_BUF_SIZE 32

#define MAX_LOG_SIZE (1024 * 1024) // 1MB
#define VLOG(...) do { if (config.verbose) { printf(__VA_ARGS__); fflush(stdout); } } while(0)
volatile sig_atomic_t keep_running = 1;  // bien co de dung cho signal handler de shut down daemon
volatile sig_atomic_t pending_sigusr1  = 0;
volatile sig_atomic_t pending_sigusr2 =0;

// prototype
void parse_arguments(int argc, char *argv[], uint32_t *base_interval, uint32_t spec_intervals[3]) ;
void setup_signals(void);
void setup_config(int argc, char *argv[]);
int init_threads(void);
void process_loop(void);
void graceful_shutdown(void);
int setup_device_and_kernel(void);

// cau truc du lieu 5 luong
struct shared_data {
    int fd;
    time_t start_time;

    // nhom ring buffer giao tiep Reader -> Writer
    struct sensor_sample ring_buf[RING_BUF_SIZE];
    int head; // vi tri ghi
    int tail; // vi tri doc
    int count; // so luong phan tu hien co
    pthread_mutex_t buf_mutex; // bao ve ring buffer
    pthread_cond_t buf_cond; // bao hieu buffer khong rong de reader danh thuc writer
    
    // nhom bien trang thai giao tiep IPC -> Reader/writer
    uint32_t interval[SENSOR_COUNT]; // khoang thoi gian giua cac lan doc du lieu (ms)
    uint32_t record_count[SENSOR_COUNT]; // so luong du lieu da ghi vao file
    int is_paused[SENSOR_COUNT]; // co dung hay khong
    pthread_mutex_t state_mutex; // bao ve cac bien trang thai
    pthread_cond_t pause_cond[SENSOR_COUNT]; // bao hieu co thay doi trang thai
};

typedef struct{
    char device_path[256];
    char log_file[256];
    char socket_path[256];
    int verbose;
} App_config;

App_config config;

struct shared_data shared; // bien toan cuc de cac thread truy cap
pthread_t ipc_thread;
pthread_t writer_tid;
pthread_t reader_tids[SENSOR_COUNT];

void init_shared_data( uint32_t default_interval_ms) {
    // khoi tao ring buffer
    shared.head = 0;
    shared.tail = 0;
    shared.count = 0;
    shared.start_time = time(NULL);
    pthread_mutex_init(&shared.buf_mutex, NULL);
    pthread_cond_init(&shared.buf_cond, NULL);

    // khoi tao cac bien trang thai mutex/condvar
    pthread_mutex_init(&shared.state_mutex, NULL);
    for (int i=0; i < SENSOR_COUNT; i++) {
        shared.interval[i] = default_interval_ms;
        shared.record_count[i] = 0;
        shared.is_paused[i] = 0;
        pthread_cond_init(&shared.pause_cond[i], NULL);

    }
}
void cleanup_shared_data(){
    pthread_mutex_destroy(&shared.buf_mutex);
    pthread_cond_destroy(&shared.buf_cond);

    pthread_mutex_destroy(&shared.state_mutex);
    for (int i=0 ; i< SENSOR_COUNT; i++){
        pthread_cond_destroy(&shared.pause_cond[i]);
    }
}


 // luong lang nghe IPC
void *ipc_listener_thread(void *arg){
    (void)arg;
    int server_fd, client_fd;
    struct sockaddr_un server_addr, client_addr;
    socklen_t client_addr_len = sizeof(client_addr);
    char buffer[256];

    server_fd = socket(AF_UNIX, SOCK_STREAM, 0);  // tao socket = cap 1 file descriptor
    // AF_UNIX: noi bo may tinh, AF_INET: qua mang. SOCK_STREAM: ket noi, SOCK_DGRAM: khong ket noi
    if (server_fd < 0) {
        perror("[IPC] Loi tao socket");
        return NULL;
    }

    unlink(config.socket_path); // xoa file socket cu neu co

    // cau hinh dia chi socket
    memset(&server_addr, 0, sizeof(server_addr)); // khoi tao cau truc dia chi
    server_addr.sun_family = AF_UNIX; // loai socket la UNIX domain
    strncpy(server_addr.sun_path, config.socket_path, sizeof(server_addr.sun_path) - 1);
    
    // lien ket socket voi dia chi
    if (bind(server_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        perror("[IPC] Loi bind socket");
        close(server_fd);
        return NULL;
    }

    // mo cong lang nghe ket noi
    if (listen(server_fd, 5) < 0) {
        perror("[IPC] Loi listen socket");
        close(server_fd);
        return NULL;
    } 

    VLOG("[IPC] Daemon dang lang nghe ket noi IPC tren %s\n", config.socket_path);

    while (keep_running){
        fd_set read_check;
        FD_SET(server_fd, &read_check);
        FD_SET(server_fd, &read_check);

        struct timeval tv;
        tv.tv_sec  = 0;
        tv.tv_usec = 100000; // 100ms
        int activity = select(server_fd +1, &read_check, NULL, NULL, &tv);
        
        if(activity < 0){
            if (!keep_running ) break;
            continue;
        }else if(activity == 0){
            continue;
        }
        client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_addr_len);
        
        if (client_fd < 0) {
            if (!keep_running) break; // thoat neu daemon bi yeu cau dung
            perror("[IPC] Loi accept ket noi");
            continue;
        }
    
        memset(buffer, 0, sizeof(buffer));
        ssize_t bytes_read = read(client_fd, buffer, sizeof(buffer) - 1);
        if (bytes_read > 0) {
            buffer[bytes_read] = '\0'; // ket thuc chuoi
            VLOG("[IPC] Nhan du lieu: %s \n", buffer);

            // phan tich lenh o day
            // buffer là mảng chứa lệnh nhận từ Client (ví dụ: "stats all" hoặc "pause 1")
            char response[2048] = {0};
            int id, val;
            buffer[strcspn(buffer, "\r\n")] = 0;
            VLOG("[IPC] Da nhan lenh: '%s'\n", buffer);
            // lenh stats <id> tra ve JSON
            if (sscanf(buffer, "stats %d", &id) == 1) {
                if(id >= 0 && id < SENSOR_COUNT ){
                    struct sensor_stats stats;
                    stats.sensor_id = id;
                    //dung ioctl xuong kernel 
                    if (ioctl(shared.fd, SENSOR_GET_STATS,&stats) == 0)
                    {
                        snprintf(response, sizeof(response),
                        "{\n"
                        "  \"sensor_id\": %d,\n"
                        "  \"read_count\": %u,\n"
                        "  \"error_count\": %u,\n"
                        "  \"sampling_rate\": %u,\n"
                        "  \"last_value\": %d\n"
                        "}\n",
                        stats.sensor_id, stats.read_count, stats.error_count,
                        stats.sampling_rate, stats.last_value);

                    }
                    else{
                        snprintf(response, sizeof(response), "ERR: KHONG THE GOI IOCTL \n");

                    }
                }else
                {
                    snprintf(response, sizeof(response),"ERR: invalid sensor");
                }
            }
            else if (sscanf(buffer, "set-rate all %d", &val)== 1 )
            {
                if (val>=1 && val <= 100){
                    int success =1;
                    for (int i =0; i< SENSOR_COUNT; i++){
                        ioctl(shared.fd, SENSOR_SELECT, &i);
                        if( ioctl(shared.fd, SENSOR_SET_RATE, &val) <0){
                            success = 0;
                        }else{
                            pthread_mutex_lock(&shared.state_mutex);
                            shared.interval[i] = val; // chuyen hz - ms
                            pthread_mutex_unlock(&shared.state_mutex);

                        }

                    }
                    if (success) snprintf(response, sizeof(response), "OK\n");
                    else snprintf(response, sizeof(response), "ERR: ioctl failed\n");

                }else{
                    snprintf(response, sizeof(response), "ERR: rate out of range(1-100)\n");
                }
            }
            else if(sscanf(buffer, "set-rate %d %d", &id, &val) == 2)
            {
                if (id >=0 && id <= SENSOR_COUNT && val>=1 && val <= 100){
                    ioctl(shared.fd, SENSOR_SELECT, &id);
                    if (ioctl(shared.fd, SENSOR_SET_RATE, &val)== 0){
                        pthread_mutex_lock(&shared.state_mutex);
                        shared.interval[id] = val;
                        pthread_mutex_unlock(&shared.state_mutex);
                        snprintf(response, sizeof(response), "OK\n");
                    }else{
                        snprintf(response, sizeof(response),"ERR: ioctl failed\n");
                    }
                }else{
                    snprintf(response, sizeof(response),"ERR: invalid ID or RATE\n");
                }
            }

            else if(strncmp(buffer, "status", 6) == 0){
                pthread_mutex_lock(&shared.state_mutex);
                snprintf(response, sizeof(response), 
                "{\n"
                "  \"uptime_seconds\": %ld,\n"
                "  \"record_counts\": [%d, %d, %d]\n"
                "}\n", 
                time(NULL) - shared.start_time, 
                shared.record_count[0], shared.record_count[1], shared.record_count[2]);
                pthread_mutex_unlock(&shared.state_mutex);
            }

            else if (sscanf(buffer, "pause %d", &id) == 1)
            {
                if (id >= 0 && id < SENSOR_COUNT){
                    pthread_mutex_lock(&shared.state_mutex);
                    shared.is_paused[id] = 1 ;
                    pthread_mutex_unlock(&shared.state_mutex);
                    snprintf(response, sizeof(response), "OK\n");
                }else{
                    snprintf(response, sizeof(response), "ERR: Invalid sensor ID\n");                   
                }
            }

            else if(sscanf(buffer, "resume %d", &id)  == 1)
            {
                if (id >= 0 && id <SENSOR_COUNT){
                    pthread_mutex_lock(&shared.state_mutex);
                    shared.is_paused[id] = 0;
                    pthread_cond_signal(&shared.pause_cond[id]);// ham danh thuc cond
                    pthread_mutex_unlock(&shared.state_mutex);
                    snprintf(response, sizeof(response), "OK\n");
                }else{
                snprintf(response, sizeof(response), "ID invalid\n");
                }
            }

            else {
                snprintf(response, sizeof(response), "ERR: unknown command\n");
            }

            write(client_fd, response, strlen(response));     
        }
        
        close(client_fd);  // dong ket noi voi client
    }   
    // dong socket va xoa file socket
    close(server_fd);
    unlink(config.socket_path);
    VLOG("[IPC] da tat luong lang nghe.\n");
    return NULL;
}
// ham xu ly tin hieu ngat 
void signal_handler(int sigtype) {
    if (sigtype == SIGINT || sigtype == SIGTERM ){
        keep_running = 0;
    } else if (sigtype == SIGUSR1 ){
        pending_sigusr1 = 1;
    } else if( sigtype == SIGUSR2){
        pending_sigusr2 = 1;
    }
}

void *reader_thread(void *arg){
    int sensor_id = *(int *)arg;
    free(arg); // giai phong bo nho cap phat cho sensor_id

    int fd = open(config.device_path, O_RDWR);
    if (fd < 0) {
        perror("[READER] Loi mo thiet bi sensor");
        return NULL;
    }
    ioctl(fd, SENSOR_SELECT, &sensor_id); // neu khong co thi se chi dung sensor 0
    VLOG("[READER %d] Da mo thiet bi sensor\n", sensor_id);
    while (keep_running){
        pthread_mutex_lock(&shared.state_mutex); 
        while (shared.is_paused[sensor_id] && keep_running) {
            pthread_cond_wait(&shared.pause_cond[sensor_id], &shared.state_mutex);
        }
        uint32_t interval_ms =shared.interval[sensor_id];
        pthread_mutex_unlock(&shared.state_mutex);

        if( !keep_running) 
            break; // thoat neu daemon bi yeu cau dung
        
        struct sensor_sample sample;
        ssize_t bytes_read = read(fd, &sample, sizeof(sample));


        VLOG("[Reader %d] da doc %zd bytes. \n", sensor_id, bytes_read);
        if (bytes_read > 0){
            pthread_mutex_lock(&shared.buf_mutex); // bao ve ring buffer
            sample.sensor_id = sensor_id; // ghi de du lieu rac tu kernel bang ID 

            VLOG("[Reader %d] co bytes_read = %d, sample.sensor_id = %d, sensor_id = %d\n", 
            sensor_id, (int)bytes_read, sample.sensor_id, sensor_id);
            if(shared.count == RING_BUF_SIZE) { // bang thi xoa mau cu nhat di
                shared.tail = (shared.tail +1) % RING_BUF_SIZE; // xoa mau cu nhat
                shared.count--;
            }
            shared.ring_buf[shared.head] = sample;
            shared.head = (shared.head +1) %RING_BUF_SIZE; // chua 1 cach reader vs writer 1 dvi
            shared.count++;
            VLOG("[Reader %d] da day vao ring buffer %d\n", sensor_id, shared.count);
            pthread_cond_signal(&shared.buf_cond); // bao hieu co mau moi
            pthread_mutex_unlock(&shared.buf_mutex);
        }
        usleep(1000000/ interval_ms); // doc theo khoang thoi gian cau hinh
    }
    close(fd);
    VLOG("[READER %d] Da dong thiet bi sensor\n", sensor_id);
    return NULL;
}
void  *writer_thread(void *arg){
    (void)arg;
    const char *log_filename = config.log_file;
    FILE *log_file = fopen(config.log_file, "a");
    const char *sensor_types[] = {"TEMP", "HUMID", "PRESS"};

    const char *sensor_units[] = {"°C", "%RH", "hPa"};
    VLOG("[writer] Da mo file log: %s\n", log_filename);

    while(keep_running){
        struct sensor_sample sample;

        pthread_mutex_lock(&shared.buf_mutex);

        while(shared.count == 0 && keep_running){
            pthread_cond_wait(&shared.buf_cond, &shared.buf_mutex);
        }
        if (!keep_running && shared.count == 0) {
            pthread_mutex_unlock(&shared.buf_mutex);
            break; // thoat neu daemon bi yeu cau dung va buffer rong
        }
        sample= shared.ring_buf[shared.tail];
        shared.tail = (shared.tail + 1) % RING_BUF_SIZE;
        shared.count--;

        pthread_mutex_unlock(&shared.buf_mutex);

        if (log_file) {
            int real_value = sample.value ;

            int id = sample.sensor_id;
            if (id >=0 && id <= 2) {
                struct timeval tv;
                gettimeofday(&tv, NULL);

                struct tm*tm_info = localtime(&tv.tv_sec);
                char time_str[26];
                strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);
                fprintf(log_file, "[%s.%03ld] SENSOR=%d TYPE=%s VALUE=%d UNIT=%s\n",
                time_str, (long)(tv.tv_usec / 1000), id, sensor_types[id], real_value, sensor_units[id]);
                fflush(log_file); // ghi vao file ngay lap tuc
            }
            if (ftell(log_file) > MAX_LOG_SIZE){
                fclose(log_file);
                rename(log_filename, "sensor_data.log.old");
                log_file = fopen(log_filename, "a");
            }
        }
        // cap nhat bien dem cho ipc
        pthread_mutex_lock(&shared.state_mutex);
        shared.record_count[sample.sensor_id]++;
        pthread_mutex_unlock(&shared.state_mutex);
    }
    if (log_file) fclose(log_file);
    VLOG("[writer] da dong file log\n");
    return NULL;
}
int main(int argc, char *argv[]) {

    setup_signals();  // khoi tao tin hieu ngat

    setup_config(argc, argv); // config runtime

    if (setup_device_and_kernel() < 0){
        return 1;
    }

    init_threads();

    process_loop();
    graceful_shutdown();

    return 0;
}


// cau hinh runtime
void parse_arguments(int argc, char *argv[], uint32_t *base_interval, uint32_t spec_intervals[3]) {
    // duyet qua tham so dong lenh
    for (int i =1 ; i< argc; i++){
        char *arg = argv[i];
        char *val = NULL;
        if ( (i + 1) < argc ){
            val = argv[i+1];
        }
        
        if (strcmp(arg, "-v") == 0){
            config.verbose = 1;
            continue; // quay ve dau vong lap
        }
        if (val == NULL)
        {
            fprintf(stderr, "warning: tham so '%s' thieu gia tri \n", arg);
            continue;
        }
        if      (strcmp(arg, "-d") == 0)  strncpy(config.device_path, val, sizeof(config.device_path));
        else if (strcmp(arg, "-l") == 0)  strncpy(config.log_file, val, sizeof(config.log_file));
        else if (strcmp(arg, "-s") == 0)  strncpy(config.socket_path, val, sizeof(config.socket_path));
        else if (strcmp(arg, "-i") == 0)  *base_interval = atoi(val);
        else if (strcmp(arg, "-i0") == 0) spec_intervals[0] = atoi(val);
        else if (strcmp(arg, "-i1") == 0) spec_intervals[1] = atoi(val);
        else if (strcmp(arg, "-i2") == 0) spec_intervals[2] = atoi(val);
        else {
            fprintf(stderr, "Canh bao: Bo qua tham so khong hop le '%s'\n", arg);
            continue; 
        }
        i++;


    }

    
}
void setup_signals(void){
    // khoi tao signal
    struct sigaction sa;
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
}

// hoc doc file chua config o dau file de su dung cho dong bo server va client, tranh viec thay doi trong runtime
void load_config_file(const char *filename) {
    FILE *file = fopen(filename, "r");
    if (!file) {
        // Không bắt buộc phải có file conf, nếu không có thì báo log rồi dùng mặc định
        printf("[CONFIG] Khong tim thay %s, dung cau hinh mac dinh.\n", filename);
        return;
    }

    char line[256];
    while (fgets(line, sizeof(line), file)) {
        // Bỏ qua dòng trống và dòng comment (bắt đầu bằng dấu #)
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;

        char key[64] = {0};
        char value[128] = {0};

        // Phân tách chuỗi theo định dạng KEY=VALUE
        if (sscanf(line, "%63[^=]=%127[^\r\n]", key, value) == 2) {
            if (strcmp(key, "DEVICE_PATH") == 0) {
                strncpy(config.device_path, value, sizeof(config.device_path) - 1);
            } 
            else if (strcmp(key, "LOG_FILE") == 0) {
                strncpy(config.log_file, value, sizeof(config.log_file) - 1);
            } 
            else if (strcmp(key, "SOCKET_PATH") == 0) {
                strncpy(config.socket_path, value, sizeof(config.socket_path) - 1);
            } 
            
        }
    }
    
    printf("[CONFIG] Da tai cau hinh tu file: %s\n", filename);
    fclose(file);
}
void setup_config(int argc, char *argv[]){
    // cau hinh runtime
    uint32_t base_interval = 1;
    uint32_t spec_intervals[3] = {0, 0, 0};
    // 1. Gán giá trị mặc định (Hardcode)
    strncpy(config.device_path, "/dev/sensor0", sizeof(config.device_path));
    strncpy(config.log_file, "/var/log/sensor_collector.log", sizeof(config.log_file));
    strncpy(config.socket_path, "/run/sensor_collector.sock", sizeof(config.socket_path));
    config.verbose = 0;

    // 2. Đọc cấu hình từ File (Nó sẽ ghi đè lên các giá trị mặc định ở trên nếu có)
    // Giả sử file conf để ở thư mục hiện tại để test
    load_config_file("./system_config.conf");
    parse_arguments(argc, argv, &base_interval, spec_intervals);
    init_shared_data(base_interval);

    // ghi de interval rieng cho tung sensor( -io, -i1, -i2)
    for (int i = 0; i< SENSOR_COUNT; i++){
        if (spec_intervals[i] >0 ){
            shared.interval[i] = spec_intervals[i];
        }
    }
    // In ra cấu hình cuối cùng để kiểm chứng
    printf("==========================================\n");
    printf("[MAIN] CAU HINH CHAY THUC TE:\n");
    printf("       - Device: %s\n", config.device_path);
    printf("       - Log:    %s\n", config.log_file);
    printf("       - Socket: %s\n", config.socket_path);
    printf("       - Rate:   %d Hz\n", base_interval);
    printf("==========================================\n");
        

}
int setup_device_and_kernel(void) {
    shared.fd = open(config.device_path, O_RDWR);
    if (shared.fd < 0) {
        perror("[MAIN] Loi mo thiet bi");
        return -1;
    }

    for (int i = 0; i < SENSOR_COUNT; i++) {
        int hz = shared.interval[i];
        if (hz < 1) hz = 1;
        if (ioctl(shared.fd, SENSOR_SELECT, &i) < 0) {
            fprintf(stderr, "[LOI] Khong the SELECT sensor %d. (Kernel co the dang ban)\n", i);
        }
        if (ioctl(shared.fd, SENSOR_SET_RATE, &hz) < 0) {
            fprintf(stderr, "[LOI] Khong the SET_RATE cho sensor %d. (Gia tri cu van bi giu lai)\n", i);
        }
    }
    return 0;
}
int init_threads(void){
    // khoi tao 1 luong ipc
    if (pthread_create(&ipc_thread, NULL, ipc_listener_thread, NULL) != 0){
        perror("Loi tao luong lang nghe IPC");
        return EXIT_FAILURE;
    }

    // khoi tao 1 luong writer
    pthread_create(&writer_tid, NULL, writer_thread, NULL);
    // khoi tao 3 luong reader cho 3 sensor
    for (int i=0; i< SENSOR_COUNT; i++){
        int *sensor_id = malloc(sizeof(int));
        *sensor_id = i;
        pthread_create(&reader_tids[i], NULL, reader_thread, sensor_id);
    }
    VLOG("Deamon dang chay. Nhan Ctrl+C de thoat.\n");
    return 0;
}
void process_loop(void){
     while (keep_running) {
        if (pending_sigusr1){
            pending_sigusr1 = 0;
            pthread_mutex_lock(&shared.state_mutex);
            for (int i =0; i < SENSOR_COUNT; i++){
                shared.interval[i] *= 2;
                int hz = shared.interval[i];
                if (hz < 1) hz = 1;

                ioctl(shared.fd, SENSOR_SELECT, &i);
                ioctl(shared.fd, SENSOR_SET_RATE, &hz);

            }
            pthread_mutex_unlock(&shared.state_mutex);
            VLOG("[MAIN] SIGUSR1: da tang chu ki doc gap doi \n");
        }
        // xu ly giam 1 nua chu ki
        if (pending_sigusr2){
            pending_sigusr2 = 0;
            pthread_mutex_lock(&shared.state_mutex);
            for (int i =0 ; i < SENSOR_COUNT; i++){
                shared.interval[i] /= 2;
                if (shared.interval[i] < 100) shared.interval[i] = 100;

                int hz = shared.interval[i];
                if (hz > 100) hz = 100;

                ioctl(shared.fd, SENSOR_SELECT, &i);
                ioctl(shared.fd, SENSOR_SET_RATE, &hz);
            }
            pthread_mutex_unlock(&shared.state_mutex);
            VLOG("[MAIN] sigusr2 giam 1 nua chu ki \n ");
        }
        usleep(100000);
    }
}
void graceful_shutdown(void){
    // danh thuc cac luong dang cho
    pthread_mutex_lock(&shared.buf_mutex);
    pthread_cond_broadcast(&shared.buf_cond);
    pthread_mutex_unlock(&shared.buf_mutex);

    // danh thuc cac luong reader dang cho
    pthread_mutex_lock(&shared.state_mutex);
    for (int i = 0; i < SENSOR_COUNT; i++) {
        pthread_cond_broadcast(&shared.pause_cond[i]);
    }
    pthread_mutex_unlock(&shared.state_mutex);
    
    // tat reader truoc writer
    for (int i =0 ; i < SENSOR_COUNT ; i++ ){
        pthread_join(reader_tids[i], NULL);
    }
    VLOG("[MAIN] Da dung xong 3 luong reader \n");

    // tat writer
    pthread_join(writer_tid,NULL);
    VLOG("[MAIN] Da dung xong 1 luong writer \n");

    // tat IPC listerner
    pthread_join(ipc_thread,NULL);
    VLOG("[MAIN] Da dung xong luong ipc listener \n");

    cleanup_shared_data();
    close(shared.fd);
    VLOG("[MAIN] Da thoat chuong trinh \n");
}
