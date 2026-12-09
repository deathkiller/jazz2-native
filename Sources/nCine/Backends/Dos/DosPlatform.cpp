#if defined(WITH_DOS)

#include "DosPlatform.h"
#include "../../../Main.h"

#include <algorithm>
#include <cstdarg>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include <cpuid.h>
#include <crt0.h>
#include <dos.h>
#include <dpmi.h>
#include <fcntl.h>
#include <float.h>
#include <strings.h>
#include <time.h>
#include <sys/fsext.h>
#include <sys/stat.h>

#include <Containers/SmallVector.h>
#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>

using namespace Death::Containers;
using namespace Death::Containers::Literals;

extern "C" {
	// The default 512 KB stack is too small for level loading
	unsigned _stklen = 1024 * 1024;
	// Every name is cut to 8.3 by DOS, so the same content works with and without a long file name driver
	int _crt0_startup_flags = _CRT0_FLAG_NO_LFN;
}

namespace nCine::Backends
{
	namespace
	{
		constexpr std::int32_t MaxRestoreHandlers = 8;

		DosPlatform::RestoreHandler _restoreHandlers[MaxRestoreHandlers];
		std::int32_t _restoreHandlerCount = 0;
		DosPlatform::PerformanceClass _performanceClass = DosPlatform::PerformanceClass::Low;

		void OnFatalSignal(int signalNumber)
		{
			// The default handler prints the crash report, which needs the text mode back
			DosPlatform::RestoreHardware();
			std::signal(signalNumber, SIG_DFL);
			std::raise(signalNumber);
		}

		DosPlatform::PerformanceClass RunPerformanceProbe()
		{
			constexpr std::int32_t BufferPixels = 32 * 1024;
			std::uint8_t* source = static_cast<std::uint8_t*>(std::malloc(BufferPixels));
			std::uint16_t* dest = static_cast<std::uint16_t*>(std::malloc(BufferPixels * sizeof(std::uint16_t)));
			std::uint16_t lut[256];
			if (source == nullptr || dest == nullptr) {
				std::free(source);
				std::free(dest);
				LOGW("Performance probe skipped (out of memory), assuming the Low class");
				return DosPlatform::PerformanceClass::Low;
			}
			for (std::int32_t i = 0; i < BufferPixels; i++) {
				source[i] = std::uint8_t(i * 31);
				dest[i] = std::uint16_t(i * 7);
			}
			for (std::int32_t i = 0; i < 256; i++) {
				lut[i] = std::uint16_t(i * 257);
			}

			// The rasterizer's inner loop in miniature: palette lookup and a 565 blend, for about 40 ms
			volatile std::uint32_t sink = 0;
			const std::uint64_t frequency = DosPlatform::TimerFrequency();
			const std::uint64_t minTicks = (frequency * 40) / 1000;
			std::uint64_t start = DosPlatform::TimerTicks();
			std::uint64_t elapsed = 0;
			std::int32_t passes = 0;
			do {
				std::uint32_t accumulator = 0;
				for (std::int32_t i = 0; i < BufferPixels; i++) {
					const std::uint16_t texel = lut[source[i]];
					const std::uint16_t back = dest[i];
					const std::uint32_t mixed = ((texel & 0xF7DEu) >> 1) + ((back & 0xF7DEu) >> 1);
					dest[i] = std::uint16_t(mixed);
					accumulator += mixed;
				}
				sink = sink + accumulator;
				passes++;
				elapsed = DosPlatform::TimerTicks() - start;
			} while (elapsed < minTicks);
			const std::uint32_t nsPerPixel = std::uint32_t((elapsed * 1000000000ull) / (frequency * std::uint64_t(passes) * BufferPixels));

			// The game's update loop in miniature: two dependent floating-point chains
			constexpr std::int32_t FloatIterations = 200000;
			start = DosPlatform::TimerTicks();
			float x = 1.0001f, y = 0.9999f;
			for (std::int32_t i = 0; i < FloatIterations; i++) {
				x = x * 1.000001f + 0.000001f;
				y = y * 0.999999f + 0.000002f;
			}
			elapsed = DosPlatform::TimerTicks() - start;
			volatile float floatSink = x + y;
			static_cast<void>(floatSink);
			const std::uint32_t nsPerFlop = std::uint32_t((elapsed * 1000000000ull) / (frequency * std::uint64_t(FloatIterations) * 2));

			std::free(source);
			std::free(dest);

			// The same thresholds as on Amiga, not calibrated on real PC hardware yet
			DosPlatform::PerformanceClass measured;
			if (nsPerPixel < 25) {
				measured = DosPlatform::PerformanceClass::Ultra;
			} else if (nsPerPixel < 60) {
				measured = DosPlatform::PerformanceClass::High;
			} else if (nsPerPixel < 150) {
				measured = DosPlatform::PerformanceClass::Medium;
			} else {
				measured = DosPlatform::PerformanceClass::Low;
			}
			// A slow FPU makes the update loop the bottleneck instead of the rasterizer
			if (nsPerFlop > nsPerPixel * 10 && measured != DosPlatform::PerformanceClass::Low) {
				measured = static_cast<DosPlatform::PerformanceClass>(static_cast<std::int32_t>(measured) - 1);
			}

			LOGI("Performance probe: {} ns/composited pixel, {} ns/FPU multiply-add", nsPerPixel, nsPerFlop);
			return measured;
		}
	}

	bool DosPlatform::Initialize()
	{
		// Files are text by default on DOS, which translates line endings
		_fmode = O_BINARY;

		// CPUID exists if the ID bit of EFLAGS can be toggled
		std::uint32_t flagsBefore, flagsAfter;
		__asm__ __volatile__(
			"pushfl\n\t"
			"popl %0\n\t"
			"movl %0, %1\n\t"
			"xorl $0x200000, %1\n\t"
			"pushl %1\n\t"
			"popfl\n\t"
			"pushfl\n\t"
			"popl %1\n\t"
			"pushl %0\n\t"
			"popfl"
			: "=&r"(flagsBefore), "=&r"(flagsAfter));

		unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
		char vendor[13] = "unknown";
		if (((flagsBefore ^ flagsAfter) & 0x200000) != 0) {
			__cpuid(0, eax, ebx, ecx, edx);
			std::memcpy(vendor, &ebx, 4);
			std::memcpy(vendor + 4, &edx, 4);
			std::memcpy(vendor + 8, &ecx, 4);
			vendor[12] = '\0';
			__cpuid(1, eax, ebx, ecx, edx);
		}
		if ((edx & 1) == 0) {
			// stderr, because LOG* compiles to nothing without DEATH_TRACE
			std::fprintf(stderr, "nCine: a Pentium-class processor with an FPU is required\n");
			return false;
		}

		// A floating-point exception must never trap
		_control87(MCW_EM, MCW_EM);

		__dpmi_version_ret dpmiVersion = {};
		__dpmi_get_version(&dpmiVersion);
		LOGI("Machine: {} family {} model {}, {} KB physical + {} KB virtual memory free, DOS {}.{}, DPMI {}.{}",
			vendor, std::uint32_t((eax >> 8) & 0x0F), std::uint32_t((eax >> 4) & 0x0F),
			std::uint32_t(_go32_dpmi_remaining_physical_memory() / 1024), std::uint32_t(_go32_dpmi_remaining_virtual_memory() / 1024),
			std::uint32_t(_osmajor), std::uint32_t(_osminor), std::uint32_t(dpmiVersion.major), std::uint32_t(dpmiVersion.minor));

		std::atexit(RestoreHardware);
		for (int signalNumber : { SIGSEGV, SIGFPE, SIGILL, SIGABRT, SIGINT, SIGTERM }) {
			std::signal(signalNumber, OnFatalSignal);
		}

		_performanceClass = RunPerformanceProbe();

		// An explicit preset wins over the measurement
		bool presetForced = false;
		if (const char* preset = std::getenv("NCINE_PRESET")) {
			presetForced = true;
			if (::strcasecmp(preset, "low") == 0) {
				_performanceClass = PerformanceClass::Low;
			} else if (::strcasecmp(preset, "medium") == 0) {
				_performanceClass = PerformanceClass::Medium;
			} else if (::strcasecmp(preset, "high") == 0) {
				_performanceClass = PerformanceClass::High;
			} else if (::strcasecmp(preset, "ultra") == 0) {
				_performanceClass = PerformanceClass::Ultra;
			} else {
				presetForced = false;
				LOGW("Ignoring NCINE_PRESET=\"{}\" (expected low, medium, high or ultra)", preset);
			}
		}

		LOGI("Performance preset: {}{}", _performanceClass == PerformanceClass::Ultra ? "Ultra"
			: _performanceClass == PerformanceClass::High ? "High"
			: _performanceClass == PerformanceClass::Medium ? "Medium" : "Low",
			(presetForced ? " (forced by NCINE_PRESET)" : ""));
		return true;
	}

	void DosPlatform::Shutdown()
	{
		RestoreHardware();
	}

	std::uint32_t DosPlatform::TimerFrequency()
	{
		return UCLOCKS_PER_SEC;
	}

	std::uint64_t DosPlatform::TimerTicks()
	{
		return std::uint64_t(uclock());
	}

	DosPlatform::PerformanceClass DosPlatform::GetPerformanceClass()
	{
		return _performanceClass;
	}

	void DosPlatform::SetPerformanceClass(PerformanceClass performanceClass)
	{
		_performanceClass = performanceClass;
	}

	void DosPlatform::AddRestoreHandler(RestoreHandler handler)
	{
		if (_restoreHandlerCount < MaxRestoreHandlers) {
			_restoreHandlers[_restoreHandlerCount++] = handler;
		}
	}

	void DosPlatform::RestoreHardware()
	{
		while (_restoreHandlerCount > 0) {
			_restoreHandlers[--_restoreHandlerCount]();
		}
	}

	void DosPlatform::LockMemory(const void* address, std::uint32_t size)
	{
		_go32_dpmi_lock_data(const_cast<void*>(address), size);
	}

	namespace
	{
		struct LongName
		{
			String Long;
			String Short;
		};

		// The directory of the list as _fixpath() gives it, in lowercase and with a slash at the end
		String _longNameRoot;
		// Sorted by the long path, which is relative to the directory and in lowercase
		SmallVector<LongName, 0> _longNames;
		bool _longNameHandlerInstalled = false;
		// The handler calls open() and stat() itself, which call it again
		bool _inLongNameHandler = false;

		// Writes the path a long name stands for, returns false if it's not one of them
		bool MapLongName(const char* path, char* mappedPath, std::size_t size)
		{
			char fixedPath[FILENAME_MAX];
			_fixpath(path, fixedPath);
			String lowercasePath = StringUtils::lowercase(StringView(fixedPath));
			if (!lowercasePath.hasPrefix(_longNameRoot)) {
				return false;
			}

			// The longest part of the path that is listed, a directory can be listed with everything under it
			StringView candidate = StringView(lowercasePath).exceptPrefix(_longNameRoot.size());
			while (!candidate.empty()) {
				auto it = std::lower_bound(_longNames.begin(), _longNames.end(), candidate, [](const LongName& entry, StringView value) {
					return StringView(entry.Long) < value;
				});
				if (it != _longNames.end() && StringView(it->Long) == candidate) {
					// The directory and what follows the listed part as given, MS-DOS cuts the rest
					const std::size_t rootLength = _longNameRoot.size();
					const StringView rest = StringView(fixedPath).exceptPrefix(rootLength + candidate.size());
					return (std::size_t(std::snprintf(mappedPath, size, "%.*s%s%.*s", int(rootLength), fixedPath, it->Short.data(),
						int(rest.size()), rest.data())) < size);
				}
				StringView slash = candidate.findLast('/');
				candidate = (slash.empty() ? StringView() : candidate.prefix(slash.begin()));
			}
			return false;
		}

		int LongNameHandler(__FSEXT_Fnumber function, int* result, va_list args)
		{
			if ((function != __FSEXT_open && function != __FSEXT_stat) || _inLongNameHandler) {
				return 0;
			}
			const char* path = va_arg(args, const char*);
			char mappedPath[FILENAME_MAX];
			if (path == nullptr || !MapLongName(path, mappedPath, sizeof(mappedPath))) {
				return 0;
			}

			_inLongNameHandler = true;
			if (function == __FSEXT_open) {
				const int flags = va_arg(args, int);
				const int mode = ((flags & O_CREAT) != 0 ? va_arg(args, int) : 0);
				*result = ::open(mappedPath, flags, mode);
			} else {
				struct stat* statBuffer = va_arg(args, struct stat*);
				*result = ::stat(mappedPath, statBuffer);
			}
			_inLongNameHandler = false;
			return 1;
		}
	}

	void DosPlatform::LoadLongNameMap(const char* directory)
	{
		char fixedRoot[FILENAME_MAX];
		_fixpath(directory, fixedRoot);
		String root = StringUtils::lowercase(StringView(fixedRoot));
		if (!root.hasSuffix('/')) {
			root = root + "/"_s;
		}

		SmallVector<LongName, 0> names;
		if (FILE* f = std::fopen(String(root + StringView(LongNameMapFile)).data(), "rb")) {
			char line[FILENAME_MAX * 2];
			while (std::fgets(line, sizeof(line), f) != nullptr) {
				// Split at the last colon, the short path never has one
				StringView entry = StringView(line).trimmedSuffix();
				StringView colon = entry.findLast(':');
				if (!colon.empty() && colon.begin() != entry.begin() && colon.end() != entry.end()) {
					names.push_back({ String(entry.prefix(colon.begin())), String(entry.suffix(colon.end())) });
				}
			}
			std::fclose(f);
		}
		if (names.empty()) {
			return;
		}

		std::sort(names.begin(), names.end(), [](const LongName& a, const LongName& b) {
			return StringView(a.Long) < StringView(b.Long);
		});
		_longNameRoot = Death::move(root);
		_longNames = Death::move(names);
		if (!_longNameHandlerInstalled) {
			_longNameHandlerInstalled = true;
			__FSEXT_add_open_handler(LongNameHandler);
		}
		LOGI("{} long names under \"{}\" are not cut to 8.3", _longNames.size(), _longNameRoot);
	}
}

#endif
