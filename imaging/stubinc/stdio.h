#ifndef _STDIO_H
#define _STDIO_H
typedef unsigned long size_t;
int printf(const char *, ...);
int snprintf(char *, size_t, const char *, ...);
int sprintf(char *, const char *, ...);
int puts(const char *);
#endif
