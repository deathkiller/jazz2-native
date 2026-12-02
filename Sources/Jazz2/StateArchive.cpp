#include "StateArchive.h"

#include <algorithm>
#include <cstring>

using namespace Death::IO;

namespace Jazz2
{
	StateArchive::StateArchive(Stream& stream, bool loading)
		: _stream(stream), _end(loading ? stream.GetSize() : 0), _loading(loading), _error(false)
	{
	}

	bool StateArchive::IsLoading() const
	{
		return _loading;
	}

	bool StateArchive::IsSaving() const
	{
		return !_loading;
	}

	bool StateArchive::HasError() const
	{
		return _error;
	}

	void StateArchive::SetError()
	{
		_error = true;
	}

	Stream& StateArchive::GetStream()
	{
		return _stream;
	}

	std::int64_t StateArchive::GetRemainingBytes() const
	{
		return (_loading ? std::max<std::int64_t>(_end - _stream.GetPosition(), 0) : 0);
	}

	void StateArchive::Bool(bool& value)
	{
		std::uint8_t stored = (value ? 1 : 0);
		Value(stored);
		value = (stored != 0);
	}

	void StateArchive::Bytes(void* data, std::int64_t size)
	{
		if (size <= 0) {
			return;
		}
		if (_loading) {
			if (CanRead(size)) {
				_stream.Read(data, size);
			} else {
				std::memset(data, 0, std::size_t(size));
			}
		} else {
			_stream.Write(data, size);
		}
	}

	bool StateArchive::CanRead(std::int64_t size)
	{
		if (_error || _stream.GetPosition() + size > _end) {
			_error = true;
			return false;
		}
		return true;
	}

	void StateArchive::VariableInt32Impl(std::int32_t& value)
	{
		if (_loading) {
			value = (CanRead(1) ? _stream.ReadVariableInt32() : 0);
			CheckVariableRead();
		} else {
			_stream.WriteVariableInt32(value);
		}
	}

	void StateArchive::VariableUint32Impl(std::uint32_t& value)
	{
		if (_loading) {
			value = (CanRead(1) ? _stream.ReadVariableUint32() : 0);
			CheckVariableRead();
		} else {
			_stream.WriteVariableUint32(value);
		}
	}

	void StateArchive::VariableInt64Impl(std::int64_t& value)
	{
		if (_loading) {
			value = (CanRead(1) ? _stream.ReadVariableInt64() : 0);
			CheckVariableRead();
		} else {
			_stream.WriteVariableInt64(value);
		}
	}

	void StateArchive::VariableUint64Impl(std::uint64_t& value)
	{
		if (_loading) {
			value = (CanRead(1) ? _stream.ReadVariableUint64() : 0);
			CheckVariableRead();
		} else {
			_stream.WriteVariableUint64(value);
		}
	}

	void StateArchive::CountImpl(std::uint32_t& count, std::uint32_t minBytesPerItem)
	{
		VariableUint32Impl(count);
		if (_loading && std::uint64_t(count) * std::max<std::uint32_t>(minBytesPerItem, 1) > std::uint64_t(GetRemainingBytes())) {
			_error = true;
			count = 0;
		}
	}

	void StateArchive::CheckVariableRead()
	{
		if (_stream.GetPosition() > _end) {
			_error = true;
		}
	}
}
