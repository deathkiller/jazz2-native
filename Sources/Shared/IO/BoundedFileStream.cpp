#include "BoundedFileStream.h"

namespace Death { namespace IO {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	BoundedFileStream::BoundedFileStream(Containers::StringView path, std::uint64_t offset, std::uint32_t size, std::int32_t bufferSize)
		: BoundedFileStream(Containers::String{path}, offset, size, bufferSize)
	{
	}

	BoundedFileStream::BoundedFileStream(Containers::String&& path, std::uint64_t offset, std::uint32_t size, std::int32_t bufferSize)
		: _underlyingStream(FileSystem::Open(path, FileAccess::Read, bufferSize)), _offset(offset), _size(size), _position(0)
	{
		_underlyingStream->Seek(static_cast<std::int64_t>(offset), SeekOrigin::Begin);
	}

	BoundedFileStream::BoundedFileStream(std::shared_ptr<FileStreamPool> pool, std::uint64_t offset, std::uint32_t size, std::int32_t bufferSize)
		: _underlyingStream(pool->Acquire(bufferSize)), _pool(Death::move(pool)), _offset(offset), _size(size), _position(0)
	{
		_underlyingStream->Seek(static_cast<std::int64_t>(offset), SeekOrigin::Begin);
	}

	BoundedFileStream::~BoundedFileStream()
	{
		Dispose();
	}

	void BoundedFileStream::Dispose()
	{
		if (_underlyingStream != nullptr) {
			if (_pool != nullptr) {
				// Back to the pool with the file still open, for the next resource read from the same archive
				_pool->Release(Death::move(_underlyingStream));
				_pool = nullptr;
			}
			// A stream that was not pooled (or that the full pool declined) closes the file here
			_underlyingStream = nullptr;
		}
	}

	std::int64_t BoundedFileStream::Seek(std::int64_t offset, SeekOrigin origin)
	{
		if (_underlyingStream == nullptr) {
			return Stream::Invalid;
		}

		std::int64_t newPos;
		switch (origin) {
			case SeekOrigin::Begin: newPos = offset; break;
			case SeekOrigin::Current: newPos = _position + offset; break;
			case SeekOrigin::End: newPos = static_cast<std::int64_t>(_size) + offset; break;
			default: return Stream::OutOfRange;
		}

		if (newPos < 0 || newPos > static_cast<std::int64_t>(_size)) {
			return Stream::OutOfRange;
		}
		std::int64_t underlyingPos = _underlyingStream->Seek(static_cast<std::int64_t>(_offset) + newPos, SeekOrigin::Begin);
		if (underlyingPos < static_cast<std::int64_t>(_offset)) {
			return (underlyingPos < 0 ? underlyingPos : Stream::OutOfRange);
		}
		_position = underlyingPos - static_cast<std::int64_t>(_offset);
		return _position;
	}

	std::int64_t BoundedFileStream::GetPosition() const
	{
		if (_underlyingStream == nullptr) {
			return Stream::Invalid;
		}
		return _position;
	}

	std::int64_t BoundedFileStream::Read(void* destination, std::int64_t bytesToRead)
	{
		if (bytesToRead <= 0) {
			return 0;
		}

		DEATH_ASSERT(destination != nullptr, "destination is null", 0);
		if (_underlyingStream == nullptr) {
			return Stream::Invalid;
		}

		if (bytesToRead > static_cast<std::int64_t>(_size) - _position) {
			bytesToRead = static_cast<std::int64_t>(_size) - _position;
			if (bytesToRead <= 0) {
				return 0;
			}
		}

		std::int64_t bytesRead = _underlyingStream->Read(destination, bytesToRead);
		if (bytesRead > 0) {
			_position += bytesRead;
		}
		return bytesRead;
	}

	std::int64_t BoundedFileStream::Write(const void* source, std::int64_t bytesToWrite)
	{
		// Not supported
		return Stream::Invalid;
	}

	bool BoundedFileStream::Flush()
	{
		// Not supported
		return true;
	}

	bool BoundedFileStream::IsValid()
	{
		return (_underlyingStream != nullptr && _underlyingStream->IsValid());
	}

	std::int64_t BoundedFileStream::GetSize() const
	{
		return _size;
	}

	std::int64_t BoundedFileStream::SetSize(std::int64_t size)
	{
		return Stream::Invalid;
	}

}}