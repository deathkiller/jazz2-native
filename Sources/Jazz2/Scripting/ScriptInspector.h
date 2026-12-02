#pragma once

#if (defined(WITH_ANGELSCRIPT) && defined(WITH_ANGELSCRIPT_DEBUGGER)) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <angelscript.h>

#include <Containers/SmallVector.h>
#include <Containers/String.h>
#include <Containers/StringView.h>

#include <deque>
#include <utility>
#include <vector>

using namespace Death::Containers;

namespace Jazz2::Scripting
{
	/**
		@brief Value of a script as @ref ScriptInspector describes it

		Texts for an editor, and a reference to the children of the value if it has any.
	*/
	struct InspectedValue
	{
		/** @brief Name, or the expression it was evaluated from */
		String Name;
		/** @brief Type as it's declared */
		String Type;
		/** @brief Value as a text */
		String Value;
		/** @brief Reference to the children for @ref ScriptInspector::GetChildren(), 0 if it has none */
		std::int32_t ChildRef;
		/** @brief Number of indexed children, the items of an array */
		std::int32_t IndexedCount;
	};

	/**
		@brief Inspects the variables of a script stopped in a context

		Describes locals, globals, members and items of arrays, and evaluates paths of names and indexes like
		`a.b[2].c`, also through accessors the game registered (`jjP` is `get_jjP()`). Values returned by accessors
		are held, so they and their children stay valid until @ref Release(), which has to be called before the
		script goes on.
	*/
	class ScriptInspector
	{
	public:
		/** @brief Variables of a stack frame */
		enum class Scope {
			Locals,			/**< Local variables */
			This,			/**< Members of the object of a method */
			ScriptGlobals,	/**< Global variables of the module */
			GameGlobals		/**< Global properties and accessors of the game */
		};

		/** @brief Children to describe */
		enum class ChildFilter {
			All,		/**< All children */
			Named,		/**< Named children only */
			Indexed		/**< Indexed children only, the items of an array */
		};

		ScriptInspector();
		~ScriptInspector();

		ScriptInspector(const ScriptInspector&) = delete;
		ScriptInspector& operator=(const ScriptInspector&) = delete;

		/** @brief Returns the inspected context, `nullptr` if there's none */
		asIScriptContext* GetContext() const;
		/** @brief Inspects a stopped context */
		void SetContext(asIScriptContext* ctx);
		/** @brief Releases the held values and forgets the context and the references */
		void Release();
		/** @brief Called before an engine is released */
		void OnEngineDestroyed(asIScriptEngine* engine);

		/** @brief Returns a reference to the variables of a scope of a stack frame, 0 if the frame doesn't have it */
		std::int32_t GetScope(asUINT frame, Scope scope);
		/** @brief Describes the children of a reference into @p children, at most @p count of them (0 for any) from @p start */
		void GetChildren(std::int32_t childRef, ChildFilter filter, std::uint32_t start, std::uint32_t count, SmallVectorImpl<InspectedValue>& children);
		/** @brief Evaluates a path of names and indexes in a stack frame, returns `false` if it can't */
		bool Evaluate(StringView expression, asUINT frame, InspectedValue& result);

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Doxygen 1.12.0 outputs also private structs/unions even if it shouldn't

		// A value of a script at its address as AngelScript gives it, a handle by the address of the handle
		struct ScriptValue {
			void* Address;
			std::int32_t TypeId;
		};

		// What a reference stands for
		struct Reference {
			enum class Kind {
				Locals,
				ModuleGlobals,
				EngineGlobals,
				Object,
				Array
			};

			Kind Type;
			asUINT Frame;
			asIScriptModule* Module;
			void* Object;
			std::int32_t TypeId;
		};

		// A copy of a handle or a primitive value, 8 bytes also in 32-bit builds
		union HeldValue {
			void* Handle;
			std::uint64_t Bits;
		};
#endif

		asIScriptContext* _context;
		std::vector<Reference> _references;
		// A deque doesn't move its items, their addresses are given out
		std::deque<HeldValue> _heldValues;
		std::vector<std::pair<void*, asITypeInfo*>> _heldObjects;
		// Calls the accessors, the stopped context can't
		asIScriptContext* _evalContext;
		asIScriptEngine* _evalEngine;

		std::int32_t AddReference(const Reference& reference);
		void* HoldHandle(void* handle);
		InspectedValue Describe(StringView name, const ScriptValue& value);
		bool ObjectOf(const ScriptValue& value, void*& object, asITypeInfo*& type);
		// Calls `fn(name, getter, value)` for the fields and the accessors of the game of an object until it returns `false`
		template<class F>
		void ForEachMember(void* object, std::int32_t typeId, F&& fn);
		bool CallGetter(void* object, asIScriptFunction* getter, ScriptValue& result, const std::uint32_t* index = nullptr);
		asIScriptFunction* FindGetter(asITypeInfo* type, StringView name, bool indexed);
		bool FindName(StringView name, asUINT frame, ScriptValue& result);
		bool FindMember(const ScriptValue& owner, StringView name, ScriptValue& result);
	};
}

#endif
