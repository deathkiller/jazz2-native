#include "AtomicFile.h"

#if defined(WITH_EDITOR) || defined(WITH_LEVEL_PACKS) || defined(WITH_MULTIPLAYER) || defined(WITH_ANGELSCRIPT_TOOLS)

#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <IO/FileSystem.h>

#if defined(__linux__) || defined(DEATH_TARGET_APPLE) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#	define ATOMIC_FILE_USE_POSIX
#	include <climits>
#	include <cstdlib>
#	include <fcntl.h>
#	include <sys/stat.h>
#	include <unistd.h>
#endif

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::Utils
{
	namespace
	{
		// Passes everything to the file and remembers whether any write came up short
		class CheckedStream : public Stream
		{
		public:
			explicit CheckedStream(Stream& target) : _target(target), _failed(false) {}

			void Dispose() override {}
			std::int64_t Seek(std::int64_t offset, SeekOrigin origin) override { return _target.Seek(offset, origin); }
			std::int64_t GetPosition() const override { return _target.GetPosition(); }
			std::int64_t Read(void* destination, std::int64_t bytesToRead) override { return _target.Read(destination, bytesToRead); }
			std::int64_t Write(const void* source, std::int64_t bytesToWrite) override {
				std::int64_t written = _target.Write(source, bytesToWrite);
				if (bytesToWrite > 0 && written != bytesToWrite) {
					_failed = true;
				}
				return written;
			}
			bool Flush() override { return _target.Flush(); }
			bool IsValid() override { return !_failed && _target.IsValid(); }
			std::int64_t GetSize() const override { return _target.GetSize(); }
			std::int64_t SetSize(std::int64_t size) override { return _target.SetSize(size); }

			bool HasFailed() const { return _failed; }

		private:
			Stream& _target;
			bool _failed;
		};

		// A file reached through a symbolic link is replaced where the link leads, the link would be replaced by a file
		// of its own otherwise, and the file it led to would stay as it was
		String ResolveTarget(StringView path)
		{
#if defined(ATOMIC_FILE_USE_POSIX)
			String nullTerminated = String::nullTerminatedView(path);
			struct stat info;
			if (::lstat(nullTerminated.data(), &info) == 0 && S_ISLNK(info.st_mode)) {
				char resolved[PATH_MAX];
				if (::realpath(nullTerminated.data(), resolved) != nullptr) {
					return String(resolved);
				}
			}
#endif
			return String(path);
		}

		// The rename is lasting only once the directory it's in is written too, on a file system that doesn't do so by itself
		void SyncDirectory(StringView path)
		{
#if defined(ATOMIC_FILE_USE_POSIX)
			String directory = fs::GetDirectoryName(path);
			if (directory.empty()) {
				directory = "."_s;
			}
			std::int32_t fd = ::open(directory.data(), O_RDONLY);
			if (fd >= 0) {
				::fsync(fd);
				::close(fd);
			}
#else
			static_cast<void>(path);
#endif
		}

		// Writes the whole content into the temporary file, it has the same permissions as the file it replaces then
		bool WriteTemporary(const String& path, const String& tempPath, Function<bool(Stream&)>& write, bool isPrivate)
		{
#if defined(ATOMIC_FILE_USE_POSIX)
			struct stat info;
			bool isReplaced = (::stat(path.data(), &info) == 0);
			if (isReplaced || isPrivate) {
				// Nobody else can read it while it's being written, also if one was left there before
				::unlink(tempPath.data());
				std::int32_t fd = ::open(tempPath.data(), O_WRONLY | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
				if (fd >= 0) {
					::close(fd);
				}
			}
#else
			static_cast<void>(isPrivate);
#endif
			bool success;
			{
				auto s = fs::Open(tempPath, FileAccess::Write);
				if (!s->IsValid()) {
					LOGE("File \"{}\" cannot be created", tempPath);
					return false;
				}
				CheckedStream checked(*s);
				success = write(checked);
				// The last buffered bytes are written by the flush, only then a full disk shows up
				success = (success && !checked.HasFailed() && s->Flush());
			}
			if (!success) {
				fs::RemoveFile(tempPath);
				LOGE("File \"{}\" cannot be written", path);
				return false;
			}
#if defined(ATOMIC_FILE_USE_POSIX)
			if (isReplaced && ::chmod(tempPath.data(), info.st_mode & 07777) != 0) {
				LOGW("Permissions of file \"{}\" cannot be kept", path);
			}
#endif
			return true;
		}

		bool CopyToBackup(const String& path, const String& backupPath)
		{
#if defined(ATOMIC_FILE_USE_POSIX)
			// An older one can still be readable by more users than the file is now
			struct stat info;
			if (::stat(path.data(), &info) == 0) {
				::chmod(backupPath.data(), (info.st_mode & 07777) | S_IWUSR);
			}
#endif
			return fs::Copy(path, backupPath, true);
		}

		bool ReplaceByTemporary(StringView tempPath, StringView path)
		{
			// The move replaces the target in one step, the old file stays where it was if it fails
			if (!fs::Move(tempPath, path)) {
				LOGE("File \"{}\" cannot be replaced, the new content was left in \"{}\"", path, tempPath);
				return false;
			}
			SyncDirectory(path);
			return true;
		}
	}

	bool AtomicFile::Write(StringView requestedPath, Function<bool(Stream&)>&& write, bool keepBackup, bool isPrivate)
	{
		if (requestedPath.empty()) {
			return false;
		}

		String path = ResolveTarget(requestedPath);
		String tempPath = path + ".tmp"_s;
		if (!WriteTemporary(path, tempPath, write, isPrivate)) {
			return false;
		}

		if (keepBackup && fs::FileExists(path)) {
			String backupPath = path + ".bak"_s;
			// Not a reason to fail, the new content is complete
			if (!CopyToBackup(path, backupPath)) {
				LOGW("Backup \"{}\" cannot be written", backupPath);
			}
		}

		return ReplaceByTemporary(tempPath, path);
	}

	bool AtomicFile::Write(StringView path, const void* data, std::int64_t size, bool keepBackup, bool isPrivate)
	{
		return Write(path, [data, size](Stream& s) {
			return (size <= 0 || s.Write(data, size) == size);
		}, keepBackup, isPrivate);
	}

	bool AtomicFile::Stage(StringView requestedPath, Function<bool(Stream&)>&& write)
	{
		if (requestedPath.empty()) {
			return false;
		}

		String path = ResolveTarget(requestedPath);
		return WriteTemporary(path, path + ".tmp"_s, write, false);
	}

	bool AtomicFile::Commit(StringView requestedPath, bool keepBackup)
	{
		String path = ResolveTarget(requestedPath);
		String tempPath = path + ".tmp"_s;
		if (keepBackup && fs::FileExists(path)) {
			String backupPath = path + ".bak"_s;
			if (!CopyToBackup(path, backupPath)) {
				// Committed together with other files, it has to be possible to put it back
				LOGE("Backup \"{}\" cannot be written", backupPath);
				return false;
			}
		}
		return ReplaceByTemporary(tempPath, path);
	}

	void AtomicFile::Discard(StringView requestedPath)
	{
		String path = ResolveTarget(requestedPath);
		fs::RemoveFile(String(path + ".tmp"_s));
	}

	bool AtomicFile::RestoreBackup(StringView requestedPath, bool existedBefore)
	{
		String path = ResolveTarget(requestedPath);
		if (!existedBefore) {
			return fs::RemoveFile(path);
		}
		String backupPath = path + ".bak"_s;
		String tempPath = path + ".tmp"_s;
		// Copied next to the file and moved over it in one step, a copy straight over it would leave it cut short if it
		// failed in the middle; the backup stays in case the file can't be replaced now either
		if (!fs::Copy(backupPath, tempPath, true)) {
			fs::RemoveFile(tempPath);
			LOGE("Backup \"{}\" cannot be put back", backupPath);
			return false;
		}
		return ReplaceByTemporary(tempPath, path);
	}

	void AtomicFile::MakePrivate(StringView path)
	{
#if defined(ATOMIC_FILE_USE_POSIX)
		String nullTerminated = String::nullTerminatedView(path);
		struct stat info;
		if (::stat(nullTerminated.data(), &info) == 0) {
			if ((info.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
				::chmod(nullTerminated.data(), info.st_mode & 07777 & ~(S_IRWXG | S_IRWXO));
			}
		} else {
			std::int32_t fd = ::open(nullTerminated.data(), O_WRONLY | O_CREAT, S_IRUSR | S_IWUSR);
			if (fd >= 0) {
				::close(fd);
			}
		}
#else
		static_cast<void>(path);
#endif
	}
}

#endif
