/*
	POSIX surface over the kernel of the Xbox

	nxdk comes with a plain C library and a subset of the Windows API, but no POSIX functions. The rest of the project
	takes the Windows API for the real Windows (wide characters, shell, Winsock, ...), of which almost nothing exists
	on the console, so the few POSIX functions it uses everywhere else are provided here instead. The headers next to
	this file are on the include path of this platform only.

	Paths are "D:/Directory/File", both slashes are accepted. Relative ones start in the directory of the executable,
	which nxdk mounts as "D:".
*/

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include <dirent.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <pthread.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* Of PDCLib, translates GetLastError() */
int _PDCLIB_w32errno(DWORD error);

#define MAX_DESCRIPTORS 64
#define FIRST_DESCRIPTOR 3
#define DIRFD_BASE 0x10000

/* 100ns units between 1601 and 1970 */
#define UNIX_EPOCH_OFFSET 116444736000000000LL

static HANDLE descriptors[MAX_DESCRIPTORS];
static unsigned char appendMode[MAX_DESCRIPTORS];

struct XboxDirectory {
	HANDLE find;
	int hasNext;
	WIN32_FIND_DATAA next;
	struct dirent current;
	char path[PATH_MAX];
};

static int FailWithLastError(void)
{
	errno = _PDCLIB_w32errno(GetLastError());
	return -1;
}

static int Fail(int error)
{
	errno = error;
	return -1;
}

/* Converts the path to the native form, without a trailing separator. The root of a drive becomes "D:". */
static int ToNativePath(const char* path, char* result)
{
	size_t length = 0;
	if (path == NULL || path[0] == '\0') {
		return Fail(ENOENT);
	}
	if (path[1] != ':') {
		result[length++] = 'D';
		result[length++] = ':';
		result[length++] = '\\';
	}
	for (; *path != '\0'; path++) {
		char c = (*path == '/' ? '\\' : *path);
		if (c == '\\' && length > 0 && result[length - 1] == '\\') {
			continue;
		}
		/* "." means nothing to the filesystem drivers */
		if (c == '.' && (path[1] == '\0' || path[1] == '/' || path[1] == '\\') && length > 0 && result[length - 1] == '\\') {
			continue;
		}
		if (length >= PATH_MAX - 3) {
			return Fail(ENAMETOOLONG);
		}
		result[length++] = c;
	}
	while (length > 0 && result[length - 1] == '\\') {
		length--;
	}
	result[length] = '\0';
	return 0;
}

static int IsRoot(const char* nativePath)
{
	return (nativePath[1] == ':' && nativePath[2] == '\0');
}

static struct timespec ToTimespec(FILETIME time)
{
	struct timespec ts;
	long long value = (((long long)time.dwHighDateTime << 32) | time.dwLowDateTime) - UNIX_EPOCH_OFFSET;
	if (value < 0) {
		value = 0;
	}
	ts.tv_sec = (time_t)(value / 10000000);
	ts.tv_nsec = (long)(value % 10000000) * 100;
	return ts;
}

static void FillStat(struct stat* sb, DWORD attributes, DWORD sizeHigh, DWORD sizeLow, FILETIME created, FILETIME accessed, FILETIME written)
{
	memset(sb, 0, sizeof(*sb));
	sb->st_mode = S_IRUSR | S_IRGRP | S_IROTH;
	if ((attributes & FILE_ATTRIBUTE_READONLY) == 0) {
		sb->st_mode |= S_IWUSR | S_IWGRP | S_IWOTH;
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		sb->st_mode |= S_IFDIR | S_IXUSR | S_IXGRP | S_IXOTH;
	} else {
		sb->st_mode |= S_IFREG;
		sb->st_size = ((off_t)sizeHigh << 32) | sizeLow;
	}
	sb->st_nlink = 1;
	sb->st_ctim = ToTimespec(created);
	sb->st_atim = ToTimespec(accessed);
	sb->st_mtim = ToTimespec(written);
}

static HANDLE GetHandle(int fd)
{
	if (fd < FIRST_DESCRIPTOR || fd >= MAX_DESCRIPTORS || descriptors[fd] == NULL) {
		errno = EBADF;
		return NULL;
	}
	return descriptors[fd];
}

int open(const char* path, int flags, ...)
{
	char native[PATH_MAX];
	int fd;
	HANDLE handle;
	DWORD access, disposition;

	if (ToNativePath(path, native) != 0) {
		return -1;
	}

	switch (flags & O_ACCMODE) {
		case O_RDONLY: access = GENERIC_READ; break;
		case O_WRONLY: access = GENERIC_WRITE; break;
		default: access = GENERIC_READ | GENERIC_WRITE; break;
	}
	if ((flags & O_CREAT) != 0) {
		disposition = ((flags & O_EXCL) != 0 ? CREATE_NEW : ((flags & O_TRUNC) != 0 ? CREATE_ALWAYS : OPEN_ALWAYS));
	} else {
		disposition = ((flags & O_TRUNC) != 0 ? TRUNCATE_EXISTING : OPEN_EXISTING);
	}

	for (fd = FIRST_DESCRIPTOR; fd < MAX_DESCRIPTORS; fd++) {
		/* Reserves the slot, so a thread of the audio driver can't take the same one */
		if (InterlockedCompareExchangePointer(&descriptors[fd], INVALID_HANDLE_VALUE, NULL) == NULL) {
			break;
		}
	}
	if (fd == MAX_DESCRIPTORS) {
		return Fail(EMFILE);
	}

	handle = CreateFileA(native, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, disposition, FILE_ATTRIBUTE_NORMAL, NULL);
	if (handle == INVALID_HANDLE_VALUE) {
		FailWithLastError();
		descriptors[fd] = NULL;
		return -1;
	}
	appendMode[fd] = ((flags & O_APPEND) != 0);
	descriptors[fd] = handle;
	return fd;
}

int close(int fd)
{
	HANDLE handle = GetHandle(fd);
	if (handle == NULL) {
		return -1;
	}
	descriptors[fd] = NULL;
	return (CloseHandle(handle) ? 0 : FailWithLastError());
}

ssize_t read(int fd, void* buffer, size_t size)
{
	DWORD bytesRead = 0;
	HANDLE handle = GetHandle(fd);
	if (handle == NULL) {
		return -1;
	}
	if (size == 0) {
		return 0;
	}
	if (!ReadFile(handle, buffer, (DWORD)size, &bytesRead, NULL)) {
		/* The kernel reports the end of the file as an error */
		return (GetLastError() == ERROR_HANDLE_EOF ? 0 : FailWithLastError());
	}
	return (ssize_t)bytesRead;
}

ssize_t write(int fd, const void* buffer, size_t size)
{
	DWORD bytesWritten = 0;
	HANDLE handle = GetHandle(fd);
	if (handle == NULL) {
		return -1;
	}
	if (size == 0) {
		return 0;
	}
	if (appendMode[fd]) {
		LARGE_INTEGER zero;
		zero.QuadPart = 0;
		SetFilePointerEx(handle, zero, NULL, FILE_END);
	}
	return (WriteFile(handle, buffer, (DWORD)size, &bytesWritten, NULL) ? (ssize_t)bytesWritten : FailWithLastError());
}

off_t lseek(int fd, off_t offset, int whence)
{
	LARGE_INTEGER distance, position;
	HANDLE handle = GetHandle(fd);
	if (handle == NULL) {
		return -1;
	}
	distance.QuadPart = offset;
	if (!SetFilePointerEx(handle, distance, &position, (whence == SEEK_SET ? FILE_BEGIN : (whence == SEEK_CUR ? FILE_CURRENT : FILE_END)))) {
		return FailWithLastError();
	}
	return position.QuadPart;
}

int fsync(int fd)
{
	IO_STATUS_BLOCK status;
	HANDLE handle = GetHandle(fd);
	if (handle == NULL) {
		return -1;
	}
	return (NT_SUCCESS(NtFlushBuffersFile(handle, &status)) ? 0 : Fail(EIO));
}

int ftruncate(int fd, off_t length)
{
	int result;
	off_t position = lseek(fd, 0, SEEK_CUR);
	if (position < 0 || lseek(fd, length, SEEK_SET) < 0) {
		return -1;
	}
	result = (SetEndOfFile(descriptors[fd]) ? 0 : FailWithLastError());
	lseek(fd, position, SEEK_SET);
	return result;
}

int fallocate(int fd, int mode, off_t offset, off_t length)
{
	(void)fd; (void)mode; (void)offset; (void)length;
	return Fail(ENOSYS);
}

int flock(int fd, int operation)
{
	(void)operation;
	return (GetHandle(fd) != NULL ? 0 : -1);
}

int stat(const char* path, struct stat* sb)
{
	char native[PATH_MAX];
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (ToNativePath(path, native) != 0) {
		return -1;
	}
	if (IsRoot(native)) {
		ULONG mounted = GetLogicalDrives();
		char letter = native[0] & ~0x20;
		if (letter < 'A' || letter > 'Z' || (mounted & (1u << (letter - 'A'))) == 0) {
			return Fail(ENOENT);
		}
		memset(sb, 0, sizeof(*sb));
		sb->st_mode = S_IFDIR | S_IRWXU | S_IRWXG | S_IRWXO;
		sb->st_nlink = 1;
		return 0;
	}
	if (!GetFileAttributesExA(native, GetFileExInfoStandard, &data)) {
		return FailWithLastError();
	}
	FillStat(sb, data.dwFileAttributes, data.nFileSizeHigh, data.nFileSizeLow, data.ftCreationTime, data.ftLastAccessTime, data.ftLastWriteTime);
	return 0;
}

int lstat(const char* path, struct stat* sb)
{
	/* No symbolic links on either of the filesystems */
	return stat(path, sb);
}

int fstat(int fd, struct stat* sb)
{
	BY_HANDLE_FILE_INFORMATION info;
	HANDLE handle = GetHandle(fd);
	if (handle == NULL) {
		return -1;
	}
	if (!GetFileInformationByHandle(handle, &info)) {
		return FailWithLastError();
	}
	FillStat(sb, info.dwFileAttributes, info.nFileSizeHigh, info.nFileSizeLow, info.ftCreationTime, info.ftLastAccessTime, info.ftLastWriteTime);
	return 0;
}

int access(const char* path, int mode)
{
	struct stat sb;
	if (stat(path, &sb) != 0) {
		return -1;
	}
	return ((mode & W_OK) != 0 && (sb.st_mode & S_IWUSR) == 0 ? Fail(EACCES) : 0);
}

int chmod(const char* path, mode_t mode)
{
	(void)mode;
	return access(path, F_OK);
}

int fchmod(int fd, mode_t mode)
{
	(void)mode;
	return (GetHandle(fd) != NULL ? 0 : -1);
}

int mkdir(const char* path, mode_t mode)
{
	char native[PATH_MAX];
	(void)mode;
	if (ToNativePath(path, native) != 0) {
		return -1;
	}
	if (IsRoot(native)) {
		return Fail(EEXIST);
	}
	return (CreateDirectoryA(native, NULL) ? 0 : FailWithLastError());
}

int rmdir(const char* path)
{
	char native[PATH_MAX];
	if (ToNativePath(path, native) != 0) {
		return -1;
	}
	return (RemoveDirectoryA(native) ? 0 : FailWithLastError());
}

int unlink(const char* path)
{
	char native[PATH_MAX];
	if (ToNativePath(path, native) != 0) {
		return -1;
	}
	return (DeleteFileA(native) ? 0 : FailWithLastError());
}

/* The next two replace the ones of PDCLib, which take only paths in the native form */
int remove(const char* path)
{
	struct stat sb;
	if (stat(path, &sb) != 0) {
		return -1;
	}
	return (S_ISDIR(sb.st_mode) ? rmdir(path) : unlink(path));
}

int rename(const char* oldPath, const char* newPath)
{
	char nativeOld[PATH_MAX], nativeNew[PATH_MAX];
	if (ToNativePath(oldPath, nativeOld) != 0 || ToNativePath(newPath, nativeNew) != 0) {
		return -1;
	}
	if (MoveFileA(nativeOld, nativeNew)) {
		return 0;
	}
	/* An existing file is replaced, as POSIX requires */
	if ((GetLastError() == ERROR_ALREADY_EXISTS || GetLastError() == ERROR_FILE_EXISTS) &&
		DeleteFileA(nativeNew) && MoveFileA(nativeOld, nativeNew)) {
		return 0;
	}
	return FailWithLastError();
}

int chdir(const char* path)
{
	(void)path;
	return Fail(ENOSYS);
}

char* getcwd(char* buffer, size_t size)
{
	if (size < 4) {
		errno = ERANGE;
		return NULL;
	}
	memcpy(buffer, "D:/", 4);
	return buffer;
}

ssize_t readlink(const char* path, char* buffer, size_t size)
{
	(void)path; (void)buffer; (void)size;
	return Fail(EINVAL);
}

char* realpath(const char* path, char* resolved)
{
	char native[PATH_MAX];
	size_t i;
	if (ToNativePath(path, native) != 0 || access(path, F_OK) != 0) {
		return NULL;
	}
	if (resolved == NULL) {
		resolved = (char*)malloc(PATH_MAX);
		if (resolved == NULL) {
			errno = ENOMEM;
			return NULL;
		}
	}
	for (i = 0; native[i] != '\0'; i++) {
		resolved[i] = (native[i] == '\\' ? '/' : native[i]);
	}
	resolved[i] = '\0';
	return resolved;
}

static DIR* openedDirectories[8];

DIR* opendir(const char* path)
{
	char native[PATH_MAX];
	size_t length;
	int i;
	DIR* dir;

	if (ToNativePath(path, native) != 0) {
		return NULL;
	}
	dir = (DIR*)malloc(sizeof(DIR));
	if (dir == NULL) {
		errno = ENOMEM;
		return NULL;
	}
	length = strlen(native);
	native[length] = '\\';
	native[length + 1] = '\0';
	memcpy(dir->path, native, length + 2);
	native[length + 1] = '*';
	native[length + 2] = '\0';

	dir->find = FindFirstFileA(native, &dir->next);
	dir->hasNext = (dir->find != INVALID_HANDLE_VALUE);
	if (!dir->hasNext) {
		/* An empty directory fails the same way as a missing one */
		struct stat sb;
		DWORD error = GetLastError();
		if (stat(path, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
			free(dir);
			errno = _PDCLIB_w32errno(error);
			return NULL;
		}
	}
	for (i = 0; i < 8; i++) {
		if (openedDirectories[i] == NULL) {
			openedDirectories[i] = dir;
			break;
		}
	}
	return dir;
}

struct dirent* readdir(DIR* dir)
{
	if (!dir->hasNext) {
		return NULL;
	}
	dir->current.d_ino = 0;
	dir->current.d_type = ((dir->next.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? DT_DIR : DT_REG);
	strcpy(dir->current.d_name, dir->next.cFileName);
	dir->hasNext = FindNextFileA(dir->find, &dir->next);
	return &dir->current;
}

int closedir(DIR* dir)
{
	int i;
	for (i = 0; i < 8; i++) {
		if (openedDirectories[i] == dir) {
			openedDirectories[i] = NULL;
		}
	}
	if (dir->find != INVALID_HANDLE_VALUE) {
		FindClose(dir->find);
	}
	free(dir);
	return 0;
}

int dirfd(DIR* dir)
{
	int i;
	for (i = 0; i < 8; i++) {
		if (openedDirectories[i] == dir) {
			return DIRFD_BASE + i;
		}
	}
	return Fail(EINVAL);
}

int fstatat(int dirFd, const char* path, struct stat* sb, int flags)
{
	char fullPath[PATH_MAX];
	size_t length;
	(void)flags;
	if (dirFd == AT_FDCWD || path[0] == '\0' || path[1] == ':') {
		return stat(path, sb);
	}
	if (dirFd < DIRFD_BASE || dirFd >= DIRFD_BASE + 8 || openedDirectories[dirFd - DIRFD_BASE] == NULL) {
		return Fail(EBADF);
	}
	length = strlen(openedDirectories[dirFd - DIRFD_BASE]->path);
	if (length + strlen(path) >= sizeof(fullPath)) {
		return Fail(ENAMETOOLONG);
	}
	memcpy(fullPath, openedDirectories[dirFd - DIRFD_BASE]->path, length);
	strcpy(fullPath + length, path);
	return stat(fullPath, sb);
}

/* The buffer is shared by all levels, so that the recursion doesn't take much of the stack */
static int WalkTree(char* path, __nftw_func_t callback, int level)
{
	struct stat sb;
	struct FTW ftw;
	size_t length = strlen(path);
	char* name;
	int result, isDirectory;

	if (stat(path, &sb) != 0) {
		return -1;
	}
	isDirectory = S_ISDIR(sb.st_mode);
	if (isDirectory) {
		struct dirent* entry;
		DIR* dir = opendir(path);
		if (dir == NULL) {
			return -1;
		}
		while ((entry = readdir(dir)) != NULL) {
			if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
				continue;
			}
			if (length + 1 + strlen(entry->d_name) >= PATH_MAX) {
				closedir(dir);
				return Fail(ENAMETOOLONG);
			}
			path[length] = '/';
			strcpy(path + length + 1, entry->d_name);
			result = WalkTree(path, callback, level + 1);
			path[length] = '\0';
			if (result != 0) {
				closedir(dir);
				return result;
			}
		}
		closedir(dir);
	}
	name = strrchr(path, '/');
	ftw.base = (name != NULL ? (int)(name + 1 - path) : 0);
	ftw.level = level;
	return callback(path, &sb, (isDirectory ? FTW_DP : FTW_F), &ftw);
}

int nftw(const char* path, __nftw_func_t callback, int maxDescriptors, int flags)
{
	char buffer[PATH_MAX];
	size_t length = strlen(path);
	(void)maxDescriptors; (void)flags;
	if (length >= sizeof(buffer)) {
		return Fail(ENAMETOOLONG);
	}
	memcpy(buffer, path, length + 1);
	while (length > 1 && (buffer[length - 1] == '/' || buffer[length - 1] == '\\')) {
		buffer[--length] = '\0';
	}
	return WalkTree(buffer, callback, 0);
}

/* localtime() of PDCLib is the same as gmtime(), so there is no offset to report either */
long timezone = 0;

void tzset(void)
{
}

int clock_gettime(clockid_t clock, struct timespec* ts)
{
	if (clock == CLOCK_MONOTONIC) {
		LARGE_INTEGER counter, frequency;
		QueryPerformanceFrequency(&frequency);
		QueryPerformanceCounter(&counter);
		ts->tv_sec = (time_t)(counter.QuadPart / frequency.QuadPart);
		ts->tv_nsec = (long)((counter.QuadPart % frequency.QuadPart) * 1000000000LL / frequency.QuadPart);
	} else {
		LARGE_INTEGER now;
		KeQuerySystemTime(&now);
		now.QuadPart -= UNIX_EPOCH_OFFSET;
		ts->tv_sec = (time_t)(now.QuadPart / 10000000);
		ts->tv_nsec = (long)(now.QuadPart % 10000000) * 100;
	}
	return 0;
}

int clock_getres(clockid_t clock, struct timespec* ts)
{
	(void)clock;
	if (ts != NULL) {
		ts->tv_sec = 0;
		ts->tv_nsec = 100;
	}
	return 0;
}

int gettimeofday(struct timeval* tv, void* tz)
{
	struct timespec ts;
	(void)tz;
	clock_gettime(CLOCK_REALTIME, &ts);
	tv->tv_sec = (long)ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
	return 0;
}

int nanosleep(const struct timespec* requested, struct timespec* remaining)
{
	LARGE_INTEGER interval;
	/* Negative is relative */
	interval.QuadPart = -((LONGLONG)requested->tv_sec * 10000000 + requested->tv_nsec / 100);
	KeDelayExecutionThread(UserMode, FALSE, &interval);
	if (remaining != NULL) {
		remaining->tv_sec = 0;
		remaining->tv_nsec = 0;
	}
	return 0;
}

int usleep(useconds_t microseconds)
{
	struct timespec ts;
	ts.tv_sec = microseconds / 1000000;
	ts.tv_nsec = (long)(microseconds % 1000000) * 1000;
	return nanosleep(&ts, NULL);
}

long sysconf(int name)
{
	switch (name) {
		case _SC_PAGESIZE: return 4096;
		case _SC_NPROCESSORS_ONLN: return 1;
		case _SC_OPEN_MAX: return MAX_DESCRIPTORS;
		default: return Fail(EINVAL);
	}
}

pid_t getpid(void)
{
	return 1;
}

uid_t getuid(void)
{
	return 0;
}

int gethostname(char* name, size_t size)
{
	(void)name; (void)size;
	return Fail(ENOSYS);
}

pthread_t pthread_self(void)
{
	return (pthread_t)(uintptr_t)GetCurrentThreadId();
}

size_t strnlen(const char* s, size_t maxLength)
{
	size_t length = 0;
	while (length < maxLength && s[length] != '\0') {
		length++;
	}
	return length;
}

int strcasecmp(const char* a, const char* b)
{
	return _stricmp(a, b);
}

int strncasecmp(const char* a, const char* b, size_t n)
{
	return _strnicmp(a, b, n);
}

/*
	Math functions which are in nxdk, but the only thing they do is a failed assertion. All variants have to be here, even
	unused ones, otherwise the linker would take also the original object file. `long double` is the same as `double`.
*/

#define LN_2 0.69314718055994530942

double exp2(double x)
{
	return exp(x * LN_2);
}

float exp2f(float x)
{
	return (float)exp(x * LN_2);
}

long double exp2l(long double x)
{
	return exp((double)x * LN_2);
}

double log2(double x)
{
	return log(x) / LN_2;
}

float log2f(float x)
{
	return (float)(log(x) / LN_2);
}

long double log2l(long double x)
{
	return log((double)x) / LN_2;
}

long long int llround(double x)
{
	/* The fraction is compared separately, adding a half first would round the largest value below it up */
	double truncated = (double)(long long int)x;
	double fraction = x - truncated;
	return (long long int)truncated + (fraction >= 0.5 ? 1 : (fraction <= -0.5 ? -1 : 0));
}

long long int llroundf(float x)
{
	return llround(x);
}

long long int llroundl(long double x)
{
	return llround((double)x);
}

long int lround(double x)
{
	return (long int)llround(x);
}

long int lroundf(float x)
{
	return (long int)llround(x);
}

long int lroundl(long double x)
{
	return (long int)llround((double)x);
}

/*
	The same applies to the conversion of numbers. Digits over the 19th don't fit to the mantissa and are only counted.
	Numbers with at most 15 digits and a small exponent, so practically everything in the content, are exact.
*/

double strtod(const char* restrict s, char** restrict end)
{
	const char* p = s;
	while (*p == ' ' || (*p >= '\t' && *p <= '\r')) {
		p++;
	}

	int isNegative = (*p == '-');
	if (*p == '-' || *p == '+') {
		p++;
	}

	unsigned long long int mantissa = 0;
	int exponent = 0, digits = 0, anyDigit = 0, isFraction = 0;
	for (; ; p++) {
		if (*p == '.' && !isFraction) {
			isFraction = 1;
			continue;
		}
		if (*p < '0' || *p > '9') {
			break;
		}
		anyDigit = 1;
		if (digits < 19) {
			mantissa = mantissa * 10 + (unsigned int)(*p - '0');
			if (mantissa != 0) {
				digits++;
			}
			if (isFraction) {
				exponent--;
			}
		} else if (!isFraction) {
			exponent++;
		}
	}

	if (!anyDigit) {
		if (end != NULL) {
			*end = (char*)s;
		}
		return 0.0;
	}

	if (*p == 'e' || *p == 'E') {
		const char* q = p + 1;
		int isExponentNegative = (*q == '-');
		if (*q == '-' || *q == '+') {
			q++;
		}
		if (*q >= '0' && *q <= '9') {
			int value = 0;
			for (; *q >= '0' && *q <= '9'; q++) {
				if (value < 100000) {
					value = value * 10 + (*q - '0');
				}
			}
			exponent += (isExponentNegative ? -value : value);
			p = q;
		}
	}
	if (end != NULL) {
		*end = (char*)p;
	}

	static const double Powers[] = { 1e1, 1e2, 1e4, 1e8, 1e16, 1e32, 1e64, 1e128, 1e256 };

	double result = (double)mantissa;
	if (mantissa != 0 && exponent != 0) {
		int isSmall = (exponent < 0);
		unsigned int remaining = (unsigned int)(isSmall ? -exponent : exponent);
		if (remaining > 400) {
			remaining = 400;
		}
		if (remaining <= 22) {
			/* Such power is exact, so there is only one rounding */
			double power = 1.0;
			for (int i = 0; remaining != 0; i++, remaining >>= 1) {
				if (remaining & 1) {
					power *= Powers[i];
				}
			}
			result = (isSmall ? result / power : result * power);
		} else {
			for (int i = 0; remaining != 0; i++, remaining >>= 1) {
				if (remaining & 1) {
					result = (isSmall ? result / Powers[i] : result * Powers[i]);
				}
			}
		}
		if (result == 0.0 || result > 1.7976931348623157e308) {
			errno = ERANGE;
		}
	}
	return (isNegative ? -result : result);
}

float strtof(const char* restrict s, char** restrict end)
{
	return (float)strtod(s, end);
}

long double strtold(const char* restrict s, char** restrict end)
{
	return strtod(s, end);
}

/*
	Memory functions of nxdk go byte by byte, which is where the software renderer would spend most of the time
*/

void* memcpy(void* restrict dst, const void* restrict src, size_t n)
{
	void* d = dst;
	size_t dwords = n >> 2, bytes = n & 3;
	__asm__ __volatile__ ("rep movsl" : "+D"(d), "+S"(src), "+c"(dwords) : : "memory");
	__asm__ __volatile__ ("rep movsb" : "+D"(d), "+S"(src), "+c"(bytes) : : "memory");
	return dst;
}

void* memmove(void* dst, const void* src, size_t n)
{
	if ((size_t)dst - (size_t)src >= n) {
		return memcpy(dst, src, n);
	}

	/* The destination starts inside the source, so it has to be copied from the end */
	char* d = (char*)dst + n - 1;
	const char* s = (const char*)src + n - 1;
	size_t dwords = n >> 2, bytes = n & 3;
	__asm__ __volatile__ (
		"std\n\t"
		"rep movsb\n\t"
		"subl $3, %%edi\n\t"
		"subl $3, %%esi\n\t"
		"movl %3, %%ecx\n\t"
		"rep movsl\n\t"
		"cld"
		: "+D"(d), "+S"(s), "+c"(bytes) : "r"(dwords) : "memory", "cc");
	return dst;
}

void* memset(void* dst, int value, size_t n)
{
	void* d = dst;
	size_t dwords = n >> 2, bytes = n & 3;
	unsigned int pattern = (unsigned char)value * 0x01010101u;
	__asm__ __volatile__ ("rep stosl" : "+D"(d), "+c"(dwords) : "a"(pattern) : "memory");
	__asm__ __volatile__ ("rep stosb" : "+D"(d), "+c"(bytes) : "a"(pattern) : "memory");
	return dst;
}

typedef unsigned int __attribute__((may_alias, aligned(1))) UnalignedDword;

int memcmp(const void* a, const void* b, size_t n)
{
	const unsigned char* x = (const unsigned char*)a;
	const unsigned char* y = (const unsigned char*)b;
	while (n >= 4 && *(const UnalignedDword*)x == *(const UnalignedDword*)y) {
		x += 4;
		y += 4;
		n -= 4;
	}
	for (; n > 0; x++, y++, n--) {
		if (*x != *y) {
			return (*x < *y ? -1 : 1);
		}
	}
	return 0;
}
