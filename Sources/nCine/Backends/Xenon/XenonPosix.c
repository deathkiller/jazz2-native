/*
 * POSIX functions that neither newlib nor libxenon have, so the common code can use its POSIX implementation. Files are
 * accessed through devices of libxenon (`<device>:/<path>`), everything here is built on what they support.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <ppc/timebase.h>

#define NANOSECONDS_PER_SECOND 1000000000ULL

static int Fail(int error)
{
	errno = error;
	return -1;
}

/*
 * libxenon has these too, so all calls are redirected here by the linker (`--wrap`):
 *  - `lstat()` always fails and `access()` fails for everything except `R_OK`
 *  - `clock_gettime()` and `clock_getres()` are there only since December 2026, and the first one asks the system management
 *    controller for the time on every call
 */
int __wrap_access(const char* path, int mode);
int __wrap_lstat(const char* path, struct stat* sb);
int __wrap_clock_gettime(clockid_t clock, struct timespec* ts);
int __wrap_clock_getres(clockid_t clock, struct timespec* ts);

int __wrap_access(const char* path, int mode)
{
	struct stat sb;
	(void)mode;
	return stat(path, &sb);
}

int __wrap_lstat(const char* path, struct stat* sb)
{
	/* There are no links */
	return stat(path, sb);
}

int rmdir(const char* path)
{
	/* `unlink()` of the FAT driver removes also empty directories */
	return unlink(path);
}

char* realpath(const char* path, char* resolved)
{
	/* There are no links, and every path starts with a device */
	struct stat sb;
	if (stat(path, &sb) != 0) {
		return NULL;
	}
	if (resolved == NULL) {
		return strdup(path);
	}
	return strcpy(resolved, path);
}

ssize_t readlink(const char* path, char* buffer, size_t size)
{
	(void)path; (void)buffer; (void)size;
	return Fail(EINVAL);
}

int symlink(const char* target, const char* path)
{
	(void)target; (void)path;
	return Fail(ENOSYS);
}

int flock(int fd, int operation)
{
	(void)fd; (void)operation;
	return 0;
}

int fallocate(int fd, int mode, off_t offset, off_t length)
{
	(void)fd; (void)mode; (void)offset; (void)length;
	return Fail(ENOSYS);
}

long sysconf(int name)
{
	switch (name) {
		case _SC_PAGESIZE: return 4096;
		case _SC_NPROCESSORS_ONLN: return 1;
		default: return Fail(EINVAL);
	}
}

static int WalkTree(char* path, __nftw_func_t callback, int level)
{
	struct stat sb;
	if (stat(path, &sb) != 0) {
		return -1;
	}

	size_t length = strlen(path);
	size_t base = length;
	while (base > 0 && path[base - 1] != '/') {
		base--;
	}
	struct FTW ftw = { (int)base, level };

	if (!S_ISDIR(sb.st_mode)) {
		return callback(path, &sb, FTW_F, &ftw);
	}

	DIR* dir = opendir(path);
	if (dir == NULL) {
		return -1;
	}
	int result = 0;
	struct dirent* entry;
	while (result == 0 && (entry = readdir(dir)) != NULL) {
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
			continue;
		}
		size_t nameLength = strlen(entry->d_name);
		if (length + 1 + nameLength >= PATH_MAX) {
			result = Fail(ENAMETOOLONG);
			break;
		}
		path[length] = '/';
		memcpy(path + length + 1, entry->d_name, nameLength + 1);
		result = WalkTree(path, callback, level + 1);
		path[length] = '\0';
	}
	closedir(dir);

	return (result != 0 ? result : callback(path, &sb, FTW_DP, &ftw));
}

int nftw(const char* path, __nftw_func_t callback, int maxDescriptors, int flags)
{
	char buffer[PATH_MAX];
	size_t length = strlen(path);
	(void)maxDescriptors; (void)flags;

	while (length > 1 && path[length - 1] == '/') {
		length--;
	}
	if (length >= sizeof(buffer)) {
		return Fail(ENAMETOOLONG);
	}
	memcpy(buffer, path, length);
	buffer[length] = '\0';
	return WalkTree(buffer, callback, 0);
}

static uint64_t ReadTimebase(void)
{
	/* `mftb()` of libxenon doesn't handle a carry between the two halves */
	uint32_t high, low, highAgain;
	do {
		__asm__ volatile("mftbu %0" : "=r"(high));
		__asm__ volatile("mftbl %0" : "=r"(low));
		__asm__ volatile("mftbu %0" : "=r"(highAgain));
	} while (high != highAgain);
	return ((uint64_t)high << 32) | low;
}

static uint64_t GetMonotonicNanoseconds(void)
{
	/* Seconds are converted separately, so the multiplication can't overflow */
	uint64_t ticks = ReadTimebase();
	return (ticks / PPC_TIMEBASE_FREQ) * NANOSECONDS_PER_SECOND +
		((ticks % PPC_TIMEBASE_FREQ) * NANOSECONDS_PER_SECOND) / PPC_TIMEBASE_FREQ;
}

int __wrap_clock_gettime(clockid_t clock, struct timespec* ts)
{
	uint64_t now = GetMonotonicNanoseconds();
	if (clock == CLOCK_REALTIME) {
		/* The time is known only to the system management controller and it takes long to answer, so it's asked once */
		static uint64_t realtimeOffset = 0;
		if (realtimeOffset == 0) {
			struct timeval tv;
			if (gettimeofday(&tv, NULL) != 0) {
				return -1;
			}
			realtimeOffset = (uint64_t)tv.tv_sec * NANOSECONDS_PER_SECOND + (uint64_t)tv.tv_usec * 1000 - now;
		}
		now += realtimeOffset;
	}
	ts->tv_sec = (time_t)(now / NANOSECONDS_PER_SECOND);
	ts->tv_nsec = (long)(now % NANOSECONDS_PER_SECOND);
	return 0;
}

int __wrap_clock_getres(clockid_t clock, struct timespec* ts)
{
	(void)clock;
	if (ts != NULL) {
		ts->tv_sec = 0;
		ts->tv_nsec = (long)(NANOSECONDS_PER_SECOND / PPC_TIMEBASE_FREQ) + 1;
	}
	return 0;
}

int nanosleep(const struct timespec* requested, struct timespec* remaining)
{
	/* There is nothing else to run in the meantime */
	uint64_t end = GetMonotonicNanoseconds() + (uint64_t)requested->tv_sec * NANOSECONDS_PER_SECOND + (uint64_t)requested->tv_nsec;
	while (GetMonotonicNanoseconds() < end) {
	}
	if (remaining != NULL) {
		remaining->tv_sec = 0;
		remaining->tv_nsec = 0;
	}
	return 0;
}

int usleep(useconds_t microseconds)
{
	struct timespec requested = { (time_t)(microseconds / 1000000), (long)(microseconds % 1000000) * 1000 };
	return nanosleep(&requested, NULL);
}
