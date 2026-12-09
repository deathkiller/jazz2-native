#pragma once

#if defined(WITH_SBAUDIO) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../AudioDeviceBase.h"

namespace nCine
{
	/**
		@brief MS-DOS implementation of @ref IAudioDevice on top of a Sound Blaster

		Everything is software-mixed on the main thread into one stream (integer accumulator, 32.32 fixed-point
		cursors, Q15 gains), topped up once per frame from @ref UpdatePlayers() ahead of the position the card
		plays from. The card loops over a buffer in conventional memory through auto-initialized DMA and its
		interrupt is only acknowledged. A Sound Blaster 16 plays 16-bit stereo, older cards 8-bit mono.
	*/
	class DosAudioDevice : public AudioDeviceBase
	{
	public:
		DosAudioDevice();
		~DosAudioDevice() override;

		bool IsValid() const override;

		const char* GetName() const override;

		void SetGain(float gain) override;

		void UpdateListener(const Vector3f& position, const Vector3f& velocity) override;

		std::int32_t GetNativeFrequency() override;
		void SetMixingFrequency(std::int32_t frequency) override;

		std::uint32_t RegisterPlayer(IAudioPlayer* player) override;
		void UpdatePlayers() override;

		std::uint32_t CreateBuffer(BufferUsage usage) override;
		void DeleteBuffer(std::uint32_t bufferId) override;
		bool UploadBuffer(std::uint32_t bufferId, BufferFormat format, const void* data, std::int32_t size, std::int32_t frequency) override;

		void SetSourceBuffer(std::uint32_t sourceId, std::uint32_t bufferId) override;
		void SetSourceGain(std::uint32_t sourceId, float gain) override;
		void SetSourcePitch(std::uint32_t sourceId, float pitch) override;
		void SetSourceLooping(std::uint32_t sourceId, bool looping) override;
		void SetSourceRelative(std::uint32_t sourceId, bool relative) override;
		void SetSourcePosition(std::uint32_t sourceId, const Vector3f& position) override;
		void SetSourceLowPass(std::uint32_t sourceId, float value) override;
		std::int32_t GetSourceSampleOffset(std::uint32_t sourceId) override;
		void SetSourceSampleOffset(std::uint32_t sourceId, std::int32_t offset) override;
		void PlaySource(std::uint32_t sourceId) override;
		void PauseSource(std::uint32_t sourceId) override;
		void StopSource(std::uint32_t sourceId) override;
		bool IsSourcePlaying(std::uint32_t sourceId) override;

		void QueueBuffer(std::uint32_t sourceId, std::uint32_t bufferId) override;
		std::int32_t GetProcessedBufferCount(std::uint32_t sourceId) override;
		void UnqueueBuffers(std::uint32_t sourceId, std::int32_t count, std::uint32_t* bufferIds) override;

		void SuspendDevice() override;
		void ResumeDevice() override;

	protected:
		void OnBlockingOperationBegan() override;

	private:
		/** @brief Sources the mixer walks, a silent one costs nothing */
		static constexpr std::int32_t MaxSources = 32;
		/** @brief Upper bound on the streaming queue of a source (@ref AudioStream uses three) */
		static constexpr std::int32_t MaxQueuedBuffers = 4;
		/** @brief The mixer always works in stereo, an 8-bit card gets the two channels averaged */
		static constexpr std::int32_t ChannelCount = 2;
		/** @brief Frames mixed per block */
		static constexpr std::int32_t BlockFrames = 1024;
		/** @brief Frames of the buffer the card loops over */
		static constexpr std::int32_t RingFrames = 8192;
		/** @brief Frames kept mixed ahead of the card, both the latency and the headroom for a late frame */
		static constexpr std::int32_t TargetQueuedFrames = RingFrames / 2;
		/** @brief Entries the buffer table starts with */
		static constexpr std::int32_t InitialBufferCapacity = 64;

		/** @brief One uploaded PCM buffer, interleaved */
		struct Buffer
		{
			bool Used = false;
			std::uint8_t* Samples = nullptr;
			std::int32_t Capacity = 0;
			std::int32_t BytesPerSample = 2;
			std::int32_t ChannelCount = 1;
			std::int32_t Frequency = 22050;
			std::int32_t FrameCount = 0;
		};

		/** @brief One mixer voice */
		struct Source
		{
			bool Playing = false;
			bool Paused = false;
			bool Looping = false;
			bool Relative = true;
			float Gain = 1.0f;
			float Pitch = 1.0f;
			Vector3f Position = Vector3f(0.0f, 0.0f, 0.0f);

			std::uint32_t BufferId = 0;
			/** @brief Playback cursor in 32.32 fixed-point frames */
			std::int64_t Cursor = 0;

			std::uint32_t Queue[MaxQueuedBuffers] = {};
			std::int32_t QueueCount = 0;
			std::uint32_t Processed[MaxQueuedBuffers] = {};
			std::int32_t ProcessedCount = 0;
		};

		bool _valid;
		bool _suspended;
		/** @brief Rate the card plays at, which is what the mixer resamples to */
		std::int32_t _outputFrequency;
		/** @brief Whether the card plays 16-bit stereo, 8-bit mono otherwise */
		bool _sixteenBit;
		/** @brief DMA channel the card fetches the samples through */
		std::int32_t _dmaChannel;
		/** @brief Selector and physical address of the buffer in conventional memory the card loops over */
		std::int32_t _ringSelector;
		std::uint32_t _ringAddress;
		/** @brief Frame the mixer writes next, negative to start again just ahead of the card */
		std::int32_t _writeFrame;

		/** @brief The one block the mixer fills before it is copied into the ring */
		std::int16_t* _block;
		/** @brief 32-bit accumulator the sources are summed into before clamping */
		std::int32_t* _mixBuffer;

		Buffer* _buffers;
		std::int32_t _bufferCount;
		std::int32_t _bufferCapacity;

		Source _sources[MaxSources];

		DosAudioDevice(const DosAudioDevice&) = delete;
		DosAudioDevice& operator=(const DosAudioDevice&) = delete;

		Source* GetSource(std::uint32_t sourceId);
		Buffer* GetActiveBuffer(Source& source);
		void ReleaseBuffer(Buffer& buffer);

		/** @brief Fills the ring with silence */
		void SilenceRing();
		/** @brief Programs the DMA controller and the card and starts looping over the ring */
		void StartPlayback();
		/** @brief Returns the frame of the ring the card is playing */
		std::int32_t GetPlayFrame() const;
		/** @brief Tops the ring up to @ref TargetQueuedFrames ahead of the card, mixing a block at a time */
		void FillRing();
		void MixInto(std::int16_t* output, std::int32_t frames);
		bool MixSource(Source& source, std::int32_t* output, std::int32_t frames);
		void ComputePanning(const Source& source, float& leftGain, float& rightGain) const;
		static void ReadFrame(const Buffer& buffer, std::int32_t frame, std::int32_t& left, std::int32_t& right);
	};
}

#endif
