#pragma once

#include "../../Main.h"

#if defined(WITH_VORBIS) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "IAudioReader.h"

#include <memory>

#ifndef DOXYGEN_GENERATING_OUTPUT
#define OV_EXCLUDE_STATIC_CALLBACKS
#include <ogg/ogg.h>
#include <vorbis/vorbisfile.h>
#endif

#if defined(WITH_VORBIS_DYNAMIC) && defined(DEATH_TARGET_WINDOWS)
#	include <CommonWindows.h>
#endif

#include <IO/Stream.h>

namespace nCine
{
	class AudioLoaderOgg;

	/**
		@brief Audio reader for the Ogg Vorbis format, backed by `libvorbis`
	*/
	class AudioReaderOgg : public IAudioReader
	{
		friend class AudioLoaderOgg;

	public:
		AudioReaderOgg(std::unique_ptr<Death::IO::Stream> fileHandle, const OggVorbis_File& oggFile);
		~AudioReaderOgg() override;

		AudioReaderOgg(const AudioReaderOgg&) = delete;
		AudioReaderOgg& operator=(const AudioReaderOgg&) = delete;

		std::int32_t Read(void* buffer, std::int32_t bufferSize) const override;
		void Rewind() const override;

		bool CanSeek() const override;
		std::int64_t GetFramePosition() const override;
		bool SeekToFrame(std::int64_t frame) override;

	private:
		/** @brief Audio file handle */
		std::unique_ptr<Death::IO::Stream> _fileHandle;
		/** @brief Vorbisfile decoder handle */
		mutable OggVorbis_File _oggFile;

#if defined(WITH_VORBIS_DYNAMIC)
		using ov_clear_t = decltype(ov_clear);
		using ov_read_t = decltype(ov_read);
		using ov_raw_seek_t = decltype(ov_raw_seek);
		using ov_info_t = decltype(ov_info);
		using ov_open_callbacks_t = decltype(ov_open_callbacks);
		using ov_pcm_total_t = decltype(ov_pcm_total);
		using ov_time_total_t = decltype(ov_time_total);
		using ov_pcm_seek_t = decltype(ov_pcm_seek);
		using ov_pcm_tell_t = decltype(ov_pcm_tell);

		static HMODULE _ovLib;
		static bool _ovLibInitialized;
		static ov_clear_t* _ov_clear;
		static ov_read_t* _ov_read;
		static ov_raw_seek_t* _ov_raw_seek;
		static ov_info_t* _ov_info;
		static ov_open_callbacks_t* _ov_open_callbacks;
		static ov_pcm_total_t* _ov_pcm_total;
		static ov_time_total_t* _ov_time_total;
		// Optional, a library without them only can't seek
		static ov_pcm_seek_t* _ov_pcm_seek;
		static ov_pcm_tell_t* _ov_pcm_tell;

		static bool TryLoadLibrary();
#endif
	};
}

#endif
