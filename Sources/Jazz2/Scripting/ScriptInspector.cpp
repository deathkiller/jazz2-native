#if defined(WITH_ANGELSCRIPT) && defined(WITH_ANGELSCRIPT_DEBUGGER)

#include "ScriptInspector.h"
#include "RegisterArray.h"

#include <Base/Format.h>
#include <Containers/StringConcatenable.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

using namespace Death::Containers::Literals;

namespace Jazz2::Scripting
{
	namespace
	{
		String QualifiedName(const char* nameSpace, StringView name)
		{
			return (nameSpace != nullptr && nameSpace[0] != '\0' ? String(nameSpace + "::"_s + name) : String(name));
		}
	}

	ScriptInspector::ScriptInspector()
		: _context(nullptr), _evalContext(nullptr), _evalEngine(nullptr)
	{
	}

	ScriptInspector::~ScriptInspector()
	{
		Release();
		if (_evalContext != nullptr) {
			_evalContext->Release();
		}
	}

	asIScriptContext* ScriptInspector::GetContext() const
	{
		return _context;
	}

	void ScriptInspector::SetContext(asIScriptContext* ctx)
	{
		Release();
		_context = ctx;
	}

	void ScriptInspector::Release()
	{
		for (auto& [object, type] : _heldObjects) {
			type->GetEngine()->ReleaseScriptObject(object, type);
		}
		_heldObjects.clear();
		_heldValues.clear();
		_references.clear();
		_context = nullptr;
	}

	void ScriptInspector::OnEngineDestroyed(asIScriptEngine* engine)
	{
		if (_evalEngine == engine && _evalContext != nullptr) {
			_evalContext->Release();
			_evalContext = nullptr;
			_evalEngine = nullptr;
		}
	}

	template<class F>
	void ScriptInspector::ForEachMember(void* object, std::int32_t typeId, F&& fn)
	{
		// The accessors of a script class are script code, only its fields are shown
		if ((typeId & asTYPEID_SCRIPTOBJECT) != 0) {
			auto* scriptObject = static_cast<asIScriptObject*>(object);
			for (asUINT i = 0; i < scriptObject->GetPropertyCount(); i++) {
				if (!fn(StringView(scriptObject->GetPropertyName(i)), nullptr, ScriptValue{ scriptObject->GetAddressOfProperty(i), scriptObject->GetPropertyTypeId(i) })) {
					return;
				}
			}
			return;
		}
		asITypeInfo* type = _context->GetEngine()->GetTypeInfoById(typeId);
		if (type == nullptr) {
			return;
		}
		for (asUINT i = 0; i < type->GetPropertyCount(); i++) {
			const char* name = nullptr;
			std::int32_t propertyTypeId = 0;
			std::int32_t offset = 0;
			bool isReference = false;
			type->GetProperty(i, &name, &propertyTypeId, nullptr, nullptr, &offset, &isReference);
			void* address = static_cast<char*>(object) + offset;
			if (isReference) {
				address = *static_cast<void**>(address);
			}
			if (!fn(StringView(name), nullptr, ScriptValue{ address, propertyTypeId })) {
				return;
			}
		}
		// Accessors of the game are properties too, their values are read by calling them
		for (asUINT i = 0; i < type->GetMethodCount(); i++) {
			asIScriptFunction* method = type->GetMethodByIndex(i);
			StringView methodName = method->GetName();
			if (methodName.hasPrefix("get_"_s) && method->GetParamCount() == 0 && !fn(methodName.exceptPrefix(4), method, ScriptValue{ nullptr, 0 })) {
				return;
			}
		}
	}

	std::int32_t ScriptInspector::GetScope(asUINT frame, Scope scope)
	{
		if (_context == nullptr || frame >= _context->GetCallstackSize()) {
			return 0;
		}
		switch (scope) {
			case Scope::Locals:
				return AddReference({ Reference::Kind::Locals, frame, nullptr, nullptr, 0 });
			case Scope::This: {
				void* thisPointer = _context->GetThisPointer(frame);
				return (thisPointer != nullptr ? AddReference({ Reference::Kind::Object, frame, nullptr, thisPointer, _context->GetThisTypeId(frame) }) : 0);
			}
			case Scope::ScriptGlobals: {
				asIScriptFunction* func = _context->GetFunction(frame);
				asIScriptModule* module = (func != nullptr ? func->GetModule() : nullptr);
				return (module != nullptr ? AddReference({ Reference::Kind::ModuleGlobals, frame, module, nullptr, 0 }) : 0);
			}
			case Scope::GameGlobals:
				return AddReference({ Reference::Kind::EngineGlobals, frame, nullptr, nullptr, 0 });
		}
		return 0;
	}

	void ScriptInspector::GetChildren(std::int32_t childRef, ChildFilter filter, std::uint32_t start, std::uint32_t count, SmallVectorImpl<InspectedValue>& children)
	{
		if (_context == nullptr || childRef <= 0 || childRef > std::int32_t(_references.size())) {
			return;
		}
		// A copy, describing a child adds references
		Reference reference = _references[childRef - 1];
		bool isArray = (reference.Type == Reference::Kind::Array);
		if ((filter == ChildFilter::Named && isArray) || (filter == ChildFilter::Indexed && !isArray)) {
			return;
		}

		if (isArray) {
			auto* array = static_cast<CScriptArray*>(reference.Object);
			// Without a count only the first items, an editor asks for the others by pages
			std::uint64_t end = std::min<std::uint64_t>(std::uint64_t(start) + (count > 0 ? count : 1000), array->GetSize());
			for (std::uint64_t i = start; i < end; i++) {
				children.push_back(Describe(Death::format("[{}]", i), { array->At(asUINT(i)), array->GetElementTypeId() }));
			}
			return;
		}

		std::uint32_t index = 0;
		auto add = [&](StringView name, const ScriptValue& value) {
			if (index >= start && (count == 0 || index - start < count)) {
				children.push_back(Describe(name, value));
			}
			index++;
		};

		asIScriptEngine* engine = _context->GetEngine();
		switch (reference.Type) {
			case Reference::Kind::Locals: {
				std::int32_t varCount = _context->GetVarCount(reference.Frame);
				for (std::int32_t i = 0; i < varCount; i++) {
					const char* name = nullptr;
					std::int32_t typeId = 0;
					_context->GetVar(asUINT(i), reference.Frame, &name, &typeId);
					if (name != nullptr && name[0] != '\0' && _context->IsVarInScope(asUINT(i), reference.Frame)) {
						add(name, { _context->GetAddressOfVar(asUINT(i), reference.Frame), typeId });
					}
				}
				break;
			}
			case Reference::Kind::ModuleGlobals: {
				for (asUINT i = 0; i < reference.Module->GetGlobalVarCount(); i++) {
					const char* name = nullptr;
					const char* nameSpace = nullptr;
					std::int32_t typeId = 0;
					reference.Module->GetGlobalVar(i, &name, &nameSpace, &typeId);
					add(QualifiedName(nameSpace, name), { reference.Module->GetAddressOfGlobalVar(i), typeId });
				}
				break;
			}
			case Reference::Kind::EngineGlobals: {
				for (asUINT i = 0; i < engine->GetGlobalPropertyCount(); i++) {
					const char* name = nullptr;
					const char* nameSpace = nullptr;
					std::int32_t typeId = 0;
					void* pointer = nullptr;
					engine->GetGlobalPropertyByIndex(i, &name, &nameSpace, &typeId, nullptr, nullptr, &pointer);
					add(QualifiedName(nameSpace, name), { pointer, typeId });
				}
				// Accessors of the game are global variables too, `jjP` is `get_jjP()`
				for (asUINT i = 0; i < engine->GetGlobalFunctionCount(); i++) {
					asIScriptFunction* func = engine->GetGlobalFunctionByIndex(i);
					StringView funcName = func->GetName();
					ScriptValue value;
					if (funcName.hasPrefix("get_"_s) && func->GetParamCount() == 0 && CallGetter(nullptr, func, value)) {
						add(QualifiedName(func->GetNamespace(), funcName.exceptPrefix(4)), value);
					}
				}
				break;
			}
			case Reference::Kind::Object: {
				ForEachMember(reference.Object, reference.TypeId, [&](StringView name, asIScriptFunction* getter, ScriptValue value) {
					if (getter == nullptr || CallGetter(reference.Object, getter, value)) {
						add(name, value);
					}
					return true;
				});
				break;
			}
			default:
				break;
		}
	}

	bool ScriptInspector::Evaluate(StringView expression, asUINT frame, InspectedValue& result)
	{
		if (_context == nullptr || frame >= _context->GetCallstackSize()) {
			return false;
		}

		StringView text = expression.trimmed();
		ScriptValue value = { nullptr, 0 };
		std::size_t i = 0;
		bool first = true;
		while (i < text.size()) {
			if (text[i] == '.') {
				i++;
				continue;
			}
			if (text[i] == '[') {
				std::size_t close = i + 1;
				while (close < text.size() && text[close] != ']') {
					close++;
				}
				std::uint32_t index = std::uint32_t(std::strtoul(String(text.slice(i + 1, close)).data(), nullptr, 10));
				void* object = nullptr;
				asITypeInfo* type = nullptr;
				if (!ObjectOf(value, object, type) || StringView(type->GetName()) != "array"_s) {
					return false;
				}
				auto* array = static_cast<CScriptArray*>(object);
				if (index >= array->GetSize()) {
					return false;
				}
				value = { array->At(index), array->GetElementTypeId() };
				i = close + 1;
				first = false;
				continue;
			}

			std::size_t end = i;
			while (end < text.size() && (std::isalnum(std::uint8_t(text[end])) || text[end] == '_' || text[end] == ':')) {
				end++;
			}
			if (end == i) {
				return false;
			}
			StringView name = text.slice(i, end);
			ScriptValue next;
			// An indexed accessor, `jjObjects[n]` is `get_jjObjects(n)`
			if (end < text.size() && text[end] == '[') {
				void* object = nullptr;
				asITypeInfo* type = nullptr;
				asIScriptFunction* getter = nullptr;
				if (first) {
					getter = FindGetter(nullptr, name, true);
				} else if (ObjectOf(value, object, type)) {
					getter = FindGetter(type, name, true);
				}
				if (getter != nullptr) {
					std::size_t close = end + 1;
					while (close < text.size() && text[close] != ']') {
						close++;
					}
					std::uint32_t index = std::uint32_t(std::strtol(String(text.slice(end + 1, close)).data(), nullptr, 10));
					if (!CallGetter(object, getter, next, &index)) {
						return false;
					}
					value = next;
					i = (close < text.size() ? close + 1 : close);
					first = false;
					continue;
				}
			}
			if (first ? !FindName(name, frame, next) : !FindMember(value, name, next)) {
				return false;
			}
			value = next;
			i = end;
			first = false;
		}
		if (first) {
			return false;
		}
		result = Describe(text, value);
		return true;
	}

	std::int32_t ScriptInspector::AddReference(const Reference& reference)
	{
		_references.push_back(reference);
		return std::int32_t(_references.size());
	}

	void* ScriptInspector::HoldHandle(void* handle)
	{
		HeldValue& held = _heldValues.emplace_back();
		held.Handle = handle;
		return &held.Handle;
	}

	InspectedValue ScriptInspector::Describe(StringView name, const ScriptValue& value)
	{
		asIScriptEngine* engine = _context->GetEngine();
		InspectedValue result;
		result.Name = name;
		result.ChildRef = 0;
		result.IndexedCount = 0;
		const char* typeName = engine->GetTypeDeclaration(value.TypeId, true);
		result.Type = (typeName != nullptr ? StringView(typeName) : "?"_s);

		void* address = value.Address;
		if (address == nullptr) {
			result.Value = "(not initialized)"_s;
			return result;
		}

		switch (value.TypeId) {
			case asTYPEID_BOOL: result.Value = (*static_cast<bool*>(address) ? "true"_s : "false"_s); return result;
			case asTYPEID_INT8: result.Value = Death::format("{}", *static_cast<std::int8_t*>(address)); return result;
			case asTYPEID_INT16: result.Value = Death::format("{}", *static_cast<std::int16_t*>(address)); return result;
			case asTYPEID_INT32: result.Value = Death::format("{}", *static_cast<std::int32_t*>(address)); return result;
			case asTYPEID_INT64: result.Value = Death::format("{}", *static_cast<std::int64_t*>(address)); return result;
			case asTYPEID_UINT8: result.Value = Death::format("{}", *static_cast<std::uint8_t*>(address)); return result;
			case asTYPEID_UINT16: result.Value = Death::format("{}", *static_cast<std::uint16_t*>(address)); return result;
			case asTYPEID_UINT32: result.Value = Death::format("{}", *static_cast<std::uint32_t*>(address)); return result;
			case asTYPEID_UINT64: result.Value = Death::format("{}", *static_cast<std::uint64_t*>(address)); return result;
			case asTYPEID_FLOAT: result.Value = Death::format("{}", *static_cast<float*>(address)); return result;
			case asTYPEID_DOUBLE: result.Value = Death::format("{}", *static_cast<double*>(address)); return result;
		}

		asITypeInfo* type = engine->GetTypeInfoById(value.TypeId);
		if (type != nullptr && (type->GetFlags() & asOBJ_ENUM) != 0) {
			// An enum is as large as its underlying type, `enum E : uint8`
			std::int32_t underlyingTypeId = type->GetUnderlyingTypeId();
			std::int64_t raw;
			switch (underlyingTypeId) {
				case asTYPEID_INT8: raw = *static_cast<std::int8_t*>(address); break;
				case asTYPEID_INT16: raw = *static_cast<std::int16_t*>(address); break;
				case asTYPEID_INT64:
				case asTYPEID_UINT64: std::memcpy(&raw, address, sizeof(raw)); break;
				case asTYPEID_UINT8: raw = *static_cast<std::uint8_t*>(address); break;
				case asTYPEID_UINT16: raw = *static_cast<std::uint16_t*>(address); break;
				case asTYPEID_UINT32: raw = *static_cast<std::uint32_t*>(address); break;
				default: raw = *static_cast<std::int32_t*>(address); break;
			}
			result.Value = (underlyingTypeId == asTYPEID_UINT64 ? Death::format("{}", std::uint64_t(raw)) : Death::format("{}", raw));
			for (asUINT i = 0; i < type->GetEnumValueCount(); i++) {
				asINT64 enumValue = 0;
				const char* valueName = type->GetEnumValueByIndex(i, &enumValue);
				if (enumValue == raw) {
					result.Value = Death::format("{} ({})", valueName, result.Value);
					break;
				}
			}
			return result;
		}
		if (type == nullptr) {
			result.Value = "?"_s;
			return result;
		}

		void* object = nullptr;
		asITypeInfo* objectType = nullptr;
		if (!ObjectOf(value, object, objectType)) {
			result.Value = "null"_s;
			return result;
		}
		if (objectType->GetFuncdefSignature() != nullptr) {
			result.Value = static_cast<asIScriptFunction*>(object)->GetDeclaration(true, true, false);
			return result;
		}
		std::int32_t objectTypeId = (value.TypeId & ~(asTYPEID_OBJHANDLE | asTYPEID_HANDLETOCONST));
		StringView objectTypeName = objectType->GetName();
		if (objectTypeName == "string"_s) {
			const String& text = *static_cast<const String*>(object);
			if (text.size() > 1000) {
				result.Value = "\""_s + text.prefix(1000) + "...\""_s;
			} else {
				result.Value = "\""_s + text + "\""_s;
			}
			return result;
		}
		if (objectTypeName == "array"_s) {
			auto* array = static_cast<CScriptArray*>(object);
			result.Value = Death::format("[{} items]", array->GetSize());
			result.IndexedCount = std::int32_t(array->GetSize());
			result.ChildRef = AddReference({ Reference::Kind::Array, 0, nullptr, object, objectTypeId });
			return result;
		}
		result.Value = "{"_s + objectTypeName + "}"_s;
		result.ChildRef = AddReference({ Reference::Kind::Object, 0, nullptr, object, objectTypeId });
		return result;
	}

	bool ScriptInspector::ObjectOf(const ScriptValue& value, void*& object, asITypeInfo*& type)
	{
		if (value.Address == nullptr || (value.TypeId & asTYPEID_MASK_OBJECT) == 0) {
			return false;
		}
		object = ((value.TypeId & asTYPEID_OBJHANDLE) != 0 ? *static_cast<void**>(value.Address) : value.Address);
		type = _context->GetEngine()->GetTypeInfoById(value.TypeId);
		return (object != nullptr && type != nullptr);
	}

	bool ScriptInspector::CallGetter(void* object, asIScriptFunction* getter, ScriptValue& result, const std::uint32_t* index)
	{
		asIScriptEngine* engine = _context->GetEngine();
		if (_evalEngine != engine) {
			if (_evalContext != nullptr) {
				_evalContext->Release();
			}
			_evalContext = engine->CreateContext();
			_evalEngine = engine;
		}
		if (_evalContext == nullptr || _evalContext->Prepare(getter) < 0) {
			return false;
		}
		if (object != nullptr) {
			_evalContext->SetObject(object);
		}
		if (index != nullptr) {
			std::int32_t paramTypeId = 0;
			getter->GetParam(0, &paramTypeId);
			switch (engine->GetSizeOfPrimitiveType(paramTypeId)) {
				case 1: _evalContext->SetArgByte(0, asBYTE(*index)); break;
				case 2: _evalContext->SetArgWord(0, asWORD(*index)); break;
				case 8: _evalContext->SetArgQWord(0, asQWORD(*index)); break;
				default: _evalContext->SetArgDWord(0, *index); break;
			}
		}
		if (_evalContext->Execute() != asEXECUTION_FINISHED) {
			_evalContext->Unprepare();
			return false;
		}
		asDWORD flags = 0;
		std::int32_t typeId = getter->GetReturnTypeId(&flags);
		void* address = _evalContext->GetAddressOfReturnValue();
		if (address == nullptr) {
			_evalContext->Unprepare();
			return false;
		}
		// The context keeps the value only until the next call, what can be expanded later is kept until Release()
		if ((flags & asTM_INOUTREF) != 0) {
			result = { *static_cast<void**>(address), typeId };
		} else if ((typeId & asTYPEID_OBJHANDLE) != 0) {
			void* handle = *static_cast<void**>(address);
			if (handle != nullptr) {
				asITypeInfo* type = engine->GetTypeInfoById(typeId);
				engine->AddRefScriptObject(handle, type);
				_heldObjects.emplace_back(handle, type);
			}
			result = { HoldHandle(handle), typeId };
		} else if ((typeId & asTYPEID_MASK_OBJECT) != 0) {
			asITypeInfo* type = engine->GetTypeInfoById(typeId);
			void* copy = engine->CreateScriptObjectCopy(_evalContext->GetReturnObject(), type);
			if (copy == nullptr) {
				_evalContext->Unprepare();
				return false;
			}
			_heldObjects.emplace_back(copy, type);
			result = { copy, typeId };
		} else {
			HeldValue& held = _heldValues.emplace_back();
			held.Bits = 0;
			std::int32_t size = engine->GetSizeOfPrimitiveType(typeId);
			std::memcpy(&held, address, std::min<std::size_t>(sizeof(held), size > 0 ? std::size_t(size) : sizeof(std::int32_t)));
			result = { &held, typeId };
		}
		_evalContext->Unprepare();
		return true;
	}

	asIScriptFunction* ScriptInspector::FindGetter(asITypeInfo* type, StringView name, bool indexed)
	{
		asIScriptEngine* engine = _context->GetEngine();
		String getterName = "get_"_s + name;
		asUINT count = (type != nullptr ? type->GetMethodCount() : engine->GetGlobalFunctionCount());
		for (asUINT i = 0; i < count; i++) {
			asIScriptFunction* func = (type != nullptr ? type->GetMethodByIndex(i) : engine->GetGlobalFunctionByIndex(i));
			if (getterName != func->GetName() || func->GetParamCount() != (indexed ? 1 : 0)) {
				continue;
			}
			if (indexed) {
				// Only an integer index, `get_jjObjects(int)`, `get_jjLocalPlayers(uint8)` and the like
				std::int32_t paramTypeId = 0;
				asDWORD paramFlags = 0;
				func->GetParam(0, &paramTypeId, &paramFlags);
				if (paramTypeId < asTYPEID_INT8 || paramTypeId > asTYPEID_UINT64 || (paramFlags & asTM_INOUTREF) != 0) {
					continue;
				}
			}
			return func;
		}
		return nullptr;
	}

	bool ScriptInspector::FindName(StringView name, asUINT frame, ScriptValue& result)
	{
		// The nearest local of the name, a later declaration hides an earlier one
		for (std::int32_t i = _context->GetVarCount(frame) - 1; i >= 0; i--) {
			const char* varName = nullptr;
			std::int32_t typeId = 0;
			_context->GetVar(asUINT(i), frame, &varName, &typeId);
			if (varName != nullptr && name == varName && _context->IsVarInScope(asUINT(i), frame)) {
				result = { _context->GetAddressOfVar(asUINT(i), frame), typeId };
				return true;
			}
		}
		if (void* thisPointer = _context->GetThisPointer(frame)) {
			ScriptValue owner = { HoldHandle(thisPointer), _context->GetThisTypeId(frame) | asTYPEID_OBJHANDLE };
			if (name == "this"_s) {
				result = owner;
				return true;
			}
			if (FindMember(owner, name, result)) {
				return true;
			}
		}
		asIScriptFunction* func = _context->GetFunction(frame);
		if (asIScriptModule* module = (func != nullptr ? func->GetModule() : nullptr)) {
			std::int32_t index = module->GetGlobalVarIndexByName(String::nullTerminatedView(name).data());
			if (index >= 0) {
				std::int32_t typeId = 0;
				module->GetGlobalVar(asUINT(index), nullptr, nullptr, &typeId);
				result = { module->GetAddressOfGlobalVar(asUINT(index)), typeId };
				return true;
			}
		}
		asIScriptEngine* engine = _context->GetEngine();
		for (asUINT i = 0; i < engine->GetGlobalPropertyCount(); i++) {
			const char* propertyName = nullptr;
			std::int32_t typeId = 0;
			void* pointer = nullptr;
			engine->GetGlobalPropertyByIndex(i, &propertyName, nullptr, &typeId, nullptr, nullptr, &pointer);
			if (propertyName != nullptr && name == propertyName) {
				result = { pointer, typeId };
				return true;
			}
		}
		asIScriptFunction* getter = FindGetter(nullptr, name, false);
		return (getter != nullptr && CallGetter(nullptr, getter, result));
	}

	bool ScriptInspector::FindMember(const ScriptValue& owner, StringView name, ScriptValue& result)
	{
		void* object = nullptr;
		asITypeInfo* type = nullptr;
		if (!ObjectOf(owner, object, type)) {
			return false;
		}
		bool found = false;
		ForEachMember(object, owner.TypeId, [&](StringView memberName, asIScriptFunction* getter, ScriptValue value) {
			if (memberName != name) {
				return true;
			}
			found = (getter == nullptr || CallGetter(object, getter, value));
			if (found) {
				result = value;
			}
			return false;
		});
		return found;
	}
}

#endif
