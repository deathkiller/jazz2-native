#include "ALAudioDevice.h"
#include "ALDebug.h"
#include "../../AudioBufferPlayer.h"
#include "../../AudioStreamPlayer.h"
#include "../../../ServiceLocator.h"

#include <Containers/StringUtils.h>

#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
#	include <Environment.h>
#	include <Utf8.h>
#endif

#if !defined(ALC_EXT_EFX_NAME)
#	define ALC_EXT_EFX_NAME "ALC_EXT_EFX"
#endif

using namespace Death;
using namespace Death::Containers::Literals;

namespace nCine
{
	namespace
	{
		ALenum ToALFormat(IAudioDevice::BufferFormat format)
		{
			switch (format) {
				case IAudioDevice::BufferFormat::Stereo8: return AL_FORMAT_STEREO8;
				case IAudioDevice::BufferFormat::Mono16: return AL_FORMAT_MONO16;
				case IAudioDevice::BufferFormat::Stereo16: return AL_FORMAT_STEREO16;
				default: return AL_FORMAT_MONO8;
			}
		}
	}

	ALAudioDevice::ALAudioDevice()
		: _device(nullptr), _context(nullptr), _sources{}, _nativeFreq(44100), _deviceName(nullptr)
#if defined(OPENAL_FILTERS_SUPPORTED)
		, _filters{}
#endif
#if defined(ALC_SOFT_reopen_device)
		, _alcReopenDeviceSOFT(nullptr)
#endif
#if defined(ALC_EXT_disconnect) && !defined(WITH_LIBRETRO)
		, _connectionCheckLeft(ConnectionCheckInterval), _deviceDisconnected(false)
#endif
#if defined(WITH_LIBRETRO)
		, _alcRenderSamplesSOFT(nullptr)
#endif
#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		, _pEnumerator(nullptr), _lastDeviceChangeTime(0), _shouldRecreate(false)
#endif
	{
		Init();
	}

	void ALAudioDevice::Init()
	{
		LOGD("Initializing OpenAL audio device...");

#if defined(WITH_LIBRETRO)
		// The frontend plays the audio: an ALC_SOFT_loopback device mixes on demand for RenderSamples()
		auto alcLoopbackOpenDeviceSOFT = (LPALCLOOPBACKOPENDEVICESOFT)alcGetProcAddress(nullptr, "alcLoopbackOpenDeviceSOFT");
		_alcRenderSamplesSOFT = (LPALCRENDERSAMPLESSOFT)alcGetProcAddress(nullptr, "alcRenderSamplesSOFT");
		if (alcLoopbackOpenDeviceSOFT != nullptr && _alcRenderSamplesSOFT != nullptr) {
			_device = alcLoopbackOpenDeviceSOFT(nullptr);
		} else {
			LOGE("The OpenAL library does not support ALC_SOFT_loopback");
		}
#else
		_device = alcOpenDevice(nullptr);
#endif
		if (_device == nullptr) {
			LOGE("alcOpenDevice() failed with error 0x{:x}, continuing without audio", alGetError());
			return;
		}
		_deviceName = alcGetString(_device, ALC_DEVICE_SPECIFIER);

#if defined(WITH_LIBRETRO)
		// A loopback context needs its render format: 16-bit stereo at the rate in retro_system_av_info
		const ALCint loopbackAttrs[] = {
			ALC_FORMAT_CHANNELS_SOFT, ALC_STEREO_SOFT,
			ALC_FORMAT_TYPE_SOFT, ALC_SHORT_SOFT,
			ALC_FREQUENCY, 48000,
			0
		};
		_context = alcCreateContext(_device, loopbackAttrs);
#else
		_context = alcCreateContext(_device, nullptr);
#endif
		if (_context == nullptr) {
			LOGE("alcCreateContext() failed with error 0x{:x}, continuing without audio", alGetError());
			alcCloseDevice(_device);
			_device = nullptr;
			_deviceName = nullptr;
			return;
		}

#if !defined(DEATH_TARGET_EMSCRIPTEN)
		// Try to get native sample rate of default audio device (default is 44100)
		ALCint nativeFreq = 0;
		alcGetIntegerv(_device, ALC_FREQUENCY, 1, &nativeFreq);
		if (nativeFreq >= 44100 && nativeFreq <= 192000) {
			_nativeFreq = nativeFreq;
		}
#endif

		if (!alcMakeContextCurrent(_context)) {
			LOGE("alcMakeContextCurrent() failed with error 0x{:x}, continuing without audio", alGetError());
			alcDestroyContext(_context);
			alcCloseDevice(_device);
			_context = nullptr;
			_device = nullptr;
			_deviceName = nullptr;
			return;
		}

		alGetError();
		alGenSources(MaxSources, _sources);
		const ALenum error = alGetError();
		if (error != AL_NO_ERROR) {
			LOGE("alGenSources() failed with error 0x{:x}", error);
		} else {
			// Distance model parameters never change per source, so they are set once
			for (std::int32_t i = 0; i < MaxSources; i++) {
				alSourcef(_sources[i], AL_REFERENCE_DISTANCE, ReferenceDistance);
				alSourcef(_sources[i], AL_MAX_DISTANCE, MaxDistance);
			}

			std::uint32_t sourceIds[MaxSources];
			for (std::int32_t i = 0; i < MaxSources; i++) {
				sourceIds[i] = _sources[i];
			}
			SetSourcePool(arrayView(sourceIds, MaxSources));
		}

		alDistanceModel(AL_LINEAR_DISTANCE_CLAMPED);
		alDopplerFactor(1.0f);
		alSpeedOfSound(360.0f);
		alListener3f(AL_POSITION, 0.0f, 0.0f, 0.0f);
		alListenerf(AL_GAIN, _gain);

#if defined(AL_STOP_SOURCES_ON_DISCONNECT_SOFT) && defined(ALC_EXT_disconnect) && !defined(WITH_LIBRETRO) && !defined(DEATH_TARGET_EMSCRIPTEN)
		// Keep sources playing on disconnect so a returning device resumes them; only safe where
		// CheckDeviceConnection() can release them if it never returns, otherwise the pool runs dry
		alDisable(AL_STOP_SOURCES_ON_DISCONNECT_SOFT);
#endif

#if defined(ALC_SOFT_reopen_device)
		// ALC extension, so it is queried with the device; all platforms use it (see CheckDeviceConnection())
		if (alcIsExtensionPresent(_device, "ALC_SOFT_reopen_device")) {
			_alcReopenDeviceSOFT = (LPALCREOPENDEVICESOFT)alcGetProcAddress(_device, "alcReopenDeviceSOFT");
		}
#endif

#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		RegisterAudioEvents();
#endif

#if defined(DEATH_TRACE)
		// Log OpenAL device info
		LOGI("--- OpenAL device info ---");
		StringView deviceName = alcGetString(_device, ALC_DEVICE_SPECIFIER);
		StringView renderer = alGetString(AL_RENDERER);
		StringView version = alGetString(AL_VERSION);
		LOGI(deviceName != renderer ? "Device Name: {} ({})" : "Device Name: {}", deviceName, renderer);
		LOGI("OpenAL Version: {}", version);

		ALCint attributesSize = 0;
		alcGetIntegerv(_device, ALC_ATTRIBUTES_SIZE, 1, &attributesSize);
		if (attributesSize > 0) {
			constexpr std::int32_t MaxAttributes = 16;
			ALCint attributes[MaxAttributes * 2];
			const ALCint numAttributes = (attributesSize < MaxAttributes * 2) ? attributesSize : MaxAttributes * 2;

			alcGetIntegerv(_device, ALC_ALL_ATTRIBUTES, numAttributes, attributes);

			ALCint monoSources = 0, stereoSources = 0, efxVersionMajor = 0, efxVersionMinor = 0, efxAuxSends = 0;
			for (std::int32_t i = 0; i + 1 < numAttributes; i += 2) {
				switch (attributes[i]) {
					case ALC_MONO_SOURCES: monoSources = attributes[i + 1]; break;
					case ALC_STEREO_SOURCES: stereoSources = attributes[i + 1]; break;
#if defined(ALC_EFX_MAJOR_VERSION)
					case ALC_EFX_MAJOR_VERSION: efxVersionMajor = attributes[i + 1]; break;
#endif
#if defined(ALC_EFX_MINOR_VERSION)
					case ALC_EFX_MINOR_VERSION: efxVersionMinor = attributes[i + 1]; break;
#endif
#if defined(ALC_MAX_AUXILIARY_SENDS)
					case ALC_MAX_AUXILIARY_SENDS: efxAuxSends = attributes[i + 1]; break;
#endif
				}
			}

			bool hasExtEfx = alcIsExtensionPresent(_device, ALC_EXT_EFX_NAME);
			if (hasExtEfx) {
				LOGI("ALC_EXT_EFX Version: {}.{} ({} auxiliary sends)", efxVersionMajor, efxVersionMinor, efxAuxSends);
			} else {
				LOGI("ALC_EXT_EFX Version: unsupported", hasExtEfx);
			}

#	if defined(AL_DEFAULT_RESAMPLER_SOFT)
			bool defaultResamplerOverriden = false;
			if (alIsExtensionPresent("AL_SOFT_source_resampler")) {
				ALCint defaultResampler = alGetInteger(AL_DEFAULT_RESAMPLER_SOFT);
				String resamplerName = alGetStringiSOFT(AL_RESAMPLER_NAME_SOFT, defaultResampler);
				if (!resamplerName.empty()) {
					LOGI("Resampler: {} ({})", resamplerName, defaultResampler);

					StringUtils::lowercaseInPlace(resamplerName);
					// "Linear" is default in v1.22.2, "Cubic" is default in v1.23.1 and "Cubic Spline" in v1.24.2
					if (resamplerName != "linear"_s && !resamplerName.hasPrefix("cubic"_s)) {
						defaultResamplerOverriden = true;
					}
				}
			}
#	endif

			LOGI("Sources: {} (M) / {} (S)", monoSources, stereoSources);

			for (std::int32_t i = 0; i + 1 < numAttributes; i += 2) {
				switch (attributes[i]) {
					case ALC_FREQUENCY:
						LOGI("Output Frequency: {} Hz", attributes[i + 1]);
						break;
					case ALC_REFRESH:
						LOGI("Refresh Rate: {} Hz", attributes[i + 1]);
						break;
					case ALC_SYNC:
						LOGI("Asynchronous: {}", attributes[i + 1] == ALC_FALSE);
						break;
#	if defined(ALC_SOFT_HRTF)
					case ALC_HRTF_STATUS_SOFT:
						const char* statusStr;
						switch (attributes[i + 1]) {
							case ALC_HRTF_DISABLED_SOFT: statusStr = "disabled"; break;
							case ALC_HRTF_ENABLED_SOFT: statusStr = "enabled"; break;
							case ALC_HRTF_DENIED_SOFT: statusStr = "disabled (denied)"; break;
							case ALC_HRTF_HEADPHONES_DETECTED_SOFT: // Not used by OpenAL Soft anymore
							case ALC_HRTF_REQUIRED_SOFT: statusStr = "enabled (enforced)"; break;
							default: statusStr = "unsupported"; break;
						}
						LOGI("HRTF: {}", statusStr);
						break;
#	endif
				}
			}

#	if defined(AL_DEFAULT_RESAMPLER_SOFT)
			if (defaultResamplerOverriden) {
				LOGW("The default resampler has been overridden on your system, which may result in degraded sound quality");
			}
#	endif
		}
#endif
	}

	ALAudioDevice::~ALAudioDevice()
	{
		LOGD("Disposing OpenAL audio device...");

		// Shut down the decoding thread first, so it doesn't touch any readers afterwards
		ShutdownDecodeThread();

#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		UnregisterAudioEvents();
#endif

		if (_device == nullptr) {
			return;
		}

#if defined(OPENAL_FILTERS_SUPPORTED)
		for (std::int32_t i = 0; i < MaxSources; i++) {
			if (_filters[i] != 0) {
				alSourcei(_sources[i], AL_DIRECT_FILTER, 0);
				alDeleteFilters(1, &_filters[i]);
				_filters[i] = 0;
			}
		}
#endif

		for (ALuint sourceId : _sources) {
			alSourcei(sourceId, AL_BUFFER, AL_NONE);
		}
		alDeleteSources(MaxSources, _sources);

		alcDestroyContext(_context);

		if (!alcCloseDevice(_device)) {
			LOGW("alcCloseDevice() failed with error 0x{:x}", alGetError());
		}
	}

	bool ALAudioDevice::IsValid() const
	{
		return (_device != nullptr);
	}

	const char* ALAudioDevice::GetName() const
	{
		return _deviceName;
	}

	void ALAudioDevice::SetGain(float gain)
	{
		_gain = gain;
		alListenerf(AL_GAIN, _gain);
	}

	void ALAudioDevice::UpdateListener(const Vector3f& position, const Vector3f& velocity)
	{
		_listenerPos = position;

		alListener3f(AL_POSITION, position.X * LengthToPhysical, position.Y * -LengthToPhysical, position.Z * -LengthToPhysical);
		alListener3f(AL_VELOCITY, velocity.X * VelocityToPhysical, velocity.Y * -VelocityToPhysical, velocity.Z * -VelocityToPhysical);
	}

	std::int32_t ALAudioDevice::GetNativeFrequency()
	{
		return _nativeFreq;
	}

	std::uint32_t ALAudioDevice::CreateBuffer(BufferUsage usage)
	{
		alGetError();
		// Through an `ALuint` local, `std::uint32_t` can be a different type (`long unsigned int` on MIPS)
		ALuint bufferId = 0;
		alGenBuffers(1, &bufferId);
		const ALenum error = alGetError();
		if DEATH_UNLIKELY(error != AL_NO_ERROR) {
			LOGW("alGenBuffers() failed with error 0x{:x}", error);
			return 0;
		}
		return bufferId;
	}

	void ALAudioDevice::DeleteBuffer(std::uint32_t bufferId)
	{
		const ALuint id = bufferId;
		alDeleteBuffers(1, &id);
		AL_LOG_ERRORS();
	}

	bool ALAudioDevice::UploadBuffer(std::uint32_t bufferId, BufferFormat format, const void* data, std::int32_t size, std::int32_t frequency)
	{
		alGetError();
		// On iOS `alBufferDataStatic()` could be used instead
		alBufferData(bufferId, ToALFormat(format), data, size, frequency);
		const ALenum error = alGetError();
		if DEATH_UNLIKELY(error != AL_NO_ERROR) {
			LOGW("alBufferData() failed with error 0x{:x}", error);
			return false;
		}
		return true;
	}

	void ALAudioDevice::SetSourceBuffer(std::uint32_t sourceId, std::uint32_t bufferId)
	{
		alSourcei(sourceId, AL_BUFFER, ALint(bufferId));
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::SetSourceGain(std::uint32_t sourceId, float gain)
	{
		alSourcef(sourceId, AL_GAIN, gain);
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::SetSourcePitch(std::uint32_t sourceId, float pitch)
	{
		alSourcef(sourceId, AL_PITCH, pitch);
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::SetSourceLooping(std::uint32_t sourceId, bool looping)
	{
		alSourcei(sourceId, AL_LOOPING, looping ? AL_TRUE : AL_FALSE);
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::SetSourceRelative(std::uint32_t sourceId, bool relative)
	{
		alSourcei(sourceId, AL_SOURCE_RELATIVE, relative ? AL_TRUE : AL_FALSE);
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::SetSourcePosition(std::uint32_t sourceId, const Vector3f& position)
	{
		alSource3f(sourceId, AL_POSITION, position.X, position.Y, position.Z);
		AL_LOG_ERRORS();
	}

#if defined(OPENAL_FILTERS_SUPPORTED)
	ALuint* ALAudioDevice::GetSourceFilter(std::uint32_t sourceId)
	{
		for (std::int32_t i = 0; i < MaxSources; i++) {
			if (_sources[i] == sourceId) {
				return &_filters[i];
			}
		}
		return nullptr;
	}
#endif

	void ALAudioDevice::SetSourceLowPass(std::uint32_t sourceId, float value)
	{
#if defined(OPENAL_FILTERS_SUPPORTED)
		ALuint* filterHandle = GetSourceFilter(sourceId);
		if (filterHandle == nullptr) {
			return;
		}

		if (value < 1.0f) {
			if (*filterHandle == 0) {
				alGenFilters(1, filterHandle);
				alFilteri(*filterHandle, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
				alFilterf(*filterHandle, AL_LOWPASS_GAIN, 1.0f);
			}
			if (*filterHandle != 0) {
				alFilterf(*filterHandle, AL_LOWPASS_GAINHF, value);
				alSourcei(sourceId, AL_DIRECT_FILTER, *filterHandle);
			}
		} else if (*filterHandle != 0) {
			alFilterf(*filterHandle, AL_LOWPASS_GAINHF, 1.0f);
			alSourcei(sourceId, AL_DIRECT_FILTER, 0);
		}
		AL_LOG_ERRORS();
#endif
	}

	std::int32_t ALAudioDevice::GetSourceSampleOffset(std::uint32_t sourceId)
	{
		ALint sampleOffset = 0;
		alGetSourcei(sourceId, AL_SAMPLE_OFFSET, &sampleOffset);
		AL_LOG_ERRORS();
		return sampleOffset;
	}

	void ALAudioDevice::SetSourceSampleOffset(std::uint32_t sourceId, std::int32_t offset)
	{
		alSourcei(sourceId, AL_SAMPLE_OFFSET, offset);
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::PlaySource(std::uint32_t sourceId)
	{
		alSourcePlay(sourceId);
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::PauseSource(std::uint32_t sourceId)
	{
		alSourcePause(sourceId);
		AL_LOG_ERRORS();
	}

	void ALAudioDevice::StopSource(std::uint32_t sourceId)
	{
		alSourceStop(sourceId);
		AL_LOG_ERRORS();
	}

	bool ALAudioDevice::IsSourcePlaying(std::uint32_t sourceId)
	{
		ALenum state = AL_STOPPED;
		alGetSourcei(sourceId, AL_SOURCE_STATE, &state);
		AL_LOG_ERRORS();
		return (state == AL_PLAYING);
	}

	void ALAudioDevice::QueueBuffer(std::uint32_t sourceId, std::uint32_t bufferId)
	{
		const ALuint id = bufferId;
		alSourceQueueBuffers(sourceId, 1, &id);
		AL_LOG_ERRORS();
	}

	std::int32_t ALAudioDevice::GetProcessedBufferCount(std::uint32_t sourceId)
	{
		ALint numProcessedBuffers = 0;
		alGetSourcei(sourceId, AL_BUFFERS_PROCESSED, &numProcessedBuffers);
		AL_LOG_ERRORS();
		return numProcessedBuffers;
	}

	void ALAudioDevice::UnqueueBuffers(std::uint32_t sourceId, std::int32_t count, std::uint32_t* bufferIds)
	{
		// Through locals of OpenAL's own type, for the same reason as in CreateBuffer()
		constexpr std::int32_t MaxUnqueuedBuffers = 8;
		ALuint unqueuedIds[MaxUnqueuedBuffers] = {};
		if DEATH_UNLIKELY(count > MaxUnqueuedBuffers) {
			count = MaxUnqueuedBuffers;
		}

		// The caller must hold `count` entries (the clamp above only bounds the local array);
		// a failed unqueue returns zeros instead of invalid buffer names
		alGetError();
		alSourceUnqueueBuffers(sourceId, count, unqueuedIds);
		if DEATH_UNLIKELY(alGetError() != AL_NO_ERROR) {
			for (std::int32_t i = 0; i < MaxUnqueuedBuffers; i++) {
				unqueuedIds[i] = 0;
			}
		}

		for (std::int32_t i = 0; i < count; i++) {
			bufferIds[i] = unqueuedIds[i];
		}
	}

#if defined(WITH_LIBRETRO)
	bool ALAudioDevice::RenderSamples(std::int16_t* buffer, std::int32_t numFrames)
	{
		if (_device == nullptr) {
			return false;
		}
		_alcRenderSamplesSOFT(_device, buffer, numFrames);
		return true;
	}
#endif

	void ALAudioDevice::SuspendDevice()
	{
#if defined(ALC_SOFT_pause_device)
		if (_device != nullptr) {
			alcDevicePauseSOFT(_device);
		}
#endif
	}

	void ALAudioDevice::ResumeDevice()
	{
#if defined(ALC_SOFT_pause_device)
		if (_device != nullptr) {
			alcDeviceResumeSOFT(_device);
		}
#endif
#if defined(ALC_EXT_disconnect) && !defined(WITH_LIBRETRO)
		// A device lost in the background shows up on resume, so check on the very next frame
		_connectionCheckLeft = 0;
#endif
	}

	void ALAudioDevice::UpdatePlayers()
	{
#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		// Audio device cannot be recreated in event callback, so do it here
		if (_shouldRecreate) {
			_shouldRecreate = false;
			RecreateAudioDevice();
		}
#endif
#if defined(ALC_EXT_disconnect) && !defined(WITH_LIBRETRO)
		CheckDeviceConnection();
#endif

		AudioDeviceBase::UpdatePlayers();
	}

#if defined(ALC_EXT_disconnect) && !defined(WITH_LIBRETRO)
	void ALAudioDevice::CheckDeviceConnection()
	{
		if (_device == nullptr) {
			return;
		}
		// Hardware is not unplugged often enough to be worth a query every frame
		if (_connectionCheckLeft > 0) {
			_connectionCheckLeft--;
			return;
		}
		_connectionCheckLeft = ConnectionCheckInterval;

		ALCint connected = ALC_TRUE;
		alcGetIntegerv(_device, ALC_CONNECTED, 1, &connected);
		if (connected != ALC_FALSE) {
			if (_deviceDisconnected) {
				_deviceDisconnected = false;
				LOGI("Audio device is connected again");
			}
			return;
		}

		// Sources are not stopped on disconnect (see Init()), so they stay frozen in AL_PLAYING,
		// no player ever releases its source and the pool runs dry
		if (!_deviceDisconnected) {
			_deviceDisconnected = true;
			LOGW("Audio device has been disconnected");
		}

#	if defined(ALC_SOFT_reopen_device)
		if (_alcReopenDeviceSOFT != nullptr && _alcReopenDeviceSOFT(_device, nullptr, nullptr)) {
			// The sources survive the reopen and resume from where they stopped
			_deviceDisconnected = false;
			_deviceName = alcGetString(_device, ALC_DEVICE_SPECIFIER);

			ALCint nativeFreq = 0;
			alcGetIntegerv(_device, ALC_FREQUENCY, 1, &nativeFreq);
			if (nativeFreq >= 44100 && nativeFreq <= 192000) {
				_nativeFreq = nativeFreq;
			}

			LOGI("Audio device has been reopened as \"{}\"", _deviceName);
			return;
		}
#	endif

		// Nothing to reopen onto, so release the players to refill the pool; a device that reappears is
		// picked up by the next check
		StopPlayers();
	}
#endif

#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
	void ALAudioDevice::RecreateAudioDevice()
	{
		// Try to use ALC_SOFT_reopen_device extension to reopen the device
		// TODO: If the extension is not present, the device should be fully recreated
		LOGI("Audio device must be recreated due to system changes");
		if (_alcReopenDeviceSOFT != nullptr) {
			if (!_alcReopenDeviceSOFT(_device, nullptr, nullptr)) {
				LOGE("Cannot recreate audio device - alcReopenDeviceSOFT() failed!");
			}

			// Try to get native sample rate of new audio device
			ALCint nativeFreq = 0;
			alcGetIntegerv(_device, ALC_FREQUENCY, 1, &nativeFreq);
			if (nativeFreq >= 44100 && nativeFreq <= 192000) {
				_nativeFreq = nativeFreq;
			}

#	if defined(DEATH_DEBUG) && defined(DEATH_TRACE) && defined(ALC_SOFT_HRTF)
			ALCint status;
			alcGetIntegerv(_device, ALC_HRTF_STATUS_SOFT, 1, &status);
			const char* statusStr;
			switch (status) {
				case ALC_HRTF_DISABLED_SOFT: statusStr = "disabled"; break;
				case ALC_HRTF_ENABLED_SOFT: statusStr = "enabled"; break;
				case ALC_HRTF_DENIED_SOFT: statusStr = "disabled (denied)"; break;
				case ALC_HRTF_HEADPHONES_DETECTED_SOFT: // Not used by OpenAL Soft anymore
				case ALC_HRTF_REQUIRED_SOFT: statusStr = "enabled (enforced)"; break;
				default: statusStr = "unknown"; break;
			}
			LOGD("HRTF: {}", statusStr);
#	endif
		} else {
			LOGE("Cannot recreate audio device - missing extension");
		}
	}

	void ALAudioDevice::RegisterAudioEvents()
	{
		HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&_pEnumerator));
		if (hr == CO_E_NOTINITIALIZED) {
			LOGW("CoCreateInstance() failed with error CO_E_NOTINITIALIZED");
			hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
			if (SUCCEEDED(hr)) {
				hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,  CLSCTX_ALL, IID_PPV_ARGS(&_pEnumerator));
				if (FAILED(hr)) {
					LOGE("CoCreateInstance() failed with error 0x{:.8x}", hr);
				}
			}
		} else if (FAILED(hr)) {
			LOGE("CoCreateInstance() failed with error 0x{:.8x}", hr);
		}

		if (_pEnumerator != nullptr) {
			HRESULT hr = _pEnumerator->RegisterEndpointNotificationCallback(this);
			if (FAILED(hr)) {
				LOGE("RegisterEndpointNotificationCallback() failed with error 0x{:.8x}", hr);
			}
		}
	}

	void ALAudioDevice::UnregisterAudioEvents()
	{
		if (_pEnumerator == nullptr) {
			return;
		}

		_pEnumerator->UnregisterEndpointNotificationCallback(this);
		_pEnumerator->Release();
		_pEnumerator = nullptr;
	}

	ULONG ALAudioDevice::AddRef()
	{
		return 1;
	}

	ULONG ALAudioDevice::Release()
	{
		return 1;
	}

	HRESULT ALAudioDevice::QueryInterface(REFIID iid, void** object)
	{
		if (iid == IID_IUnknown || iid == __uuidof(IMMNotificationClient)) {
			*object = static_cast<IMMNotificationClient*>(this);
			return S_OK;
		}
		*object = nullptr;
		return E_NOINTERFACE;
	}

	HRESULT ALAudioDevice::OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key)
	{
		return S_OK;
	}

	HRESULT ALAudioDevice::OnDeviceAdded(LPCWSTR pwstrDeviceId)
	{
		return S_OK;
	}

	HRESULT ALAudioDevice::OnDeviceRemoved(LPCWSTR pwstrDeviceId)
	{
		return S_OK;
	}

	HRESULT ALAudioDevice::OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState)
	{
		// OnDefaultDeviceChanged() is called afterwards, so no need to handle it here
		//_shouldRecreate = true;
		return S_OK;
	}

	HRESULT ALAudioDevice::OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDefaultDeviceId)
	{
		// Only listen for console device changes
		if (flow != eRender || role != eConsole) {
			return S_OK;
		}

		// If no device is now available, pwstrDefaultDeviceId will be nullptr
		if (pwstrDefaultDeviceId == nullptr) {
			return S_OK;
		}

		std::uint64_t now = Environment::QueryUnbiasedInterruptTimeAsMs();
		String newDeviceId = Utf8::FromUtf16(pwstrDefaultDeviceId);
		if (now - _lastDeviceChangeTime > DeviceChangeLimitMs || newDeviceId != _lastDeviceId) {
			_lastDeviceChangeTime = now;
			_lastDeviceId = Death::move(newDeviceId);
			_shouldRecreate = true;
		}

		return S_OK;
	}
#endif
}
