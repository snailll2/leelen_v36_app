#ifndef _STRING_H
#define _STRING_H
typedef unsigned long size_t;
void * memset(void *, int, size_t);
void * memcpy(void *, const void *, size_t);
void * memmove(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char * strstr(const char *, const char *);
char * strchr(const char *, int);
char * strcpy(char *, const char *);
char * strncpy(char *, const char *, size_t);
char * strcat(char *, const char *);
void * memset_s(void *, size_t, int, size_t);
#endif
