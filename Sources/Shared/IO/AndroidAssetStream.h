#pragma once

/** @file
	@brief Class @ref Death::IO::AndroidAssetStream
*/

#include "../CommonBase.h"

#if defined(DEATH_TARGET_ANDROID) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "Stream.h"
#include "FileAccess.h"
#include "../Containers/String.h"
#include "../Containers/StringView.h"

#include <android/asset_manager.h>

struct android_app;

namespace Death { namespace IO {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	using Containers::Literals::operator"" _s;

	/**
		@brief Read-only streaming directly from Android asset files

		@partialsupport Available only on @ref DEATH_TARGET_ANDROID "Android" platform.
	*/
	class AndroidAssetStream : public Stream
	{
	public:
		/** @{ @name Constants */

		/** @brief Path prefix of Android asset files */
		static constexpr Containers::StringView Prefix = "assets:"_s;

		/** @} */

		AndroidAssetStream(Containers::StringView path, FileAccess mode);
		AndroidAssetStream(Containers::String&& path, FileAccess mode);
		~AndroidAssetStream() override;

		AndroidAssetStream(const AndroidAssetStream&) = delete;
		AndroidAssetStream& operator=(const AndroidAssetStream&) = delete;

		void Dispose() override;
		std::int64_t Seek(std::int64_t offset, SeekOrigin origin) override;
		std::int64_t GetPosition() const override;
		std::int64_t Read(void* destination, std::int64_t bytesToRead) override;
		std::int64_t Write(const void* source, std::int64_t bytesToWrite) override;
		bool Flush() override;
		bool IsValid() override;	
		std::int64_t GetSize() const override;
		std::int64_t SetSize(std::int64_t size) override;

		/** @brief Returns file path */
		Containers::StringView GetPath() const;

#if defined(DEATH_USE_FILE_DESCRIPTORS)
		/** @brief Returns file descriptor */
		DEATH_ALWAYS_INLINE std::int32_t GetFileDescriptor() const {
			return _fileDescriptor;
		}
#endif

		/** @brief Sets the global pointer to the AAssetManager */
		static void InitializeAssetManager(android_app* state);
		/** @brief Sets the AAssetManager and the paths, for an application without a native activity */
		static void InitializeAssetManager(AAssetManager* assetManager, Containers::StringView internalDataPath, Containers::StringView externalDataPath);

		/** @brief Returns the path of an Android asset without the prefix */
		static Containers::StringView TryGetAssetPath(const Containers::StringView path);
		
		/** @brief Returns the asset manager of the application, or @cpp nullptr @ce before @ref InitializeAssetManager() */
		static AAssetManager* GetAssetManager();
		/** @brief Returns path to the application's internal data directory */
		static Containers::StringView GetInternalDataPath();
		/** @brief Returns path to the external (removable/mountable) data directory, empty if there is none */
		static Containers::StringView GetExternalDataPath();
		/** @brief Returns path to the directory with OBB files, empty if there is none */
		static Containers::StringView GetObbPath();

		/** @brief Checks if an asset path exists as a file or as a directory and can be opened */
		static bool TryOpen(const Containers::StringView path);
		/** @brief Checks if an asset path exists and can be opened as a file */
		static bool TryOpenFile(const Containers::StringView path);
		/** @brief Checks if an asset path exists and can be opened as a directory */
		static bool TryOpenDirectory(const Containers::StringView path);
		/** @brief Returns the total size of the asset data */
		static std::int64_t GetFileSize(const Containers::StringView path);

#ifndef DOXYGEN_GENERATING_OUTPUT
		static AAssetDir* OpenDirectory(const Containers::StringView path);
		static void CloseDirectory(AAssetDir* assetDir);
		static void RewindDirectory(AAssetDir* assetDir);
		static const char* GetNextFileName(AAssetDir* assetDir);
#endif

	private:
		static AAssetManager* _assetManager;
		static Containers::String _internalDataPath;
		static Containers::String _externalDataPath;
		static Containers::String _obbPath;

		Containers::String _path;
		std::int64_t _size;
#if defined(DEATH_USE_FILE_DESCRIPTORS)
		std::int32_t _fileDescriptor;
		unsigned long int _startOffset;
#else
		AAsset* _asset;
#endif

		void Open(FileAccess mode);
	};
}}

#endif
