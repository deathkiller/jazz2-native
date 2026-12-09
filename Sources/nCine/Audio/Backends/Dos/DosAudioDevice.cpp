#include "DosAudioDevice.h"

#if defined(WITH_SBAUDIO)

#include "../../AudioMixerCommon.h"
#include "../../IAudioPlayer.h"
#include "../../../Backends/Dos/DosPlatform.h"
#include "../../../../Main.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>

#include <dos.h>
#include <dpmi.h>
#include <go32.h>
#include <pc.h>

namespace nCine
{
	namespace
	{
		// Page registers of the DMA channels 0-7
		const std::uint8_t DmaPagePorts[] = { 0x87, 0x83, 0x81, 0x82, 0x8F, 0x8B, 0x89, 0x8A };

		// Read by the interrupt handler, so they are locked in memory
		std::uint16_t _basePort = 0;
		std::uint16_t _acknowledgePort = 0;
		std::int32_t _irq = -1;

		bool _cardHooked = false;
		bool _irqWasMasked = false;
		_go32_dpmi_seginfo _previousHandler;
		_go32_dpmi_seginfo _handler;

		void OnSoundInterrupt()
		{
			// The card only needs to know that the interrupt was taken, the mixer reads the DMA position instead
			inportb(_acknowledgePort);
			if (_irq >= 8) {
				outportb(0xA0, 0x20);
			}
			outportb(0x20, 0x20);
		}

		bool ResetDsp()
		{
			outportb(_basePort + 0x06, 1);
			// The reset line has to stay high for 3 microseconds
			for (std::int32_t i = 0; i < 8; i++) {
				inportb(_basePort + 0x06);
			}
			outportb(_basePort + 0x06, 0);
			for (std::int32_t i = 0; i < 65536; i++) {
				if ((inportb(_basePort + 0x0E) & 0x80) != 0 && inportb(_basePort + 0x0A) == 0xAA) {
					return true;
				}
			}
			return false;
		}

		void WriteDsp(std::uint8_t value)
		{
			for (std::int32_t i = 0; i < 65536 && (inportb(_basePort + 0x0C) & 0x80) != 0; i++) {
			}
			outportb(_basePort + 0x0C, value);
		}

		std::uint8_t ReadDsp()
		{
			for (std::int32_t i = 0; i < 65536 && (inportb(_basePort + 0x0E) & 0x80) == 0; i++) {
			}
			return inportb(_basePort + 0x0A);
		}

		void ReleaseCard()
		{
			if (_cardHooked) {
				_cardHooked = false;
				// Stops the output, the card would loop over the buffer forever otherwise
				ResetDsp();
				if (_irqWasMasked) {
					const std::uint16_t maskPort = (_irq >= 8 ? 0xA1 : 0x21);
					outportb(maskPort, inportb(maskPort) | (1 << (_irq & 7)));
				}
				_go32_dpmi_set_protected_mode_interrupt_vector(_irq >= 8 ? 0x70 + (_irq - 8) : 0x08 + _irq, &_previousHandler);
			}
		}
	}

	DosAudioDevice::DosAudioDevice()
		: _valid(false), _suspended(false), _outputFrequency(22050), _sixteenBit(false), _dmaChannel(-1), _ringSelector(-1),
			_ringAddress(0), _writeFrame(-1), _block(nullptr), _mixBuffer(nullptr), _buffers(nullptr), _bufferCount(0), _bufferCapacity(0)
	{
		// The settings of the card, e.g. "A220 I5 D1 H5 T6"
		const char* blaster = std::getenv("BLASTER");
		if (blaster == nullptr) {
			LOGW("The BLASTER variable is not set, sound will be disabled");
			return;
		}
		std::int32_t lowDma = -1, highDma = -1;
		for (const char* p = blaster; *p != '\0'; ) {
			const char key = *p++;
			if (key == ' ') {
				continue;
			}
			char* end;
			const long value = std::strtol(p, &end, (key == 'A' || key == 'a' ? 16 : 10));
			if (end != p) {
				switch (key) {
					case 'A': case 'a': _basePort = std::uint16_t(value); break;
					case 'I': case 'i': _irq = std::int32_t(value); break;
					case 'D': case 'd': lowDma = std::int32_t(value); break;
					case 'H': case 'h': highDma = std::int32_t(value); break;
				}
			}
			p = end;
			while (*p != '\0' && *p != ' ') {
				p++;
			}
		}
		if (_basePort == 0 || _irq < 2 || _irq > 15 || lowDma < 0 || lowDma > 3 || !ResetDsp()) {
			LOGW("No Sound Blaster found with BLASTER={}, sound will be disabled", blaster);
			return;
		}

		WriteDsp(0xE1);
		const std::uint8_t versionMajor = ReadDsp();
		const std::uint8_t versionMinor = ReadDsp();
		if (versionMajor < 2) {
			LOGW("Sound Blaster with DSP {}.{} cannot loop over a buffer, sound will be disabled", versionMajor, versionMinor);
			return;
		}

		// Mixing cost is linear in the rate, so it follows the preset
		const Backends::DosPlatform::PerformanceClass performanceClass = Backends::DosPlatform::GetPerformanceClass();
		_outputFrequency = (performanceClass == Backends::DosPlatform::PerformanceClass::Ultra ||
			performanceClass == Backends::DosPlatform::PerformanceClass::High ? 44100 : 22050);
		_sixteenBit = (versionMajor >= 4);
		if (_sixteenBit) {
			_dmaChannel = (highDma >= 5 && highDma <= 7 ? highDma : lowDma);
			_acknowledgePort = _basePort + 0x0F;
		} else {
			_dmaChannel = lowDma;
			_acknowledgePort = _basePort + 0x0E;
			_outputFrequency = 22050;
		}

		// The DMA controller cannot cross a 64 KB boundary, so one that surely fits is taken from twice the size
		const std::int32_t ringBytes = RingFrames * (_sixteenBit ? 4 : 1);
		int selector = -1;
		const std::int32_t segment = __dpmi_allocate_dos_memory((ringBytes * 2 + 15) / 16, &selector);
		if (segment < 0) {
			LOGE("Cannot allocate {} bytes of conventional memory for the audio buffer, sound will be disabled", ringBytes * 2);
			return;
		}
		_ringSelector = selector;
		_ringAddress = std::uint32_t(segment) * 16;
		if ((_ringAddress & 0xFFFF) + ringBytes > 0x10000) {
			_ringAddress = (_ringAddress + 0xFFFF) & ~0xFFFFu;
		}

		_block = static_cast<std::int16_t*>(std::malloc(std::size_t(BlockFrames) * ChannelCount * sizeof(std::int16_t)));
		_mixBuffer = static_cast<std::int32_t*>(std::malloc(std::size_t(BlockFrames) * ChannelCount * sizeof(std::int32_t)));
		_buffers = static_cast<Buffer*>(std::malloc(std::size_t(InitialBufferCapacity) * sizeof(Buffer)));
		if (_block == nullptr || _mixBuffer == nullptr || _buffers == nullptr) {
			LOGE("Cannot allocate the audio mixing buffers, sound will be disabled");
			return;
		}
		_bufferCapacity = InitialBufferCapacity;

		// Buffer id 0 is reserved as "no buffer"
		::new (&_buffers[0]) Buffer{};
		_bufferCount = 1;

		std::uint32_t sourceIds[MaxSources];
		for (std::int32_t i = 0; i < MaxSources; i++) {
			sourceIds[i] = std::uint32_t(i + 1);
		}
		SetSourcePool(arrayView(sourceIds, MaxSources));

		Backends::DosPlatform::LockMemory(&_basePort, sizeof(_basePort));
		Backends::DosPlatform::LockMemory(&_acknowledgePort, sizeof(_acknowledgePort));
		Backends::DosPlatform::LockMemory(&_irq, sizeof(_irq));
		// The length of the handler is not known, a page covers it
		_go32_dpmi_lock_code(reinterpret_cast<void*>(OnSoundInterrupt), 4096);

		const std::int32_t vector = (_irq >= 8 ? 0x70 + (_irq - 8) : 0x08 + _irq);
		_go32_dpmi_get_protected_mode_interrupt_vector(vector, &_previousHandler);
		_handler.pm_offset = reinterpret_cast<std::uintptr_t>(OnSoundInterrupt);
		_handler.pm_selector = _go32_my_cs();
		if (_go32_dpmi_allocate_iret_wrapper(&_handler) != 0 || _go32_dpmi_set_protected_mode_interrupt_vector(vector, &_handler) != 0) {
			LOGE("Cannot install the Sound Blaster interrupt handler, sound will be disabled");
			return;
		}
		const std::uint16_t maskPort = (_irq >= 8 ? 0xA1 : 0x21);
		const std::uint8_t mask = inportb(maskPort);
		_irqWasMasked = (mask & (1 << (_irq & 7))) != 0;
		outportb(maskPort, mask & ~(1 << (_irq & 7)));
		_cardHooked = true;
		Backends::DosPlatform::AddRestoreHandler(ReleaseCard);

		SilenceRing();
		StartPlayback();

		_valid = true;
		LOGI("Audio device initialized: Sound Blaster DSP {}.{} at 0x{:x}, IRQ {}, DMA {}, mixing {} Hz {}", versionMajor, versionMinor,
			_basePort, _irq, _dmaChannel, _outputFrequency, _sixteenBit ? "16-bit stereo" : "8-bit mono");
	}

	DosAudioDevice::~DosAudioDevice()
	{
		ShutdownDecodeThread();

		ReleaseCard();
		if (_ringSelector >= 0) {
			__dpmi_free_dos_memory(_ringSelector);
			_ringSelector = -1;
		}

		if (_buffers != nullptr) {
			for (std::int32_t i = 0; i < _bufferCount; i++) {
				std::free(_buffers[i].Samples);
			}
			std::free(_buffers);
			_buffers = nullptr;
		}
		std::free(_mixBuffer);
		_mixBuffer = nullptr;
		std::free(_block);
		_block = nullptr;
	}

	const char* DosAudioDevice::GetName() const
	{
		return "Sound Blaster";
	}

	std::int32_t DosAudioDevice::GetNativeFrequency()
	{
		return _outputFrequency;
	}

	void DosAudioDevice::SetMixingFrequency(std::int32_t frequency)
	{
		if (!_sixteenBit) {
			// The 8-bit cards cannot go faster without the high-speed mode
			frequency = std::min<std::int32_t>(frequency, 22050);
		}
		if (!_valid || frequency == _outputFrequency || frequency < 8000 || frequency > 44100) {
			return;
		}

		ResetDsp();
		_outputFrequency = frequency;
		if (!_suspended) {
			SilenceRing();
			StartPlayback();
		}
	}

	void DosAudioDevice::UpdatePlayers()
	{
		AudioDeviceBase::UpdatePlayers();

		if (_valid && !_suspended) {
			FillRing();
		}
	}

	void DosAudioDevice::SilenceRing()
	{
		const std::int32_t ringBytes = RingFrames * (_sixteenBit ? 4 : 1);
		const std::int32_t blockBytes = BlockFrames * ChannelCount * std::int32_t(sizeof(std::int16_t));
		// 8-bit samples are unsigned
		std::memset(_block, _sixteenBit ? 0x00 : 0x80, std::size_t(blockBytes));
		for (std::int32_t offset = 0; offset < ringBytes; offset += blockBytes) {
			dosmemput(_block, std::min<std::int32_t>(blockBytes, ringBytes - offset), _ringAddress + offset);
		}
		_writeFrame = -1;
	}

	void DosAudioDevice::StartPlayback()
	{
		const std::uint32_t ringBytes = RingFrames * (_sixteenBit ? 4 : 1);
		// The 16-bit channels count in words
		const bool wideChannel = (_dmaChannel >= 4);
		const std::uint32_t channel = std::uint32_t(_dmaChannel & 3);
		const std::uint32_t address = (wideChannel ? (_ringAddress >> 1) & 0xFFFF : _ringAddress & 0xFFFF);
		const std::uint32_t count = (wideChannel ? ringBytes / 2 : ringBytes) - 1;
		const std::uint16_t addressPort = (wideChannel ? 0xC0 + channel * 4 : channel * 2);
		const std::uint16_t countPort = (wideChannel ? 0xC2 + channel * 4 : channel * 2 + 1);

		// Masked while it is programmed: single transfers from memory, starting again at the end
		outportb(wideChannel ? 0xD4 : 0x0A, 0x04 | channel);
		outportb(wideChannel ? 0xD8 : 0x0C, 0);
		outportb(wideChannel ? 0xD6 : 0x0B, 0x58 | channel);
		outportb(addressPort, address & 0xFF);
		outportb(addressPort, address >> 8);
		outportb(DmaPagePorts[_dmaChannel], _ringAddress >> 16);
		outportb(countPort, count & 0xFF);
		outportb(countPort, count >> 8);
		outportb(wideChannel ? 0xD4 : 0x0A, channel);

		// Speaker on, older cards start with it off
		WriteDsp(0xD1);
		if (_sixteenBit) {
			WriteDsp(0x41);
			WriteDsp(std::uint8_t(_outputFrequency >> 8));
			WriteDsp(std::uint8_t(_outputFrequency & 0xFF));
			// 16-bit signed stereo, an interrupt after every half of the ring
			const std::uint32_t samples = RingFrames * ChannelCount / 2 - 1;
			WriteDsp(0xB6);
			WriteDsp(0x30);
			WriteDsp(std::uint8_t(samples & 0xFF));
			WriteDsp(std::uint8_t(samples >> 8));
		} else {
			// The rate is set as a time constant, so the card plays the nearest rate it can express
			const std::int32_t timeConstant = 256 - 1000000 / _outputFrequency;
			_outputFrequency = 1000000 / (256 - timeConstant);
			WriteDsp(0x40);
			WriteDsp(std::uint8_t(timeConstant));
			const std::uint32_t samples = RingFrames / 2 - 1;
			WriteDsp(0x48);
			WriteDsp(std::uint8_t(samples & 0xFF));
			WriteDsp(std::uint8_t(samples >> 8));
			WriteDsp(0x1C);
		}
		_writeFrame = -1;
	}

	std::int32_t DosAudioDevice::GetPlayFrame() const
	{
		const std::uint32_t ringBytes = RingFrames * (_sixteenBit ? 4 : 1);
		const bool wideChannel = (_dmaChannel >= 4);
		const std::uint32_t transfers = (wideChannel ? ringBytes / 2 : ringBytes);
		const std::uint16_t countPort = (wideChannel ? 0xC2 + (_dmaChannel & 3) * 4 : (_dmaChannel & 3) * 2 + 1);

		// The two halves of the count are read one after the other, so nothing may come in between
		disable();
		outportb(wideChannel ? 0xD8 : 0x0C, 0);
		std::uint32_t remaining = inportb(countPort);
		remaining |= std::uint32_t(inportb(countPort)) << 8;
		enable();

		// The count wraps to 0xFFFF for a moment at the end of the ring
		const std::uint32_t position = (remaining < transfers ? transfers - 1 - remaining : 0);
		return std::int32_t((wideChannel ? position * 2 : position) / (_sixteenBit ? 4 : 1));
	}

	void DosAudioDevice::FillRing()
	{
		const std::int32_t playFrame = GetPlayFrame();
		std::int32_t queuedFrames = (_writeFrame >= 0 ? (_writeFrame - playFrame) & (RingFrames - 1) : -1);
		if (queuedFrames < 0 || queuedFrames > TargetQueuedFrames) {
			// Playback has just started or the card has overtaken the mixer, so start again just ahead of it
			queuedFrames = BlockFrames / 4;
			_writeFrame = (playFrame + queuedFrames) & (RingFrames - 1);
		}

		const std::int32_t bytesPerFrame = (_sixteenBit ? 4 : 1);
		std::int32_t framesLeft = TargetQueuedFrames - queuedFrames;
		while (framesLeft > 0) {
			const std::int32_t frames = std::min<std::int32_t>(framesLeft, BlockFrames);
			MixInto(_block, frames);
			if (!_sixteenBit) {
				// In place, the output is shorter than the input
				std::uint8_t* output = reinterpret_cast<std::uint8_t*>(_block);
				for (std::int32_t i = 0; i < frames; i++) {
					output[i] = std::uint8_t(((_block[i * 2] + _block[i * 2 + 1]) >> 9) + 128);
				}
			}

			const std::uint8_t* data = reinterpret_cast<const std::uint8_t*>(_block);
			const std::int32_t framesToEnd = std::min<std::int32_t>(frames, RingFrames - _writeFrame);
			dosmemput(data, framesToEnd * bytesPerFrame, _ringAddress + _writeFrame * bytesPerFrame);
			if (framesToEnd < frames) {
				dosmemput(data + framesToEnd * bytesPerFrame, (frames - framesToEnd) * bytesPerFrame, _ringAddress);
			}
			_writeFrame = (_writeFrame + frames) & (RingFrames - 1);
			framesLeft -= frames;
		}
	}

	void DosAudioDevice::SuspendDevice()
	{
		if (_valid && !_suspended) {
			ResetDsp();
			_suspended = true;
		}
	}

	void DosAudioDevice::ResumeDevice()
	{
		if (_valid && _suspended) {
			SilenceRing();
			StartPlayback();
			_suspended = false;
		}
	}

	void DosAudioDevice::OnBlockingOperationBegan()
	{
		// The card would keep looping over the ring while UpdatePlayers() is not called
		if (_valid && !_suspended) {
			SilenceRing();
		}
	}

	bool DosAudioDevice::IsValid() const
	{
		return _valid;
	}

	void DosAudioDevice::SetGain(float gain)
	{
		// Applied while mixing, so the card itself always plays at unity
		_gain = gain;
	}

	void DosAudioDevice::UpdateListener(const Vector3f& position, const Vector3f& velocity)
	{
		static_cast<void>(velocity);
		_listenerPos = position;
	}

	std::uint32_t DosAudioDevice::RegisterPlayer(IAudioPlayer* player)
	{
		const std::uint32_t sourceId = AudioDeviceBase::RegisterPlayer(player);
		if (sourceId != UnavailableSource) {
			if (Source* source = GetSource(sourceId)) {
				*source = Source{};
			}
		}
		return sourceId;
	}

	DosAudioDevice::Source* DosAudioDevice::GetSource(std::uint32_t sourceId)
	{
		if (sourceId == 0 || sourceId > std::uint32_t(MaxSources)) {
			return nullptr;
		}
		return &_sources[sourceId - 1];
	}

	std::uint32_t DosAudioDevice::CreateBuffer(BufferUsage usage)
	{
		static_cast<void>(usage);

		if (_buffers == nullptr) {
			return 0;
		}

		for (std::int32_t i = 1; i < _bufferCount; i++) {
			if (!_buffers[i].Used) {
				_buffers[i] = Buffer{};
				_buffers[i].Used = true;
				return std::uint32_t(i);
			}
		}

		if (_bufferCount == _bufferCapacity) {
			const std::int32_t newCapacity = _bufferCapacity * 2;
			Buffer* grown = static_cast<Buffer*>(std::realloc(_buffers, std::size_t(newCapacity) * sizeof(Buffer)));
			if (grown == nullptr) {
				LOGE("Cannot grow the audio buffer table to {} entries", newCapacity);
				return 0;
			}
			_buffers = grown;
			_bufferCapacity = newCapacity;
		}

		::new (&_buffers[_bufferCount]) Buffer{};
		_buffers[_bufferCount].Used = true;
		return std::uint32_t(_bufferCount++);
	}

	void DosAudioDevice::ReleaseBuffer(Buffer& buffer)
	{
		for (Source& source : _sources) {
			if (source.BufferId != 0 && source.BufferId < std::uint32_t(_bufferCount) && &_buffers[source.BufferId] == &buffer) {
				source.Playing = false;
				source.BufferId = 0;
			}
		}

		std::free(buffer.Samples);
		buffer.Samples = nullptr;
		buffer.Capacity = 0;
		buffer.FrameCount = 0;
	}

	void DosAudioDevice::DeleteBuffer(std::uint32_t bufferId)
	{
		if (bufferId == 0 || bufferId >= std::uint32_t(_bufferCount)) {
			return;
		}
		ReleaseBuffer(_buffers[bufferId]);
		_buffers[bufferId].Used = false;
	}

	bool DosAudioDevice::UploadBuffer(std::uint32_t bufferId, BufferFormat format, const void* data, std::int32_t size, std::int32_t frequency)
	{
		if (bufferId == 0 || bufferId >= std::uint32_t(_bufferCount) || data == nullptr || size <= 0) {
			return false;
		}

		std::int32_t bytesPerSample, channelCount;
		switch (format) {
			case BufferFormat::Mono8: bytesPerSample = 1; channelCount = 1; break;
			case BufferFormat::Stereo8: bytesPerSample = 1; channelCount = 2; break;
			case BufferFormat::Mono16: bytesPerSample = 2; channelCount = 1; break;
			case BufferFormat::Stereo16: bytesPerSample = 2; channelCount = 2; break;
			default: return false;
		}

		const std::int32_t frameSize = bytesPerSample * channelCount;
		const std::int32_t frameCount = size / frameSize;
		const std::int32_t byteCount = frameCount * frameSize;

		Buffer& buffer = _buffers[bufferId];
		if (byteCount <= 0) {
			ReleaseBuffer(buffer);
			return false;
		}

		// Streaming sources re-upload often, so an allocation that is big enough is kept
		if (byteCount > buffer.Capacity) {
			ReleaseBuffer(buffer);
			buffer.Samples = static_cast<std::uint8_t*>(std::malloc(std::size_t(byteCount)));
			if (buffer.Samples == nullptr) {
				LOGE("Cannot allocate {} bytes for audio buffer {}, the sound will be silent", byteCount, bufferId);
				return false;
			}
			buffer.Capacity = byteCount;
		}

		// 8-bit arrives unsigned and is re-centered, 16-bit is already native-endian
		if (bytesPerSample == 1) {
			const std::uint8_t* source = static_cast<const std::uint8_t*>(data);
			std::int8_t* dest = reinterpret_cast<std::int8_t*>(buffer.Samples);
			for (std::int32_t i = 0; i < byteCount; i++) {
				dest[i] = std::int8_t(std::int32_t(source[i]) - 128);
			}
		} else {
			std::memcpy(buffer.Samples, data, std::size_t(byteCount));
		}

		buffer.BytesPerSample = bytesPerSample;
		buffer.ChannelCount = channelCount;
		buffer.Frequency = (frequency > 0 ? frequency : _outputFrequency);
		buffer.FrameCount = frameCount;
		return true;
	}

	void DosAudioDevice::SetSourceBuffer(std::uint32_t sourceId, std::uint32_t bufferId)
	{
		if (Source* source = GetSource(sourceId)) {
			source->BufferId = bufferId;
			source->Cursor = 0;
		}
	}

	void DosAudioDevice::SetSourceGain(std::uint32_t sourceId, float gain)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Gain = gain;
		}
	}

	void DosAudioDevice::SetSourcePitch(std::uint32_t sourceId, float pitch)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Pitch = (pitch > 0.0f ? pitch : 1.0f);
		}
	}

	void DosAudioDevice::SetSourceLooping(std::uint32_t sourceId, bool looping)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Looping = looping;
		}
	}

	void DosAudioDevice::SetSourceRelative(std::uint32_t sourceId, bool relative)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Relative = relative;
		}
	}

	void DosAudioDevice::SetSourcePosition(std::uint32_t sourceId, const Vector3f& position)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Position = position;
		}
	}

	void DosAudioDevice::SetSourceLowPass(std::uint32_t sourceId, float value)
	{
		// No per-voice DSP in this mixer
		static_cast<void>(sourceId);
		static_cast<void>(value);
	}

	std::int32_t DosAudioDevice::GetSourceSampleOffset(std::uint32_t sourceId)
	{
		Source* source = GetSource(sourceId);
		return (source != nullptr ? std::int32_t(source->Cursor >> 32) : 0);
	}

	void DosAudioDevice::SetSourceSampleOffset(std::uint32_t sourceId, std::int32_t offset)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Cursor = std::int64_t(offset > 0 ? offset : 0) << 32;
		}
	}

	void DosAudioDevice::PlaySource(std::uint32_t sourceId)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Playing = true;
			source->Paused = false;
		}
	}

	void DosAudioDevice::PauseSource(std::uint32_t sourceId)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Paused = true;
		}
	}

	void DosAudioDevice::StopSource(std::uint32_t sourceId)
	{
		if (Source* source = GetSource(sourceId)) {
			source->Playing = false;
			source->Paused = false;
			source->Cursor = 0;
			for (std::int32_t i = 0; i < source->QueueCount && source->ProcessedCount < MaxQueuedBuffers; i++) {
				source->Processed[source->ProcessedCount++] = source->Queue[i];
			}
			source->QueueCount = 0;
		}
	}

	bool DosAudioDevice::IsSourcePlaying(std::uint32_t sourceId)
	{
		const Source* source = GetSource(sourceId);
		return (source != nullptr && source->Playing && !source->Paused);
	}

	void DosAudioDevice::QueueBuffer(std::uint32_t sourceId, std::uint32_t bufferId)
	{
		Source* source = GetSource(sourceId);
		if (source == nullptr || bufferId == 0 || bufferId >= std::uint32_t(_bufferCount)) {
			return;
		}
		if (source->QueueCount >= MaxQueuedBuffers) {
			LOGW("Audio source {} queue is full, dropping a buffer", sourceId);
			return;
		}
		source->Queue[source->QueueCount++] = bufferId;
	}

	std::int32_t DosAudioDevice::GetProcessedBufferCount(std::uint32_t sourceId)
	{
		const Source* source = GetSource(sourceId);
		return (source != nullptr ? source->ProcessedCount : 0);
	}

	void DosAudioDevice::UnqueueBuffers(std::uint32_t sourceId, std::int32_t count, std::uint32_t* bufferIds)
	{
		Source* source = GetSource(sourceId);
		if (source == nullptr || count <= 0) {
			return;
		}
		if (count > source->ProcessedCount) {
			count = source->ProcessedCount;
		}
		if (bufferIds != nullptr) {
			for (std::int32_t i = 0; i < count; i++) {
				bufferIds[i] = source->Processed[i];
			}
		}
		source->ProcessedCount -= count;
		for (std::int32_t i = 0; i < source->ProcessedCount; i++) {
			source->Processed[i] = source->Processed[i + count];
		}
	}

	DosAudioDevice::Buffer* DosAudioDevice::GetActiveBuffer(Source& source)
	{
		const std::uint32_t bufferId = (source.QueueCount > 0 ? source.Queue[0] : source.BufferId);
		if (bufferId == 0 || bufferId >= std::uint32_t(_bufferCount)) {
			return nullptr;
		}
		Buffer& buffer = _buffers[bufferId];
		return (buffer.Used && buffer.Samples != nullptr && buffer.FrameCount > 0 ? &buffer : nullptr);
	}

	DEATH_ALWAYS_INLINE void DosAudioDevice::ReadFrame(const Buffer& buffer, std::int32_t frame, std::int32_t& left, std::int32_t& right)
	{
		const std::int32_t index = frame * buffer.ChannelCount;
		if (buffer.BytesPerSample == 1) {
			const std::int8_t* samples = reinterpret_cast<const std::int8_t*>(buffer.Samples);
			left = std::int32_t(samples[index]) << 8;
			right = (buffer.ChannelCount == 2 ? std::int32_t(samples[index + 1]) << 8 : left);
		} else {
			const std::int16_t* samples = reinterpret_cast<const std::int16_t*>(buffer.Samples);
			left = samples[index];
			right = (buffer.ChannelCount == 2 ? samples[index + 1] : left);
		}
	}

	void DosAudioDevice::ComputePanning(const Source& source, float& leftGain, float& rightGain) const
	{
		AudioMixer::ComputeStereoGains(source.Relative, source.Position, _listenerPos, source.Gain, _gain, leftGain, rightGain);
	}

	bool DosAudioDevice::MixSource(Source& source, std::int32_t* output, std::int32_t frames)
	{
		Buffer* buffer = GetActiveBuffer(source);
		if (buffer == nullptr) {
			return false;
		}

		// Float only per block (Q15 gains, 32.32 step), the per-sample loop is all integer
		float leftGain, rightGain;
		ComputePanning(source, leftGain, rightGain);
		const std::int32_t leftQ15 = std::int32_t(leftGain * 32768.0f + 0.5f);
		const std::int32_t rightQ15 = std::int32_t(rightGain * 32768.0f + 0.5f);

		std::int64_t step = AudioMixer::ComputeResampleStep(buffer->Frequency, _outputFrequency, source.Pitch);
		std::int64_t end = std::int64_t(buffer->FrameCount) << 32;

		for (std::int32_t i = 0; i < frames; i++) {
			while (source.Cursor >= end) {
				if (source.QueueCount > 0) {
					if (source.ProcessedCount < MaxQueuedBuffers) {
						source.Processed[source.ProcessedCount++] = source.Queue[0];
					}
					for (std::int32_t q = 1; q < source.QueueCount; q++) {
						source.Queue[q - 1] = source.Queue[q];
					}
					source.QueueCount--;
					source.Cursor -= end;
					buffer = GetActiveBuffer(source);
					if (buffer == nullptr) {
						return false;
					}
					step = AudioMixer::ComputeResampleStep(buffer->Frequency, _outputFrequency, source.Pitch);
					end = std::int64_t(buffer->FrameCount) << 32;
				} else if (source.Looping) {
					source.Cursor %= end;
				} else {
					return false;
				}
			}

			const std::int32_t index = std::int32_t(source.Cursor >> 32);
			const std::int32_t fraction = std::int32_t((source.Cursor >> 24) & 0xFF);
			const std::int32_t nextIndex = (index + 1 < buffer->FrameCount ? index + 1 : index);

			std::int32_t l0, r0, l1, r1;
			ReadFrame(*buffer, index, l0, r0);
			ReadFrame(*buffer, nextIndex, l1, r1);
			const std::int32_t left = l0 + (((l1 - l0) * fraction) >> 8);
			const std::int32_t right = r0 + (((r1 - r0) * fraction) >> 8);

			output[i * ChannelCount] += (left * leftQ15) >> 15;
			output[i * ChannelCount + 1] += (right * rightQ15) >> 15;
			source.Cursor += step;
		}
		return true;
	}

	void DosAudioDevice::MixInto(std::int16_t* output, std::int32_t frames)
	{
		// Silence is the common case and skips the accumulator entirely
		bool anyPlaying = false;
		for (const Source& source : _sources) {
			if (source.Playing && !source.Paused) {
				anyPlaying = true;
				break;
			}
		}
		if (!anyPlaying) {
			std::memset(output, 0, std::size_t(frames) * ChannelCount * sizeof(std::int16_t));
			return;
		}

		std::int32_t* accumulator = _mixBuffer;
		std::memset(accumulator, 0, std::size_t(frames) * ChannelCount * sizeof(std::int32_t));

		for (Source& source : _sources) {
			if (!source.Playing || source.Paused) {
				continue;
			}
			if (!MixSource(source, accumulator, frames)) {
				source.Playing = false;
				source.Cursor = 0;
			}
		}

		// Clamp the wide accumulator into 16 bits
		const std::int32_t total = frames * ChannelCount;
		for (std::int32_t i = 0; i < total; i++) {
			output[i] = AudioMixer::ClampToInt16(accumulator[i]);
		}
	}
}

#endif
