#pragma once

#if defined(WITH_ANGELSCRIPT) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <angelscript.h>

#include <memory>

#include <Containers/ArrayView.h>
#include <Containers/SmallVector.h>
#include <IO/Stream.h>

using namespace Death::Containers;
using namespace Death::IO;

namespace Jazz2::Scripting
{
	/**
		@brief Identifies objects of the application that scripts hold handles to, see @ref ScriptStateSerializer

		A handle to an object of the application can't be stored as it is, the object is identified by what finds it
		again in another session, e.g. the index of a player, or it's stored by its content.
	*/
	class IScriptStateMapper
	{
	public:
		/** @brief A part of an object of the application, stored as a value of a script */
		struct AppPart {
			/** @brief Name the part is matched by on restore, it has to outlive the mapper */
			const char* Name;
			/** @brief Address of the value, as scripts see it */
			void* Address;
			/** @brief Type ID of the value */
			std::int32_t TypeId;
		};

		/** @brief An object of the application stored along with the script, see @ref EnumerateAppRoots() */
		struct AppRoot {
			/** @brief The object, `nullptr` for one the mapper knows only by @ref Key */
			void* Object;
			/** @brief Type of the object */
			asITypeInfo* Type;
			/** @brief What else the mapper identifies the object by */
			std::int32_t Key;
		};

		virtual ~IScriptStateMapper();

		/** @brief Writes what identifies an object of the application or its content, returns `false` if it can't be stored */
		virtual bool SaveAppHandle(void* object, asITypeInfo* type, Stream& dest) = 0;
		/**
		 * @brief Returns the object of the application identified by what @ref SaveAppHandle() wrote, or `nullptr`
		 *
		 * @p owned is set if the object was created and the caller owns a reference to it.
		 */
		virtual void* RestoreAppHandle(asITypeInfo* type, Stream& src, bool& owned) = 0;
		/**
		 * @brief Returns `true` if objects of the type are stored by their content
		 *
		 * Such an object is stored once by @ref SaveAppHandle(), the handles refer to it and share it again after a
		 * restore, where @ref RestoreAppHandle() creates it.
		 */
		virtual bool IsStoredByContent(asITypeInfo* type);
		/**
		 * @brief Describes the state of an object of the application as parts, returns `false` if it has none
		 *
		 * Used for values of the application (stored in variables) and for the objects of @ref EnumerateAppRoots().
		 */
		virtual bool GetAppParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts);
		/**
		 * @brief Describes what a handle keeps of the object it leads to, returns `false` if nothing
		 *
		 * The parts are stored after what @ref SaveAppHandle() wrote and filled into what @ref RestoreAppHandle()
		 * returns, by the parts @ref GetAppParts() gives it.
		 */
		virtual bool GetHandleParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts);
		/** @brief Lists the objects of the application whose state is stored along with the script */
		virtual void EnumerateAppRoots(SmallVectorImpl<AppRoot>& roots);
		/** @brief Writes what creates or finds an object of @ref EnumerateAppRoots() again, returns `false` to leave it out */
		virtual bool SaveAppRoot(const AppRoot& root, Stream& dest);
		/** @brief Creates or finds an object from what @ref SaveAppRoot() wrote, the application keeps it */
		virtual void* RestoreAppRoot(asITypeInfo* type, Stream& src);
		/** @brief Called once the objects of the application were created, before handles to them are restored */
		virtual void OnAppRootsRestored();
	};

	/**
		@brief Stores the global variables of a script module, which @ref ScriptStateRestorer restores into another build of the same script

		Numbers, enums, strings, arrays, dictionaries, `ref`, objects of script classes and handles between them are
		stored, with objects shared by more handles and cycles kept as they are. Handles to functions and delegates are
		stored by declaration, handles to objects of the application through @ref IScriptStateMapper, which also
		describes values of the application and objects of the application stored along with the script as parts.
		Every type is described once, the values refer to it. Multi-byte values are stored as little-endian.
	*/
	class ScriptStateSerializer
	{
	public:
		ScriptStateSerializer() = delete;

		/** @brief Writes the global variables of @p module */
		static void Save(asIScriptModule* module, IScriptStateMapper* mapper, Stream& dest);
	};

	/**
		@brief Restores the global variables of a script module from what @ref ScriptStateSerializer::Save() wrote

		Values are matched by the names and declared types of variables and members, so a script that changed since the
		state was stored gets what still fits, the rest keeps the values it has. Constructors of script classes don't run
		on restore, except for elements an array the script has already gains. Everything is read before anything
		changes, so a caller can refuse a state that is damaged or incomplete.
	*/
	class ScriptStateRestorer
	{
	public:
		/** @brief What @ref Apply() restored */
		struct Summary {
			/** @brief Global variables that got their values */
			std::uint32_t RestoredGlobals;
			/** @brief Stored global variables the script doesn't have any more, or not of the same type */
			std::uint32_t SkippedGlobals;
			/** @brief Objects of the application found or created again */
			std::uint32_t Roots;
			/** @brief Stored objects of the script */
			std::uint32_t Objects;
		};

		ScriptStateRestorer(asIScriptModule* module, IScriptStateMapper* mapper);
		~ScriptStateRestorer();

		ScriptStateRestorer(const ScriptStateRestorer&) = delete;
		ScriptStateRestorer& operator=(const ScriptStateRestorer&) = delete;

		/**
		 * @brief Reads the state without changing anything, returns `false` if it's damaged
		 *
		 * @p data is referred to until @ref Apply() returned.
		 */
		bool Read(ArrayView<const std::uint8_t> data);
		/**
		 * @brief Returns `true` if an object of a script class in the state held an object of the application that couldn't be stored
		 *
		 * The script would go on with a state that doesn't fit together, it shouldn't be applied then.
		 */
		bool IsIncomplete() const;
		/** @brief Restores the global variables and the objects of the application from what @ref Read() read */
		Summary Apply();

	private:
		class Impl;
		std::unique_ptr<Impl> _impl;
	};
}

#endif
