#ifndef _UNISTD_H
#define _UNISTD_H
#define _SC_NPROCESSORS_ONLN 84
long sysconf(int name);
int usleep(unsigned usec);
static inline int gethostname(char *name, unsigned long n) { if (n) name[0] = 0; return 0; }
#endif
