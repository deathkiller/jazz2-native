#if defined(WITH_ANGELSCRIPT)

#include "ScriptStateSerializer.h"
#include "RegisterArray.h"
#include "RegisterDictionary.h"
#include "RegisterRef.h"
#include "../StateArchive.h"

#include "../../nCine/Base/HashMap.h"

#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <IO/MemoryStream.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <vector>

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace nCine;

namespace Jazz2::Scripting
{
	namespace
	{
		// Values nested deeper are taken as damaged data
		constexpr std::uint32_t MaxValueDepth = 8;
		// The kind of an object after the last one of the contents
		constexpr std::uint8_t ContentsEnd = 0xFF;
		// The object is stored right in a variable, a member or an array, it's filled where it is
		constexpr std::uint8_t ObjectInline = 0x01;
		// It held an object of the application that couldn't be stored, it isn't created again on restore
		constexpr std::uint8_t ObjectIncomplete = 0x02;
		// The function is a delegate, the object it's bound to follows it
		constexpr std::uint8_t FunctionDelegate = 0x01;
		// The function is one of the application, not of the module
		constexpr std::uint8_t FunctionOfApp = 0x02;
		// A type ID of a declaration that isn't looked up yet
		constexpr std::int32_t UnresolvedTypeId = INT32_MIN;

		enum class ValueKind : std::uint8_t {
			Skip,
			Primitive,
			String,
			Null,
			Object,
			AppHandle,
			Function,
			Pod,
			Ref,
			Parts
		};

		enum class ObjectKind : std::uint8_t {
			ScriptObject,
			Array,
			Dictionary,
			AppContent
		};

		// How the values of a type are stored
		enum class TypeClass : std::uint8_t {
			Other,
			String,
			Ref,
			ScriptObject,
			Array,
			Dictionary,
			AppContent
		};

		TypeClass ClassifyType(asITypeInfo* type, IScriptStateMapper* mapper)
		{
			if ((type->GetFlags() & asOBJ_SCRIPT_OBJECT) != 0) {
				return TypeClass::ScriptObject;
			}
			StringView name = type->GetName();
			if ((type->GetFlags() & asOBJ_VALUE) != 0) {
				return (name == "string"_s ? TypeClass::String : (name == "ref"_s ? TypeClass::Ref : TypeClass::Other));
			}
			if (name == "array"_s) {
				return TypeClass::Array;
			}
			if (name == "dictionary"_s) {
				return TypeClass::Dictionary;
			}
			return (mapper != nullptr && mapper->IsStoredByContent(type) ? TypeClass::AppContent : TypeClass::Other);
		}

		// Values are stored as little-endian, a big-endian machine turns each element of a block around
		void SwapLittleEndian(void* data, std::size_t elementSize, std::size_t count)
		{
#if defined(DEATH_TARGET_BIG_ENDIAN)
			auto* bytes = static_cast<std::uint8_t*>(data);
			for (std::size_t i = 0; i < count; i++, bytes += elementSize) {
				std::reverse(bytes, bytes + elementSize);
			}
#else
			static_cast<void>(data);
			static_cast<void>(elementSize);
			static_cast<void>(count);
#endif
		}

		// The registered members of plain data of the application are swapped one by one
		void SwapPodLittleEndian(asITypeInfo* type, void* data)
		{
#if defined(DEATH_TARGET_BIG_ENDIAN)
			asIScriptEngine* engine = type->GetEngine();
			for (asUINT i = 0; i < type->GetPropertyCount(); i++) {
				std::int32_t typeId = 0, offset = -1;
				type->GetProperty(i, nullptr, &typeId, nullptr, nullptr, &offset);
				std::int32_t size = ((typeId & asTYPEID_MASK_OBJECT) == 0 ? engine->GetSizeOfPrimitiveType(typeId) : 0);
				if (size > 1 && offset >= 0 && offset + size <= std::int32_t(type->GetSize())) {
					SwapLittleEndian(static_cast<std::uint8_t*>(data) + offset, std::size_t(size), 1);
				}
			}
#else
			static_cast<void>(type);
			static_cast<void>(data);
#endif
		}

		class Saver
		{
		public:
			Saver(asIScriptEngine* engine, IScriptStateMapper* mapper, Stream& out);

			void WriteRoots();
			void WriteGlobals(asIScriptModule* module);
			void WriteContents();
			void WriteTables();

		private:
			struct Entry {
				void* Object;
				asITypeInfo* Type;
				ObjectKind Kind;
				std::uint8_t Flags;
			};

			// Parts of a value of the application as the mapper lists them, see PartsSchemaOf()
			struct PartsSchema {
				asITypeInfo* Type;
				std::uint32_t Index;
				SmallVector<const char*, 0> Names;
				SmallVector<std::int32_t, 0> TypeIds;
			};

			asIScriptEngine* _engine;
			IScriptStateMapper* _mapper;
			Stream& _out;
			// What the mapper writes, it's written with its size afterwards
			MemoryStream _payload;
			HashMap<void*, std::uint32_t> _ids;
			std::vector<Entry> _entries;
			// The object whose contents are written, a handle in it that can't be stored makes it incomplete
			std::size_t _writtenEntry;
			SmallVector<String, 0> _strings;
			HashMap<String, std::uint32_t> _stringIndices;
			HashMap<std::int32_t, std::uint32_t> _declIndices;
			HashMap<asITypeInfo*, TypeClass> _typeClasses;
			HashMap<asITypeInfo*, std::uint32_t> _objectSchemas;
			// Name and declaration of each member of each schema, as indices of strings
			SmallVector<SmallVector<std::pair<std::uint32_t, std::uint32_t>, 0>, 0> _schemas;
			std::vector<PartsSchema> _partsSchemas;

			std::uint32_t IdOf(void* object, asITypeInfo* type, ObjectKind kind, bool isInline);
			std::uint32_t StringIndexOf(StringView value);
			std::uint32_t DeclIndexOf(std::int32_t typeId);
			TypeClass ClassOf(asITypeInfo* type);
			std::uint32_t ObjectSchemaOf(asIScriptObject* object);
			std::uint32_t PartsSchemaOf(asITypeInfo* type, ArrayView<const IScriptStateMapper::AppPart> parts);
			void ResetPayload();
			void WritePayload();
			void WriteKind(ValueKind kind);
			void WriteString(StringView value);
			void WriteValue(void* address, std::int32_t typeId, bool allowInline = true);
			bool WriteParts(void* object, asITypeInfo* type);
			void WritePartValues(asITypeInfo* type, ArrayView<const IScriptStateMapper::AppPart> parts);
			void WriteHandleTarget(void* object, asITypeInfo* type);
			void WriteFunction(asIScriptFunction* func);
		};

		Saver::Saver(asIScriptEngine* engine, IScriptStateMapper* mapper, Stream& out)
			: _engine(engine), _mapper(mapper), _out(out), _payload(256), _writtenEntry(SIZE_MAX)
		{
		}

		std::uint32_t Saver::IdOf(void* object, asITypeInfo* type, ObjectKind kind, bool isInline)
		{
			auto it = _ids.find(object);
			if (it != _ids.end()) {
				if (isInline) {
					_entries[it->second - 1].Flags |= ObjectInline;
				}
				return it->second;
			}
			_entries.push_back({ object, type, kind, std::uint8_t(isInline ? ObjectInline : 0) });
			std::uint32_t id = std::uint32_t(_entries.size());
			_ids.emplace(object, id);
			return id;
		}

		std::uint32_t Saver::StringIndexOf(StringView value)
		{
			String key = value;
			auto it = _stringIndices.find(key);
			if (it != _stringIndices.end()) {
				return it->second;
			}
			std::uint32_t index = std::uint32_t(_strings.size());
			_strings.push_back(key);
			_stringIndices.emplace(Death::move(key), index);
			return index;
		}

		std::uint32_t Saver::DeclIndexOf(std::int32_t typeId)
		{
			auto it = _declIndices.find(typeId);
			if (it != _declIndices.end()) {
				return it->second;
			}
			std::uint32_t index = StringIndexOf(_engine->GetTypeDeclaration(typeId, true));
			_declIndices.emplace(typeId, index);
			return index;
		}

		TypeClass Saver::ClassOf(asITypeInfo* type)
		{
			auto it = _typeClasses.find(type);
			if (it != _typeClasses.end()) {
				return it->second;
			}
			TypeClass typeClass = ClassifyType(type, _mapper);
			_typeClasses.emplace(type, typeClass);
			return typeClass;
		}

		std::uint32_t Saver::ObjectSchemaOf(asIScriptObject* object)
		{
			asITypeInfo* type = object->GetObjectType();
			auto it = _objectSchemas.find(type);
			if (it != _objectSchemas.end()) {
				return it->second;
			}
			std::uint32_t index = std::uint32_t(_schemas.size());
			auto& schema = _schemas.emplace_back();
			for (asUINT i = 0; i < object->GetPropertyCount(); i++) {
				schema.emplace_back(StringIndexOf(object->GetPropertyName(i)), DeclIndexOf(object->GetPropertyTypeId(i)));
			}
			_objectSchemas.emplace(type, index);
			return index;
		}

		std::uint32_t Saver::PartsSchemaOf(asITypeInfo* type, ArrayView<const IScriptStateMapper::AppPart> parts)
		{
			// The mapper names the parts by the same strings each time, the same list is the same schema
			for (const PartsSchema& known : _partsSchemas) {
				if (known.Type != type || known.Names.size() != parts.size()) {
					continue;
				}
				bool same = true;
				for (std::size_t i = 0; i < parts.size() && same; i++) {
					same = (known.Names[i] == parts[i].Name && known.TypeIds[i] == parts[i].TypeId);
				}
				if (same) {
					return known.Index;
				}
			}
			PartsSchema& added = _partsSchemas.emplace_back();
			added.Type = type;
			added.Index = std::uint32_t(_schemas.size());
			auto& schema = _schemas.emplace_back();
			for (const auto& part : parts) {
				added.Names.push_back(part.Name);
				added.TypeIds.push_back(part.TypeId);
				schema.emplace_back(StringIndexOf(part.Name), DeclIndexOf(part.TypeId));
			}
			return added.Index;
		}

		void Saver::ResetPayload()
		{
			_payload.Seek(0, SeekOrigin::Begin);
			_payload.SetSize(0);
		}

		void Saver::WritePayload()
		{
			_out.WriteVariableUint32(std::uint32_t(_payload.GetSize()));
			if (_payload.GetSize() > 0) {
				_out.Write(_payload.GetBuffer(), _payload.GetSize());
			}
		}

		void Saver::WriteKind(ValueKind kind)
		{
			_out.WriteValue<std::uint8_t>(std::uint8_t(kind));
		}

		void Saver::WriteString(StringView value)
		{
			_out.WriteVariableUint32(std::uint32_t(value.size()));
			if (!value.empty()) {
				_out.Write(value.data(), std::int64_t(value.size()));
			}
		}

		void Saver::WriteValue(void* address, std::int32_t typeId, bool allowInline)
		{
			if (address == nullptr) {
				WriteKind(ValueKind::Skip);
				return;
			}
			if ((typeId & asTYPEID_MASK_OBJECT) == 0) {
				std::int32_t size = _engine->GetSizeOfPrimitiveType(typeId);
				if (size <= 0 || size > 8) {
					WriteKind(ValueKind::Skip);
					return;
				}
				std::uint8_t bytes[8];
				std::memcpy(bytes, address, std::size_t(size));
				SwapLittleEndian(bytes, std::size_t(size), 1);
				WriteKind(ValueKind::Primitive);
				_out.WriteValue<std::uint8_t>(std::uint8_t(size));
				_out.Write(bytes, size);
				return;
			}

			asITypeInfo* type = _engine->GetTypeInfoById(typeId);
			if (type == nullptr) {
				WriteKind(ValueKind::Skip);
				return;
			}
			if (type->GetFuncdefSignature() != nullptr) {
				WriteFunction(*static_cast<asIScriptFunction**>(address));
				return;
			}
			if ((typeId & asTYPEID_OBJHANDLE) != 0) {
				WriteHandleTarget(*static_cast<void**>(address), type);
				return;
			}

			// The object itself is stored where the address points
			switch (ClassOf(type)) {
				case TypeClass::String:
					WriteKind(ValueKind::String);
					WriteString(*static_cast<const String*>(address));
					break;
				case TypeClass::Ref: {
					auto* handle = static_cast<CScriptHandle*>(address);
					asITypeInfo* refType = handle->GetType();
					WriteKind(ValueKind::Ref);
					_out.WriteVariableUint32(refType != nullptr ? DeclIndexOf(refType->GetTypeId()) + 1 : 0);
					WriteHandleTarget(handle->GetRef(), refType);
					break;
				}
				case TypeClass::ScriptObject:
					WriteKind(ValueKind::Object);
					_out.WriteVariableUint32(IdOf(address, static_cast<asIScriptObject*>(address)->GetObjectType(), ObjectKind::ScriptObject, allowInline));
					break;
				case TypeClass::Array:
					WriteKind(ValueKind::Object);
					_out.WriteVariableUint32(IdOf(address, type, ObjectKind::Array, allowInline));
					break;
				case TypeClass::Dictionary:
					WriteKind(ValueKind::Object);
					_out.WriteVariableUint32(IdOf(address, type, ObjectKind::Dictionary, allowInline));
					break;
				case TypeClass::AppContent:
					// Created again on restore, it can't take the place of an object a variable has in itself
					WriteKind(ValueKind::Skip);
					break;
				default:
					if (WriteParts(address, type)) {
						break;
					}
					if ((type->GetFlags() & (asOBJ_VALUE | asOBJ_POD)) == (asOBJ_VALUE | asOBJ_POD)) {
						std::uint32_t size = type->GetSize();
						WriteKind(ValueKind::Pod);
						_out.WriteVariableUint32(size);
#if defined(DEATH_TARGET_BIG_ENDIAN)
						SmallVector<std::uint8_t, 64> bytes;
						bytes.resize_for_overwrite(size);
						std::memcpy(bytes.data(), address, size);
						SwapPodLittleEndian(type, bytes.data());
						_out.Write(bytes.data(), size);
#else
						_out.Write(address, size);
#endif
					} else {
						WriteKind(ValueKind::Skip);
					}
					break;
			}
		}

		bool Saver::WriteParts(void* object, asITypeInfo* type)
		{
			SmallVector<IScriptStateMapper::AppPart, 64> parts;
			if (_mapper == nullptr || !_mapper->GetAppParts(object, type, parts)) {
				return false;
			}
			WritePartValues(type, parts);
			return true;
		}

		void Saver::WritePartValues(asITypeInfo* type, ArrayView<const IScriptStateMapper::AppPart> parts)
		{
			WriteKind(ValueKind::Parts);
			_out.WriteVariableUint32(PartsSchemaOf(type, parts));
			_out.WriteVariableUint32(std::uint32_t(parts.size()));
			for (const auto& part : parts) {
				WriteValue(part.Address, part.TypeId);
			}
		}

		void Saver::WriteHandleTarget(void* object, asITypeInfo* type)
		{
			if (object == nullptr || type == nullptr) {
				WriteKind(ValueKind::Null);
				return;
			}
			switch (ClassOf(type)) {
				case TypeClass::ScriptObject:
					// A handle of a base class or an interface, the object is of its own class
					WriteKind(ValueKind::Object);
					_out.WriteVariableUint32(IdOf(object, static_cast<asIScriptObject*>(object)->GetObjectType(), ObjectKind::ScriptObject, false));
					return;
				case TypeClass::Array:
					WriteKind(ValueKind::Object);
					_out.WriteVariableUint32(IdOf(object, type, ObjectKind::Array, false));
					return;
				case TypeClass::Dictionary:
					WriteKind(ValueKind::Object);
					_out.WriteVariableUint32(IdOf(object, type, ObjectKind::Dictionary, false));
					return;
				case TypeClass::AppContent:
					WriteKind(ValueKind::Object);
					_out.WriteVariableUint32(IdOf(object, type, ObjectKind::AppContent, false));
					return;
				default:
					break;
			}
			if ((type->GetFlags() & asOBJ_REF) != 0 && _mapper != nullptr) {
				ResetPayload();
				if (_mapper->SaveAppHandle(object, type, _payload)) {
					WriteKind(ValueKind::AppHandle);
					_out.WriteVariableUint32(DeclIndexOf(type->GetTypeId()));
					WritePayload();
					SmallVector<IScriptStateMapper::AppPart, 64> parts;
					if (_mapper->GetHandleParts(object, type, parts)) {
						WritePartValues(type, parts);
					} else {
						WriteKind(ValueKind::Skip);
					}
					return;
				}
			}
			if (_writtenEntry < _entries.size()) {
				if ((_entries[_writtenEntry].Flags & ObjectIncomplete) == 0) {
					LOGD("A handle to {} in {} can't be stored, the object isn't restored", type->GetName(), _entries[_writtenEntry].Type->GetName());
				}
				_entries[_writtenEntry].Flags |= ObjectIncomplete;
			}
			WriteKind(ValueKind::Skip);
		}

		void Saver::WriteFunction(asIScriptFunction* func)
		{
			if (func == nullptr) {
				WriteKind(ValueKind::Null);
				return;
			}
			WriteKind(ValueKind::Function);
			if (asIScriptFunction* method = func->GetDelegateFunction()) {
				_out.WriteValue<std::uint8_t>(FunctionDelegate);
				_out.WriteVariableUint32(StringIndexOf(method->GetDeclaration(false, false, false)));
				_out.WriteVariableUint32(StringIndexOf({}));
				WriteHandleTarget(func->GetDelegateObject(), func->GetDelegateObjectType());
				return;
			}
			_out.WriteValue<std::uint8_t>(func->GetModule() == nullptr ? FunctionOfApp : 0);
			_out.WriteVariableUint32(StringIndexOf(func->GetDeclaration(false, false, false)));
			const char* nameSpace = func->GetNamespace();
			_out.WriteVariableUint32(StringIndexOf(nameSpace != nullptr ? StringView(nameSpace) : StringView()));
		}

		void Saver::WriteRoots()
		{
			SmallVector<IScriptStateMapper::AppRoot, 0> roots;
			if (_mapper != nullptr) {
				_mapper->EnumerateAppRoots(roots);
			}
			_out.WriteVariableUint32(std::uint32_t(roots.size()));
			for (const auto& root : roots) {
				ResetPayload();
				if (!_mapper->SaveAppRoot(root, _payload)) {
					_out.WriteVariableUint32(0);
					continue;
				}
				_out.WriteVariableUint32(DeclIndexOf(root.Type->GetTypeId()) + 1);
				WritePayload();
				if (root.Object == nullptr || !WriteParts(root.Object, root.Type)) {
					WriteKind(ValueKind::Skip);
				}
			}
		}

		void Saver::WriteGlobals(asIScriptModule* module)
		{
			std::uint32_t count = 0;
			for (asUINT i = 0; i < module->GetGlobalVarCount(); i++) {
				bool isConst = false;
				module->GetGlobalVar(i, nullptr, nullptr, nullptr, &isConst);
				if (!isConst) {
					count++;
				}
			}
			_out.WriteVariableUint32(count);
			for (asUINT i = 0; i < module->GetGlobalVarCount(); i++) {
				const char* name = nullptr;
				const char* nameSpace = nullptr;
				int typeId = 0;
				bool isConst = false;
				module->GetGlobalVar(i, &name, &nameSpace, &typeId, &isConst);
				if (isConst) {
					continue;
				}
				WriteString(nameSpace != nullptr && nameSpace[0] != '\0' ? String(nameSpace + "::"_s + name) : String(name));
				_out.WriteVariableUint32(DeclIndexOf(typeId));
				WriteValue(module->GetAddressOfGlobalVar(i), typeId);
			}
		}

		void Saver::WriteContents()
		{
			// Contents can lead to more objects, they're appended and written in turn
			for (std::size_t i = 0; i < _entries.size(); i++) {
				_writtenEntry = i;
				Entry entry = _entries[i];
				_out.WriteValue<std::uint8_t>(std::uint8_t(entry.Kind));
				_out.WriteVariableUint32(DeclIndexOf(entry.Type->GetTypeId()));
				switch (entry.Kind) {
					case ObjectKind::ScriptObject: {
						auto* object = static_cast<asIScriptObject*>(entry.Object);
						asUINT count = object->GetPropertyCount();
						_out.WriteVariableUint32(ObjectSchemaOf(object));
						_out.WriteVariableUint32(count);
						for (asUINT j = 0; j < count; j++) {
							WriteValue(object->GetAddressOfProperty(j), object->GetPropertyTypeId(j));
						}
						break;
					}
					case ObjectKind::Array: {
						auto* array = static_cast<CScriptArray*>(entry.Object);
						std::uint32_t count = array->GetSize();
						std::int32_t typeId = array->GetElementTypeId();
						std::int32_t elementSize = ((typeId & asTYPEID_MASK_OBJECT) == 0 ? _engine->GetSizeOfPrimitiveType(typeId) : 0);
						_out.WriteVariableUint32(count);
						if (elementSize == 1 || elementSize == 2 || elementSize == 4 || elementSize == 8) {
							// Numbers in one block, by the size of each
							_out.WriteValue<std::uint8_t>(std::uint8_t(elementSize));
							if (count > 0) {
#if defined(DEATH_TARGET_BIG_ENDIAN)
								SmallVector<std::uint8_t, 0> bytes;
								bytes.resize_for_overwrite(std::size_t(count) * elementSize);
								std::memcpy(bytes.data(), array->GetBuffer(), bytes.size());
								SwapLittleEndian(bytes.data(), std::size_t(elementSize), count);
								_out.Write(bytes.data(), std::int64_t(bytes.size()));
#else
								_out.Write(array->GetBuffer(), std::int64_t(count) * elementSize);
#endif
							}
						} else {
							_out.WriteValue<std::uint8_t>(0);
							for (std::uint32_t j = 0; j < count; j++) {
								WriteValue(array->At(j), typeId);
							}
						}
						break;
					}
					case ObjectKind::Dictionary: {
						auto* dictionary = static_cast<CScriptDictionary*>(entry.Object);
						_out.WriteVariableUint32(dictionary->GetSize());
						for (auto it = dictionary->begin(); it != dictionary->end(); it++) {
							std::int32_t typeId = it.GetTypeId();
							WriteString(it.GetKey());
							_out.WriteVariableUint32(DeclIndexOf(typeId));
							// A dictionary keeps copies of objects, they aren't a part of it
							WriteValue(const_cast<void*>(it.GetAddressOfValue()), typeId, false);
						}
						break;
					}
					case ObjectKind::AppContent: {
						ResetPayload();
						if (_mapper == nullptr || !_mapper->SaveAppHandle(entry.Object, entry.Type, _payload)) {
							LOGD("{} can't be stored, the state isn't complete", entry.Type->GetName());
							_entries[i].Flags |= ObjectIncomplete;
							ResetPayload();
						}
						WritePayload();
						break;
					}
				}
			}
			_writtenEntry = SIZE_MAX;
			_out.WriteValue<std::uint8_t>(ContentsEnd);
		}

		void Saver::WriteTables()
		{
			_out.WriteVariableUint32(std::uint32_t(_entries.size()));
			for (const Entry& entry : _entries) {
				_out.WriteValue<std::uint8_t>(entry.Flags);
			}
			_out.WriteVariableUint32(std::uint32_t(_strings.size()));
			for (const String& value : _strings) {
				WriteString(value);
			}
			_out.WriteVariableUint32(std::uint32_t(_schemas.size()));
			for (const auto& schema : _schemas) {
				_out.WriteVariableUint32(std::uint32_t(schema.size()));
				for (const auto& [name, declaration] : schema) {
					_out.WriteVariableUint32(name);
					_out.WriteVariableUint32(declaration);
				}
			}
		}
	}

	// ------------------------------------------------------------------ restoring

	class ScriptStateRestorer::Impl
	{
	public:
		Impl(asIScriptModule* module, IScriptStateMapper* mapper);

		asIScriptEngine* GetEngine() const;
		bool Read(ArrayView<const std::uint8_t> data);
		bool IsIncomplete() const;
		Summary Apply();

	private:
		// A value of the state, its strings and blocks of bytes stay in the data
		struct Value {
			ValueKind Kind;
			// Size of a primitive, flags of a function
			std::uint8_t Flags;
			// ID of an object, string of a declaration (one more for a reference), schema of parts, length of a string or a block
			std::uint32_t A;
			// First nested value, string of the declaration of a dictionary entry
			std::uint32_t B;
			// Number of nested values, length of a block, string of a namespace
			std::uint32_t C;
			// Bytes of a primitive as stored, offset of a string or a block in the data
			std::uint64_t Raw;
		};

		struct ParsedObject {
			ObjectKind Kind;
			std::uint8_t Flags;
			// Size of each number of an array stored as one block, 0 for an array of values
			std::uint8_t ElementSize;
			bool Created;
			bool ChildrenBound;
			bool Filled;
			std::uint32_t TypeDecl;
			std::uint32_t Schema;
			// First value and the number of them, or offset and length of the block in the data
			std::uint32_t First;
			std::uint32_t Count;
			asITypeInfo* Type;
			void* Address;
		};

		// An object of the application stored along with the script
		struct Root {
			// String of the declaration plus one, 0 for one the mapper left out
			std::uint32_t Decl;
			std::uint32_t Offset;
			std::uint32_t Length;
			std::uint32_t Parts;
			void* Address;
		};

		struct Global {
			std::uint32_t NameOffset;
			std::uint32_t NameLength;
			std::uint32_t Decl;
			std::uint32_t Value;
		};

		struct SchemaMember {
			std::uint32_t Name;
			std::uint32_t Decl;
		};

		struct Schema {
			std::uint32_t First;
			std::uint32_t Count;
		};

		// The property or the part each member of a schema goes to, -1 for none
		struct MemberMap {
			std::uint32_t Schema;
			asITypeInfo* Type;
			const char* FirstPartName;
			std::size_t PartCount;
			SmallVector<std::int32_t, 0> Indices;
		};

		asIScriptModule* _module;
		asIScriptEngine* _engine;
		IScriptStateMapper* _mapper;
		ArrayView<const std::uint8_t> _data;
		std::vector<Value> _values;
		std::vector<ParsedObject> _objects;
		std::vector<Root> _roots;
		std::vector<Global> _globals;
		// Offset and length of each string in the data
		std::vector<std::pair<std::uint32_t, std::uint32_t>> _strings;
		std::vector<SchemaMember> _members;
		std::vector<Schema> _schemas;
		// Type ID of each string taken as a declaration, looked up on first use
		std::vector<std::int32_t> _typeIds;
		// The maps are referred to while more are added
		std::deque<MemberMap> _memberMaps;
		HashMap<asITypeInfo*, TypeClass> _typeClasses;
		// Objects of the script that a stored object was bound to, each one only to one of them
		HashMap<void*, bool> _boundObjects;
		// Objects stored right in variables are bound first, so a handle doesn't take them
		bool _reuseHandles;

		void ReadSpan(StateArchive& ar, std::uint32_t& offset, std::uint32_t& length);
		std::uint32_t ReadValue(StateArchive& ar, std::uint32_t depth);
		std::uint32_t ReadValues(StateArchive& ar, std::uint32_t count, std::uint32_t depth);
		void ReadValueAt(StateArchive& ar, std::uint32_t index, std::uint32_t depth);
		void ReadObject(StateArchive& ar, ObjectKind kind);
		bool Validate() const;
		StringView StringAt(std::uint64_t offset, std::uint32_t length) const;
		StringView StringOf(std::uint32_t index) const;
		std::int32_t TypeIdOf(std::uint32_t index);
		asITypeInfo* TypeOf(std::uint32_t index);
		TypeClass ClassOf(asITypeInfo* type);
		const SmallVector<std::int32_t, 0>& PropertyMapOf(std::uint32_t schema, asITypeInfo* type);
		const SmallVector<std::int32_t, 0>& PartsMapOf(std::uint32_t schema, ArrayView<const IScriptStateMapper::AppPart> parts);
		ParsedObject* ObjectOf(const Value& value);
		void ReadPrimitive(const Value& value, void* dest) const;
		void Bind(const Value& value, void* address, std::int32_t typeId);
		void BindChildren(ParsedObject& object);
		void Create(ParsedObject& object);
		bool Fill(const Value& value, void* address, std::int32_t typeId);
		bool FillParts(const Value& value, void* object, asITypeInfo* type);
		void FillChildren(ParsedObject& object);
		void FillDictionary(ParsedObject& object);
		void SetHandle(void* address, std::int32_t typeId, void* object, asITypeInfo* objectType);
		void* ResolveHandle(const Value& value, asITypeInfo* type, bool& owned, asITypeInfo*& objectType);
		asIScriptFunction* ResolveFunction(const Value& value, bool& owned);
	};

	ScriptStateRestorer::Impl::Impl(asIScriptModule* module, IScriptStateMapper* mapper)
		: _module(module), _engine(module->GetEngine()), _mapper(mapper), _reuseHandles(false)
	{
	}

	asIScriptEngine* ScriptStateRestorer::Impl::GetEngine() const
	{
		return _engine;
	}

	bool ScriptStateRestorer::Impl::Read(ArrayView<const std::uint8_t> data)
	{
		if (data.size() >= UINT32_MAX) {
			return false;
		}
		_data = data;
		MemoryStream stream(data.data(), std::int64_t(data.size()));
		StateArchive ar(stream, true);

		std::uint32_t rootCount = 0;
		ar.Count(rootCount);
		_roots.reserve(rootCount);
		for (std::uint32_t i = 0; i < rootCount && !ar.HasError(); i++) {
			Root root = {};
			root.Parts = UINT32_MAX;
			ar.VariableUint32(root.Decl);
			if (root.Decl != 0) {
				ReadSpan(ar, root.Offset, root.Length);
				root.Parts = ReadValue(ar, 0);
			}
			_roots.push_back(root);
		}

		std::uint32_t globalCount = 0;
		ar.Count(globalCount, 3);
		_globals.reserve(globalCount);
		for (std::uint32_t i = 0; i < globalCount && !ar.HasError(); i++) {
			Global global = {};
			ReadSpan(ar, global.NameOffset, global.NameLength);
			ar.VariableUint32(global.Decl);
			global.Value = ReadValue(ar, 0);
			_globals.push_back(global);
		}

		while (!ar.HasError()) {
			std::uint8_t kind = ContentsEnd;
			ar.Value(kind);
			if (ar.HasError() || kind == ContentsEnd) {
				break;
			}
			if (kind > std::uint8_t(ObjectKind::AppContent)) {
				ar.SetError();
				break;
			}
			ReadObject(ar, ObjectKind(kind));
		}

		std::uint32_t objectCount = 0;
		ar.Count(objectCount);
		if (objectCount != _objects.size()) {
			ar.SetError();
		}
		for (ParsedObject& object : _objects) {
			ar.Value(object.Flags);
		}

		std::uint32_t stringCount = 0;
		ar.Count(stringCount);
		_strings.resize(stringCount);
		for (auto& [offset, length] : _strings) {
			ReadSpan(ar, offset, length);
		}
		_typeIds.assign(stringCount, UnresolvedTypeId);

		std::uint32_t schemaCount = 0;
		ar.Count(schemaCount);
		_schemas.resize(schemaCount);
		for (Schema& schema : _schemas) {
			ar.Count(schema.Count, 2);
			schema.First = std::uint32_t(_members.size());
			for (std::uint32_t i = 0; i < schema.Count && !ar.HasError(); i++) {
				SchemaMember member = {};
				ar.VariableUint32(member.Name);
				ar.VariableUint32(member.Decl);
				_members.push_back(member);
			}
		}

		return (!ar.HasError() && stream.GetPosition() == stream.GetSize() && Validate());
	}

	bool ScriptStateRestorer::Impl::IsIncomplete() const
	{
		return std::any_of(_objects.begin(), _objects.end(), [](const ParsedObject& object) {
			return ((object.Flags & (ObjectIncomplete | ObjectInline)) == ObjectIncomplete);
		});
	}

	void ScriptStateRestorer::Impl::ReadSpan(StateArchive& ar, std::uint32_t& offset, std::uint32_t& length)
	{
		ar.Count(length);
		Stream& stream = ar.GetStream();
		offset = std::uint32_t(stream.GetPosition());
		if (length > 0) {
			stream.Seek(length, SeekOrigin::Current);
		}
	}

	std::uint32_t ScriptStateRestorer::Impl::ReadValue(StateArchive& ar, std::uint32_t depth)
	{
		std::uint32_t index = std::uint32_t(_values.size());
		_values.emplace_back();
		ReadValueAt(ar, index, depth);
		return index;
	}

	std::uint32_t ScriptStateRestorer::Impl::ReadValues(StateArchive& ar, std::uint32_t count, std::uint32_t depth)
	{
		// Contiguous, the values nested in them are appended after them
		std::uint32_t first = std::uint32_t(_values.size());
		_values.resize(_values.size() + count);
		for (std::uint32_t i = 0; i < count && !ar.HasError(); i++) {
			ReadValueAt(ar, first + i, depth);
		}
		return first;
	}

	void ScriptStateRestorer::Impl::ReadValueAt(StateArchive& ar, std::uint32_t index, std::uint32_t depth)
	{
		if (depth > MaxValueDepth) {
			ar.SetError();
			return;
		}
		Value value = {};
		std::uint8_t kind = 0;
		ar.Value(kind);
		value.Kind = ValueKind(kind);
		switch (value.Kind) {
			case ValueKind::Skip:
			case ValueKind::Null:
				break;
			case ValueKind::Primitive:
				ar.Value(value.Flags);
				if (value.Flags == 0 || value.Flags > sizeof(value.Raw)) {
					ar.SetError();
				} else {
					ar.Bytes(&value.Raw, value.Flags);
				}
				break;
			case ValueKind::String:
			case ValueKind::Pod: {
				std::uint32_t offset = 0;
				ReadSpan(ar, offset, value.A);
				value.Raw = offset;
				break;
			}
			case ValueKind::Object:
				ar.VariableUint32(value.A);
				break;
			case ValueKind::AppHandle: {
				std::uint32_t offset = 0;
				ar.VariableUint32(value.A);
				ReadSpan(ar, offset, value.C);
				value.Raw = offset;
				value.B = ReadValue(ar, depth + 1);
				break;
			}
			case ValueKind::Function:
				ar.Value(value.Flags);
				ar.VariableUint32(value.A);
				ar.VariableUint32(value.C);
				value.B = ((value.Flags & FunctionDelegate) != 0 ? ReadValue(ar, depth + 1) : UINT32_MAX);
				break;
			case ValueKind::Ref:
				ar.VariableUint32(value.A);
				value.B = ReadValue(ar, depth + 1);
				break;
			case ValueKind::Parts:
				ar.VariableUint32(value.A);
				ar.Count(value.C);
				value.B = ReadValues(ar, value.C, depth + 1);
				break;
			default:
				ar.SetError();
				break;
		}
		_values[index] = value;
	}

	void ScriptStateRestorer::Impl::ReadObject(StateArchive& ar, ObjectKind kind)
	{
		ParsedObject object = {};
		object.Kind = kind;
		ar.VariableUint32(object.TypeDecl);
		switch (kind) {
			case ObjectKind::ScriptObject:
				ar.VariableUint32(object.Schema);
				ar.Count(object.Count);
				object.First = ReadValues(ar, object.Count, 0);
				break;
			case ObjectKind::Array:
				ar.Count(object.Count);
				ar.Value(object.ElementSize);
				if (object.ElementSize == 0) {
					object.First = ReadValues(ar, object.Count, 0);
				} else if ((object.ElementSize == 1 || object.ElementSize == 2 || object.ElementSize == 4 || object.ElementSize == 8) &&
					std::uint64_t(object.Count) * object.ElementSize <= std::uint64_t(ar.GetRemainingBytes())) {
					object.First = std::uint32_t(ar.GetStream().GetPosition());
					ar.GetStream().Seek(std::int64_t(object.Count) * object.ElementSize, SeekOrigin::Current);
				} else {
					ar.SetError();
				}
				break;
			case ObjectKind::Dictionary:
				// Each entry is its key, with the declaration of its value, and the value
				ar.Count(object.Count, 3);
				object.First = std::uint32_t(_values.size());
				_values.resize(_values.size() + std::size_t(object.Count) * 2);
				for (std::uint32_t i = 0; i < object.Count && !ar.HasError(); i++) {
					Value key = {};
					key.Kind = ValueKind::String;
					std::uint32_t offset = 0;
					ReadSpan(ar, offset, key.A);
					key.Raw = offset;
					ar.VariableUint32(key.B);
					_values[object.First + i * 2] = key;
					ReadValueAt(ar, object.First + i * 2 + 1, 0);
				}
				break;
			case ObjectKind::AppContent:
				ReadSpan(ar, object.First, object.Count);
				break;
		}
		_objects.push_back(object);
	}

	bool ScriptStateRestorer::Impl::Validate() const
	{
		const std::size_t stringCount = _strings.size();
		for (const Value& value : _values) {
			bool valid;
			switch (value.Kind) {
				case ValueKind::Object: valid = (value.A > 0 && value.A <= _objects.size()); break;
				case ValueKind::AppHandle: valid = (value.A < stringCount); break;
				case ValueKind::Function: valid = (value.A < stringCount && value.C < stringCount); break;
				case ValueKind::Ref: valid = (value.A <= stringCount); break;
				case ValueKind::Parts: valid = (value.A < _schemas.size() && value.C == _schemas[value.A].Count); break;
				default: valid = true; break;
			}
			if (!valid) {
				return false;
			}
		}
		for (const ParsedObject& object : _objects) {
			if (object.TypeDecl >= stringCount ||
				(object.Kind == ObjectKind::ScriptObject && (object.Schema >= _schemas.size() || object.Count != _schemas[object.Schema].Count))) {
				return false;
			}
			for (std::uint32_t i = 0; object.Kind == ObjectKind::Dictionary && i < object.Count; i++) {
				if (_values[object.First + i * 2].B >= stringCount) {
					return false;
				}
			}
		}
		for (const Global& global : _globals) {
			if (global.Decl >= stringCount) {
				return false;
			}
		}
		for (const Root& root : _roots) {
			if (root.Decl > stringCount) {
				return false;
			}
		}
		for (const SchemaMember& member : _members) {
			if (member.Name >= stringCount || member.Decl >= stringCount) {
				return false;
			}
		}
		return true;
	}

	StringView ScriptStateRestorer::Impl::StringAt(std::uint64_t offset, std::uint32_t length) const
	{
		return StringView(reinterpret_cast<const char*>(_data.data()) + offset, length);
	}

	StringView ScriptStateRestorer::Impl::StringOf(std::uint32_t index) const
	{
		return (index < _strings.size() ? StringAt(_strings[index].first, _strings[index].second) : StringView());
	}

	std::int32_t ScriptStateRestorer::Impl::TypeIdOf(std::uint32_t index)
	{
		if (index >= _typeIds.size()) {
			return -1;
		}
		std::int32_t& typeId = _typeIds[index];
		if (typeId == UnresolvedTypeId) {
			String declaration = StringOf(index);
			if (declaration.empty()) {
				typeId = -1;
			} else {
				typeId = _module->GetTypeIdByDecl(declaration.data());
				if (typeId < 0) {
					typeId = _engine->GetTypeIdByDecl(declaration.data());
				}
			}
		}
		return typeId;
	}

	asITypeInfo* ScriptStateRestorer::Impl::TypeOf(std::uint32_t index)
	{
		std::int32_t typeId = TypeIdOf(index);
		return (typeId >= 0 ? _engine->GetTypeInfoById(typeId) : nullptr);
	}

	TypeClass ScriptStateRestorer::Impl::ClassOf(asITypeInfo* type)
	{
		auto it = _typeClasses.find(type);
		if (it != _typeClasses.end()) {
			return it->second;
		}
		TypeClass typeClass = ClassifyType(type, _mapper);
		_typeClasses.emplace(type, typeClass);
		return typeClass;
	}

	const SmallVector<std::int32_t, 0>& ScriptStateRestorer::Impl::PropertyMapOf(std::uint32_t schema, asITypeInfo* type)
	{
		for (const MemberMap& map : _memberMaps) {
			if (map.Schema == schema && map.Type == type) {
				return map.Indices;
			}
		}
		MemberMap& map = _memberMaps.emplace_back();
		map.Schema = schema;
		map.Type = type;
		map.FirstPartName = nullptr;
		map.PartCount = 0;
		const Schema& members = _schemas[schema];
		map.Indices.resize(members.Count);
		const asUINT propertyCount = type->GetPropertyCount();
		for (std::uint32_t i = 0; i < members.Count; i++) {
			const SchemaMember& member = _members[members.First + i];
			StringView name = StringOf(member.Name);
			std::int32_t found = -1;
			// Usually in the same order, the search starts where the member was
			for (asUINT j = 0; j < propertyCount; j++) {
				asUINT property = (i + j) % propertyCount;
				const char* propertyName = nullptr;
				int propertyTypeId = 0;
				type->GetProperty(property, &propertyName, &propertyTypeId);
				if (propertyName != nullptr && name == propertyName) {
					// The member is restored only if it's still of the same type
					found = (propertyTypeId == TypeIdOf(member.Decl) ? std::int32_t(property) : -1);
					break;
				}
			}
			map.Indices[i] = found;
		}
		return map.Indices;
	}

	const SmallVector<std::int32_t, 0>& ScriptStateRestorer::Impl::PartsMapOf(std::uint32_t schema, ArrayView<const IScriptStateMapper::AppPart> parts)
	{
		// The mapper names the parts by the same strings each time, the same list gets the same map
		for (const MemberMap& map : _memberMaps) {
			if (map.Schema == schema && map.Type == nullptr && map.PartCount == parts.size() && map.FirstPartName == parts[0].Name) {
				return map.Indices;
			}
		}
		MemberMap& map = _memberMaps.emplace_back();
		map.Schema = schema;
		map.Type = nullptr;
		map.FirstPartName = parts[0].Name;
		map.PartCount = parts.size();
		const Schema& members = _schemas[schema];
		map.Indices.resize(members.Count);
		for (std::uint32_t i = 0; i < members.Count; i++) {
			const SchemaMember& member = _members[members.First + i];
			StringView name = StringOf(member.Name);
			std::int32_t found = -1;
			for (std::size_t j = 0; j < parts.size(); j++) {
				std::size_t part = (i + j) % parts.size();
				if (name == parts[part].Name) {
					found = (parts[part].TypeId == TypeIdOf(member.Decl) ? std::int32_t(part) : -1);
					break;
				}
			}
			map.Indices[i] = found;
		}
		return map.Indices;
	}

	ScriptStateRestorer::Impl::ParsedObject* ScriptStateRestorer::Impl::ObjectOf(const Value& value)
	{
		return (value.Kind == ValueKind::Object && value.A > 0 && value.A <= _objects.size() ? &_objects[value.A - 1] : nullptr);
	}

	void ScriptStateRestorer::Impl::ReadPrimitive(const Value& value, void* dest) const
	{
		std::uint8_t bytes[8];
		std::memcpy(bytes, &value.Raw, value.Flags);
		SwapLittleEndian(bytes, value.Flags, 1);
		std::memcpy(dest, bytes, value.Flags);
	}

	void ScriptStateRestorer::Impl::Bind(const Value& value, void* address, std::int32_t typeId)
	{
		ParsedObject* object = ObjectOf(value);
		// An object stored by its content is always created again, an existing one would keep its own content
		if (object == nullptr || object->Kind == ObjectKind::AppContent || object->Type == nullptr || object->Address != nullptr ||
			address == nullptr || (typeId & asTYPEID_MASK_OBJECT) == 0) {
			return;
		}
		void* existing;
		asITypeInfo* existingType;
		if ((typeId & asTYPEID_OBJHANDLE) != 0) {
			// An object that held what couldn't be stored would be paired with something else of the game
			if (!_reuseHandles || (object->Flags & ObjectIncomplete) != 0) {
				return;
			}
			// A handle that leads to an object of the same class already, the object is reused
			existing = *static_cast<void**>(address);
			if (existing == nullptr) {
				return;
			}
			existingType = _engine->GetTypeInfoById(typeId);
			if (existingType != nullptr && (existingType->GetFlags() & asOBJ_SCRIPT_OBJECT) != 0) {
				existingType = static_cast<asIScriptObject*>(existing)->GetObjectType();
			}
		} else {
			// An object stored right in a variable, a member or an array keeps its place
			existing = address;
			existingType = _engine->GetTypeInfoById(typeId);
		}
		if (existingType != object->Type || _boundObjects.find(existing) != _boundObjects.end()) {
			return;
		}
		_boundObjects.emplace(existing, true);
		object->Address = existing;
		BindChildren(*object);
	}

	void ScriptStateRestorer::Impl::BindChildren(ParsedObject& object)
	{
		if (object.ChildrenBound || object.Address == nullptr) {
			return;
		}
		object.ChildrenBound = true;
		switch (object.Kind) {
			case ObjectKind::ScriptObject: {
				auto* scriptObject = static_cast<asIScriptObject*>(object.Address);
				const auto& properties = PropertyMapOf(object.Schema, object.Type);
				for (std::uint32_t i = 0; i < object.Count; i++) {
					if (properties[i] >= 0) {
						asUINT property = asUINT(properties[i]);
						Bind(_values[object.First + i], scriptObject->GetAddressOfProperty(property), scriptObject->GetPropertyTypeId(property));
					}
				}
				break;
			}
			case ObjectKind::Array: {
				// Elements an array of objects of a script class gains are made by their constructors, it can't take them otherwise
				auto* array = static_cast<CScriptArray*>(object.Address);
				if (array->GetSize() != object.Count) {
					array->Resize(object.Count);
				}
				for (std::uint32_t i = 0; object.ElementSize == 0 && i < array->GetSize() && i < object.Count; i++) {
					Bind(_values[object.First + i], array->At(i), array->GetElementTypeId());
				}
				break;
			}
			default:
				break;
		}
	}

	void ScriptStateRestorer::Impl::Create(ParsedObject& object)
	{
		switch (object.Kind) {
			case ObjectKind::ScriptObject:
				object.Address = _engine->CreateUninitializedScriptObject(object.Type);
				break;
			case ObjectKind::Array: {
				asITypeInfo* elementType = object.Type->GetSubType();
				if (elementType != nullptr && (object.Type->GetSubTypeId() & asTYPEID_OBJHANDLE) == 0 && (elementType->GetFlags() & asOBJ_SCRIPT_OBJECT) != 0) {
					// Objects of a script class without their constructors, handed over as an initialization list hands them
					SmallVector<std::uint8_t, 0> list;
					list.resize_for_overwrite(sizeof(std::uint32_t) + std::size_t(object.Count) * sizeof(void*));
					std::memcpy(list.data(), &object.Count, sizeof(std::uint32_t));
					for (std::uint32_t i = 0; i < object.Count; i++) {
						void* element = _engine->CreateUninitializedScriptObject(elementType);
						std::memcpy(list.data() + sizeof(std::uint32_t) + i * sizeof(void*), &element, sizeof(void*));
					}
					object.Address = CScriptArray::Create(object.Type, list.data());
				} else {
					object.Address = CScriptArray::Create(object.Type, object.Count);
				}
				break;
			}
			case ObjectKind::Dictionary:
				object.Address = CScriptDictionary::Create(_engine);
				break;
			case ObjectKind::AppContent: {
				bool owned = false;
				MemoryStream payload(_data.data() + object.First, std::int64_t(object.Count));
				object.Address = (_mapper != nullptr ? _mapper->RestoreAppHandle(object.Type, payload, owned) : nullptr);
				object.Created = (object.Address != nullptr && owned);
				return;
			}
		}
		object.Created = (object.Address != nullptr);
	}

	void ScriptStateRestorer::Impl::SetHandle(void* address, std::int32_t typeId, void* object, asITypeInfo* objectType)
	{
		void** slot = static_cast<void**>(address);
		void* previous = *slot;
		if (previous == object) {
			return;
		}
		if (object != nullptr) {
			_engine->AddRefScriptObject(object, objectType);
		}
		*slot = object;
		if (previous != nullptr) {
			_engine->ReleaseScriptObject(previous, _engine->GetTypeInfoById(typeId));
		}
	}

	void* ScriptStateRestorer::Impl::ResolveHandle(const Value& value, asITypeInfo* type, bool& owned, asITypeInfo*& objectType)
	{
		owned = false;
		objectType = type;
		if (ParsedObject* object = ObjectOf(value)) {
			objectType = object->Type;
			return object->Address;
		}
		if (value.Kind != ValueKind::AppHandle || _mapper == nullptr) {
			return nullptr;
		}
		asITypeInfo* savedType = TypeOf(value.A);
		if (savedType == nullptr || (type != nullptr && savedType != type)) {
			return nullptr;
		}
		objectType = savedType;
		MemoryStream payload(_data.data() + value.Raw, std::int64_t(value.C));
		void* object = _mapper->RestoreAppHandle(savedType, payload, owned);
		// What the handle kept of the object
		const Value& parts = _values[value.B];
		if (object != nullptr && parts.Kind == ValueKind::Parts) {
			FillParts(parts, object, savedType);
		}
		return object;
	}

	asIScriptFunction* ScriptStateRestorer::Impl::ResolveFunction(const Value& value, bool& owned)
	{
		owned = false;
		String declaration = StringOf(value.A);
		if ((value.Flags & FunctionDelegate) != 0) {
			// A delegate, the method of an object
			ParsedObject* object = (value.B < _values.size() ? ObjectOf(_values[value.B]) : nullptr);
			if (object == nullptr || object->Address == nullptr || object->Type == nullptr) {
				return nullptr;
			}
			asIScriptFunction* method = object->Type->GetMethodByDecl(declaration.data());
			if (method == nullptr) {
				LOGW("Method \"{}\" of {} wasn't found, its delegate is restored as null", declaration, object->Type->GetName());
				return nullptr;
			}
			owned = true;
			return _engine->CreateDelegate(method, object->Address);
		}
		String nameSpace = StringOf(value.C);
		asIScriptFunction* func;
		if ((value.Flags & FunctionOfApp) != 0) {
			String previous = _engine->GetDefaultNamespace();
			_engine->SetDefaultNamespace(nameSpace.data());
			func = _engine->GetGlobalFunctionByDecl(declaration.data());
			_engine->SetDefaultNamespace(previous.data());
		} else if (declaration.contains('$')) {
			// An anonymous function is named after the function that declares it ("$Outer()$0"), which no
			// declaration parses, so it's found by comparing the whole declaration instead
			func = nullptr;
			for (asUINT i = 0, count = _module->GetFunctionCount(); i < count; i++) {
				asIScriptFunction* candidate = _module->GetFunctionByIndex(i);
				const char* candidateNamespace = candidate->GetNamespace();
				if (StringView(candidateNamespace != nullptr ? candidateNamespace : "") == nameSpace &&
					StringView(candidate->GetDeclaration(false, false, false)) == declaration) {
					func = candidate;
					break;
				}
			}
		} else {
			String previous = _module->GetDefaultNamespace();
			_module->SetDefaultNamespace(nameSpace.data());
			func = _module->GetFunctionByDecl(declaration.data());
			_module->SetDefaultNamespace(previous.data());
		}
		if (func == nullptr) {
			LOGW("Function \"{}\" wasn't found, its handle is restored as null", declaration);
		}
		return func;
	}

	bool ScriptStateRestorer::Impl::Fill(const Value& value, void* address, std::int32_t typeId)
	{
		if (address == nullptr) {
			return false;
		}
		asITypeInfo* type = ((typeId & asTYPEID_MASK_OBJECT) != 0 ? _engine->GetTypeInfoById(typeId) : nullptr);
		bool isHandle = ((typeId & asTYPEID_OBJHANDLE) != 0 || (type != nullptr && type->GetFuncdefSignature() != nullptr));

		switch (value.Kind) {
			case ValueKind::Primitive:
				if ((typeId & asTYPEID_MASK_OBJECT) != 0 || std::int32_t(value.Flags) != _engine->GetSizeOfPrimitiveType(typeId)) {
					return false;
				}
				ReadPrimitive(value, address);
				return true;

			case ValueKind::String:
				if (isHandle || type == nullptr || ClassOf(type) != TypeClass::String) {
					return false;
				}
				*static_cast<String*>(address) = StringAt(value.Raw, value.A);
				return true;

			case ValueKind::Null:
				if (!isHandle) {
					return false;
				}
				if (type->GetFuncdefSignature() != nullptr) {
					auto** slot = static_cast<asIScriptFunction**>(address);
					if (*slot != nullptr) {
						(*slot)->Release();
						*slot = nullptr;
					}
				} else {
					SetHandle(address, typeId, nullptr, nullptr);
				}
				return true;

			case ValueKind::Object: {
				ParsedObject* object = ObjectOf(value);
				if (object == nullptr) {
					return false;
				}
				if (!isHandle) {
					// Filled where it is, see Bind()
					return (object->Address == address);
				}
				if (object->Address == nullptr) {
					// Not created again, the handle keeps what the script gave it
					return false;
				}
				SetHandle(address, typeId, object->Address, object->Type);
				return true;
			}

			case ValueKind::AppHandle: {
				if (!isHandle) {
					return false;
				}
				bool owned;
				asITypeInfo* objectType;
				void* object = ResolveHandle(value, type, owned, objectType);
				SetHandle(address, typeId, object, objectType);
				if (owned && object != nullptr) {
					_engine->ReleaseScriptObject(object, objectType);
				}
				return (object != nullptr);
			}

			case ValueKind::Function: {
				if (type == nullptr || type->GetFuncdefSignature() == nullptr) {
					return false;
				}
				bool owned;
				asIScriptFunction* func = ResolveFunction(value, owned);
				auto** slot = static_cast<asIScriptFunction**>(address);
				if (func != nullptr && !owned) {
					func->AddRef();
				}
				if (*slot != nullptr) {
					(*slot)->Release();
				}
				*slot = func;
				return (func != nullptr);
			}

			case ValueKind::Pod:
				if (isHandle || type == nullptr || (type->GetFlags() & asOBJ_POD) == 0 || type->GetSize() != value.A) {
					return false;
				}
				std::memcpy(address, _data.data() + value.Raw, value.A);
				SwapPodLittleEndian(type, address);
				return true;

			case ValueKind::Ref: {
				if (isHandle || type == nullptr || ClassOf(type) != TypeClass::Ref) {
					return false;
				}
				auto* handle = static_cast<CScriptHandle*>(address);
				asITypeInfo* refType = (value.A != 0 ? TypeOf(value.A - 1) : nullptr);
				bool owned = false;
				asITypeInfo* objectType = refType;
				void* object = (refType != nullptr ? ResolveHandle(_values[value.B], refType, owned, objectType) : nullptr);
				handle->Set(object, object != nullptr ? objectType : nullptr);
				if (owned && object != nullptr) {
					_engine->ReleaseScriptObject(object, objectType);
				}
				return true;
			}

			case ValueKind::Parts:
				return (!isHandle && FillParts(value, address, type));

			default:
				return false;
		}
	}

	bool ScriptStateRestorer::Impl::FillParts(const Value& value, void* object, asITypeInfo* type)
	{
		SmallVector<IScriptStateMapper::AppPart, 64> parts;
		if (_mapper == nullptr || type == nullptr || !_mapper->GetAppParts(object, type, parts)) {
			return false;
		}
		if (parts.empty()) {
			return true;
		}
		const auto& indices = PartsMapOf(value.A, parts);
		for (std::uint32_t i = 0; i < value.C; i++) {
			if (indices[i] >= 0) {
				const IScriptStateMapper::AppPart& part = parts[indices[i]];
				Fill(_values[value.B + i], part.Address, part.TypeId);
			}
		}
		return true;
	}

	void ScriptStateRestorer::Impl::FillChildren(ParsedObject& object)
	{
		if (object.Filled || object.Address == nullptr) {
			return;
		}
		object.Filled = true;
		switch (object.Kind) {
			case ObjectKind::ScriptObject: {
				auto* scriptObject = static_cast<asIScriptObject*>(object.Address);
				const auto& properties = PropertyMapOf(object.Schema, object.Type);
				for (std::uint32_t i = 0; i < object.Count; i++) {
					if (properties[i] >= 0) {
						asUINT property = asUINT(properties[i]);
						Fill(_values[object.First + i], scriptObject->GetAddressOfProperty(property), scriptObject->GetPropertyTypeId(property));
					}
				}
				break;
			}
			case ObjectKind::Array: {
				auto* array = static_cast<CScriptArray*>(object.Address);
				std::int32_t typeId = array->GetElementTypeId();
				if (object.ElementSize == 0) {
					for (std::uint32_t i = 0; i < array->GetSize() && i < object.Count; i++) {
						Fill(_values[object.First + i], array->At(i), typeId);
					}
				} else if ((typeId & asTYPEID_MASK_OBJECT) == 0 && _engine->GetSizeOfPrimitiveType(typeId) == object.ElementSize &&
					array->GetSize() == object.Count && object.Count > 0) {
					std::memcpy(array->GetBuffer(), _data.data() + object.First, std::size_t(object.Count) * object.ElementSize);
					SwapLittleEndian(array->GetBuffer(), object.ElementSize, object.Count);
				}
				break;
			}
			case ObjectKind::Dictionary:
				FillDictionary(object);
				break;
			case ObjectKind::AppContent:
				break;
		}
	}

	void ScriptStateRestorer::Impl::FillDictionary(ParsedObject& object)
	{
		auto* dictionary = static_cast<CScriptDictionary*>(object.Address);
		dictionary->DeleteAll();
		for (std::uint32_t i = 0; i < object.Count; i++) {
			const Value& key = _values[object.First + i * 2];
			const Value& value = _values[object.First + i * 2 + 1];
			std::int32_t typeId = TypeIdOf(key.B);
			if (typeId < 0) {
				continue;
			}
			String name = StringAt(key.Raw, key.A);
			switch (value.Kind) {
				case ValueKind::Primitive: {
					if ((typeId & asTYPEID_MASK_OBJECT) == 0 && _engine->GetSizeOfPrimitiveType(typeId) == value.Flags) {
						std::uint8_t buffer[8] = {};
						ReadPrimitive(value, buffer);
						dictionary->Set(name, buffer, typeId);
					}
					break;
				}
				case ValueKind::String: {
					String text = StringAt(value.Raw, value.A);
					dictionary->Set(name, &text, typeId);
					break;
				}
				case ValueKind::Object: {
					ParsedObject* target = ObjectOf(value);
					if (target != nullptr && target->Address != nullptr) {
						if ((typeId & asTYPEID_OBJHANDLE) != 0) {
							void* handle = target->Address;
							dictionary->Set(name, &handle, typeId);
						} else {
							dictionary->Set(name, target->Address, typeId);
						}
					}
					break;
				}
				case ValueKind::AppHandle: {
					bool owned;
					asITypeInfo* objectType;
					void* handle = ResolveHandle(value, _engine->GetTypeInfoById(typeId), owned, objectType);
					if (handle != nullptr) {
						dictionary->Set(name, &handle, typeId);
						if (owned) {
							_engine->ReleaseScriptObject(handle, objectType);
						}
					}
					break;
				}
				case ValueKind::Function: {
					bool owned;
					asIScriptFunction* func = ResolveFunction(value, owned);
					if (func != nullptr) {
						dictionary->Set(name, &func, typeId);
						if (owned) {
							func->Release();
						}
					}
					break;
				}
				default:
					break;
			}
		}
	}

	ScriptStateRestorer::Summary ScriptStateRestorer::Impl::Apply()
	{
		Summary summary = {};
		summary.Objects = std::uint32_t(_objects.size());
		for (ParsedObject& object : _objects) {
			object.Type = TypeOf(object.TypeDecl);
		}

		// The objects of the application first, handles to them are restored with the variables
		if (_mapper != nullptr) {
			for (Root& root : _roots) {
				asITypeInfo* type = (root.Decl != 0 ? TypeOf(root.Decl - 1) : nullptr);
				if (type != nullptr) {
					MemoryStream payload(_data.data() + root.Offset, std::int64_t(root.Length));
					root.Address = _mapper->RestoreAppRoot(type, payload);
					summary.Roots++;
				}
			}
			_mapper->OnAppRootsRestored();
		}

		struct Target {
			const Value* Data;
			void* Address;
			std::int32_t TypeId;
			std::uint32_t Global;
		};
		HashMap<String, std::uint32_t> globalsByName;
		for (std::uint32_t i = 0; i < _globals.size(); i++) {
			globalsByName.emplace(StringAt(_globals[i].NameOffset, _globals[i].NameLength), i);
		}
		SmallVector<Target, 0> targets;
		for (asUINT i = 0; i < _module->GetGlobalVarCount(); i++) {
			const char* name = nullptr;
			const char* nameSpace = nullptr;
			int typeId = 0;
			bool isConst = false;
			_module->GetGlobalVar(i, &name, &nameSpace, &typeId, &isConst);
			if (isConst || name == nullptr) {
				continue;
			}
			String key = (nameSpace != nullptr && nameSpace[0] != '\0' ? String(nameSpace + "::"_s + name) : String(name));
			auto it = globalsByName.find(key);
			if (it == globalsByName.end() || TypeIdOf(_globals[it->second].Decl) != typeId) {
				continue;
			}
			targets.push_back({ &_values[_globals[it->second].Value], _module->GetAddressOfGlobalVar(i), typeId, it->second });
		}

		// The objects the script has already are filled where they are, what can't be stored keeps its value then
		for (const Target& target : targets) {
			Bind(*target.Data, target.Address, target.TypeId);
		}
		_reuseHandles = true;
		for (ParsedObject& object : _objects) {
			object.ChildrenBound = false;
		}
		for (const Target& target : targets) {
			Bind(*target.Data, target.Address, target.TypeId);
		}
		for (ParsedObject& object : _objects) {
			BindChildren(object);
		}

		// The others are created again, without running constructors of script classes
		for (ParsedObject& object : _objects) {
			if (object.Type != nullptr && object.Address == nullptr && (object.Flags & (ObjectInline | ObjectIncomplete)) == 0) {
				Create(object);
			}
		}
		for (ParsedObject& object : _objects) {
			BindChildren(object);
		}

		for (const Target& target : targets) {
			if (Fill(*target.Data, target.Address, target.TypeId)) {
				summary.RestoredGlobals++;
			} else {
				const Global& global = _globals[target.Global];
				LOGD("Global variable \"{}\" isn't restored", StringAt(global.NameOffset, global.NameLength));
			}
		}
		// Dictionaries copy the values they're given, so what they hold is filled before them (it has a higher index)
		for (ParsedObject& object : _objects) {
			if (object.Kind != ObjectKind::Dictionary) {
				FillChildren(object);
			}
		}
		for (std::size_t i = _objects.size(); i > 0; i--) {
			FillChildren(_objects[i - 1]);
		}
		for (const Root& root : _roots) {
			if (root.Address != nullptr && root.Parts < _values.size() && _values[root.Parts].Kind == ValueKind::Parts) {
				FillParts(_values[root.Parts], root.Address, TypeOf(root.Decl - 1));
			}
		}
		summary.SkippedGlobals = std::uint32_t(_globals.size()) - summary.RestoredGlobals;

		// The variables and members own the objects now
		for (ParsedObject& object : _objects) {
			if (object.Created) {
				_engine->ReleaseScriptObject(object.Address, object.Type);
			}
		}
		return summary;
	}

	ScriptStateRestorer::ScriptStateRestorer(asIScriptModule* module, IScriptStateMapper* mapper)
		: _impl(std::make_unique<Impl>(module, mapper))
	{
	}

	ScriptStateRestorer::~ScriptStateRestorer()
	{
	}

	bool ScriptStateRestorer::Read(ArrayView<const std::uint8_t> data)
	{
		return _impl->Read(data);
	}

	bool ScriptStateRestorer::IsIncomplete() const
	{
		return _impl->IsIncomplete();
	}

	ScriptStateRestorer::Summary ScriptStateRestorer::Apply()
	{
		// The collector mustn't look at the objects while their handles are being set, it would take them for garbage
		asIScriptEngine* engine = _impl->GetEngine();
		asPWORD autoCollect = engine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT);
		engine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, false);
		Summary summary = _impl->Apply();
		engine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, autoCollect);
		return summary;
	}

	void ScriptStateSerializer::Save(asIScriptModule* module, IScriptStateMapper* mapper, Stream& dest)
	{
		// The roots first, the objects they hold get their IDs before those of the variables
		Saver saver(module->GetEngine(), mapper, dest);
		saver.WriteRoots();
		saver.WriteGlobals(module);
		saver.WriteContents();
		saver.WriteTables();
	}

	IScriptStateMapper::~IScriptStateMapper()
	{
	}

	bool IScriptStateMapper::IsStoredByContent(asITypeInfo* type)
	{
		return false;
	}

	bool IScriptStateMapper::GetAppParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts)
	{
		return false;
	}

	bool IScriptStateMapper::GetHandleParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts)
	{
		return false;
	}

	void IScriptStateMapper::EnumerateAppRoots(SmallVectorImpl<AppRoot>& roots)
	{
	}

	bool IScriptStateMapper::SaveAppRoot(const AppRoot& root, Stream& dest)
	{
		return false;
	}

	void* IScriptStateMapper::RestoreAppRoot(asITypeInfo* type, Stream& src)
	{
		return nullptr;
	}

	void IScriptStateMapper::OnAppRootsRestored()
	{
	}
}

#endif
