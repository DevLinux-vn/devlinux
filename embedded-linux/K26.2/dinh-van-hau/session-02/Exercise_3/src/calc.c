#include <stdio.h>
#include "calc.h"

float calc_add(float a, float b) {
    return a + b;
}

float calc_sub(float a, float b) {
    return a - b;
}

float calc_mul(float a, float b) {
    return a * b;
}

float calc_div(float a, float b) {
    if (b == 0) {
        printf("Error: Division by zero is not allowed.\n");
        return -1;
    }
    return a / b;
}