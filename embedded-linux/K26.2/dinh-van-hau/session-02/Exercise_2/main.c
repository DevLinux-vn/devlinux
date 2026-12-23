#include "stringutils.h"
#include <stdio.h>

int main() {
    char str[100];

    printf("Enter a string: ");
    fgets(str, sizeof(str), stdin);

    // Thay thế ký tự xuống dòng bằng ký tự kết thúc chuỗi nếu có
    size_t len = str_count(str);
    if (len > 0 && str[len -1] ==  '\n') {
        str[len - 1] = '\0';
        printf("String without newline: %s\n", str);
    }

    str_count(str);
    printf("Length: %d\n", str_count(str));

    str_to_upper(str);
    printf("Uppercase: %s\n", str);

    str_reverse(str);
    printf("Reversed: %s\n", str);
}