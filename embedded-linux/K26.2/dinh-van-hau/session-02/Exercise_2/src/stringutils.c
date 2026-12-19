#include "stringutils.h"
#include <stdio.h>
#include <ctype.h>
#include <ctype.h>


void str_to_upper(char *s) {
    for (int i = 0; s[i] != '\0'; i++) {
        s[i] = toupper((unsigned char)s[i]);
        // s[i] != '\0': Tiếp tục lặp nếu chưa gặp ký tự kết thúc chuỗi.
        // unsigned char là ép kiểu ký tự để đảm bảo rằng hàm toupper hoạt 
        // động đúng với các ký tự có giá trị âm (nếu có), từ 0-255
    }
}

int str_count(const char *s) {
    int count = 0;
    for (int i = 0; s[i] != '\0'; i++) {
        count++;
    }
    return count;
}

void str_reverse(char *s) {
    int len = str_count(s);
    for (int i = 0; i< len/2; i++) {
        char temp = s[i];
        s[i] = s[len - i - 1];
        s[len - i - 1] = temp; 
    }
}