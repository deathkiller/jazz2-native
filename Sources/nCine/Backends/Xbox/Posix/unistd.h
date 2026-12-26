#pragma once

#include <sys/types.h>
#include <malloc.h>	/* For alloca() */
#include <stdio.h>	/* For SEEK_* and rename() */

#ifdef __cplusplus
extern "C" {
#endif

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#define _SC_PAGESIZE         1
#define _SC_NPROCESSORS_ONLN 2
#define _SC_OPEN_MAX         3

int close(int fd);
ssize_t read(int fd, void* buffer, size_t size);
ssize_t write(int fd, const void* buffer, size_t size);
off_t lseek(int fd, off_t offset, int whence);
int fsync(int fd);
int ftruncate(int fd, off_t length);

int access(const char* path, int mode);
int unlink(const char* path);
int rmdir(const char* path);
int chdir(const char* path);
char* getcwd(char* buffer, size_t size);
ssize_t readlink(const char* path, char* buffer, size_t size);
char* realpath(const char* path, char* resolved);

int usleep(useconds_t microseconds);
long sysconf(int name);
pid_t getpid(void);
uid_t getuid(void);
/* Always fails, the console has no name without its dashboard */
int gethostname(char* name, size_t size);

#ifdef __cplusplus
}
#endif
