#include <stdio.h>
#include <time.h>
#include "logger.h" 

void log_write(const char *msg) {
    FILE *f = fopen("app.log", "a"); // a là ghi ở cuối file
    if (f == NULL) {
        printf("Error opening log file.\n");
        return ;
    }
    fprintf(f, "%s\n", msg); // ghi msg vào file app.log
    fclose(f);
}

void log_timestamp(void) {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);

    char buffer[20];

    strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", t);

    log_write(buffer);
}

void log_error(const char *msg) {

    char buffer[256];
    snprintf(buffer, sizeof(buffer), "[ERROR]: %s", msg);
    // Hàm snprintf() tương tự printf(), nhưng thay vì in ra màn hình, nó ghi chuỗi đã định dạng 
    // vào một vùng nhớ có giới hạn kích thước. Nếu nội dung quá dài, chuỗi sẽ bị cắt bớt để tránh tràn bộ nhớ.
    log_write(buffer);
    
}