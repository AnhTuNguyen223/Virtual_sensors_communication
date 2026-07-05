#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <string.h>
#define SOCKET_PATH "/run/sensor_collector.sock"
#define BUFFER_SIZE 2048

int send_command(const char *cmd, char *response){
    int sockfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if(sockfd <0){
        perror("Loi tao socket");
        return -1;
    }
    struct sockaddr_un server_addr = {0};
    server_addr.sun_family = AF_UNIX;
    strncpy(server_addr.sun_path, SOCKET_PATH, sizeof(server_addr.sun_path) -1);

    if (connect (sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) <0)
    {
        close(sockfd);
        return -1;
    }

    write(sockfd, cmd, strlen(cmd));
    ssize_t n = read(sockfd, response, BUFFER_SIZE -1 );
    if (n>0) response[n] = '\0';
    close(sockfd);
    return 0;
}
int main(int argc, char *argv[]) {
    if (argc < 2){
    fprintf(stderr, "Cac lenh ho tro:\n");
    fprintf(stderr, "  stats all                - Lay thong tin tat ca sensor\n");
    fprintf(stderr, "  stats <id>                - Lay thong sensor tuong ung\n");
    fprintf(stderr, "  status                   - Xem trang thai hoat dong cua Daemon\n");
    fprintf(stderr, "  pause <id>               - Tam dung sensor (id: 0-2)\n");
    fprintf(stderr, "  resume <id>              - Tiep tuc sensor (id: 0-2)\n");
    fprintf(stderr, "  set-rate <id> <rate>     - Dat toc do Hz cho 1 sensor\n");
    fprintf(stderr, "  set-rate all <rate>      - Dat toc do Hz cho tat ca sensor\n");
    }

    if (argc == 3 && strcmp(argv[1], "stats") == 0 && strcmp(argv[2],"all") == 0)
    {
        const char *types[] = {"TEMP", "HUMID", "PRESS"};
        const char *units[] = {"*C","%RH", "hPa" };

        printf("%-6s %-7s %-9s %-9s %-9s %-12s\n", 
               "SENSOR", "TYPE", "RATE(Hz)", "READ_CNT", "ERR_CNT", "LAST_VALUE");
        printf("%-6s %-7s %-9s %-9s %-9s %-12s\n", 
               "------", "------", "--------", "--------", "-------", "----------");
        for (int i = 0; i< 3; i++){
            char cmd[16], resp[BUFFER_SIZE] = {0};
            snprintf(cmd, sizeof(cmd), "stats %d", i);
            if (send_command(cmd, resp) < 0) {
                fprintf(stderr, "LOI: Daemon chua chay");
                return EXIT_FAILURE;
            }
            int id;
            unsigned int read_cnt, err_cnt, rate;
            int last_val;

            if (sscanf(resp, "{\n  \"sensor_id\": %d,\n  \"read_count\": %u,\n  \"error_count\": %u,\n  \"sampling_rate\": %u,\n  \"last_value\": %d\n}", 
                       &id, &read_cnt, &err_cnt, &rate, &last_val) == 5) {
                
                printf("%-6d %-7s %-9u %-9u %-9u %.2f%s\n", 
                       id, types[id], rate, read_cnt, err_cnt, last_val / 100.0, units[id]);
            } else {
                printf("%-6d %-7s Loi phan tich du lieu JSON\n", i, types[i]);
            }
        }
        return 0;
    }

    char cmd_buffer[BUFFER_SIZE] = {0};
    for (int i = 1; i< argc; i++){
        strncat(cmd_buffer, argv[i], sizeof(cmd_buffer) - strlen(cmd_buffer) - 1);
        if (i < argc - 1) strcat(cmd_buffer, " ");
    }

    char response[BUFFER_SIZE] = {0};
    if (send_command(cmd_buffer, response) < 0){
        fprintf(stderr, "Loi: Daemon chua chay");
        return 1; // failure
    }
    printf("%s\n", response);
    return 0; // return 0
}