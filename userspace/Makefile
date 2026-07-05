CC = gcc
CFLAGS = -Wall -Wextra -pthread

all: sensor_collector sensor_ctl 

sensor_collector: sensor_collector.c
	$(CC) $(CFLAGS) -o $@ $^

sensor_ctl: sensor_ctl.c
	$(CC) $(CFLAGS) -o $@ $^


clean:
	rm -f sensor_collector sensor_ctl *.log *.sock