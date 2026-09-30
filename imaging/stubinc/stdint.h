#ifndef _STDINT_H
#define _STDINT_H
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef unsigned long uint64_t;
typedef signed char int8_t;
typedef short int16_t;
typedef int int32_t;
typedef long int64_t;
typedef uint32_t uint_fast32_t;
typedef int int_fast32_t;
#define UINT32_MAX 0xffffffffu
#endif
#ifndef NULL
#define NULL ((void*)0)
#endif
