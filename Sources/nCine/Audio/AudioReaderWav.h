#pragma once

#include "IAudioReader.h"

#include <memory>

#include <IO/Stream.h>

namespace nCine
{
	class IFile;

	/**
		@brief Audio reader for the WAVE (`.wav`) format
	*/
	class AudioReaderWav : public IAudioReader
	{
	public:
		/**
		 * @param bytesPerSample	Needed to byte-swap the samples on big-endian targets
		 * @param channelCount		Needed to tell frames apart, see @ref SeekToFrame()
		 * @param dataOffset		Where the samples begin in the file, the stream has to be there already
		 * @param dataSize			Size of the samples in bytes, the file can have other chunks after them
		 */
		AudioReaderWav(std::unique_ptr<Death::IO::Stream> fileHandle, std::int32_t bytesPerSample, std::int32_t channelCount, std::int64_t dataOffset, std::int64_t dataSize);

		AudioReaderWav(const AudioReaderWav&) = delete;
		AudioReaderWav& operator=(const AudioReaderWav&) = delete;

		std::int32_t Read(void* buffer, std::int32_t bufferSize) const override;
		void Rewind() const override;

		bool CanSeek() const override;
		std::int64_t GetFramePosition() const override;
		bool SeekToFrame(std::int64_t frame) override;

	private:
		std::unique_ptr<Death::IO::Stream> _fileHandle;
		std::int32_t _bytesPerSample;
		std::int32_t _channelCount;
		std::int64_t _dataOffset;
		std::int64_t _dataSize;
	};
}
