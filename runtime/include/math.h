/* mcc51 math.h. Floating point is not supported by the code generator;
 * mcc51 diagnoses floating-point operations that survive optimization. */
#ifndef MCC51_MATH_H
#define MCC51_MATH_H
float sqrtf(float x);
float sinf(float x);
float cosf(float x);
float fabsf(float x);
float floorf(float x);
float ceilf(float x);
float roundf(float x);
#endif
