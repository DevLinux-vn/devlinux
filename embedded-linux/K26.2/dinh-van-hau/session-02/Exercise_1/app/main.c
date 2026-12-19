#include <stdio.h>
#include "mathutils.h"

int main() {
    int a, b, n;
    printf("Enter two integers to add and subtract: ");
    if (scanf("%d %d", &a, &b) != 2) { // scanf là lệnh Người dùng nhập từ bàn phím
        printf("Invalid input. Please enter two integers.\n");
        return 1;
    }

    printf("Sum: %d\n", math_add(a, b));
    printf("Difference: %d\n", math_sub(a, b));


    printf("Enter a non-negative integer to calculate its factorial: ");
    if (scanf("%d", &n) != 1) {
        printf("Invalid input. Please enter a non-negative integer.\n");
        return 1;
    }
    printf("Factorial: %d\n", math_factorial(n));
    return 0;

}