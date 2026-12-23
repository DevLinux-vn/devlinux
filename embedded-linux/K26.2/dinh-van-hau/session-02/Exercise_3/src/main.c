#include <stdio.h>
#include "calc.h"
#include "logger.h"

int main()
{
    float a, b;
    float result_add, result_sub, result_mul, result_div;
    char buffer[256];
    log_timestamp();

    printf("Enter two numbers to add, subtract, multiply, and divide: ");
    if (scanf("%f %f", &a, &b) != 2)
    { // scanf là lệnh Người dùng nhập từ bàn phím
        log_error("Invalid input. Please enter two numbers.");
        printf("Invalid input. Please enter two numbers.");
        return 1;
    }

    result_add = calc_add(a, b);
    printf("%g + %g = %g\n", a, b, result_add); //%g là định dạng in ra số thực, giúp loại bỏ số 0 thừa
    snprintf(buffer, sizeof(buffer), "%g + %g = %g", a, b, result_add); // Lưu định dạng vào buffer, sau đó ghi vào file log thông qua hàm log_write
    log_write(buffer);

    result_sub = calc_sub(a, b);
    printf("%g - %g = %g\n", a, b, result_sub);
    snprintf(buffer, sizeof(buffer), "%g - %g = %g", a, b, result_sub);
    log_write(buffer);

    result_mul = calc_mul(a, b);
    printf("%g * %g = %g\n", a, b, result_mul);
    snprintf(buffer, sizeof(buffer), "%g * %g = %g", a, b, result_mul);
    log_write(buffer);

    if (b == 0)
    {
        log_error("Division by zero is not allowed.\n");
        printf("Error: Division by zero is not allowed.\n");
        return 1;
    }
    result_div = calc_div(a, b);
    printf("%g / %g = %g\n", a, b, result_div);
    snprintf(buffer, sizeof(buffer), "%g / %g = %g\n", a, b, result_div);
    log_write(buffer);

    return 0;
}