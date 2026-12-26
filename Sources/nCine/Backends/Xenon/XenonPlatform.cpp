#include "XenonPlatform.h"

#if defined(DEATH_TARGET_XBOX360)

#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <IO/FileSystem.h>

#include <sys/iosupport.h>

#include <diskio/ata.h>
#include <libfat/fat.h>

extern "C"
{
#include <console/console.h>
#include <usb/usbmain.h>
#include <xenon_soc/xenon_power.h>
#include <xenos/xenos.h>
}

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace nCine::Backends
{
	void XenonPlatform::Initialize()
	{
		xenos_init(VIDEO_MODE_AUTO);
		// Everything written to the standard output is shown on the screen until the first frame
		console_init();

		xenon_make_it_faster(XENON_SPEED_FULL);

		usb_init();
		usb_do_poll();
		xenon_ata_init();
		xenon_atapi_init();

		fatInitDefault();
	}

	StringView XenonPlatform::GetRootDirectory()
	{
		static const String rootDirectory = []() -> String {
			String firstDevice;
			// The first ones are the standard streams
			for (std::int32_t i = STD_ERR + 1; i < STD_MAX; i++) {
				const devoptab_t* device = devoptab_list[i];
				if (device == nullptr || device->name == nullptr || device->diropen_r == nullptr) {
					continue;
				}
				String path = StringView(device->name) + ":/Jazz2/"_s;
				if (FileSystem::DirectoryExists(String(path + "Content"_s))) {
					return path;
				}
				if (firstDevice.empty()) {
					firstDevice = Death::move(path);
				}
			}
			return (!firstDevice.empty() ? firstDevice : String("uda:/Jazz2/"_s));
		}();
		return rootDirectory;
	}
}

#endif
