### Luồng giao tiếp giữa userspace và Kernel 
## Luồng điều khiển cấu hình ví dụ ./sensor_ctl set-rate 0 10
- Khi gõ lệnh này -> Lệnh sẽ được truyền qua Unix Domain Socket tới luồng IPC của daemon (sensor_collector).
- Daemon biên dịch lệnh và gọi hàm ioctl(fd, SENSOR_SET_RATE, &val)
- Hệ điều hành dựa vào file descriptor (fd) cua /dev/sensor0 để  điều hướng lời gọi ioctl đến kernel module
- Hàm sensor_ioctl() trong driver tiếp nhận và xử lý
## Luồng lấy dữ liệu
- Luồng này chạy liên tục khi các Reader của Daemon kéo dữ liệu môi trường để ghi ra file log
- System call: Luồng reader_thread ở userspace gọi hàm read(fd,&sample, sizeof(sample))
- Timer: Các ngắt mô phỏng timer tự động sinh ra dữ liệu nhiệt độ/ độ ẩm định kì vào bộ đệm kernel
- Kernel module: Hàm sensor_thread() của driver thức dậy. Nó lấy 1 mẫu dữ liệu từ bộ đệm của kernel 
- Copy_to_user: Vì userspace và kernel space dùng 2 vùng RAM vật lý hoàn toàn cách ly, Kernel bắt buộc phải dùng hàm copy_to_user() để sao chép an toàn gói dữ liệu struct sensor_sample lên biến &sample của Daemon.
- Ring Buffer (userspace): Daemon nhận được dữ liệu, lập tức đẩy vào cấu trúc Ring Buffer nội bộ để  luồng writer lấy ra ghi vào file .log.


## 1. Build & Run — Hướng dẫn từng bước

Dự án gồm hai phần: **Kernel Module** và **Userspace**.

### Bước 1: Biên dịch và nạp Kernel Module

- Di chuyển vào thư mục chứa mã nguồn kernel:

cd kernel/

- Biên dịch mã nguồn thành file .ko:

make
- Nạp driver vào hệ điều hành:

sudo insmod sensor_driver.ko

- Kiểm tra xem driver đã được nạp thành công hay chưa:

lsmod | grep sensor_driver

Kết quả mong đợi:

sensor_driver          12288  0

### Bước 2: Biên dịch chương trình Userspace

- Di chuyển sang thư mục userspace:

cd ../userspace/

- Biên dịch:

make


### Bước 3: Khởi chạy daemon `sensor_collector`

Daemon cần được chạy với quyền root để có thể truy cập thiết bị và tạo Unix Domain Socket.

Khởi chạy với cấu hình mặc định:

sudo ./sensor_collector

Hoặc chạy với cấu hình tùy chỉnh:

sudo ./sensor_collector -v -i2 100

Ví dụ trên cấu hình sensor 2 đọc dữ liệu với tần số 100 Hz.

### Bước 4: Giao tiếp bằng chương trình `sensor_ctl`

Sau khi daemon đã được khởi chạy bằng `sudo`, các lệnh điều khiển sau không cần quyền `sudo`.

- Xem thống kê của tất cả cảm biến:

./sensor_ctl stats all

- Xem thời gian hoạt động (uptime) và tổng số bản ghi:

./sensor_ctl status

- Cài đặt tần số đọc cho cảm biến:

./sensor_ctl set-rate <id> <hz>

- Tạm dừng và tiếp tục thu thập dữ liệu của cảm biến:

./sensor_ctl pause <id>
./sensor_ctl resume <id>

Trong đó <id> nhận giá trị 0, 1 hoặc 2.

## 2. Design Decisions

### Tại sao mỗi sensor sử dụng một spinlock riêng thay vì một spinlock toàn cục?

Nếu chỉ sử dụng một spinlock toàn cục, mỗi khi timer của sensor 0 sinh dữ liệu, toàn bộ driver sẽ bị khóa. Khi đó timer của sensor 1 và sensor 2 phải chờ cho đến khi sensor 0 xử lý xong, làm giảm khả năng song song và hiệu năng của hệ thống.

Việc cấp cho mỗi sensor một spinlock riêng giúp tách biệt luồng xử lý của từng cảm biến. Các timer của những sensor khác nhau có thể hoạt động đồng thời mà không xảy ra tranh chấp không cần thiết.

### Per-file context (`file->private_data`) giải quyết vấn đề gì?

Trong Linux, một thiết bị ký tự (ví dụ `/dev/sensor0`) có thể được mở đồng thời bởi nhiều process hoặc nhiều lần `open()` trong cùng một process.

Mỗi lần `open()` sẽ tạo ra một `struct file` riêng. Driver sử dụng `file->private_data` để lưu trạng thái (context) riêng của lần mở đó, chẳng hạn như sensor đang được chọn hoặc các thông tin cấu hình liên quan.

Nhờ vậy, nhiều tiến trình hoặc nhiều file descriptor có thể làm việc độc lập mà không ghi đè trạng thái của nhau.


### Chiến lược khóa (Lock Strategy) cho Ring Buffer và `record_count`

**Ring Buffer**

- Sử dụng buf_mutex kết hợp với buf_cond.
- buf_mutex chỉ khóa trong khoảng thời gian rất ngắn khi Reader ghi dữ liệu vào hoặc Writer lấy dữ liệu ra khỏi Ring Buffer.
- Nếu Ring Buffer rỗng, Writer sẽ gọi pthread_cond_wait() để chuyển sang trạng thái ngủ thay vì liên tục kiểm tra dữ liệu (busy waiting).
- Khi Reader đưa dữ liệu mới vào, pthread_cond_signal() sẽ đánh thức Writer để tiếp tục ghi log.

**Biến dùng chung**
Các biến như:
- record_count
- interval
được bảo vệ bằng mutex nhằm đảm bảo Reader, Writer và IPC Thread có thể truy cập an toàn mà không xảy ra race condition.

### Tại sao Pause/Resume không sử dụng `pthread_cancel()`?

Không sử dụng pthread_cancel() vì đây là cách kết thúc luồng không an toàn.

Nếu một luồng bị hủy đúng lúc đang giữ mutex hoặc đang thao tác với tài nguyên (file, bộ nhớ...), hệ thống có thể gặp:

- Deadlock.
- Memory Leak.
- Tài nguyên không được giải phóng đúng cách.

Thay vào đó, mỗi Reader sử dụng một cờ trạng thái kết hợp với pthread_cond_wait().

- Khi nhận lệnh **pause**, cờ trạng thái được đặt. Ở lần lặp tiếp theo, Reader tự chuyển sang trạng thái ngủ bằng pthread_cond_wait(), đồng thời tự động nhả mutex.
- Khi nhận lệnh **resume**, cờ trạng thái được xóa và pthread_cond_signal() được gọi để đánh thức Reader.

Cách làm này cho phép Reader tiếp tục thực thi một cách an toàn mà không làm mất ngữ cảnh đang xử lý.

### Shutdown Sequence: Tại sao Reader phải dừng trước Writer?

Trình tự dừng hệ thống:
Reader → Writer → IPC

Lý do:

Nếu Writer dừng trước trong khi Reader vẫn tiếp tục đọc sensor, dữ liệu sẽ tiếp tục được đưa vào Ring Buffer nhưng không còn luồng nào ghi xuống file log.

Khi Ring Buffer đầy, các mẫu dữ liệu mới sẽ bị ghi đè hoặc bị mất.

Vì vậy, hệ thống thực hiện theo trình tự:
1. Dừng tất cả Reader để không tạo thêm dữ liệu mới.
2. Đánh thức Writer lần cuối để ghi hết toàn bộ dữ liệu còn lại trong Ring Buffer.
3. Sau khi Ring Buffer rỗng, Writer mới kết thúc.
4. Cuối cùng IPC Thread được đóng và daemon thoát hoàn toàn.

### 3. Known Limitations — Những điểm chưa hoàn thiện hoặc có thể cải thiện

- Việc cần cải thiện 1: `sensor_ctl` hiện chưa hỗ trợ cấu hình linh hoạt địa chỉ của Unix Domain Socket. Đường dẫn tới file socket hiện đang được cố định trong mã nguồn.

- Việc cần cải thiện 2: Cần tổ chức và làm sạch mã nguồn (clean code) hơn để tăng khả năng bảo trì và mở rộng trong tương lai.

- Việc cần cải thiện 3: Cần bổ sung thêm các trường hợp kiểm thử đa luồng nhằm đánh giá đầy đủ hơn về tính đúng đắn và khả năng đồng bộ của hệ thống.

