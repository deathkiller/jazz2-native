#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AdminProtocol.h"

namespace Jazz2::Multiplayer
{
	/**
		@brief Mutators a server can use

		A mutator is a script (`.mut`) that runs next to the one of a level, whatever the level is, as in JJ2+. It's looked for
		in the directory `Mutators` of the user content and of the content, among the files of the original game, and in
		installed level packs.
	*/
	class MutatorCatalog
	{
	public:
		/** @brief Name of the directory with mutators */
		static constexpr StringView DirectoryName = StringView("Mutators", 8, StringViewFlags::Global | StringViewFlags::NullTerminated);
		/** @brief Extension of a mutator with the dot */
		static constexpr StringView Extension = StringView(".mut", 4, StringViewFlags::Global | StringViewFlags::NullTerminated);
		/** @brief Most mutators that can run at once */
		static constexpr std::uint32_t MaxCount = 32;
		/** @brief Most mutators in a list with the disabled ones */
		static constexpr std::uint32_t MaxListedCount = 256;
		/** @brief Character before the name of a disabled mutator */
		static constexpr char DisabledPrefix = '!';

		MutatorCatalog() = delete;

		/**
		 * @brief Returns a name as it's used in the configuration, or an empty string if it can't be one
		 *
		 * It's a file name, which can be in a directory (`<directory>/<name>.mut`) or in a given level pack
		 * (`+<id>/<name>.mut`). The extension is added if it's missing. A name with `!` before it is a disabled one, see
		 * @ref Combine().
		 */
		static String NormalizeName(StringView name);
		/** @brief Returns `true` if the name has `!` before it, so the mutator doesn't run */
		static bool IsDisabled(StringView name) {
			return name.hasPrefix(DisabledPrefix);
		}
		/** @brief Returns the name without `!`, see @ref IsDisabled() */
		static StringView GetEnabledName(StringView name) {
			return (IsDisabled(name) ? name.exceptPrefix(1) : name);
		}
		/** @brief Returns the name with `!` before it, see @ref IsDisabled() */
		static String GetDisabledName(StringView name);
		/** @brief Returns `true` if both names mean the same mutator, letter case doesn't matter */
		static bool IsSame(StringView a, StringView b);
		/** @brief Returns `true` if both lists have the same mutators in the same order */
		static bool AreSame(ArrayView<const String> a, ArrayView<const String> b);
		/**
		 * @brief Returns what runs with an own list next to an inherited one
		 *
		 * A disabled one (@ref IsDisabled()) in the own list disables an inherited one. The result has also the disabled ones
		 * with @p withDisabled.
		 */
		static void Combine(ArrayView<const String> inherited, ArrayView<const String> own, SmallVectorImpl<String>& result, bool withDisabled = false);
		/** @brief Returns the own list that makes @p wanted (with the disabled ones) of the inherited one, see @ref Combine() */
		static void GetDifference(ArrayView<const String> inherited, ArrayView<const String> wanted, SmallVectorImpl<String>& own);

		/**
		 * @brief Finds a mutator, returns `false` if there's none
		 *
		 * @param name          Name from the configuration
		 * @param fullPath      Receives full path of the file
		 * @param packPath      Receives `+<id>/<name>.mut` if it's in a level pack, otherwise it's empty
		 */
		static bool TryFind(StringView name, String& fullPath, String& packPath);
		/** @brief Returns all mutators that were found, sorted by their titles, those of level packs are last */
		static void GetAll(SmallVectorImpl<AdminMutator>& mutators);

		/** @brief Returns the path a file of a mutator is sent to clients under, apart from the files of levels */
		static String GetAssetPath(StringView mutatorName, StringView fileName);
		/** @brief Returns full path of the same file on this machine by the path from @ref GetAssetPath(), empty if there's none or if it isn't of a mutator */
		static String FindAsset(StringView assetPath);

	private:
		static void ReadDescription(StringView fullPath, AdminMutator& mutator);
	};
}

#endif
