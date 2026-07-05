#!/bin/bash

# Dinh nghia mau sac
GREEN='\033[0;32m'
RED='\033[0;31m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
NC='\033[0m'

echo -e "${YELLOW}=== BAT DAU KIEM THU TOAN DIEN HE THONG SENSOR ===${NC}"

if [ "$EUID" -ne 0 ]; then
  echo -e "${RED}Loi: Vui long chay script nay bang quyen sudo!${NC}"
  exit 1
fi

# =========================================================================
# 1. KHOI DONG DAEMON
# =========================================================================
echo -e "\n${CYAN}[STEP 1] Khoi dong Daemon...${NC}"
../userspace/sensor_collector -l /tmp/test_sensor.log &
DAEMON_PID=$!
sleep 1 

if ps -p $DAEMON_PID > /dev/null; then
   echo -e "${GREEN}-> Daemon hoat dong voi PID: $DAEMON_PID${NC}"
else
   echo -e "${RED}-> Loi: Daemon khoi dong that bai!${NC}"
   exit 1
fi

# =========================================================================
# 2. TEST GIAO TIEP IPC CO BAN
# =========================================================================
echo -e "\n${CYAN}[STEP 2] Kiem tra ket noi ban dau (stats all)...${NC}"
../userspace/sensor_ctl stats all

# =========================================================================
# 3. TEST DIEU CHINH TOA DO LEL Y MAU
# =========================================================================
echo -e "\n${CYAN}[STEP 3.1] Test thay doi toc do 1 sensor (set-rate 0 10)...${NC}"
../userspace/sensor_ctl set-rate 0 10
sleep 2 

echo -e "\n${CYAN}[STEP 3.2] Test thay doi toc do TOAN BO sensor (set-rate all 5)...${NC}"
../userspace/sensor_ctl set-rate all 5
sleep 2
../userspace/sensor_ctl stats all

# =========================================================================
# 4. TEST TAM DUNG VA TIEP TUC (PAUSE/RESUME)
# =========================================================================
echo -e "\n${CYAN}[STEP 4.1] Test tam dung Sensor 1 (pause 1)...${NC}"
../userspace/sensor_ctl pause 1
echo "Doi 2 giay (Sensor 1 se khong tang READ_CNT)..."
sleep 2
../userspace/sensor_ctl stats all

echo -e "\n${CYAN}[STEP 4.2] Test tiep tuc Sensor 1 (resume 1)...${NC}"
../userspace/sensor_ctl resume 1
echo "Doi 2 giay (Sensor 1 se chay lai binh thuong)..."
sleep 2
../userspace/sensor_ctl stats all

# =========================================================================
# 5. TEST TRANG THAI HE THONG
# =========================================================================
echo -e "\n${CYAN}[STEP 5] Kiem tra trang thai tong the (status)...${NC}"
../userspace/sensor_ctl status

# =========================================================================
# 6. TEST TINH HIEU NGOAI (SIGNALS)
# =========================================================================
echo -e "\n${CYAN}[STEP 6] Test tin hieu SIGUSR1 (Tang chu ki gap doi)...${NC}"
kill -USR1 $DAEMON_PID
echo "Da gui SIGUSR1. Doi 2 giay de he thong ap dung..."
sleep 2
../userspace/sensor_ctl stats all

# =========================================================================
# 7. KHOI DONG LAI DE TEST CAU HINH RUNTIME (-i2)
# =========================================================================
echo -e "\n${CYAN}[STEP 7] Tat Daemon cu de test tham so khoi dong...${NC}"
kill -INT $DAEMON_PID
sleep 1

echo -e "\n${CYAN}[STEP 8] Khoi dong lai Daemon voi tham so (-i 2000 -i2 100)...${NC}"
# Chay mac dinh 2s/lan, nhung ep Sensor 2 chay sieu toc 100ms/lan (10Hz)
../userspace/sensor_collector -l /tmp/test_sensor_runtime.log -i 2000 -i2 100 &
DAEMON_PID2=$!
sleep 1

echo "Doi 2 giay de khao sat luong du lieu..."
sleep 2

# In bang thong ke de kiem tra
../userspace/sensor_ctl stats all

# =========================================================================
# 9. DON DEP TAI NGUYEN CUOI CUNG
# =========================================================================
echo -e "\n${CYAN}[STEP 9] Don dep he thong (Graceful Shutdown)...${NC}"
kill -INT $DAEMON_PID2
sleep 1
echo -e "${GREEN}=== HOAN TAT KIEM THU TOAN DIEN ===${NC}"