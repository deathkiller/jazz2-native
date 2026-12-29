#include "FileSystem.h"
#include "FileStream.h"
#include "MemoryStream.h"
#include "../CommonWindows.h"
#include "../Asserts.h"
#include "../Environment.h"
#include "../Utf8.h"
#include "../Containers/DateTime.h"
#include "../Containers/SmallVector.h"
#include "../Containers/StringConcatenable.h"

#if defined(DEATH_TARGET_WINDOWS)
#	include <fileapi.h>
#	include <shellapi.h>
#	include <shlobj.h>
#	if defined(DEATH_TARGET_WINDOWS_RT)
#		include <winrt/Windows.Foundation.h>
#		include <winrt/Windows.Storage.h>
#		include <winrt/Windows.System.h>
#	endif
#else
#	include <cerrno>
#	include <cstdio>
#	include <cstring>
#	if defined(DEATH_TARGET_N64)
		// libdragon's newlib carries no <dirent.h> at all (its <sys/dirent.h> is the stub that refuses the
		// include), the directory API it has instead is its own <dir.h>, adapted back into the POSIX surface
		// this file is written against right below the includes
#		include <dir.h>
#	elif !defined(DEATH_TARGET_PS2)
		// The PS2 has a <dirent.h>, but the calls behind it cannot answer for every device the console
		// mounts - so it is left out and the same POSIX surface is adapted onto `fio` below instead
#		include <dirent.h>
#	endif
#	include <fcntl.h>
#	if !defined(DEATH_TARGET_PS3) && !defined(DEATH_TARGET_AMIGAOS) && !defined(DEATH_TARGET_AMIGAOS4) && \
		!defined(DEATH_TARGET_MORPHOS) && !defined(DEATH_TARGET_DOS)
#		include <ftw.h>
#	endif
#	include <limits.h>
#	include <pwd.h>
#	include <strings.h>
#	include <sys/stat.h>
#	include <unistd.h>
#	if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
#		include <sys/mman.h>
#	endif
#	if defined(DEATH_TARGET_ANDROID)
#		include "AndroidAssetStream.h"
#	endif
#	if defined(DEATH_TARGET_SWITCH)
#		include <alloca.h>
#	endif
#	if defined(DEATH_TARGET_UNIX)
#		include <sys/wait.h>
#	endif
#	if defined(DEATH_TARGET_APPLE)
#		include <copyfile.h>
		// The two headers <objc/objc-runtime.h> wraps on macOS, the iOS SDK only has these two
#		include <objc/message.h>
#		include <objc/runtime.h>
#		include <mach-o/dyld.h>
#	elif defined(DEATH_TARGET_EMSCRIPTEN)
#		include <emscripten/emscripten.h>
#	elif defined(__FreeBSD__)
#		include <sys/types.h>
#		include <sys/sysctl.h>
#	elif defined(__linux__)
#		include <sys/sendfile.h>
#	endif
#endif

#if defined(DEATH_TARGET_EMSCRIPTEN)
EM_JS_DEPS(deathFileSystem, "$FS");
#endif

#if defined(DEATH_TARGET_N64)
// The POSIX face of libdragon's own directory API: dir_findfirst()/dir_findnext() walk by PATH rather
// than by handle, so the handle here is the remembered path plus one entry of read-ahead - the lookahead
// is what turns "0 entries / -1 done" into readdir()'s "entry / nullptr" without losing the distinction
// between an empty directory (opendir() succeeds, readdir() has nothing) and a missing one (opendir()
// fails with dir_findfirst()'s errno). DT_REG/DT_DIR carry libdragon's values (1/2) since they arrive
// straight from dir_t, DT_LNK gets a value nothing ever reports, because nothing libdragon mounts has
// symbolic links.
struct dirent
{
	char d_name[256];
	int d_type;
};
#define DT_LNK 3

struct DIR
{
	char path[1024];
	dir_t entry;
	int nextResult;
	struct dirent current;
};

static DIR* opendir(const char* path)
{
	std::size_t pathLength = strlen(path);
	if (pathLength >= sizeof(DIR::path)) {
		errno = ENAMETOOLONG;
		return nullptr;
	}
	DIR* d = new DIR();
	std::memcpy(d->path, path, pathLength + 1);
	d->nextResult = dir_findfirst(d->path, &d->entry);
	if (d->nextResult < -1) {
		// -1 is an existing directory with nothing in it; anything below that is a real error, and
		// dir_findfirst() has already set errno for it
		delete d;
		return nullptr;
	}
	return d;
}

static struct dirent* readdir(DIR* d)
{
	if (d->nextResult != 0) {
		return nullptr;
	}
	std::memcpy(d->current.d_name, d->entry.d_name, sizeof(d->current.d_name));
	d->current.d_type = d->entry.d_type;
	d->nextResult = dir_findnext(d->path, &d->entry);
	return &d->current;
}

static int closedir(DIR* d)
{
	delete d;
	return 0;
}
#endif

#if defined(DEATH_TARGET_PS2)
// The POSIX face of PS2SDK's `fio` directory API, for the same reason the N64 has one above: what
// <dirent.h> would have provided cannot answer for every device this console mounts. newlib's opendir() is
// built on open(), and `bdmfs_fatfs` - an SD card in an MX4SIO adapter - passes that straight to FatFs
// `f_open()`, which rejects a directory. Nobody sees an error, only a card that reads as carrying nothing.
// `dopen`/`dread`/`dclose` reach `f_opendir()` instead, through the same `ioman`, and the disc's `cdfs`
// implements them too - so one path serves both devices. (PS2SDK marks `fioDread()` "unstable": it does not
// suspend interrupts around its DMA. It is the only directory API the card answers at all, and it is paid
// on a handful of entries at load time rather than anywhere hot.)
#define NEWLIB_PORT_AWARE
extern "C" {
#include <fileio.h>
}

// Only this file ever sets or reads them, so the values are just the usual ones
#define DT_DIR 4
#define DT_REG 8
#define DT_LNK 10

struct dirent
{
	char d_name[256];
	int d_type;
};

struct DIR
{
	int dd;
	struct dirent current;
};

static DIR* opendir(const char* path)
{
	// FatFs accepts a volume root written either way, but rejects a deeper path that ends in a separator -
	// its segmenter runs once more after the trailing one and refuses the empty name it gets. Every caller
	// here builds paths by concatenation, so trimming it is what makes the two agree.
	char trimmed[1024];
	std::size_t pathLength = std::strlen(path);
	if (pathLength >= sizeof(trimmed)) {
		errno = ENAMETOOLONG;
		return nullptr;
	}
	while (pathLength > 1 && (path[pathLength - 1] == '/' || path[pathLength - 1] == '\\') &&
			path[pathLength - 2] != ':') {
		pathLength--;
	}
	std::memcpy(trimmed, path, pathLength);
	trimmed[pathLength] = '\0';

	const int dd = fioDopen(trimmed);
	if (dd < 0) {
		errno = ENOENT;
		return nullptr;
	}

	DIR* d = new DIR();
	d->dd = dd;
	return d;
}

static struct dirent* readdir(DIR* d)
{
	io_dirent_t entry;
	std::memset(&entry, 0, sizeof(entry));
	if (fioDread(d->dd, &entry) <= 0) {
		return nullptr;
	}

	std::size_t nameLength = std::strlen(entry.name);
	if (nameLength >= sizeof(dirent::d_name)) {
		nameLength = sizeof(dirent::d_name) - 1;
	}
	std::memcpy(d->current.d_name, entry.name, nameLength);
	d->current.d_name[nameLength] = '\0';

	// Which spelling arrives depends on the driver: the IOP's own `iox_stat.h` bits (FIO_S_IFDIR 0x1000)
	// are what a driver fills a dirent with, while the EE glue elsewhere reads the older FIO_SO_* layout
	// (FIO_SO_IFDIR 0x0020). The two cannot simply be OR-ed together - 0x0020 is FIO_S_IRGRP in the newer
	// layout, so a plain file readable by its group would read as a directory - but they can be told apart
	// first, because each carries its file type in a field the other leaves clear: FIO_S_IFMT is 0xF000 and
	// FIO_SO_IFMT is 0x0038. Anything that fills in neither is not a directory.
	const std::uint32_t mode = (std::uint32_t)entry.stat.mode;
	bool isDirectory;
	if ((mode & 0xF000) != 0) {
		isDirectory = ((mode & 0xF000) == 0x1000);
	} else {
		isDirectory = ((mode & 0x0038) == 0x0020);
	}
	d->current.d_type = (isDirectory ? DT_DIR : DT_REG);
	return &d->current;
}

static int closedir(DIR* d)
{
	fioDclose(d->dd);
	delete d;
	return 0;
}
#endif

using namespace Death::Containers;
using namespace Death::Containers::Literals;

namespace Death { namespace IO {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

#if defined(DEATH_TARGET_WINDOWS)
	const char* __GetWin32ErrorSuffix(DWORD error);

	// NT API declarations for NtQueryDirectoryFile() function
	typedef LONG NTSTATUS;

	typedef struct _IO_STATUS_BLOCK {
		union {
			NTSTATUS Status;
			PVOID Pointer;
		};
		ULONG_PTR Information;
	} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

	typedef struct _FILE_FULL_DIR_INFORMATION {
		ULONG NextEntryOffset;
		ULONG FileIndex;
		LARGE_INTEGER CreationTime;
		LARGE_INTEGER LastAccessTime;
		LARGE_INTEGER LastWriteTime;
		LARGE_INTEGER ChangeTime;
		LARGE_INTEGER EndOfFile;
		LARGE_INTEGER AllocationSize;
		ULONG FileAttributes;
		ULONG FileNameLength;
		ULONG EaSize;
		WCHAR FileName[1];
	} FILE_FULL_DIR_INFORMATION, *PFILE_FULL_DIR_INFORMATION;

	// Same layout as FILE_FULL_DIR_INFORMATION up to EaSize
	typedef struct _FILE_ID_FULL_DIR_INFORMATION {
		ULONG NextEntryOffset;
		ULONG FileIndex;
		LARGE_INTEGER CreationTime;
		LARGE_INTEGER LastAccessTime;
		LARGE_INTEGER LastWriteTime;
		LARGE_INTEGER ChangeTime;
		LARGE_INTEGER EndOfFile;
		LARGE_INTEGER AllocationSize;
		ULONG FileAttributes;
		ULONG FileNameLength;
		ULONG EaSize;
		LARGE_INTEGER FileId;
		WCHAR FileName[1];
	} FILE_ID_FULL_DIR_INFORMATION, *PFILE_ID_FULL_DIR_INFORMATION;

	typedef enum _FILE_INFORMATION_CLASS {
		FileInformationClassUnset = 0,
		FileFullDirectoryInformation = 2,
		FileIdFullDirectoryInformation = 38
	} FILE_INFORMATION_CLASS, *PFILE_INFORMATION_CLASS;

	constexpr NTSTATUS StatusNoMoreFiles = NTSTATUS(0x80000006);
	constexpr NTSTATUS StatusNoSuchFile = NTSTATUS(0xC000000F);

	typedef NTSTATUS (WINAPI *_NtQueryDirectoryFile)(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext,
		PIO_STATUS_BLOCK IoStatusBlock, PVOID FileInformation, ULONG Length, FILE_INFORMATION_CLASS FileInformationClass,
		BOOLEAN ReturnSingleEntry, PVOID FileName, BOOLEAN RestartScan);

	static _NtQueryDirectoryFile NtQueryDirectoryFile = nullptr;
#else
	const char* __GetUnixErrorSuffix(std::int32_t error);
#endif

	namespace
	{
		static std::size_t GetPathRootLength(StringView path)
		{
			if (path.empty()) return 0;

#if defined(DEATH_TARGET_WINDOWS)
			constexpr StringView ExtendedPathPrefix = "\\\\?\\"_s;
			constexpr StringView UncExtendedPathPrefix = "\\\\?\\UNC\\"_s;

			std::size_t i = 0;
			std::size_t pathLength = path.size();
			std::size_t volumeSeparatorLength = 2;		// Length to the colon "C:"
			std::size_t uncRootLength = 2;				// Length to the start of the server name "\\"

			bool extendedSyntax = path.hasPrefix(ExtendedPathPrefix);
			bool extendedUncSyntax = path.hasPrefix(UncExtendedPathPrefix);
			if (extendedSyntax) {
				// Shift the position we look for the root from to account for the extended prefix
				if (extendedUncSyntax) {
					// "\\" -> "\\?\UNC\"
					uncRootLength = UncExtendedPathPrefix.size();
				} else {
					// "C:" -> "\\?\C:"
					volumeSeparatorLength += ExtendedPathPrefix.size();
				}
			}

			if ((!extendedSyntax || extendedUncSyntax) && (path[0] == '/' || path[0] == '\\')) {
				// UNC or simple rooted path (e.g., "\foo", NOT "\\?\C:\foo")
				i = 1;
				if (extendedUncSyntax || (pathLength > 1 && (path[1] == '/' || path[1] == '\\'))) {
					// UNC ("\\?\UNC\" or "\\"), scan past the next two directory separators at most (e.g., "\\?\UNC\Server\Share" or "\\Server\Share\")
					i = uncRootLength;
					std::int32_t n = 2;	// Maximum separators to skip
					while (i < pathLength && ((path[i] != '/' && path[i] != '\\') || --n > 0)) {
						i++;
					}
					// Keep the last path separator as part of root prefix
					if (i < pathLength && (path[i] == '/' || path[i] == '\\')) {
						i++;
					}
				}
			} else if (pathLength >= volumeSeparatorLength && path[volumeSeparatorLength - 1] == ':') {
				// Path is at least longer than where we expect a colon and has a colon ("\\?\A:", "A:")
				// If the colon is followed by a directory separator, move past it
				i = volumeSeparatorLength;
				if (pathLength >= volumeSeparatorLength + 1 && (path[volumeSeparatorLength] == '/' || path[volumeSeparatorLength] == '\\')) {
					i++;
				}
			}
			
			return i;
#else
#	if defined(DEATH_TARGET_ANDROID)
			if (path.hasPrefix(AndroidAssetStream::Prefix)) {
				return AndroidAssetStream::Prefix.size();
			}
#	elif defined(DEATH_TARGET_SWITCH) || defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_PS2) || \
			defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_VITA) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_XBOX360)
			// Switch and 3DS mount points: romfs:, sdmc:, etc.
			// Wii U mount points: fs: (wut's devoptab, with "/vol/external01" and "/vol/content" under it)
			// N64 mount points: rom:, eeprom:, sd:, etc.
			// PS2 mount points: cdfs:, cdrom0:, mc0:, mass:, host:, etc.
			// PSP mount points: ms0:, ef0:, disc0:, umd0:, host0:, flash0:, etc.
			// Xbox 360 mount points: sda:, uda:, etc. (libfat of libxenon)
			// Vita mount points: app0:, ux0:, os0:, vs0:, ur0:, sa0:, tm0:, etc.
#		if defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_PS2) || defined(DEATH_TARGET_PSP)
			// "eeprom", "flash0" and "cdrom0" are one character longer than anything the other platforms mount
			constexpr std::size_t MaxMountPointLength = 6;
#		else
			// "romfs" is the longest name there
			constexpr std::size_t MaxMountPointLength = 5;
#		endif
#		if defined(DEATH_TARGET_WIIU)
			// On the console, "fs:/vol" is no directory that stat() or mkdir() can reach, only the devices mounted
			// under it are ("fs:/vol/external01", "fs:/vol/content"). So the device is part of the root, otherwise
			// CreateDirectories() tries to create "fs:/vol" and fails. Cemu does report "fs:/vol", which hid it.
			if (path.hasPrefix("fs:/vol/"_s)) {
				std::size_t i = sizeof("fs:/vol/") - 1;
				while (i < path.size() && path[i] != '/' && path[i] != '\\') {
					i++;
				}
				if (i < path.size()) {
					i++;
				}
				return i;
			}
#		endif
			// The colon comes after the name, so for the longest one it is at index MaxMountPointLength - with
			// the bound exclusive, "romfs:" was taken for a relative path and GetAbsolutePath() failed on it
			for (std::size_t i = 0; i <= MaxMountPointLength && i < path.size(); i++) {
				char c = path.data()[i];
				if (c == ':') {
					if (i + 1 < path.size() && (path.data()[i + 1] == '/' || path.data()[i + 1] == '\\')) {
						return i + 2;
					}
					return i + 1;
				}
				if (!((c >= 'a' && c <= 'z') ||
				      (c >= 'A' && c <= 'Z') ||
				      (c >= '0' && c <= '9'))) {
					break;
				}
			}
#	elif defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_AMIGAOS4) || defined(DEATH_TARGET_MORPHOS)
			// AmigaDOS roots a path at a volume, device or assign name followed by a colon ("Work:Games",
			// "Ram Disk:", "LIBS:"), and the colon IS the whole root - there is no separator after it, so
			// "Work:Games" is already absolute. The name is not restricted to the alphanumerics the console
			// mount points above are (a space is ordinary in one), so the scan runs to the first colon and
			// stops at the first '/', which cannot appear in a name. A bare ':' names the current volume's
			// root, which the same rule already covers.
			for (std::size_t i = 0; i < path.size(); i++) {
				char c = path.data()[i];
				if (c == ':') {
					return i + 1;
				}
				if (c == '/' || c == '\\') {
					break;
				}
			}
			// A leading slash is not a root here: AmigaDOS spells the parent directory that way, so
			// "/Data" is relative to the current directory rather than to anything above it
			return 0;
#	elif defined(DEATH_TARGET_DOS) || defined(DEATH_TARGET_XBOX)
			// Drive letter, with or without a separator after the colon ("C:/GAMES", "C:GAMES")
			if (path.size() >= 2 && path[1] == ':') {
				return (path.size() >= 3 && (path[2] == '/' || path[2] == '\\') ? 3 : 2);
			}
#	endif
			return (path[0] == '/' || path[0] == '\\' ? 1 : 0);
#endif
		}

		// Adds a part to an absolute path, returns `false` if it isn't a name - ".." removes the last one,
		// but never the root, which isn't always only "/" (e.g., "ms0:/" or "\\?\C:\")
		DEATH_UNUSED static bool AppendPathPart(String& path, StringView part)
		{
			if (part.empty() || part == "."_s) {
				return false;
			}
			if (part == ".."_s) {
				StringView parent = FileSystem::GetDirectoryName(path);
				if (!parent.empty()) {
					path = String{parent};
				}
				return false;
			}
			// CombinePath() would take a name like "D:" for another root
			char last = path[path.size() - 1];
			if (last != '/' && last != '\\') {
				path += StringView{FileSystem::PathSeparator};
			}
			path += part;
			return true;
		}

#if defined(DEATH_TARGET_WINDOWS)
		static bool DeleteDirectoryInternal(ArrayView<wchar_t> path, bool recursive, std::int32_t depth)
		{
			if (recursive) {
				if (path.size() + 3 <= FileSystem::MaxPathLength) {
					if DEATH_UNLIKELY(NtQueryDirectoryFile == nullptr) {
						if (HMODULE hNtdll = ::GetModuleHandle(L"ntdll.dll")) {
							NtQueryDirectoryFile = (_NtQueryDirectoryFile)::GetProcAddress(hNtdll, "NtQueryDirectoryFile");
							DEATH_ASSERT(NtQueryDirectoryFile != nullptr, "NtQueryDirectoryFile() cannot be found", false);
						}
					}

					Array<wchar_t> bufferExtended{NoInit, FileSystem::MaxPathLength};
					std::memcpy(bufferExtended.data(), path.data(), path.size() * sizeof(wchar_t));

					std::size_t bufferOffset = path.size();
					if (bufferExtended[bufferOffset - 1] == L'/' || path[bufferOffset - 1] == L'\\') {
						bufferExtended[bufferOffset - 1] = L'\\';
					} else {
						bufferExtended[bufferOffset] = L'\\';
						bufferOffset++;
					}

					// Remove trailing backslash and open directory
					Array<wchar_t> dirPath{NoInit, bufferOffset};
					std::memcpy(dirPath.data(), bufferExtended.data(), (bufferOffset - 1) * sizeof(wchar_t));
					dirPath[bufferOffset - 1] = L'\0';

#	if defined(DEATH_TARGET_WINDOWS_RT)
					HANDLE hDirectory = ::CreateFileFromAppW(dirPath, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
						nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
#	else
					HANDLE hDirectory = ::CreateFileW(dirPath, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
						nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
#	endif

					if (hDirectory != NULL && hDirectory != INVALID_HANDLE_VALUE) {
						constexpr ULONG BufferSize = 64 * 1024;
						std::uint8_t* buffer = new std::uint8_t[BufferSize];

						while (true) {
							IO_STATUS_BLOCK ioStatus;
							NTSTATUS status = NtQueryDirectoryFile(hDirectory, nullptr, nullptr, nullptr, &ioStatus,
								buffer, BufferSize, FileFullDirectoryInformation, FALSE, nullptr, FALSE);

							if (status < 0) {
								break;
							}

							FILE_FULL_DIR_INFORMATION* entry = reinterpret_cast<FILE_FULL_DIR_INFORMATION*>(buffer);

							while (true) {
								ULONG fileNameLengthInChars = entry->FileNameLength / sizeof(wchar_t);

								// Skip "." and ".."
								if (!((fileNameLengthInChars == 1 && entry->FileName[0] == L'.') ||
									  (fileNameLengthInChars == 2 && entry->FileName[0] == L'.' && entry->FileName[1] == L'.'))) {

									std::memcpy(&bufferExtended[bufferOffset], entry->FileName, entry->FileNameLength);

									if ((entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY) {
										// Don't follow symbolic links
										bool shouldRecurse = ((entry->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != FILE_ATTRIBUTE_REPARSE_POINT);
										if (shouldRecurse) {
											bufferExtended[bufferOffset + fileNameLengthInChars] = L'\0';

											if (depth < 16 && !DeleteDirectoryInternal(bufferExtended.prefix(bufferOffset + fileNameLengthInChars), true, depth + 1)) {
												break;
											}
										} else {
											bufferExtended[bufferOffset + fileNameLengthInChars] = L'\\';
											bufferExtended[bufferOffset + fileNameLengthInChars + 1] = L'\0';
											// Check to see if this is a mount point and unmount it
											// For FILE_ATTRIBUTE_REPARSE_POINT, EaSize contains the reparse point tag
											DWORD reparsePointTag = entry->EaSize;
											if (reparsePointTag == IO_REPARSE_TAG_MOUNT_POINT) {
												// Use full path plus a trailing '\'
												if (!::DeleteVolumeMountPointW(bufferExtended)) {
													// Cannot unmount this mount point
												}
											}

											// RemoveDirectory() on a symbolic link will remove the link itself
#	if defined(DEATH_TARGET_WINDOWS_RT)
											if (!::RemoveDirectoryFromAppW(bufferExtended)) {
#	else
											if (!::RemoveDirectoryW(bufferExtended)) {
#	endif
												DWORD error = ::GetLastError();
												if (error != ERROR_PATH_NOT_FOUND) {
													// Cannot remove symbolic link
												}
											}
										}
									} else {
										bufferExtended[bufferOffset + fileNameLengthInChars] = L'\0';

#	if defined(DEATH_TARGET_WINDOWS_RT)
										::DeleteFileFromAppW(bufferExtended);
#	else
										::DeleteFileW(bufferExtended);
#	endif
									}
								}

								if (entry->NextEntryOffset == 0) {
									break;
								}

								entry = reinterpret_cast<FILE_FULL_DIR_INFORMATION*>(
									reinterpret_cast<std::uint8_t*>(entry) + entry->NextEntryOffset);
							}
						}

						delete[] buffer;
						::CloseHandle(hDirectory);
					}
				}
			}

#	if defined(DEATH_TARGET_WINDOWS_RT)
			return ::RemoveDirectoryFromAppW(path);
#	else
			return ::RemoveDirectoryW(path);
#	endif
		}
#else
		// Not every platform fills in the permission bits of `st_mode`, and the ones that don't have no
		// permission model to expose in the first place: the PS2's cdfs leaves the whole mode except the
		// file type at zero, the Vita's newlib clears `struct stat` and copies only the file type over
		// from SceIoStat, the PSP reports a constant 0444/0555 even for a file it has just created on the
		// memory card, and KOS answers with the bare file type whenever a filesystem has no native stat().
		// Testing S_IRUSR there rejects everything that exists, so on those platforms the file type is all
		// that is tested and a refused access only surfaces when it is actually attempted.
#	if defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_PS2) || \
		defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_VITA) || defined(DEATH_TARGET_WIIU)
		static constexpr bool HasFilePermissions = false;
#	else
		static constexpr bool HasFilePermissions = true;
#	endif

		static bool IsModeReadable(std::uint32_t nativeMode)
		{
			return (!HasFilePermissions || (nativeMode & S_IRUSR) != 0);
		}

		static bool IsModeWritable(std::uint32_t nativeMode)
		{
			return (!HasFilePermissions || (nativeMode & S_IWUSR) != 0);
		}

		static bool IsModeExecutable(std::uint32_t nativeMode)
		{
			// Without permission bits only directories can be answered, and those are always searchable
			return (HasFilePermissions ? (nativeMode & S_IXUSR) != 0 : (nativeMode & S_IFMT) == S_IFDIR);
		}

		// Two platforms cannot answer with ::stat() at all, so everything they report is reconstructed by
		// opening the path instead. On the PS2 cdfs returns 0 for paths that don't exist, filling the
		// structure with the leftovers of an earlier lookup, so its stat() can neither prove that a path
		// exists nor that it doesn't. On the Dreamcast it does detect a missing path, but the mode it
		// reports is KOS's own file type (1 for a file, 2 for a directory) rather than POSIX mode bits and
		// the size is always zero - and its VMU filesystem fails with ENOTDIR for everything below the
		// mount point anyway, which is where every save file lives.
#	if defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_PS2)
		static constexpr bool HasReliableFileStatus = false;
#	else
		static constexpr bool HasReliableFileStatus = true;
#	endif

		/** @brief Describes @p path the same way @cpp ::stat() @ce does, but also on platforms where it can't */
		static bool TryGetFileStatus(const char* path, struct stat& sb, bool followLinks = true)
		{
			if constexpr (HasReliableFileStatus) {
#	if defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_PS3)
				// PSL1GHT's newlib declares no lstat(), which costs nothing: lv2's filesystem has no
				// symbolic links, so following them or not is the same question. libdragon has stat()
				// but no lstat() behind its newlib glue, and no symbolic links either.
				static_cast<void>(followLinks);
				return (::stat(path, &sb) == 0);
#	else
				return ((followLinks ? ::stat(path, &sb) : ::lstat(path, &sb)) == 0);
#	endif
			} else {
				// Neither platform has symbolic links, so there is nothing to follow or not to follow
				static_cast<void>(followLinks);

				// Opening the path is the one answer that cannot be wrong on either platform, and it is
				// also what tells a file from a directory: the PS2 opens directories as well and describes
				// them correctly through fstat(), while KOS resolves a name without O_DIR as a file only
				std::int32_t fd = ::open(path, O_RDONLY);
				if (fd >= 0) {
					struct stat fb;
					bool isDirectory = (::fstat(fd, &fb) == 0 && (fb.st_mode & S_IFMT) == S_IFDIR);
					// Seeking to the end is used instead of `fb.st_size` because that is one of the fields
					// the Dreamcast leaves at zero
					std::int64_t fileSize = (isDirectory ? 0 : std::int64_t(::lseek(fd, 0, SEEK_END)));
					::close(fd);
					std::memset(&sb, 0, sizeof(sb));
					// These permission bits are invented, which is why `HasFilePermissions` is false here
					sb.st_mode = (isDirectory ? (S_IFDIR | S_IRUSR | S_IXUSR) : (S_IFREG | S_IRUSR | S_IWUSR));
					sb.st_size = fileSize;
					return true;
				}
				if (DIR* d = ::opendir(path)) {
					::closedir(d);
					std::memset(&sb, 0, sizeof(sb));
					sb.st_mode = S_IFDIR | S_IRUSR | S_IXUSR;
					return true;
				}
				return false;
			}
		}

		static FileSystem::Permission NativeModeToEnum(std::uint32_t nativeMode)
		{
			FileSystem::Permission mode = FileSystem::Permission::None;

			if (IsModeReadable(nativeMode))
				mode |= FileSystem::Permission::Read;
			if (IsModeWritable(nativeMode))
				mode |= FileSystem::Permission::Write;
			if (IsModeExecutable(nativeMode))
				mode |= FileSystem::Permission::Execute;

			return mode;
		}

		static std::uint32_t AddPermissionsToCurrent(std::uint32_t currentMode, FileSystem::Permission mode)
		{
			if ((mode & FileSystem::Permission::Read) == FileSystem::Permission::Read)
				currentMode |= S_IRUSR;
			if ((mode & FileSystem::Permission::Write) == FileSystem::Permission::Write)
				currentMode |= S_IWUSR;
			if ((mode & FileSystem::Permission::Execute) == FileSystem::Permission::Execute)
				currentMode |= S_IXUSR;

			return currentMode;
		}

		static std::uint32_t RemovePermissionsFromCurrent(std::uint32_t currentMode, FileSystem::Permission mode)
		{
			if ((mode & FileSystem::Permission::Read) == FileSystem::Permission::Read)
				currentMode &= ~S_IRUSR;
			if ((mode & FileSystem::Permission::Write) == FileSystem::Permission::Write)
				currentMode &= ~S_IWUSR;
			if ((mode & FileSystem::Permission::Execute) == FileSystem::Permission::Execute)
				currentMode &= ~S_IXUSR;

			return currentMode;
		}

#	if !defined(DEATH_TARGET_SWITCH) && !defined(DEATH_TARGET_PS2) && !defined(DEATH_TARGET_PSP) && \
		!defined(DEATH_TARGET_VITA) && !defined(DEATH_TARGET_WII) && !defined(DEATH_TARGET_WIIU) && \
		!defined(DEATH_TARGET_GAMECUBE) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_DREAMCAST) && \
		!defined(DEATH_TARGET_PS3) && !defined(DEATH_TARGET_N64) && !defined(DEATH_TARGET_AMIGAOS) && \
		!defined(DEATH_TARGET_AMIGAOS4) && !defined(DEATH_TARGET_MORPHOS) && !defined(DEATH_TARGET_DOS)
		static std::int32_t DeleteDirectoryInternalCallback(const char* fpath, const struct stat* sb, std::int32_t typeflag, struct FTW* ftwbuf)
		{
			return ::remove(fpath);
		}
#	endif

		static bool DeleteDirectoryInternal(StringView path)
		{
#	if defined(DEATH_TARGET_N64)
			// Nothing libdragon mounts can lose a directory: the ROM's DragonFS is read-only, the EEPROM
			// filesystem is a fixed table of files, and its newlib glue has no rmdir() to walk with anyway
			static_cast<void>(path);
			return false;
#	elif defined(DEATH_TARGET_SWITCH) || defined(DEATH_TARGET_PS2) || defined(DEATH_TARGET_PSP) || \
		defined(DEATH_TARGET_VITA) || defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || \
		defined(DEATH_TARGET_GAMECUBE) || defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_DREAMCAST) || \
		defined(DEATH_TARGET_PS3) || defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_AMIGAOS4) || \
		defined(DEATH_TARGET_MORPHOS) || defined(DEATH_TARGET_DOS)
			// nftw() is missing in libnx, libctru, Vita, libogc, KOS and the PS3's newlib (which has no <ftw.h> at
			// all), and on PSPSDK and PS2SDK it is only declared
			// (there is no implementation behind it), so the walk is done by hand everywhere on the consoles.
			// On the PS2 the declaration is additionally unusable: its callback takes `int` parameters, and
			// `std::int32_t` is `long` on the EE, so the handler below would not even convert to it.
			auto nullTerminatedPath = String::nullTerminatedView(path);
			DIR* d = ::opendir(nullTerminatedPath.data());
			std::int32_t r = -1;
			if (d != nullptr) {
				r = 0;
				struct dirent* p;
				while (r == 0 && (p = ::readdir(d)) != nullptr) {
					if (strcmp(p->d_name, ".") == 0 || strcmp(p->d_name, "..") == 0) {
						continue;
					}

					String fileName = FileSystem::CombinePath(path, p->d_name);
					struct stat sb;
					if (TryGetFileStatus(fileName.data(), sb, false)) { // Don't follow symbolic links
						if (S_ISDIR(sb.st_mode)) {
							DeleteDirectoryInternal(fileName);
						} else {
							r = ::unlink(fileName.data());
						}
					}
				}
				::closedir(d);
			}

			if (r == 0) {
				r = ::rmdir(nullTerminatedPath.data());
			}
			return (r == 0);
#	else
			// Don't follow symbolic links
			return ::nftw(String::nullTerminatedView(path).data(), DeleteDirectoryInternalCallback, 64, FTW_DEPTH | FTW_PHYS) == 0;
#	endif
		}

#	if defined(DEATH_TARGET_UNIX)
		static bool RedirectFileDescriptorToNull(std::int32_t fd)
		{
			if (fd < 0) {
				return false;
			}

			std::int32_t tempfd;
			do {
				tempfd = ::open("/dev/null", O_RDWR | O_NOCTTY);
			} while (tempfd == -1 && errno == EINTR);

			if (tempfd == -1) {
				return false;
			}

			if (tempfd != fd) {
				if (::dup2(tempfd, fd) == -1) {
					::close(tempfd);
					return false;
				}
				if (::close(tempfd) == -1) {
					return false;
				}
			}

			return true;
		}

		static void TryCloseAllFileDescriptors()
		{
			DIR* d = ::opendir("/proc/self/fd/");
			if (d == nullptr) {
				const long fd_max = ::sysconf(_SC_OPEN_MAX);
				long fd;
				for (fd = 0; fd <= fd_max; fd++) {
					::close(fd);
				}
				return;
			}

			std::int32_t dfd = ::dirfd(d);
			struct dirent* ent;
			while ((ent = ::readdir(d)) != nullptr) {
				if (ent->d_name[0] >= '0' && ent->d_name[0] <= '9') {
					const char* p = &ent->d_name[1];
					std::int32_t fd = ent->d_name[0] - '0';
					while (*p >= '0' && *p <= '9') {
						fd = (10 * fd) + *(p++) - '0';
					}
					if (*p || fd == dfd) {
						continue;
					}
					::close(fd);
				}
			}
			::closedir(d);
		}
#	endif
#endif

#if defined(DEATH_TARGET_EMSCRIPTEN)
		EM_JS(int, __asyncjs__MountAsPersistent, (const char* path, int pathLength), {
			return Asyncify.handleSleep(function(callback) {
				var p = UTF8ToString(path, pathLength);

				FS.mkdir(p);
				FS.mount(IDBFS, {}, p);

				FS.syncfs(true, function(error) {
					callback(error ? 0 : 1);
				});
			});
		});
#endif
	}

	class FileSystem::Directory::Impl
	{
		friend class Directory;

	public:
		Impl(StringView path, EnumerationOptions options)
			: _fileNamePart(nullptr), _hasError(false)
#if defined(DEATH_TARGET_WINDOWS)
				, _hDirectory(INVALID_HANDLE_VALUE), _currentEntry(nullptr), _infoClass(FileInformationClassUnset)
#else
#	if defined(DEATH_TARGET_ANDROID)
				, _assetDir(nullptr)
#	endif
				, _dirStream(nullptr)
#endif
		{
			Open(path, options);
		}

		~Impl()
		{
			Close();
		}

		Impl(const Impl&) = delete;
		Impl& operator=(const Impl&) = delete;

		bool Open(StringView path, EnumerationOptions options)
		{
			Close();

			_options = options;
			_path[0] = '\0';
			_hasError = true;
#if defined(DEATH_TARGET_WINDOWS)
			if (!path.empty()) {
				if DEATH_UNLIKELY(NtQueryDirectoryFile == nullptr) {
					if (HMODULE hNtdll = ::GetModuleHandle(L"ntdll.dll")) {
						NtQueryDirectoryFile = (_NtQueryDirectoryFile)::GetProcAddress(hNtdll, "NtQueryDirectoryFile");
						DEATH_ASSERT(NtQueryDirectoryFile != nullptr, "NtQueryDirectoryFile() cannot be found", false);
					}
				}

				// Prepare full path to found files
				if (!SetDirectoryPath(GetAbsolutePath(path), '\\')) {
					return false;
				}

				std::size_t pathLength = (_fileNamePart - _path);
				SmallVector<wchar_t, MAX_PATH + 2> pathW(DefaultInit, pathLength + 2);
				std::int32_t pathLengthW = Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), _path, std::int32_t(pathLength));
				if (pathLengthW > 0 && pathLengthW < MaxPathLength) {
					// Remove trailing backslash for directory handle, but keep it for a drive root:
					// "C:\" is the root, whereas "C:" refers to the per-drive current directory.
					bool isDriveRoot = (pathLengthW == 3 && pathW[1] == L':' && pathW[2] == L'\\');
					if (pathW[pathLengthW - 1] == L'\\' && !isDriveRoot) {
						pathW[pathLengthW - 1] = L'\0';
						pathLengthW--;
					}

#	if defined(DEATH_TARGET_WINDOWS_RT)
					_hDirectory = ::CreateFileFromAppW(pathW.data(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
						nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
#	else
					_hDirectory = ::CreateFileW(pathW.data(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
						nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
#	endif

					if (_hDirectory != INVALID_HANDLE_VALUE) {
						_hasError = false;
						_currentEntry = nullptr;
						_infoClass = FileInformationClassUnset;
						Increment();
						return true;
					}
				}
				// The directory path was already prepared, it must not be returned as an entry
				_path[0] = '\0';
			}
			return false;
#else
			auto nullTerminatedPath = String::nullTerminatedView(path);
			if (!nullTerminatedPath.empty()) {
#	if defined(DEATH_TARGET_ANDROID)
				if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
					// It probably supports only files
					if ((_options & EnumerationOptions::SkipFiles) != EnumerationOptions::SkipFiles) {
						_assetDir = AndroidAssetStream::OpenDirectory(strippedPath);
						if (_assetDir != nullptr) {
							if (!SetDirectoryPath(path, '/')) {
								Close();
								return false;
							}
							_hasError = false;
							Increment();
							return true;
						}
					}
					return false;
				}
#	endif
				_dirStream = ::opendir(nullTerminatedPath.data());
				if (_dirStream != nullptr) {
					String absPath = GetAbsolutePath(path);
					if DEATH_UNLIKELY(absPath.empty()) {
						// The directory is open, so the path as given reaches it - an empty prefix instead put every
						// entry at the root, and the separator check below read in front of the buffer
						absPath = path;
					}
					if (!SetDirectoryPath(absPath, '/')) {
						Close();
						return false;
					}
					_hasError = false;
					Increment();
					return true;
				}
			}
			return false;
#endif
		}

		void Close()
		{
#if defined(DEATH_TARGET_WINDOWS)
			if (_hDirectory != INVALID_HANDLE_VALUE) {
				::CloseHandle(_hDirectory);
				_hDirectory = INVALID_HANDLE_VALUE;
			}
#else
#	if defined(DEATH_TARGET_ANDROID)
			if (_assetDir != nullptr) {
				AndroidAssetStream::CloseDirectory(_assetDir);
				_assetDir = nullptr;
			} else
#	endif
			if (_dirStream != nullptr) {
				::closedir(_dirStream);
				_dirStream = nullptr;
			}
#endif
		}

		void Increment()
		{
#if defined(DEATH_TARGET_WINDOWS)
			if DEATH_UNLIKELY(_hDirectory == INVALID_HANDLE_VALUE) {
				_path[0] = '\0';
				return;
			}

		Retry:
			// If current entry has a next offset, move to it
			if DEATH_UNLIKELY(_currentEntry != nullptr) {
				FILE_FULL_DIR_INFORMATION* entry = reinterpret_cast<FILE_FULL_DIR_INFORMATION*>(_currentEntry);
				if (entry->NextEntryOffset != 0) {
					_currentEntry = reinterpret_cast<std::uint8_t*>(entry) + entry->NextEntryOffset;
				} else {
					_currentEntry = nullptr;
				}
			}

			// If no current entry, query more from directory
			if (_currentEntry == nullptr) {
				// The information class is unset until the first query has shown whether file IDs are supported
				bool isFirstQuery = (_infoClass == FileInformationClassUnset);
				if (isFirstQuery) {
					_infoClass = FileIdFullDirectoryInformation;
				}

				IO_STATUS_BLOCK ioStatus;
				NTSTATUS status = NtQueryDirectoryFile(_hDirectory, nullptr, nullptr, nullptr, &ioStatus,
					_buffer, sizeof(_buffer), _infoClass, FALSE, nullptr, FALSE);

				if (status < 0 && isFirstQuery && status != StatusNoMoreFiles && status != StatusNoSuchFile) {
					// Some file systems (network redirectors, FUSE-style drivers, VM shared folders) don't provide
					// file IDs, and the status they reject the class with varies, so any failure retries without them
					_infoClass = FileFullDirectoryInformation;
					status = NtQueryDirectoryFile(_hDirectory, nullptr, nullptr, nullptr, &ioStatus,
						_buffer, sizeof(_buffer), _infoClass, FALSE, nullptr, TRUE);
				}

				if (status < 0) {
					if (status != StatusNoMoreFiles && status != StatusNoSuchFile) {
						_hasError = true;
					}
					_path[0] = '\0';
					return;
				}

				_currentEntry = _buffer;
			}

			if DEATH_LIKELY(_currentEntry != nullptr) {
				FILE_FULL_DIR_INFORMATION* entry = reinterpret_cast<FILE_FULL_DIR_INFORMATION*>(_currentEntry);
				const wchar_t* fileName = GetCurrentFileName();
				ULONG fileNameLengthInChars = entry->FileNameLength / sizeof(wchar_t);

				// Skip "." and ".." and apply filters
				if ((fileNameLengthInChars == 1 && fileName[0] == L'.') ||
					(fileNameLengthInChars == 2 && fileName[0] == L'.' && fileName[1] == L'.')) {
					goto Retry;
				}

				bool isDirectory = (entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY;
				if (((_options & EnumerationOptions::SkipDirectories) == EnumerationOptions::SkipDirectories && isDirectory) ||
					((_options & EnumerationOptions::SkipFiles) == EnumerationOptions::SkipFiles && !isDirectory)) {
					goto Retry;
				}

				Utf8::FromUtf16(_fileNamePart, std::int32_t(sizeof(_path) - (_fileNamePart - _path)), fileName, fileNameLengthInChars);
				// Write terminating NULL in case the string was longer and did not fit into the array
				_path[sizeof(_path) - 1] = '\0';
			} else {
				_path[0] = '\0';
			}
#else
#	if defined(DEATH_TARGET_ANDROID)
			// It does not return directory names
			if (_assetDir != nullptr) {
				std::size_t charsLeft = sizeof(_path) - (_fileNamePart - _path) - 1;
				while (true) {
					const char* assetName = AndroidAssetStream::GetNextFileName(_assetDir);
					if DEATH_UNLIKELY(assetName == nullptr) {
						_path[0] = '\0';
						return;
					}
					std::size_t fileNameLength = std::strlen(assetName);
					if DEATH_LIKELY(fileNameLength <= charsLeft) {
						std::memcpy(_fileNamePart, assetName, fileNameLength + 1);
						return;
					}
					// Path is too long, skip this file
				}
			}
#	endif
			if DEATH_UNLIKELY(_dirStream == nullptr) {
				_path[0] = '\0';
				return;
			}

			struct dirent* entry;
		Retry:
			errno = 0;
			entry = ::readdir(_dirStream);
			if DEATH_UNLIKELY(entry == nullptr && errno != 0) {
				_hasError = true;
			}
			if DEATH_LIKELY(entry != nullptr) {
				if (entry->d_name[0] == L'.' && (entry->d_name[1] == L'\0' || (entry->d_name[1] == L'.' && entry->d_name[2] == L'\0'))) {
					goto Retry;
				}

#	if defined(DEATH_TARGET_VITA)
				if ((_options & EnumerationOptions::SkipDirectories) == EnumerationOptions::SkipDirectories && SCE_S_ISDIR(entry->d_stat.st_mode))
					goto Retry;
				if ((_options & EnumerationOptions::SkipFiles) == EnumerationOptions::SkipFiles && SCE_S_ISREG(entry->d_stat.st_mode))
					goto Retry;
				if ((_options & EnumerationOptions::SkipSpecial) == EnumerationOptions::SkipSpecial && !SCE_S_ISDIR(entry->d_stat.st_mode) && !SCE_S_ISREG(entry->d_stat.st_mode) && !SCE_S_ISLNK(entry->d_stat.st_mode))
					goto Retry;
#	else
				if ((_options & EnumerationOptions::SkipDirectories) == EnumerationOptions::SkipDirectories && entry->d_type == DT_DIR)
					goto Retry;
#		if !defined(DEATH_TARGET_EMSCRIPTEN)
				if ((_options & EnumerationOptions::SkipFiles) == EnumerationOptions::SkipFiles && entry->d_type == DT_REG)
					goto Retry;
				if ((_options & EnumerationOptions::SkipSpecial) == EnumerationOptions::SkipSpecial && entry->d_type != DT_DIR && entry->d_type != DT_REG && entry->d_type != DT_LNK)
					goto Retry;
#		else
				// Emscripten doesn't set DT_REG for files, so we treat everything that's not a DT_DIR as a file. SkipSpecial has no effect here.
				if ((_options & EnumerationOptions::SkipFiles) == EnumerationOptions::SkipFiles && entry->d_type != DT_DIR)
					goto Retry;
#		endif
#	endif
				std::size_t charsLeft = sizeof(_path) - (_fileNamePart - _path) - 1;
#	if defined(__FreeBSD__)
				std::size_t fileNameLength = entry->d_namlen;
#	else
				std::size_t fileNameLength = std::strlen(entry->d_name);
#	endif
				if DEATH_UNLIKELY(fileNameLength > charsLeft) {
					// Path is too long, skip this file
					goto Retry;
				}
				std::memcpy(_fileNamePart, entry->d_name, fileNameLength);
				_fileNamePart[fileNameLength] = '\0';
			} else {
				_path[0] = '\0';
			}
#endif
		}

		bool TryGetEntryInfo(EntryInfo& info) const
		{
			if (_path[0] == '\0') {
				return false;
			}
#if defined(DEATH_TARGET_WINDOWS)
			if (_currentEntry == nullptr) {
				return false;
			}

			const FILE_FULL_DIR_INFORMATION* entry = reinterpret_cast<const FILE_FULL_DIR_INFORMATION*>(_currentEntry);
			info.Size = ((entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? 0 : entry->EndOfFile.QuadPart);
			info.CreationTime = FromNtTime(entry->CreationTime);
			info.LastModificationTime = FromNtTime(entry->LastWriteTime);
			info.FileId = (_infoClass == FileIdFullDirectoryInformation
				? std::uint64_t(reinterpret_cast<const FILE_ID_FULL_DIR_INFORMATION*>(_currentEntry)->FileId.QuadPart)
				: 0);
			// EaSize holds the reparse tag for reparse points
			info.ReparseTag = ((entry->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ? entry->EaSize : 0);

			EntryAttributes attributes = EntryAttributes::None;
			if (entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) attributes |= EntryAttributes::Directory;
			if (entry->FileAttributes & FILE_ATTRIBUTE_READONLY) attributes |= EntryAttributes::ReadOnly;
			if (entry->FileAttributes & FILE_ATTRIBUTE_HIDDEN) attributes |= EntryAttributes::Hidden;
			if (entry->FileAttributes & FILE_ATTRIBUTE_SYSTEM) attributes |= EntryAttributes::System;
			if (entry->FileAttributes & FILE_ATTRIBUTE_ARCHIVE) attributes |= EntryAttributes::Archive;
			if (entry->FileAttributes & FILE_ATTRIBUTE_COMPRESSED) attributes |= EntryAttributes::Compressed;
			if (entry->FileAttributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) {
				attributes |= EntryAttributes::Placeholder;
			}
			if (entry->FileAttributes & FILE_ATTRIBUTE_DEVICE) attributes |= EntryAttributes::Special;
			switch (info.ReparseTag) {
				case IO_REPARSE_TAG_SYMLINK:
				case IO_REPARSE_TAG_MOUNT_POINT:
				case 0xA000001D /*IO_REPARSE_TAG_LX_SYMLINK*/:
					attributes |= EntryAttributes::SymbolicLink;
					break;
				case 0x80000023 /*IO_REPARSE_TAG_AF_UNIX*/:
				case 0x80000024 /*IO_REPARSE_TAG_LX_FIFO*/:
				case 0x80000025 /*IO_REPARSE_TAG_LX_CHR*/:
				case 0x80000026 /*IO_REPARSE_TAG_LX_BLK*/:
					attributes |= EntryAttributes::Special;
					break;
			}
			info.Attributes = attributes;
			return true;
#elif defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_ANDROID)
			if (_dirStream == nullptr) {
				return false;
			}

			struct stat sb;
			if (::fstatat(::dirfd(_dirStream), _fileNamePart, &sb, AT_SYMLINK_NOFOLLOW) != 0) {
				return false;
			}

			info.Size = (S_ISREG(sb.st_mode) ? std::int64_t(sb.st_size) : 0);
#	if defined(DEATH_TARGET_APPLE)
			info.CreationTime = DateTime::FromUnixMilliseconds(std::int64_t(sb.st_birthtimespec.tv_sec) * 1000 + sb.st_birthtimespec.tv_nsec / 1000000);
			info.LastModificationTime = DateTime::FromUnixMilliseconds(std::int64_t(sb.st_mtimespec.tv_sec) * 1000 + sb.st_mtimespec.tv_nsec / 1000000);
#	else
			info.CreationTime = DateTime();
			info.LastModificationTime = DateTime::FromUnixMilliseconds(std::int64_t(sb.st_mtim.tv_sec) * 1000 + sb.st_mtim.tv_nsec / 1000000);
#	endif
			info.FileId = std::uint64_t(sb.st_ino);
			info.ReparseTag = 0;

			EntryAttributes attributes = EntryAttributes::None;
			if (S_ISDIR(sb.st_mode)) {
				attributes |= EntryAttributes::Directory;
			} else if (S_ISLNK(sb.st_mode)) {
				attributes |= EntryAttributes::SymbolicLink;
				// A link to a directory is a directory too, the same as a junction or a directory symlink on Windows
				struct stat targetSb;
				if (::fstatat(::dirfd(_dirStream), _fileNamePart, &targetSb, 0) == 0 && S_ISDIR(targetSb.st_mode)) {
					attributes |= EntryAttributes::Directory;
				}
			} else if (!S_ISREG(sb.st_mode)) {
				attributes |= EntryAttributes::Special;
			}
			if ((sb.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0) {
				attributes |= EntryAttributes::ReadOnly;
			}
			if (_fileNamePart[0] == '.') {
				attributes |= EntryAttributes::Hidden;
			}
			info.Attributes = attributes;
			return true;
#else
			static_cast<void>(info);
			return false;
#endif
		}

	private:
		EnumerationOptions _options;
		char _path[MaxPathLength];
		char* _fileNamePart;
		bool _hasError;
#if defined(DEATH_TARGET_WINDOWS)
		HANDLE _hDirectory;
		std::uint8_t _buffer[64 * 1024];
		std::uint8_t* _currentEntry;
		FILE_INFORMATION_CLASS _infoClass;

		const wchar_t* GetCurrentFileName() const
		{
			return (_infoClass == FileIdFullDirectoryInformation
				? reinterpret_cast<const FILE_ID_FULL_DIR_INFORMATION*>(_currentEntry)->FileName
				: reinterpret_cast<const FILE_FULL_DIR_INFORMATION*>(_currentEntry)->FileName);
		}

		static DateTime FromNtTime(const LARGE_INTEGER& value)
		{
			// Zero means the file system doesn't keep the time
			if (value.QuadPart <= 0) {
				return {};
			}
			FILETIME fileTime;
			fileTime.dwLowDateTime = value.LowPart;
			fileTime.dwHighDateTime = DWORD(value.HighPart);
			return DateTime(fileTime);
		}
#else
#	if defined(DEATH_TARGET_ANDROID)
		AAssetDir* _assetDir;
#	endif
		DIR* _dirStream;
#endif

		bool SetDirectoryPath(StringView directoryPath, char separator)
		{
			std::size_t pathLength = directoryPath.size();
			if (pathLength == 0 || pathLength + 2 >= sizeof(_path)) {
				_path[0] = '\0';
				return false;
			}
			std::memcpy(_path, directoryPath.data(), pathLength);
			if (_path[pathLength - 1] == '/' || _path[pathLength - 1] == '\\') {
				_path[pathLength - 1] = separator;
				_path[pathLength] = '\0';
				_fileNamePart = _path + pathLength;
			} else {
				_path[pathLength] = separator;
				_path[pathLength + 1] = '\0';
				_fileNamePart = _path + pathLength + 1;
			}
			return true;
		}
	};

	class FileSystem::Directory::Proxy
	{
		friend class Directory;

	public:
		Containers::StringView operator*() const & noexcept;

	private:
		explicit Proxy(Containers::StringView path);

		Containers::String _path;
	};

	FileSystem::Directory::Directory() noexcept
	{
	}

	FileSystem::Directory::Directory(StringView path, EnumerationOptions options)
		: _impl(std::make_shared<Impl>(path, options))
	{
	}

	FileSystem::Directory::~Directory()
	{
	}

	FileSystem::Directory::Directory(const Directory& other)
		: _impl(other._impl)
	{
	}

	FileSystem::Directory::Directory(Directory&& other) noexcept
		: _impl(Death::move(other._impl))
	{
	}

	FileSystem::Directory& FileSystem::Directory::operator=(const Directory& other)
	{
		_impl = other._impl;
		return *this;
	}

	FileSystem::Directory& FileSystem::Directory::operator=(Directory&& other) noexcept
	{
		_impl = Death::move(other._impl);
		return *this;
	}

	StringView FileSystem::Directory::operator*() const & noexcept
	{
		return _impl->_path;
	}

	FileSystem::Directory& FileSystem::Directory::operator++()
	{
		_impl->Increment();
		return *this;
	}

	FileSystem::Directory::Proxy FileSystem::Directory::operator++(int)
	{
		Proxy p{**this};
		++*this;
		return p;
	}

	bool FileSystem::Directory::operator==(const Directory& other) const
	{
		bool isEnd1 = (_impl == nullptr || _impl->_path[0] == '\0');
		bool isEnd2 = (other._impl == nullptr || other._impl->_path[0] == '\0');
		if (isEnd1 || isEnd2) {
			return (isEnd1 && isEnd2);
		}
		return (_impl == other._impl);
	}

	bool FileSystem::Directory::operator!=(const Directory& other) const
	{
		return !(*this == other);
	}

	bool FileSystem::Directory::TryGetEntryInfo(EntryInfo& info) const
	{
		info = EntryInfo{};
		return (_impl != nullptr && _impl->TryGetEntryInfo(info));
	}

	bool FileSystem::Directory::HasError() const noexcept
	{
		return (_impl != nullptr && _impl->_hasError);
	}

	FileSystem::Directory::Proxy::Proxy(StringView path)
		: _path(path)
	{
	}

	StringView FileSystem::Directory::Proxy::operator*() const & noexcept
	{
		return _path;
	}

#if !defined(DEATH_CASE_INSENSITIVE_FILESYSTEM)
	String FileSystem::FindPathCaseInsensitive(StringView path)
	{
		if (path.empty() || Exists(path)) {
			return path;
		}

		DIR* d = nullptr;
		String result = path;
		MutableStringView partialResult = result;
		char* nextPartBegin;

		while (MutableStringView separator = partialResult.findLast('/')) {
			if DEATH_UNLIKELY(separator.begin() == result.begin()) {
				// Nothing left, only first slash of absolute path
				break;
			}

			partialResult = partialResult.prefix(separator.begin());
			separator[0] = '\0';
			d = ::opendir(result.data());
			separator[0] = '/';
			if (d != nullptr) {
				nextPartBegin = separator.end();
				break;
			}
		}

		if (d == nullptr) {
			if (result[0] == '/' || result[0] == '\\') {
				d = ::opendir("/");
				nextPartBegin = result.begin() + 1;
			} else {
				d = ::opendir(".");
				nextPartBegin = result.begin();
			}

			if DEATH_UNLIKELY(d == nullptr) {
				return {};
			}
		}

		while (true) {
			partialResult = result.suffix(nextPartBegin);
			MutableStringView nextSeparator = partialResult.find('/');
			if DEATH_UNLIKELY(nextSeparator.begin() == nextPartBegin) {
				// Skip empty parts
				nextPartBegin = nextSeparator.end();
				continue;
			}

			bool hasNextSeparator = (nextSeparator.begin() != result.end());
			if DEATH_LIKELY(hasNextSeparator) {
				nextSeparator[0] = '\0';
			}

			struct dirent* entry = ::readdir(d);
			while (entry != nullptr) {
				if (::strcasecmp(partialResult.begin(), entry->d_name) == 0) {
#	if defined(__FreeBSD__)
					std::size_t fileNameLength = entry->d_namlen;
#	else
					std::size_t fileNameLength = std::strlen(entry->d_name);
#	endif
					DEATH_DEBUG_ASSERT(partialResult.begin() + fileNameLength == nextSeparator.begin());
					std::memcpy(partialResult.begin(), entry->d_name, fileNameLength);
					::closedir(d);

					nextPartBegin = nextSeparator.end();
					if (!hasNextSeparator || nextPartBegin == result.end()) {
						if (hasNextSeparator) {
							nextSeparator[0] = '/';
						}
						return result;
					}

					d = ::opendir(result.data());
					if DEATH_UNLIKELY(d == nullptr) {
						return {};
					}
					nextSeparator[0] = '/';
					break;
				}

				entry = ::readdir(d);
			}

			if DEATH_UNLIKELY(entry == nullptr) {
				::closedir(d);
				return {};
			}
		}
	}
#endif

	String FileSystem::CombinePath(StringView first, StringView second)
	{
		std::size_t firstSize = first.size();
		std::size_t secondSize = second.size();

		if (secondSize == 0) {
			return first;
		}
		if (firstSize == 0 || GetPathRootLength(second) > 0) {
			return second;
		}

#	if defined(DEATH_TARGET_ANDROID)
		if (first == AndroidAssetStream::Prefix) {
			return first + second;
		}
#	endif

		if (first[firstSize - 1] == '/' || first[firstSize - 1] == '\\') {
			// Path has trailing separator
			return first + second;
		} else {
			// Both paths have no clashing separators
#if defined(DEATH_TARGET_WINDOWS)
			return "\\"_s.join({ first, second });
#else
			return "/"_s.join({ first, second });
#endif
		}
	}

	String FileSystem::CombinePath(ArrayView<const StringView> paths)
	{
		if (paths.empty()) return {};

		std::size_t count = paths.size();
		std::size_t resultSize = 0;
		std::size_t startIdx = 0;
		bool needsSeparator = false;
		for (std::size_t i = 0; i < count; i++) {
			std::size_t pathSize = paths[i].size();
			if (pathSize == 0) {
				continue;
			}
			if (GetPathRootLength(paths[i]) > 0) {
				resultSize = 0;
				startIdx = i;
				needsSeparator = false;
			}

			resultSize += (needsSeparator ? 1 : 0) + pathSize;
			needsSeparator = (paths[i][pathSize - 1] != '/' && paths[i][pathSize - 1] != '\\');
		}

		String result{NoInit, resultSize};
		resultSize = 0;
		needsSeparator = false;
		for (std::size_t i = startIdx; i < count; i++) {
			std::size_t pathSize = paths[i].size();
			if (pathSize == 0) {
				continue;
			}

			if (needsSeparator) {
#if defined(DEATH_TARGET_WINDOWS)
				result[resultSize] = '\\';
#else
				result[resultSize] = '/';
#endif
				resultSize++;
			}

			std::memcpy(&result[resultSize], paths[i].data(), pathSize);
			resultSize += pathSize;
			needsSeparator = (paths[i][pathSize - 1] != '/' && paths[i][pathSize - 1] != '\\');
		}

		return result;
	}

	String FileSystem::CombinePath(std::initializer_list<StringView> paths)
	{
		return CombinePath(arrayView(paths));
	}

	StringView FileSystem::GetDirectoryName(StringView path)
	{
		if (path.empty()) return {};

		std::size_t pathRootLength = GetPathRootLength(path);
		std::size_t i = path.size();
		// Strip any trailing path separators
		while (i > pathRootLength && (path[i - 1] == '/' || path[i - 1] == '\\')) {
			i--;
		}
		if (i <= pathRootLength) return {};
		// Try to get the last path separator
		while (i > pathRootLength && path[--i] != '/' && path[i] != '\\');

		return path.slice(0, i);
	}

	StringView FileSystem::GetFileName(StringView path)
	{
		if (path.empty()) return {};

		std::size_t pathRootLength = GetPathRootLength(path);
		std::size_t pathLength = path.size();
		// Strip any trailing path separators
		while (pathLength > pathRootLength && (path[pathLength - 1] == '/' || path[pathLength - 1] == '\\')) {
			pathLength--;
		}
		if (pathLength <= pathRootLength) return {};
		std::size_t i = pathLength;
		// Try to get the last path separator
		while (i > pathRootLength && path[--i] != '/' && path[i] != '\\');

		if (path[i] == '/' || path[i] == '\\') {
			i++;
		}
		return path.slice(i, pathLength);
	}

	StringView FileSystem::GetFileNameWithoutExtension(StringView path)
	{
		StringView fileName = GetFileName(path);
		if (fileName.empty()) return {};

		const StringView foundDot = fileName.findLast('.');
		if (!foundDot) return fileName;

		bool initialDots = true;
		for (char c : fileName.prefix(foundDot.begin())) {
			if (c != '.') {
				initialDots = false;
				break;
			}
		}
		if (initialDots) return fileName;
		return fileName.prefix(foundDot.begin());
	}

	String FileSystem::GetExtension(StringView path)
	{
		StringView fileName = GetFileName(path);
		if (fileName.empty()) return {};

		const StringView foundDot = fileName.findLast('.');
		if (!foundDot) return {};

		bool initialDots = true;
		for (char c : fileName.prefix(foundDot.begin())) {
			if (c != '.') {
				initialDots = false;
				break;
			}
		}
		if (initialDots) return {};
		String result = fileName.suffix(foundDot.end());

		// Convert to lower-case
		for (char& c : result) {
			if (c >= 'A' && c <= 'Z') {
				c |= 0x20;
			}
		}

		return result;
	}

#if defined(DEATH_TARGET_WINDOWS)
	String FileSystem::FromNativeSeparators(String path)
	{
		// Take ownership first if not already (e.g., directly from `String::nullTerminatedView()`)
		if (!path.isSmall() && path.deleter()) {
			path = String{path};
		}

		for (char& c : path) {
			if (c == '\\') {
				c = '/';
			}
		}

		return path;
	}

	String FileSystem::ToNativeSeparators(String path)
	{
		// Take ownership first if not already (e.g., directly from `String::nullTerminatedView()`)
		if (!path.isSmall() && path.deleter()) {
			path = String{path};
		}

		for (char& c : path) {
			if (c == '/') {
				c = '\\';
			}
		}

		return path;
	}
#endif

	String FileSystem::GetAbsolutePath(StringView path)
	{
		if (path.empty()) return {};

#if defined(DEATH_TARGET_WINDOWS)
		String nativePath = ToNativeSeparators(path);
		std::size_t pathRootLength = GetPathRootLength(nativePath);
		if (nativePath.hasPrefix("\\\\?\\"_s) && pathRootLength > 0 && nativePath[pathRootLength - 1] == '\\') {
			// GetFullPathName() doesn't know where the root of such a path ends, ".." would remove also the drive
			String result = nativePath.prefix(pathRootLength);
			for (StringView part : nativePath.exceptPrefix(pathRootLength).split('\\')) {
				AppendPathPart(result, part);
			}
			if (nativePath.hasSuffix('\\') && !result.hasSuffix('\\')) {
				result += "\\"_s;
			}
			return result;
		}

		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));

		wchar_t buffer[MaxPathLength + 1];
		DWORD length = ::GetFullPathNameW(pathW.data(), DWORD(arraySize(buffer)), buffer, nullptr);
		if (length == 0) {
			return {};
		}
		if (length >= arraySize(buffer)) {
			// Too small, the result is the required size
			Array<wchar_t> largeBuffer{NoInit, length};
			DWORD largeLength = ::GetFullPathNameW(pathW.data(), length, largeBuffer.data(), nullptr);
			if (largeLength == 0 || largeLength >= length) {
				return {};
			}
			return Utf8::FromUtf16(largeBuffer.data(), largeLength);
		}

		return Utf8::FromUtf16(buffer, length);
#elif defined(DEATH_TARGET_SWITCH) || defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_3DS) || \
		defined(DEATH_TARGET_VITA) || defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_PS2)
		// realpath() is missing in libnx, libctru, libdragon, Vita and PS2SDK, and unreliable in KOS (lstat() fails on iso9660)
		char left[MaxPathLength];
		char nextToken[MaxPathLength];
		char result[MaxPathLength];
		std::size_t resultLength = 0;
#	if !defined(DEATH_TARGET_SWITCH) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_VITA)
		std::int32_t symlinks = 0;
#	endif

		// The view may not be null-terminated
		std::size_t pathRootLength = GetPathRootLength(path);
		if (pathRootLength > 0) {
			if (pathRootLength >= sizeof(result) || path.size() - pathRootLength >= sizeof(left)) {
				// Path is too long
				return path;
			}
			std::memcpy(result, path.data(), pathRootLength);
			resultLength = pathRootLength;
			if (path.size() == pathRootLength) {
				return String{result, resultLength};
			}

			std::memcpy(left, path.data() + pathRootLength, path.size() - pathRootLength);
			left[path.size() - pathRootLength] = '\0';
		} else {
#	if defined(DEATH_TARGET_N64)
			// libdragon's newlib has no working directory at all - every reachable path carries its mount
			// prefix ("rom:/", "eeprom:/"), so a path without one cannot be resolved into anything
			return {};
#	else
			if (::getcwd(result, sizeof(result)) == nullptr) {
				return "."_s;
			}
			resultLength = std::strlen(result);
			if (path.size() >= sizeof(left)) {
				// Path is too long
				return path;
			}
			std::memcpy(left, path.data(), path.size());
			left[path.size()] = '\0';
			pathRootLength = GetPathRootLength({result, resultLength});
#	endif
		}
		std::size_t leftLength = std::strlen(left);
		if (resultLength >= MaxPathLength) {
			// Path is too long
			return path;
		}

		while (leftLength != 0) {
			char* p = strchr(left, '/');
			char* s = (p != nullptr ? p : left + leftLength);
			std::size_t nextTokenLength = s - left;
			if (nextTokenLength >= sizeof(nextToken)) {
				// Path is too long
				return path;
			}
			std::memcpy(nextToken, left, nextTokenLength);
			nextToken[nextTokenLength] = '\0';
			leftLength -= nextTokenLength;
			if (p != nullptr) {
				std::memmove(left, s + 1, leftLength + 1);
				leftLength--;
			}
			if (result[resultLength - 1] != '/') {
				if (resultLength + 1 >= MaxPathLength) {
					return path;
				}
				result[resultLength++] = '/';
			}
			if (nextToken[0] == '\0' || strcmp(nextToken, ".") == 0) {
				continue;
			}
			if (strcmp(nextToken, "..") == 0) {
				// The root has no parent, it isn't always "/" (e.g., "sdmc:/")
				if (resultLength > pathRootLength) {
					do {
						resultLength--;
					} while (resultLength > pathRootLength && result[resultLength - 1] != '/');
				}
				continue;
			}

			if (resultLength + nextTokenLength >= sizeof(result)) {
				// Path is too long
				return path;
			}
			std::memcpy(result + resultLength, nextToken, nextTokenLength);
			resultLength += nextTokenLength;
			result[resultLength] = '\0';

			struct stat sb;
			if (!TryGetFileStatus(result, sb, false)) {
				// The last component is allowed not to exist yet, anything before it is a hard error.
				// `errno` is only meaningful where ::stat() itself is, i.e. not where the status above
				// had to be reconstructed by opening the path.
				if (p == nullptr && (!HasReliableFileStatus || errno == ENOENT)) {
					return String{result, resultLength};
				}
				return {};
			}
#	if !defined(DEATH_TARGET_SWITCH) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_VITA)
			// readlink() is missing in libnx, libctru and Vita (none of them has symbolic links to read)
			if (S_ISLNK(sb.st_mode)) {
				if (++symlinks > 8) {
					// Too many symlinks
					return {};
				}
				ssize_t symlinkLength = ::readlink(result, nextToken, sizeof(nextToken) - 1);
				if (symlinkLength < 0) {
					// Cannot resolve the symlink
					return {};
				}
				nextToken[symlinkLength] = '\0';
				if (nextToken[0] == '/') {
					resultLength = 1;
				} else if (resultLength > 1) {
					result[resultLength - 1] = '\0';
					char* q = strrchr(result, '/') + 1;
					resultLength = q - result;
				}

				if (p != nullptr) {
					if (symlinkLength > 0 && nextToken[symlinkLength - 1] != '/') {
						if (static_cast<std::size_t>(symlinkLength) + 1 >= sizeof(nextToken)) {
							// Path is too long
							return {};
						}
						nextToken[symlinkLength++] = '/';
					}
					if (static_cast<std::size_t>(symlinkLength) + leftLength >= sizeof(nextToken)) {
						// Path is too long
						return {};
					}
					std::memcpy(nextToken + symlinkLength, left, leftLength + 1);
				}
				leftLength = std::strlen(nextToken);
				std::memcpy(left, nextToken, leftLength + 1);
			}
#	endif
		}

		if (resultLength > pathRootLength && result[resultLength - 1] == '/') {
			resultLength--;
		}
		return String{result, resultLength};
#else
#	if defined(DEATH_TARGET_ANDROID)
		if (path.hasPrefix(AndroidAssetStream::Prefix)) {
			return path;
		}
#	endif
#	if defined(DEATH_TARGET_PS3) || defined(DEATH_TARGET_AMIGAOS)
		// This newlib defines no PATH_MAX, the class's own bound is larger than lv2's real path limit
		char buffer[MaxPathLength];
#	else
		// realpath() output parameter must be a pointer to a buffer with >= PATH_MAX bytes
		char buffer[PATH_MAX];
#	endif
		const char* resolvedPath = ::realpath(String::nullTerminatedView(path).data(), buffer);
		if (resolvedPath != nullptr) {
			return buffer;
		}
		if (errno != ENOENT) {
			return {};
		}

		// Some part of the path doesn't exist, so it's resolved part by part - ".." after a part that is resolved already
		// only removes it
		std::size_t pathRootLength = GetPathRootLength(path);
		String result = (pathRootLength > 0 ? String{path.prefix(pathRootLength)} : GetWorkingDirectory());
		if (result.empty()) {
			return {};
		}
		for (StringView part : path.exceptPrefix(pathRootLength).split('/')) {
			if (!AppendPathPart(result, part)) {
				continue;
			}
			if (::realpath(result.data(), buffer) != nullptr) {
				result = buffer;
			} else if (errno != ENOENT) {
				return {};
			}
		}
		return result;
#endif
	}

	bool FileSystem::IsAbsolutePath(StringView path)
	{
		return GetPathRootLength(path) > 0;
	}

	String FileSystem::GetExecutablePath()
	{
#if defined(DEATH_TARGET_EMSCRIPTEN)
		return "/"_s;
#elif defined(DEATH_TARGET_APPLE)
		// Get path size (need to set it to 0 to avoid filling nullptr with random data and crashing)
		std::uint32_t size = 0;
		if (_NSGetExecutablePath(nullptr, &size) != -1) {
			return {};
		}

		// Allocate proper size and get the path. The size includes a null terminator which the String handles on its own, so subtract it
		String path{NoInit, size - 1};
		if (_NSGetExecutablePath(path.data(), &size) != 0) {
			return {};
		}
		return path;
#elif defined(__FreeBSD__)
		std::size_t size;
		static const std::int32_t mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
		sysctl(mib, 4, nullptr, &size, nullptr, 0);
		String path{NoInit, size};
		sysctl(mib, 4, path.data(), &size, nullptr, 0);
		return path;
#elif defined(DEATH_TARGET_UNIX)
		// Reallocate like hell until we have enough place to store the path. Can't use lstat because
		// the /proc/self/exe symlink is not a real symlink and so stat::st_size returns 0.
		static const char self[] = "/proc/self/exe";
		Array<char> path;
		arrayResize(path, NoInit, 16);
		ssize_t size;
		while ((size = ::readlink(self, path, path.size())) == ssize_t(path.size())) {
			arrayResize(path, NoInit, path.size() * 2);
		}

		if (size == -1) {
			LOGE("Cannot read \"{}\" with error {}{}", self, errno, __GetUnixErrorSuffix(errno));
			return {};
		}

		// readlink() doesn't put the null terminator into the array, do it ourselves. The above loop guarantees
		// that path.size() is always larger than size - if it would be equal, we'd try once more with a larger buffer
		path[size] = '\0';
		const auto deleter = path.deleter();
		return String{path.release(), std::size_t(size), deleter};
#elif defined(DEATH_TARGET_WINDOWS)
		wchar_t path[MaxPathLength + 1];
		// Returns size *without* the null terminator
		const std::size_t size = ::GetModuleFileNameW(NULL, path, DWORD(arraySize(path)));
		return Utf8::FromUtf16(arrayView(path, size));
#else
		return {};
#endif
	}

#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
	/** @brief Returns the path of a known folder, an empty string if it doesn't exist, failures are logged only with a name */
	static String GetKnownFolderPath(REFKNOWNFOLDERID folderId, const char* folderName)
	{
		String result;
		wchar_t* pathW = nullptr;
		HRESULT hr = ::SHGetKnownFolderPath(folderId, KF_FLAG_DEFAULT, nullptr, &pathW);
		if (SUCCEEDED(hr) && pathW != nullptr && pathW[0] != L'\0') {
			result = Utf8::FromUtf16(pathW);
		} else if (folderName != nullptr) {
			LOGE("SHGetKnownFolderPath({}) failed with error 0x{:.8x}", folderName, std::uint32_t(hr));
		}
		::CoTaskMemFree(pathW);
		return result;
	}
#endif

	String FileSystem::GetConfigPath(StringView applicationName)
	{
#if defined(DEATH_TARGET_ANDROID)
		return AndroidAssetStream::GetInternalDataPath();
#elif defined(DEATH_TARGET_APPLE)
		StringView home = ::getenv("HOME");
		if (home.empty()) {
			LOGE("Cannot find home directory");
			return {};
		}

		return CombinePath({ home, "Library/Application Support"_s, applicationName });
#elif defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_EMSCRIPTEN) || defined(DEATH_TARGET_VITA)
		StringView config = ::getenv("XDG_CONFIG_HOME");
		if (IsAbsolutePath(config)) {
			return CombinePath(config, applicationName);
		}

		StringView home = ::getenv("HOME");
		if (home.empty()) {
			LOGE("Cannot find home directory");
			return {};
		}

		return CombinePath({ home, ".config"_s, applicationName });
#elif defined(DEATH_TARGET_WINDOWS_RT)
		auto appData = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
		return Death::Utf8::FromUtf16(appData.data(), appData.size());
#elif defined(DEATH_TARGET_WINDOWS)
		String path = GetKnownFolderPath(FOLDERID_RoamingAppData, "FOLDERID_RoamingAppData");
		return (path.empty() ? String{} : CombinePath(path, applicationName));
#else
		// Other platforms have no per-user configuration directory
		return {};
#endif
	}

	String FileSystem::GetSavePath(StringView applicationName)
	{
#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		// Prefer "Saved Games" directory for games on Windows if available, fall back to "%AppData%\Roaming"
		String path = GetKnownFolderPath(FOLDERID_SavedGames, nullptr);
		if (path.empty()) {
			path = GetKnownFolderPath(FOLDERID_RoamingAppData, "FOLDERID_RoamingAppData");
		}
		return (path.empty() ? String{} : CombinePath(path, applicationName));
#else
		return GetConfigPath(applicationName);
#endif
	}

	String FileSystem::GetLocalDataPath(StringView applicationName)
	{
#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		String path = GetKnownFolderPath(FOLDERID_LocalAppData, "FOLDERID_LocalAppData");
		return (path.empty() ? String{} : CombinePath(path, applicationName));
#elif defined(DEATH_TARGET_UNIX)
		String localStorage = GetLocalStorage();
		return (localStorage.empty() ? String{} : CombinePath(localStorage, applicationName));
#else
		return GetConfigPath(applicationName);
#endif
	}

	String FileSystem::GetWorkingDirectory()
	{
#if defined(DEATH_TARGET_EMSCRIPTEN)
		return "/"_s;
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, MaxPathLength + 1);
		DWORD length = ::GetCurrentDirectoryW(DWORD(pathW.size()), pathW.data());
		if (length > pathW.size()) {
			pathW.resize_for_overwrite(length);
			DWORD length2 = ::GetCurrentDirectoryW(length, pathW.data());
			DEATH_DEBUG_ASSERT(length2 == (length - 1));
			return Utf8::FromUtf16(pathW.data(), length2);
		}
		if (length == 0) {
			DWORD error = ::GetLastError();
			LOGE("GetCurrentDirectory() failed with error 0x{:.8x}{}", error, __GetWin32ErrorSuffix(error));
			return {};
		}
		return Utf8::FromUtf16(pathW.data(), length);
#elif defined(DEATH_TARGET_N64)
		// libdragon's newlib has no getcwd() and no working directory behind it - every reachable path
		// carries its mount prefix instead
		return {};
#else
		char buffer[MaxPathLength];
		if (::getcwd(buffer, MaxPathLength) == nullptr) {
			LOGE("getcwd() failed with error {}{}", errno, __GetUnixErrorSuffix(errno));
			return {};
		}
		return buffer;
#endif
	}

	bool FileSystem::SetWorkingDirectory(StringView path)
	{
#if defined(DEATH_TARGET_EMSCRIPTEN)
		return false;
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		return ::SetCurrentDirectoryW(pathW.data());
#elif defined(DEATH_TARGET_N64)
		// No chdir() either, see GetWorkingDirectory()
		static_cast<void>(path);
		return false;
#else
		return (::chdir(String::nullTerminatedView(path).data()) == 0);
#endif
	}

	String FileSystem::GetHomeDirectory()
	{
#if defined(DEATH_TARGET_WINDOWS_RT)
		// This method is not supported on WinRT
		return {};
#elif defined(DEATH_TARGET_WINDOWS)
		return GetKnownFolderPath(FOLDERID_Profile, "FOLDERID_Profile");
#else
		StringView home = ::getenv("HOME");
		if (!home.empty()) {
			return home;
		}
#	if !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_VITA) && !defined(DEATH_TARGET_N64) && \
		!defined(DEATH_TARGET_MORPHOS)
		// `getpwuid()` is not implemented on Emscripten, Vita and libdragon, and on MorphOS it lives in
		// usergroup.library - a reference to it makes the loader open that library (and bsdsocket.library
		// behind it) before the program starts
		const struct passwd* pw = ::getpwuid(getuid());
		if (pw != nullptr) {
			return pw->pw_dir;
		}
#	endif
		LOGE("Cannot find home directory");
		return {};
#endif
	}

	String FileSystem::GetTempDirectory()
	{
#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, MaxPathLength + 1);
		DWORD length = ::GetTempPathW(DWORD(pathW.size()), pathW.data());
		if (length > pathW.size()) {
			pathW.resize_for_overwrite(length);
			DWORD length2 = ::GetTempPathW(length, pathW.data());
			DEATH_DEBUG_ASSERT(length2 == (length - 1));
			return Utf8::FromUtf16(pathW.data(), length2);
		}
		if (length == 0) {
			DWORD error = ::GetLastError();
			LOGE("GetTempPath() failed with error 0x{:.8x}{}", error, __GetWin32ErrorSuffix(error));
			return {};
		}
		return Utf8::FromUtf16(pathW.data(), length);
#else
		StringView tmpDir = ::getenv("TMPDIR");
		if (DirectoryExists(tmpDir)) {
			return tmpDir;
		}

		tmpDir = ::getenv("TMP");
		if (DirectoryExists(tmpDir)) {
			return tmpDir;
		}

		tmpDir = ::getenv("TEMP");
		if (DirectoryExists(tmpDir)) {
			return tmpDir;
		}

		if (DirectoryExists("/tmp"_s)) {
			return "/tmp"_s;
		}

		LOGE("Cannot find temporary directory");
		return "."_s;
#endif
	}

#if defined(DEATH_TARGET_ANDROID)
	String FileSystem::GetExternalStorage()
	{
		StringView extStorage = ::getenv("EXTERNAL_STORAGE");
		if (!extStorage.empty()) {
			return extStorage;
		}
		return "/sdcard"_s;
	}
#endif
#if defined(DEATH_TARGET_UNIX)
	String FileSystem::GetLocalStorage()
	{
		StringView localStorage = ::getenv("XDG_DATA_HOME");
		if (IsAbsolutePath(localStorage)) {
			return localStorage;
		}

		StringView home = ::getenv("HOME");
		if (home.empty()) {
			LOGE("Cannot find home directory");
			return {};
		}

		return CombinePath(home, ".local/share/"_s);
	}
#endif
#if defined(DEATH_TARGET_WINDOWS)
	String FileSystem::GetWindowsDirectory()
	{
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, MaxPathLength + 1);
		UINT length = ::GetSystemWindowsDirectoryW(pathW.data(), UINT(pathW.size()));
		if (length > pathW.size()) {
			pathW.resize_for_overwrite(length);
			UINT length2 = ::GetSystemWindowsDirectoryW(pathW.data(), length);
			DEATH_DEBUG_ASSERT(length2 == (length - 1));
			return Utf8::FromUtf16(pathW.data(), length2);
		}
		if (length == 0) {
			DWORD error = ::GetLastError();
			LOGE("GetSystemWindowsDirectory() failed with error 0x{:.8x}{}", error, __GetWin32ErrorSuffix(error));
			return {};
		}
		return Utf8::FromUtf16(pathW.data(), length);
	}
#endif

	bool FileSystem::DirectoryExists(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(Utf8::ToUtf16(path), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY);
#elif defined(DEATH_TARGET_WINDOWS)
		const DWORD attrs = ::GetFileAttributesW(Utf8::ToUtf16(path));
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return AndroidAssetStream::TryOpenDirectory(strippedPath);
		}
#	endif
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb) && (sb.st_mode & S_IFMT) == S_IFDIR);
#endif
	}

	bool FileSystem::FileExists(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != FILE_ATTRIBUTE_DIRECTORY);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != FILE_ATTRIBUTE_DIRECTORY);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return AndroidAssetStream::TryOpenFile(strippedPath);
		}
#	endif
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb) && (sb.st_mode & S_IFMT) == S_IFREG);
#endif
	}

	bool FileSystem::Exists(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return !(!::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && ::GetLastError() == ERROR_FILE_NOT_FOUND);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return !(attrs == INVALID_FILE_ATTRIBUTES && ::GetLastError() == ERROR_FILE_NOT_FOUND);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return AndroidAssetStream::TryOpen(strippedPath);
		}
#	endif
		struct stat sb;
		return TryGetFileStatus(nullTerminatedPath.data(), sb, false);
#endif
	}

	bool FileSystem::IsReadable(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return ::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return AndroidAssetStream::TryOpen(strippedPath);
		}
#	endif
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb) && IsModeReadable(sb.st_mode));
#endif
	}

	bool FileSystem::IsWritable(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_READONLY) == 0);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) == 0);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			// Android assets are not writable
			return false;
		}
#	endif
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb) && IsModeWritable(sb.st_mode));
#endif
	}

	bool FileSystem::IsExecutable(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		return false;
#elif defined(DEATH_TARGET_WINDOWS)
		// Assuming that every file that exists is also executable
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		// Assuming that every existing directory is accessible
		if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY) {
			return true;
		} else if (attrs != INVALID_FILE_ATTRIBUTES) {
			// Using some of the Windows executable extensions to detect executable files
			auto extension = GetExtension(path);
			return (extension == "exe"_s || extension == "bat"_s || extension == "com"_s);
		} else {
			return false;
		}
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return AndroidAssetStream::TryOpenDirectory(strippedPath);
		}
#	endif
		// Tested through the mode bits like IsReadable()/IsWritable() are, and not with ::access(), which
		// KOS declares but doesn't implement at all
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb) && IsModeExecutable(sb.st_mode));
#endif
	}

	bool FileSystem::IsReadableFile(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != FILE_ATTRIBUTE_DIRECTORY);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != FILE_ATTRIBUTE_DIRECTORY);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return AndroidAssetStream::TryOpenFile(strippedPath);
		}
#	endif
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb) &&
			(sb.st_mode & S_IFMT) == S_IFREG && IsModeReadable(sb.st_mode));
#endif
	}

	bool FileSystem::IsWritableFile(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)) == 0);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)) == 0);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			// Android assets are not writable
			return false;
		}
#	endif
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb) &&
			(sb.st_mode & S_IFMT) == S_IFREG && IsModeWritable(sb.st_mode));
#endif
	}

	bool FileSystem::IsSymbolicLink(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == FILE_ATTRIBUTE_REPARSE_POINT);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == FILE_ATTRIBUTE_REPARSE_POINT);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return false;
		}
#	endif
		struct stat sb;
		return (TryGetFileStatus(nullTerminatedPath.data(), sb, false) && (sb.st_mode & S_IFMT) == S_IFLNK);
#endif
	}

	bool FileSystem::IsHidden(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) == FILE_ATTRIBUTE_HIDDEN);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_HIDDEN) == FILE_ATTRIBUTE_HIDDEN);
#elif defined(DEATH_TARGET_APPLE) || defined(__FreeBSD__)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		return (::stat(nullTerminatedPath.data(), &sb) == 0 && (sb.st_flags & UF_HIDDEN) == UF_HIDDEN);
#else
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(path)) {
			return false;
		}
#	endif
		StringView fileName = GetFileName(path);
		return (!fileName.empty() && fileName[0] == '.');
#endif
	}

	bool FileSystem::SetHidden(StringView path, bool hidden)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		if (!::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo)) {
			return false;
		}

		if (hidden == ((lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) == FILE_ATTRIBUTE_HIDDEN)) {
			return true;
		} else if (hidden) {
			return ::SetFileAttributes(pathW.data(), lpFileInfo.dwFileAttributes | FILE_ATTRIBUTE_HIDDEN);
		} else {
			return ::SetFileAttributes(pathW.data(), lpFileInfo.dwFileAttributes & ~FILE_ATTRIBUTE_HIDDEN);
		}
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		DWORD attrs = ::GetFileAttributesW(pathW.data());
		if (attrs == INVALID_FILE_ATTRIBUTES) {
			return false;
		}

		if (hidden == ((attrs & FILE_ATTRIBUTE_HIDDEN) == FILE_ATTRIBUTE_HIDDEN)) {
			return true;
		} else if (hidden) {
			return ::SetFileAttributesW(pathW.data(), attrs | FILE_ATTRIBUTE_HIDDEN);
		} else {
			return ::SetFileAttributesW(pathW.data(), attrs & ~FILE_ATTRIBUTE_HIDDEN);
		}
#elif defined(DEATH_TARGET_APPLE) || defined(__FreeBSD__)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		if (::stat(nullTerminatedPath.data(), &sb) != 0) {
			return false;
		}

		if (hidden == ((sb.st_flags & UF_HIDDEN) == UF_HIDDEN)) {
			return true;
		} else if (hidden) {
			return ::chflags(nullTerminatedPath.data(), sb.st_flags | UF_HIDDEN) == 0;
		} else {
			return ::chflags(nullTerminatedPath.data(), sb.st_flags & ~UF_HIDDEN) == 0;
		}
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return false;
		}
#	endif
		StringView fileName = GetFileName(nullTerminatedPath);
		if (hidden && !fileName.empty() && fileName[0] != '.') {
			String newPath = CombinePath(GetDirectoryName(nullTerminatedPath), String("."_s + fileName));
			return (::rename(nullTerminatedPath.data(), newPath.data()) == 0);
		} else if (!hidden && !fileName.empty() && fileName[0] == '.') {
			std::size_t numDots = 0;
			while (numDots < fileName.size() && fileName[numDots] == '.') {
				numDots++;
			}
			if (numDots == fileName.size()) {
				// "." or "..", there is no name left to rename it to
				return false;
			}
			String newPath = CombinePath(GetDirectoryName(nullTerminatedPath), fileName.exceptPrefix(numDots));
			return (::rename(nullTerminatedPath.data(), newPath.data()) == 0);
		}
#endif
		return false;
	}

	bool FileSystem::IsReadOnly(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		return (::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_READONLY) == FILE_ATTRIBUTE_READONLY);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) == FILE_ATTRIBUTE_READONLY);
#elif defined(DEATH_TARGET_APPLE) || defined(__FreeBSD__)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		return (::stat(nullTerminatedPath.data(), &sb) == 0 && (sb.st_flags & UF_IMMUTABLE) == UF_IMMUTABLE);
#elif defined(DEATH_TARGET_UNIX)
		// Nobody may write to it, the same as EntryAttributes::ReadOnly
		struct stat sb;
		return (::stat(String::nullTerminatedView(path).data(), &sb) == 0 && (sb.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0);
#else
		return false;
#endif
	}

	bool FileSystem::SetReadOnly(StringView path, bool readonly)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		if (!::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo)) {
			return false;
		}

		if (readonly == ((lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_READONLY) == FILE_ATTRIBUTE_READONLY)) {
			return true;
		} else if (readonly) {
			return ::SetFileAttributes(pathW.data(), lpFileInfo.dwFileAttributes | FILE_ATTRIBUTE_READONLY);
		} else {
			return ::SetFileAttributes(pathW.data(), lpFileInfo.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
		}
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		DWORD attrs = ::GetFileAttributesW(pathW.data());
		if (attrs == INVALID_FILE_ATTRIBUTES) {
			return false;
		}

		if (readonly == ((attrs & FILE_ATTRIBUTE_READONLY) == FILE_ATTRIBUTE_READONLY)) {
			return true;
		} else if (readonly) {
			return ::SetFileAttributesW(pathW.data(), attrs | FILE_ATTRIBUTE_READONLY);
		} else {
			return ::SetFileAttributesW(pathW.data(), attrs & ~FILE_ATTRIBUTE_READONLY);
		}
#elif defined(DEATH_TARGET_APPLE) || defined(__FreeBSD__)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		if (::stat(nullTerminatedPath.data(), &sb) != 0) {
			return false;
		}

		if (readonly == ((sb.st_flags & UF_IMMUTABLE) == UF_IMMUTABLE)) {
			return true;
		} else if (readonly) {
			return ::chflags(nullTerminatedPath.data(), sb.st_flags | UF_IMMUTABLE) == 0;
		} else {
			return ::chflags(nullTerminatedPath.data(), sb.st_flags & ~UF_IMMUTABLE) == 0;
		}
#elif defined(DEATH_TARGET_UNIX)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		if (::stat(nullTerminatedPath.data(), &sb) != 0) {
			return false;
		}

		constexpr mode_t WriteMask = (S_IWUSR | S_IWGRP | S_IWOTH);
		if (readonly == ((sb.st_mode & WriteMask) == 0)) {
			return true;
		}
		// Who else could write before isn't known anymore, so only the owner gets it back
		mode_t mode = (sb.st_mode & 07777);
		return (::chmod(nullTerminatedPath.data(), readonly ? (mode & ~WriteMask) : (mode | S_IWUSR)) == 0);
#endif
		return false;
	}

	bool FileSystem::CreateDirectories(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> fullPath(DefaultInit, path.size() + 1);
		std::int32_t fullPathSize = Utf8::ToUtf16(fullPath.data(), std::int32_t(fullPath.size()), path.data(), std::int32_t(path.size()));
		// Don't use DirectoryExists() to avoid calling Utf8::ToUtf16() twice
#	if defined(DEATH_TARGET_WINDOWS_RT)
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		if (::GetFileAttributesExFromAppW(fullPath.data(), GetFileExInfoStandard, &lpFileInfo) && (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY) {
			return true;
		}
#	else
		DWORD attrs = ::GetFileAttributesW(fullPath.data());
		if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY) {
			return true;
		}
#	endif

		std::int32_t startIdx = 0;
		if (fullPathSize >= 2) {
			if (fullPath[0] == L'\\' && fullPath[1] == L'\\') {
				// Skip the first part of UNC paths ("\\.\", "\\?\" or "\\hostname\")
				startIdx = 3;
				while (fullPath[startIdx] != L'\\' && fullPath[startIdx] != L'\0') {
					startIdx++;
				}
				startIdx++;
			}
			if (fullPath[startIdx + 1] == L':') {
				startIdx += 3;
			}
		}
		if (startIdx == 0 && (fullPath[0] == L'/' || fullPath[0] == L'\\')) {
			startIdx = 1;
		}

		bool slashWasLast = true;
		std::int32_t i = startIdx;
		for (; i < fullPathSize; i++) {
			if (fullPath[i] == L'\0') {
				break;
			}

			if (fullPath[i] == L'/' || fullPath[i] == L'\\') {
				fullPath[i] = L'\0';
#	if defined(DEATH_TARGET_WINDOWS_RT)
				if (!::GetFileAttributesExFromAppW(fullPath.data(), GetFileExInfoStandard, &lpFileInfo)) {
					if (!::CreateDirectoryFromAppW(fullPath.data(), NULL)) {
#	else
				attrs = ::GetFileAttributesW(fullPath.data());
				if (attrs == INVALID_FILE_ATTRIBUTES) {
					if (!::CreateDirectoryW(fullPath.data(), NULL)) {
#	endif
						DWORD error = ::GetLastError();
						if (error != ERROR_ALREADY_EXISTS) {
#	if defined(DEATH_TRACE_VERBOSE_IO)
							LOGW("Cannot create directory \"{}\" with error 0x{:.8x}{}", Utf8::FromUtf16(fullPath.data(), i), error, __GetWin32ErrorSuffix(error));
#	endif
							return false;
						}
					}
				}
				fullPath[i] = L'\\';
				slashWasLast = true;
			} else {
				slashWasLast = false;
			}
		}

		if (!slashWasLast) {
#	if defined(DEATH_TARGET_WINDOWS_RT)
			if (!::CreateDirectoryFromAppW(fullPath.data(), NULL)) {
#	else
			if (!::CreateDirectoryW(fullPath.data(), NULL)) {
#	endif
				DWORD error = ::GetLastError();
				if (error != ERROR_ALREADY_EXISTS) {
#	if defined(DEATH_TRACE_VERBOSE_IO)
					LOGW("Cannot create directory \"{}\" with error 0x{:.8x}{}", Utf8::FromUtf16(fullPath.data(), i), error, __GetWin32ErrorSuffix(error));
#	endif
					return false;
				}
			}
		}
		return true;
#else
		if (DirectoryExists(path)) {
			return true;
		}

		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return false;
		}
#	endif

		String fullPath = String{nullTerminatedPath};
		bool slashWasLast = true;
		struct stat sb;
		// Skip the path root, it always exists and cannot be created. On consoles it's a mount point
		// (e.g., "ms0:"), which is not a valid path on its own, so it would be resolved against the current
		// working directory instead, trying to create "<cwd>/ms0:"
		for (std::size_t i = GetPathRootLength(fullPath); i < fullPath.size(); i++) {
			if (fullPath[i] == '\0') {
				break;
			}

			if (fullPath[i] == '/' || fullPath[i] == '\\') {
				fullPath[i] = '\0';
				if (!TryGetFileStatus(fullPath.data(), sb, false)) {
					if (::mkdir(fullPath.data(), S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH) != 0 && errno != EEXIST) {
#	if defined(DEATH_TRACE_VERBOSE_IO)
						LOGW("Cannot create directory \"{}\" with error {}{}", fullPath.prefix(i), errno, __GetUnixErrorSuffix(errno));
#	endif
						return false;
					}
				}
				fullPath[i] = '/';
				slashWasLast = true;
			} else {
				slashWasLast = false;
			}
		}

		if (!slashWasLast) {
			if (::mkdir(fullPath.data(), S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH) != 0 && errno != EEXIST) {
#	if defined(DEATH_TRACE_VERBOSE_IO)
				LOGW("Cannot create directory \"{}\" with error {}{}", fullPath, errno, __GetUnixErrorSuffix(errno));
#	endif
				return false;
			}
		}
		return true;
#endif
	}

	bool FileSystem::RemoveDirectoryRecursive(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		WIN32_FILE_ATTRIBUTE_DATA lpFileInfo;
		if (!::GetFileAttributesExFromAppW(pathW.data(), GetFileExInfoStandard, &lpFileInfo) || (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != FILE_ATTRIBUTE_DIRECTORY) {
			return false;
		}

		// Do not recursively delete through reparse points
		Array<wchar_t> absPath = Utf8::ToUtf16(GetAbsolutePath(path));
		return DeleteDirectoryInternal(absPath, (lpFileInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != FILE_ATTRIBUTE_REPARSE_POINT, 0);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(DefaultInit, path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != FILE_ATTRIBUTE_DIRECTORY) {
			return false;
		}

		// Do not recursively delete through reparse points
		Array<wchar_t> absPath = Utf8::ToUtf16(GetAbsolutePath(path));
		return DeleteDirectoryInternal(absPath, (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != FILE_ATTRIBUTE_REPARSE_POINT, 0);
#else
		return DeleteDirectoryInternal(path);
#endif
	}

	bool FileSystem::RemoveFile(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		return ::DeleteFileFromAppW(pathW.data());
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		return ::DeleteFileW(pathW.data());
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return false;
		}
#	endif
		return (::unlink(nullTerminatedPath.data()) == 0);
#endif
	}

	bool FileSystem::Move(StringView oldPath, StringView newPath)
	{
		if (oldPath.empty() || newPath.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> oldPathW(oldPath.size() + 1);
		Utf8::ToUtf16(oldPathW.data(), std::int32_t(oldPathW.size()), oldPath.data(), std::int32_t(oldPath.size()));
		SmallVector<wchar_t, MAX_PATH + 1> newPathW(newPath.size() + 1);
		Utf8::ToUtf16(newPathW.data(), std::int32_t(newPathW.size()), newPath.data(), std::int32_t(newPath.size()));
		if (::MoveFileExW(oldPathW.data(), newPathW.data(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
			return true;
		}
#	if defined(DEATH_TARGET_WINDOWS_RT)
		// Files outside of the directories of the app (e.g., on an external drive) are accessible only through the broker
		return (FileExists(newPath) ? ::ReplaceFileFromAppW(newPathW.data(), oldPathW.data(), NULL, 0, NULL, NULL)
			: ::MoveFileFromAppW(oldPathW.data(), newPathW.data()));
#	else
		return false;
#	endif
#else
		auto nullTerminatedOldPath = String::nullTerminatedView(oldPath);
		auto nullTerminatedNewPath = String::nullTerminatedView(newPath);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedOldPath) || AndroidAssetStream::TryGetAssetPath(nullTerminatedNewPath)) {
			return false;
		}
#	endif
		if (::rename(nullTerminatedOldPath.data(), nullTerminatedNewPath.data()) == 0) {
			return true;
		}

		// Some console file systems don't replace an existing file, so it's moved aside and restored if the move still fails
		if (!FileExists(newPath)) {
			return false;
		}
		String backupPath = newPath + "~"_s;
		RemoveFile(backupPath);
		if (::rename(nullTerminatedNewPath.data(), backupPath.data()) != 0) {
			return false;
		}
		if (::rename(nullTerminatedOldPath.data(), nullTerminatedNewPath.data()) != 0) {
			::rename(backupPath.data(), nullTerminatedNewPath.data());
			return false;
		}
		RemoveFile(backupPath);
		return true;
#endif
	}

	bool FileSystem::MoveToTrash(StringView path)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_APPLE) && !defined(DEATH_TARGET_IOS)
		Class nsStringClass = objc_getClass("NSString");
		Class nsUrlClass = objc_getClass("NSURL");
		Class nsFileManager = objc_getClass("NSFileManager");
		if (nsStringClass != nullptr && nsUrlClass != nullptr && nsFileManager != nullptr) {
			id pathString = ((id(*)(Class, SEL, const char*))objc_msgSend)(nsStringClass, sel_getUid("stringWithUTF8String:"), String::nullTerminatedView(path).data());
			id pathUrl = ((id(*)(Class, SEL, id))objc_msgSend)(nsUrlClass, sel_getUid("fileURLWithPath:"), pathString);
			id fileManagerInstance = ((id(*)(Class, SEL))objc_msgSend)(nsFileManager, sel_getUid("defaultManager"));
			// -[NSFileManager trashItemAtURL:resultingItemURL:error:] is one selector, the arguments all follow it
			return ((BOOL(*)(id, SEL, id, id*, id*))objc_msgSend)(fileManagerInstance, sel_getUid("trashItemAtURL:resultingItemURL:error:"), pathUrl, nullptr, nullptr);
		}
		return false;
#elif defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		const StringView paths[] = { path };
		return MoveToTrash(paths);
#else
		return false;
#endif
	}

	bool FileSystem::MoveToTrash(ArrayView<const StringView> paths)
	{
		if (paths.empty()) return true;

#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		// SHFileOperation() takes a list of null-terminated paths terminated by an additional null
		std::size_t capacity = 1;
		for (StringView path : paths) {
			if (path.empty()) return false;
			capacity += path.size() + 1;
		}

		SmallVector<wchar_t, MAX_PATH + 2> listW(DefaultInit, capacity);
		std::size_t offset = 0;
		for (StringView path : paths) {
			std::int32_t length = Utf8::ToUtf16(listW.data() + offset, std::int32_t(capacity - offset), path.data(), std::int32_t(path.size()));
			if (length <= 0) return false;
			// The path is converted with native separators, the shell doesn't accept forward slashes
			for (std::int32_t i = 0; i < length; i++) {
				if (listW[offset + i] == L'/') listW[offset + i] = L'\\';
			}
			offset += std::size_t(length);
			listW[offset++] = L'\0';
		}
		listW[offset] = L'\0';

		SHFILEOPSTRUCTW sf;
		sf.hwnd = NULL;
		sf.wFunc = FO_DELETE;
		sf.pFrom = listW.data();
		sf.pTo = nullptr;
		sf.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
		sf.fAnyOperationsAborted = FALSE;
		sf.hNameMappings = nullptr;
		sf.lpszProgressTitle = nullptr;
		return (::SHFileOperationW(&sf) == 0 && !sf.fAnyOperationsAborted);
#else
		bool success = true;
		for (StringView path : paths) {
			if (!MoveToTrash(path)) {
				success = false;
			}
		}
		return success;
#endif
	}

	bool FileSystem::Copy(StringView oldPath, StringView newPath, bool overwrite)
	{
		if (oldPath.empty() || newPath.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> oldPathW(oldPath.size() + 1);
		Utf8::ToUtf16(oldPathW.data(), std::int32_t(oldPathW.size()), oldPath.data(), std::int32_t(oldPath.size()));
		SmallVector<wchar_t, MAX_PATH + 1> newPathW(newPath.size() + 1);
		Utf8::ToUtf16(newPathW.data(), std::int32_t(newPathW.size()), newPath.data(), std::int32_t(newPath.size()));
		return ::CopyFileFromAppW(oldPathW.data(), newPathW.data(), overwrite ? FALSE : TRUE);
#elif defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> oldPathW(oldPath.size() + 1);
		Utf8::ToUtf16(oldPathW.data(), std::int32_t(oldPathW.size()), oldPath.data(), std::int32_t(oldPath.size()));
		SmallVector<wchar_t, MAX_PATH + 1> newPathW(newPath.size() + 1);
		Utf8::ToUtf16(newPathW.data(), std::int32_t(newPathW.size()), newPath.data(), std::int32_t(newPath.size()));
		return ::CopyFileW(oldPathW.data(), newPathW.data(), overwrite ? FALSE : TRUE);
#else
		auto nullTerminatedOldPath = String::nullTerminatedView(oldPath);
		auto nullTerminatedNewPath = String::nullTerminatedView(newPath);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedOldPath) || AndroidAssetStream::TryGetAssetPath(nullTerminatedNewPath)) {
			return false;
		}
#	endif
		if (!overwrite && Exists(newPath)) {
			return false;
		}

#	if defined(DEATH_TARGET_VITA) || defined(DEATH_TARGET_PS3) || defined(DEATH_TARGET_AMIGAOS) || \
		defined(DEATH_TARGET_AMIGAOS4) || defined(DEATH_TARGET_MORPHOS) || defined(DEATH_TARGET_DOS)
		// O_CLOEXEC is not supported on Vita, and the PS3's newlib does not declare it - lv2 has no exec
		// for a descriptor to survive into anyway (neither Amiga runtime declares it - AmigaOS has no exec at all,
		// and neither does DJGPP)
		const std::int32_t commonFlags = 0;
#	else
		const std::int32_t commonFlags = O_CLOEXEC;
#	endif

		std::int32_t sourceFd, destFd;
		if ((sourceFd = ::open(nullTerminatedOldPath.data(), O_RDONLY | commonFlags)) == -1) {
			return false;
		}

		struct stat sb;
		if (::fstat(sourceFd, &sb) != 0) {
			::close(sourceFd);
			return false;
		}

		mode_t sourceMode = sb.st_mode;
		mode_t destMode = sourceMode;
#if !defined(DEATH_TARGET_EMSCRIPTEN)
		// Enable writing for the newly created files, needed for some file systems
		destMode |= S_IWUSR;
#endif
		if ((destFd = ::open(nullTerminatedNewPath.data(), O_WRONLY | O_CREAT | O_TRUNC | commonFlags, destMode)) == -1) {
			::close(sourceFd);
			return false;
		}

#if !defined(DEATH_TARGET_APPLE) && !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_SWITCH) && \
		!defined(DEATH_TARGET_N64) && !defined(DEATH_TARGET_GAMECUBE) && !defined(DEATH_TARGET_WII) && \
		!defined(DEATH_TARGET_WIIU) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_PS2) && \
		!defined(DEATH_TARGET_PS3) && !defined(DEATH_TARGET_PSP) && !defined(DEATH_TARGET_VITA) && \
		!defined(DEATH_TARGET_DREAMCAST) && !defined(DEATH_TARGET_AMIGAOS) && !defined(DEATH_TARGET_AMIGAOS4) && \
		!defined(DEATH_TARGET_MORPHOS) && !defined(DEATH_TARGET_DOS) && !defined(__FreeBSD__)
		// Zero size is refused, there's nothing to reserve for an empty file
		while (sb.st_size > 0) {
			if (::fallocate(destFd, FALLOC_FL_KEEP_SIZE, 0, sb.st_size) == 0) {
				break;
			}
			std::int32_t error = errno;
			if (error == EOPNOTSUPP || error == ENOSYS) {
				break;
			}
			if (error != EINTR) {
				::close(sourceFd);
				::close(destFd);
				return false;
			}
		}
#endif

#	if defined(DEATH_TARGET_APPLE)
		// fcopyfile works on FreeBSD and OS X 10.5+ 
		bool success = (::fcopyfile(sourceFd, destFd, 0, COPYFILE_ALL) == 0);
#	elif defined(__linux__)
		constexpr std::size_t MaxSendSize = 0x7FFFF000u;

		std::uint64_t size = sb.st_size;
		std::uint64_t offset = 0;
		bool success = true;
		while (offset < size) {
			std::uint64_t bytesLeft = size - offset;
			std::size_t bytesToCopy = MaxSendSize;
			if (bytesLeft < static_cast<std::uint64_t>(MaxSendSize)) {
				bytesToCopy = static_cast<std::size_t>(bytesLeft);
			}
			ssize_t sz = ::sendfile(destFd, sourceFd, nullptr, bytesToCopy);
			if DEATH_UNLIKELY(sz < 0) {
				std::int32_t error = errno;
				if (error == EINTR) {
					continue;
				}

				success = false;
				break;
			}
			if (sz == 0) {
				// The source file got shorter in the meantime
				break;
			}

			offset += sz;
		}
#	else
#		if defined(POSIX_FADV_SEQUENTIAL) && (!defined(__ANDROID__) || __ANDROID_API__ >= 21) && !defined(DEATH_TARGET_SWITCH)
		// As noted in https://eklitzke.org/efficient-file-copying-on-linux, might make the file reading faster
		::posix_fadvise(sourceFd, 0, 0, POSIX_FADV_SEQUENTIAL);
#		endif

#		if defined(DEATH_TARGET_EMSCRIPTEN)
		constexpr std::size_t BufferSize = 8 * 1024;
#		else
		constexpr std::size_t BufferSize = 128 * 1024;
#		endif
#		if defined(DEATH_TARGET_SWITCH)|| defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_GAMECUBE) || \
			defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_3DS) || \
			defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_PS2) || defined(DEATH_TARGET_PS3) || \
			defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_VITA) || defined(DEATH_TARGET_AMIGAOS) || \
			defined(DEATH_TARGET_AMIGAOS4) || defined(DEATH_TARGET_MORPHOS)
		// On devices with smaller stack size, use heap buffer instead - the alternative is not a performance
		// question there but a crash: BufferSize is larger than the whole stack these platforms give a thread
		// (the PSP's are 64 KB), so the array below would run off the end of it before a single byte was copied.
		auto heapBuffer = std::make_unique<char[]>(BufferSize);
		char* buffer = heapBuffer.get();
#		else
		char buffer[BufferSize];
#		endif
		bool success = true;
		while (true) {
			ssize_t bytesRead = ::read(sourceFd, buffer, BufferSize);
			if (bytesRead == 0) {
				break;
			}
			if DEATH_UNLIKELY(bytesRead < 0) {
				if (errno == EINTR) {
					continue;	// Retry
				}

				success = false;
				goto End;
			}

			ssize_t bytesWritten = 0;
			do {
				ssize_t sz = ::write(destFd, buffer + bytesWritten, bytesRead);
				if DEATH_UNLIKELY(sz < 0) {
					if (errno == EINTR) {
						continue;	// Retry
					}

					success = false;
					goto End;
				}

				bytesRead -= sz;
				bytesWritten += sz;
			} while (bytesRead > 0);
		}
	End:
#	endif

#	if !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_DREAMCAST) && !defined(DEATH_TARGET_N64) && \
		!defined(DEATH_TARGET_VITA) && !defined(DEATH_TARGET_PS3) && !defined(DEATH_TARGET_3DS) && \
		!defined(DEATH_TARGET_WIIU)
		// If we created a new file with an explicitly added S_IWUSR permission, we may need to update its mode bits to match the source file.
		// PSL1GHT is excluded because its newlib declares fchmod() without implementing it - lv2 has only a
		// path-based chmod - and the copy is no less correct for leaving the destination's own mode alone.
		// libdragon has neither form of chmod, and nothing it mounts keeps permission bits to update.
		// WUT's devoptab has only the path-based chmod too, so fchmod() fails there with ENOSYS.
		if (destMode != sourceMode && ::fchmod(destFd, sourceMode) != 0) {
			success = false;
		}
#	endif

		::close(sourceFd);
		::close(destFd);

		return success;
#endif
	}

	std::int64_t FileSystem::GetFileSize(StringView path)
	{
		if (path.empty()) return -1;

#if defined(DEATH_TARGET_WINDOWS)
#	if defined(DEATH_TARGET_WINDOWS_RT)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		HANDLE hFile = ::CreateFileFromAppW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	else
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		HANDLE hFile = ::CreateFileW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	endif
		if (hFile == INVALID_HANDLE_VALUE) {
			return -1;
		}
		LARGE_INTEGER fileSize;
		fileSize.QuadPart = 0;
		const BOOL status = ::GetFileSizeEx(hFile, &fileSize);
		::CloseHandle(hFile);
		return (status != 0 ? static_cast<std::int64_t>(fileSize.QuadPart) : -1);
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return AndroidAssetStream::GetFileSize(strippedPath);
		}
#	endif
		struct stat sb;
		if (!TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			return -1;
		}
		return static_cast<std::int64_t>(sb.st_size);
#endif
	}

	DateTime FileSystem::GetCreationTime(StringView path)
	{
		if (path.empty()) return {};

		DateTime date;
#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
#	if defined(DEATH_TARGET_WINDOWS_RT)
		HANDLE hFile = ::CreateFileFromAppW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	else
		HANDLE hFile = ::CreateFileW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	endif
		FILETIME fileTime;
		if (::GetFileTime(hFile, &fileTime, nullptr, nullptr)) {
			date = DateTime(fileTime);
		}
		::CloseHandle(hFile);
#elif defined(DEATH_TARGET_APPLE) && defined(_DARWIN_FEATURE_64_BIT_INODE)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		if (::stat(nullTerminatedPath.data(), &sb) == 0) {
			date = DateTime(sb.st_birthtimespec.tv_sec);
			date.SetMillisecond(sb.st_birthtimespec.tv_nsec / 1000000);
		}
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return date;
		}
#	endif
		struct stat sb;
		if (TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			// Creation time is not available on Linux, return the last change of inode instead
			date = DateTime(sb.st_ctime);
		}
#endif
		return date;
	}

	DateTime FileSystem::GetLastModificationTime(StringView path)
	{
		if (path.empty()) return {};

		DateTime date;
#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
#	if defined(DEATH_TARGET_WINDOWS_RT)
		HANDLE hFile = ::CreateFileFromAppW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	else
		HANDLE hFile = ::CreateFileW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	endif
		FILETIME fileTime;
		if (::GetFileTime(hFile, nullptr, nullptr, &fileTime)) {
			date = DateTime(fileTime);
		}
		::CloseHandle(hFile);
#elif defined(DEATH_TARGET_APPLE) && defined(_DARWIN_FEATURE_64_BIT_INODE)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		if (::stat(nullTerminatedPath.data(), &sb) == 0) {
			date = DateTime(sb.st_mtimespec.tv_sec);
			date.SetMillisecond(sb.st_mtimespec.tv_nsec / 1000000);
		}
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return date;
		}
#	endif
		struct stat sb;
		if (TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			date = DateTime(sb.st_mtime);
		}
#endif
		return date;
	}

	DateTime FileSystem::GetLastAccessTime(StringView path)
	{
		if (path.empty()) return {};

		DateTime date;
#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
#	if defined(DEATH_TARGET_WINDOWS_RT)
		HANDLE hFile = ::CreateFileFromAppW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	else
		HANDLE hFile = ::CreateFileW(pathW.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	endif
		FILETIME fileTime;
		if (::GetFileTime(hFile, nullptr, &fileTime, nullptr)) {
			date = DateTime(fileTime);
		}
		::CloseHandle(hFile);
#elif defined(DEATH_TARGET_APPLE) && defined(_DARWIN_FEATURE_64_BIT_INODE)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		struct stat sb;
		if (::stat(nullTerminatedPath.data(), &sb) == 0) {
			date = DateTime(sb.st_atimespec.tv_sec);
			date.SetMillisecond(sb.st_atimespec.tv_nsec / 1000000);
		}
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return date;
		}
#	endif
		struct stat sb;
		if (TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			date = DateTime(sb.st_atime);
		}
#endif
		return date;
	}

	bool FileSystem::SetLastModificationTime(StringView path, DateTime time)
	{
		if (path.empty() || !time.IsValid()) return false;

#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
#	if defined(DEATH_TARGET_WINDOWS_RT)
		HANDLE hFile = ::CreateFileFromAppW(pathW.data(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	else
		HANDLE hFile = ::CreateFileW(pathW.data(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#	endif
		if (hFile == INVALID_HANDLE_VALUE) {
			return false;
		}
		// 100-nanosecond intervals since January 1, 1601 (UTC)
		std::uint64_t value = std::uint64_t(time.ToUnixMilliseconds() * 10000 + 116444736000000000LL);
		FILETIME fileTime;
		fileTime.dwLowDateTime = DWORD(value & 0xFFFFFFFFu);
		fileTime.dwHighDateTime = DWORD(value >> 32);
		bool success = ::SetFileTime(hFile, nullptr, nullptr, &fileTime);
		::CloseHandle(hFile);
		return success;
#elif defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_ANDROID)
		auto nullTerminatedPath = String::nullTerminatedView(path);
		std::int64_t ms = time.ToUnixMilliseconds();
		struct timespec times[2];
		times[0].tv_sec = 0;
		times[0].tv_nsec = UTIME_OMIT;
		times[1].tv_sec = time_t(ms >= 0 ? ms / 1000 : (ms - 999) / 1000);
		times[1].tv_nsec = long((ms - std::int64_t(times[1].tv_sec) * 1000) * 1000000);
		return ::utimensat(AT_FDCWD, nullTerminatedPath.data(), times, 0) == 0;
#else
		return false;
#endif
	}

	FileSystem::Permission FileSystem::GetPermissions(StringView path)
	{
		if (path.empty()) return Permission::None;

#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		Permission mode = Permission::Read;
		if (IsExecutable(path)) {
			mode |= Permission::Execute;
		}
		const DWORD attrs = ::GetFileAttributesW(pathW.data());
		if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) == 0) {
			mode |= Permission::Write;
		}
		return mode;
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			if (AndroidAssetStream::TryOpenDirectory(strippedPath)) {
				return Permission::Read | Permission::Execute;
			} else if (AndroidAssetStream::TryOpenFile(strippedPath)) {
				return Permission::Read;
			} else {
				return Permission::None;
			}
		}
#	endif
		struct stat sb;
		if (!TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			return Permission::None;
		}
		return NativeModeToEnum(sb.st_mode);
#endif
	}

	bool FileSystem::ChangePermissions(StringView path, Permission mode)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		DWORD attrs = ::GetFileAttributesW(pathW.data());
		if (attrs != INVALID_FILE_ATTRIBUTES) {
			if ((mode & Permission::Write) == Permission::Write && (attrs & FILE_ATTRIBUTE_READONLY) == FILE_ATTRIBUTE_READONLY) {
				// Adding the write permission
				attrs &= ~FILE_ATTRIBUTE_READONLY;
				return ::SetFileAttributesW(pathW.data(), attrs);
			} else if ((mode & Permission::Write) != Permission::Write && (attrs & FILE_ATTRIBUTE_READONLY) != FILE_ATTRIBUTE_READONLY) {
				// Removing the write permission
				attrs |= FILE_ATTRIBUTE_READONLY;
				return ::SetFileAttributesW(pathW.data(), attrs);
			}
			return true;
		}
		return false;
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return false;
		}
#	endif
#	if defined(DEATH_TARGET_N64)
		// Nothing libdragon mounts keeps permission bits (see HasFilePermissions), and there is no chmod()
		// behind its newlib glue to change them with
		static_cast<void>(mode);
		return false;
#	else
		struct stat sb;
		if (!TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			return false;
		}
		const std::uint32_t currentMode = sb.st_mode;
		std::uint32_t newMode = AddPermissionsToCurrent(currentMode & ~(S_IRUSR | S_IWUSR | S_IXUSR), mode);
		return (::chmod(nullTerminatedPath.data(), newMode) == 0);
#	endif
#endif
	}

	bool FileSystem::AddPermissions(StringView path, Permission mode)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		DWORD attrs = ::GetFileAttributesW(pathW.data());
		if (attrs != INVALID_FILE_ATTRIBUTES) {
			// Adding the write permission
			if ((mode & Permission::Write) == Permission::Write && (attrs & FILE_ATTRIBUTE_READONLY) == FILE_ATTRIBUTE_READONLY) {
				attrs &= ~FILE_ATTRIBUTE_READONLY;
				return ::SetFileAttributesW(pathW.data(), attrs);
			}
			return true;
		}
		return false;
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return false;
		}
#	endif
#	if defined(DEATH_TARGET_N64)
		// See ChangePermissions()
		static_cast<void>(mode);
		return false;
#	else
		struct stat sb;
		if (!TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			return false;
		}
		const std::uint32_t currentMode = sb.st_mode;
		const std::uint32_t newMode = AddPermissionsToCurrent(currentMode, mode);
		return (::chmod(nullTerminatedPath.data(), newMode) == 0);
#	endif
#endif
	}

	bool FileSystem::RemovePermissions(StringView path, Permission mode)
	{
		if (path.empty()) return false;

#if defined(DEATH_TARGET_WINDOWS)
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		DWORD attrs = ::GetFileAttributesW(pathW.data());
		if (attrs != INVALID_FILE_ATTRIBUTES) {
			// Removing the write permission
			if ((mode & Permission::Write) == Permission::Write && (attrs & FILE_ATTRIBUTE_READONLY) != FILE_ATTRIBUTE_READONLY) {
				attrs |= FILE_ATTRIBUTE_READONLY;
				return ::SetFileAttributesW(pathW.data(), attrs);
			}
			return true;
		}
		return false;
#else
		auto nullTerminatedPath = String::nullTerminatedView(path);
#	if defined(DEATH_TARGET_ANDROID)
		if (AndroidAssetStream::TryGetAssetPath(nullTerminatedPath)) {
			return false;
		}
#	endif
#	if defined(DEATH_TARGET_N64)
		// See ChangePermissions()
		static_cast<void>(mode);
		return false;
#	else
		struct stat sb;
		if (!TryGetFileStatus(nullTerminatedPath.data(), sb)) {
			return false;
		}
		const std::uint32_t currentMode = sb.st_mode;
		const std::uint32_t newMode = RemovePermissionsFromCurrent(currentMode, mode);
		return (::chmod(nullTerminatedPath.data(), newMode) == 0);
#	endif
#endif
	}

	bool FileSystem::LaunchDirectoryAsync(StringView path)
	{
#if defined(DEATH_TARGET_IOS)
		// No Finder, but the Files app opens a directory of the app's own "Documents" through its `shareddocuments://` URL scheme
		if (!DirectoryExists(path)) {
			return false;
		}
		Class nsStringClass = objc_getClass("NSString");
		Class nsUrlClass = objc_getClass("NSURL");
		Class uiApplicationClass = objc_getClass("UIApplication");
		if (nsStringClass != nullptr && nsUrlClass != nullptr && uiApplicationClass != nullptr) {
			String url = "shareddocuments://"_s + GetAbsolutePath(path);
			id urlString = ((id(*)(Class, SEL, const char*))objc_msgSend)(nsStringClass, sel_getUid("stringWithUTF8String:"), url.data());
			id nsUrl = ((id(*)(Class, SEL, id))objc_msgSend)(nsUrlClass, sel_getUid("URLWithString:"), urlString);
			if (nsUrl == nullptr) {
				return false;
			}
			id application = ((id(*)(Class, SEL))objc_msgSend)(uiApplicationClass, sel_getUid("sharedApplication"));
			((void(*)(id, SEL, id, id, id))objc_msgSend)(application, sel_getUid("openURL:options:completionHandler:"), nsUrl, nullptr, nullptr);
			return true;
		}
		return false;
#elif defined(DEATH_TARGET_APPLE)
		if (!DirectoryExists(path)) {
			return false;
		}
		Class nsStringClass = objc_getClass("NSString");
		Class nsUrlClass = objc_getClass("NSURL");
		Class nsWorkspaceClass = objc_getClass("NSWorkspace");
		if (nsStringClass != nullptr && nsUrlClass != nullptr && nsWorkspaceClass != nullptr) {
			id pathString = ((id(*)(Class, SEL, const char*))objc_msgSend)(nsStringClass, sel_getUid("stringWithUTF8String:"), String::nullTerminatedView(path).data());
			id pathUrl = ((id(*)(Class, SEL, id))objc_msgSend)(nsUrlClass, sel_getUid("fileURLWithPath:"), pathString);
			id workspaceInstance = ((id(*)(Class, SEL))objc_msgSend)(nsWorkspaceClass, sel_getUid("sharedWorkspace"));
			return ((bool(*)(id, SEL, id))objc_msgSend)(workspaceInstance, sel_getUid("openURL:"), pathUrl);
		}
		return false;
#elif defined(DEATH_TARGET_WINDOWS_RT)
		if (!DirectoryExists(path)) {
			return false;
		}
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		std::int32_t lengthW = Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		winrt::Windows::System::Launcher::LaunchFolderPathAsync(winrt::hstring(pathW.data(), (winrt::hstring::size_type)lengthW));
		return true;
#elif defined(DEATH_TARGET_WINDOWS)
		if (!DirectoryExists(path)) {
			return false;
		}
		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		return (INT_PTR)::ShellExecuteW(NULL, nullptr, pathW.data(), nullptr, nullptr, SW_SHOWNORMAL) > 32;
#elif defined(DEATH_TARGET_UNIX)
		if (!DirectoryExists(path)) {
			return false;
		}

		pid_t child = ::fork();
		if (child < 0) {
			return false;
		}
		if (child == 0) {
			pid_t doubleFork = ::fork();
			if (doubleFork < 0) {
				_exit(1);
			}
			if (doubleFork == 0) {
				TryCloseAllFileDescriptors();

				RedirectFileDescriptorToNull(STDIN_FILENO);
				RedirectFileDescriptorToNull(STDOUT_FILENO);
				RedirectFileDescriptorToNull(STDERR_FILENO);

				// Execute child process in a new process group
				::setsid();

				// Execute "xdg-open"
				::execlp("xdg-open", "xdg-open", String::nullTerminatedView(path).data(), (char*)0);
				_exit(1);
			} else {
				_exit(0);
			}
		}

		std::int32_t status;
		::waitpid(child, &status, 0);
		return (WEXITSTATUS(status) == 0);
#else
		return false;
#endif
	}

#if defined(DEATH_TARGET_EMSCRIPTEN)
	bool FileSystem::MountAsPersistent(StringView path)
	{
		// It's calling asynchronous API synchronously, so it can block main thread for a while
		std::int32_t result = __asyncjs__MountAsPersistent(path.data(), path.size());
		if (!result) {
#	if defined(DEATH_TRACE_VERBOSE_IO)
			LOGW("MountAsPersistent(\"{}\") failed", path);
#	endif
			return false;
		}
		return true;
	}

	void FileSystem::SyncToPersistent()
	{
		EM_ASM({
			FS.syncfs(false, function(err) {
				// Don't wait for completion, it should take ~1 second, so it doesn't matter
			});
		});
	}
#endif

	std::unique_ptr<Stream> FileSystem::Open(StringView path, FileAccess mode, std::int32_t bufferSize)
	{
#if defined(DEATH_TARGET_ANDROID)
		if (auto strippedPath = AndroidAssetStream::TryGetAssetPath(path)) {
			// AndroidAssetStream is not buffered, so bufferSize is ignored here
			return std::make_unique<AndroidAssetStream>(strippedPath, mode);
		}
#endif
		return std::make_unique<FileStream>(path, mode, bufferSize);
	}

#if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX) || \
		(defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT))
	void FileSystem::MapDeleter::operator()(const char* const data, const std::size_t size)
	{
#	if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
		if (data != nullptr) ::munmap(const_cast<char*>(data), size);
		if (_fd != 0) ::close(_fd);
#	elif defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		if (data != nullptr) ::UnmapViewOfFile(data);
		if (_hMap != nullptr) ::CloseHandle(_hMap);
		if (_hFile != NULL) ::CloseHandle(_hFile);
		static_cast<void>(size);
#	endif
	}

	std::optional<Array<char, FileSystem::MapDeleter>> FileSystem::OpenAsMemoryMapped(StringView path, FileAccess mode)
	{
#	if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
		int flags, prot;
		switch (mode) {
			case FileAccess::Read:
				flags = O_RDONLY;
				prot = PROT_READ;
				break;
			case FileAccess::ReadWrite:
				flags = O_RDWR;
				prot = PROT_READ | PROT_WRITE;
				break;
			default:
#		if defined(DEATH_TRACE_VERBOSE_IO)
				LOGE("Failed to open file \"{}\" because of invalid mode ({})", path, std::uint32_t(mode));
#		endif
				return {};
		}

#		if defined(O_CLOEXEC)
		// The descriptor stays open while the file is mapped, child processes mustn't inherit it
		flags |= O_CLOEXEC;
#		endif

		const std::int32_t fd = ::open(String::nullTerminatedView(path).data(), flags);
		if (fd == -1) {
#		if defined(DEATH_TRACE_VERBOSE_IO)
			LOGE("Failed to open file \"{}\" with error {}{}", path, errno, __GetUnixErrorSuffix(errno));
#		endif
			return {};
		}

		// Explicitly fail if opening directories for reading on Unix to prevent silent errors
		struct stat sb;
		if (::fstat(fd, &sb) == 0 && S_ISDIR(sb.st_mode)) {
#		if defined(DEATH_TRACE_VERBOSE_IO)
			LOGE("Cannot open directory \"{}\" as memory-mapped file", path);
#		endif
			::close(fd);
			return {};
		}

		const off_t currentPos = ::lseek(fd, 0, SEEK_CUR);
		const std::size_t size = ::lseek(fd, 0, SEEK_END);
		::lseek(fd, currentPos, SEEK_SET);

		// Can't call mmap() with a zero size, so if the file is empty just set the pointer to null - but for consistency keep
		// the fd open and let it be handled by the deleter. Array guarantees that deleter gets called even in case of a null data.
		char* data;
		if (size == 0) {
			data = nullptr;
		} else if ((data = reinterpret_cast<char*>(::mmap(nullptr, size, prot, MAP_SHARED, fd, 0))) == MAP_FAILED) {
			::close(fd);
			return {};
		}

		return Array<char, MapDeleter>{data, size, MapDeleter{fd}};
#	elif defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		DWORD fileDesiredAccess, shareMode, protect, mapDesiredAccess;
		switch (mode) {
			case FileAccess::Read:
				fileDesiredAccess = GENERIC_READ;
				shareMode = FILE_SHARE_READ;
				protect = PAGE_READONLY;
				mapDesiredAccess = FILE_MAP_READ;
				break;
			case FileAccess::ReadWrite:
				fileDesiredAccess = GENERIC_READ | GENERIC_WRITE;
				shareMode = FILE_SHARE_READ | FILE_SHARE_WRITE;
				protect = PAGE_READWRITE;
				mapDesiredAccess = FILE_MAP_ALL_ACCESS;
				break;
			default:
#		if defined(DEATH_TRACE_VERBOSE_IO)
				LOGE("Failed to open file \"{}\" because of invalid mode ({})", path, std::uint32_t(mode));
#		endif
				return {};
		}

		SmallVector<wchar_t, MAX_PATH + 1> pathW(path.size() + 1);
		Utf8::ToUtf16(pathW.data(), std::int32_t(pathW.size()), path.data(), std::int32_t(path.size()));
		HANDLE hFile = ::CreateFileW(pathW.data(), fileDesiredAccess, shareMode, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile == INVALID_HANDLE_VALUE) {
#		if defined(DEATH_TRACE_VERBOSE_IO)
			DWORD error = ::GetLastError();
			LOGE("Failed to open file \"{}\" with error 0x{:.8x}{}", path, error, __GetWin32ErrorSuffix(error));
#		endif
			return {};
		}

		const std::size_t size = ::GetFileSize(hFile, nullptr);

		// Can't call CreateFileMapping() with a zero size, so if the file is empty just set the pointer to null -- but for consistency keep
		// the handle open and let it be handled by the deleter. Array guarantees that deleter gets called even in case of a null data.
		HANDLE hMap;
		char* data;
		if (size == 0) {
			hMap = {};
			data = nullptr;
		} else {
			if (!(hMap = ::CreateFileMappingW(hFile, nullptr, protect, 0, 0, nullptr))) {
#		if defined(DEATH_TRACE_VERBOSE_IO)
				DWORD error = ::GetLastError();
				LOGE("Failed to open file \"{}\" with error 0x{:.8x}{}", path, error, __GetWin32ErrorSuffix(error));
#		endif
				::CloseHandle(hFile);
				return {};
			}

			if (!(data = reinterpret_cast<char*>(::MapViewOfFile(hMap, mapDesiredAccess, 0, 0, 0)))) {
#		if defined(DEATH_TRACE_VERBOSE_IO)
				DWORD error = ::GetLastError();
				LOGE("Failed to open file \"{}\" with error 0x{:.8x}{}", path, error, __GetWin32ErrorSuffix(error));
#		endif
				::CloseHandle(hMap);
				::CloseHandle(hFile);
				return {};
			}
		}

		return Array<char, MapDeleter>{data, size, MapDeleter{hFile, hMap}};
#	endif
	}
#endif

}}
