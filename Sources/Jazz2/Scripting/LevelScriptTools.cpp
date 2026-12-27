#if defined(WITH_ANGELSCRIPT_TOOLS)

#include "LevelScriptLoader.h"
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
#	include "ScriptDebugger.h"
#endif
#include "../Utils/JsonFile.h"
#include "../../nCine/AppConfiguration.h"
#include "../../nCine/Base/Algorithms.h"

#include <Containers/StringConcatenable.h>
#include <Core/Json/JsonValue.h>

using namespace Death::Json;

namespace Jazz2::Scripting
{
	namespace
	{
		// The namespace of a declaration, only if it's in one
		void SetNamespace(JsonValue& entry, const char* nameSpace)
		{
			if (nameSpace != nullptr && nameSpace[0] != '\0') {
				entry.Set("namespace"_s, nameSpace);
			}
		}

		JsonValue DescribeFunction(asIScriptEngine* engine, asIScriptFunction* func)
		{
			JsonValue entry = JsonValue::MakeObject();
			entry.Set("name"_s, func->GetName());
			SetNamespace(entry, func->GetNamespace());
			entry.Set("declaration"_s, func->GetDeclaration(false, false, true));

			asDWORD returnFlags = 0;
			std::int32_t returnTypeId = func->GetReturnTypeId(&returnFlags);
			String returnType = engine->GetTypeDeclaration(returnTypeId, true);
			if ((returnFlags & asTM_CONST) != 0) {
				returnType = "const "_s + returnType;
			}
			if ((returnFlags & asTM_INOUTREF) != 0) {
				returnType += "&"_s;
			}
			entry.Set("returnType"_s, returnType);

			JsonValue& params = entry.Set("params"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < func->GetParamCount(); i++) {
				int typeId = 0;
				asDWORD flags = 0;
				const char* name = nullptr;
				const char* defaultArg = nullptr;
				func->GetParam(i, &typeId, &flags, &name, &defaultArg);
				// The type as it's declared, e.g. `const string &in`
				String type = engine->GetTypeDeclaration(typeId, true);
				if ((flags & asTM_CONST) != 0) {
					type = "const "_s + type;
				}
				switch (flags & asTM_INOUTREF) {
					case asTM_INREF: type += " &in"_s; break;
					case asTM_OUTREF: type += " &out"_s; break;
					case asTM_INOUTREF: type += " &"_s; break;
				}
				JsonValue param = JsonValue::MakeObject();
				param.Set("type"_s, type);
				if (name != nullptr && name[0] != '\0') {
					param.Set("name"_s, name);
				}
				if (defaultArg != nullptr && defaultArg[0] != '\0') {
					param.Set("default"_s, defaultArg);
				}
				params.Append(Death::move(param));
			}

			if (func->IsReadOnly()) {
				entry.Set("const"_s, true);
			}
			if (func->IsProperty()) {
				entry.Set("property"_s, true);
			}
			return entry;
		}

		JsonValue DescribeObjectType(asIScriptEngine* engine, asITypeInfo* type, bool fromScript)
		{
			asQWORD flags = type->GetFlags();
			JsonValue entry = JsonValue::MakeObject();
			entry.Set("name"_s, type->GetName());
			SetNamespace(entry, type->GetNamespace());
			const char* kind = ((flags & asOBJ_VALUE) != 0 ? "value" : "class");
			if (fromScript && (flags & asOBJ_SCRIPT_OBJECT) != 0 && type->GetSize() == 0) {
				kind = "interface";
			}
			entry.Set("kind"_s, kind);
			if (fromScript) {
				entry.Set("script"_s, true);
			}

			if ((flags & asOBJ_TEMPLATE) != 0 && type->GetSubTypeCount() > 0) {
				JsonValue& subTypes = entry.Set("subTypes"_s, JsonValue::MakeArray());
				for (asUINT i = 0; i < type->GetSubTypeCount(); i++) {
					asITypeInfo* subType = type->GetSubType(i);
					subTypes.Append(subType != nullptr ? subType->GetName() : "T");
				}
			}
			if (asITypeInfo* baseType = type->GetBaseType()) {
				entry.Set("base"_s, baseType->GetName());
			}
			if (type->GetInterfaceCount() > 0) {
				JsonValue& interfaces = entry.Set("interfaces"_s, JsonValue::MakeArray());
				for (asUINT i = 0; i < type->GetInterfaceCount(); i++) {
					interfaces.Append(type->GetInterface(i)->GetName());
				}
			}

			JsonValue& properties = entry.Set("properties"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < type->GetPropertyCount(); i++) {
				const char* name = nullptr;
				int typeId = 0;
				bool isPrivate = false, isProtected = false, isReference = false, isConst = false;
				type->GetProperty(i, &name, &typeId, &isPrivate, &isProtected, nullptr, &isReference, nullptr, nullptr, nullptr, &isConst);
				JsonValue property = JsonValue::MakeObject();
				property.Set("name"_s, name);
				String propertyType = engine->GetTypeDeclaration(typeId, true);
				if (isReference) {
					propertyType += "&"_s;
				}
				property.Set("type"_s, propertyType);
				if (isConst) {
					property.Set("readOnly"_s, true);
				}
				if (isPrivate || isProtected) {
					property.Set("access"_s, isPrivate ? "private"_s : "protected"_s);
				}
				properties.Append(Death::move(property));
			}

			JsonValue& methods = entry.Set("methods"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < type->GetMethodCount(); i++) {
				// Operators too, an editor tells by `opIndex` what indexing gives
				if (asIScriptFunction* method = type->GetMethodByIndex(i, false)) {
					methods.Append(DescribeFunction(engine, method));
				}
			}

			JsonValue& constructors = entry.Set("constructors"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < type->GetFactoryCount(); i++) {
				constructors.Append(DescribeFunction(engine, type->GetFactoryByIndex(i)));
			}
			for (asUINT i = 0; i < type->GetBehaviourCount(); i++) {
				asEBehaviours behaviour;
				asIScriptFunction* func = type->GetBehaviourByIndex(i, &behaviour);
				if (behaviour == asBEHAVE_CONSTRUCT || behaviour == asBEHAVE_LIST_CONSTRUCT || behaviour == asBEHAVE_LIST_FACTORY) {
					constructors.Append(DescribeFunction(engine, func));
				}
			}

			if (type->GetChildFuncdefCount() > 0) {
				JsonValue& funcdefs = entry.Set("funcdefs"_s, JsonValue::MakeArray());
				for (asUINT i = 0; i < type->GetChildFuncdefCount(); i++) {
					funcdefs.Append(DescribeFunction(engine, type->GetChildFuncdef(i)->GetFuncdefSignature()));
				}
			}
			return entry;
		}

		JsonValue DescribeEnum(asITypeInfo* type, bool fromScript)
		{
			JsonValue entry = JsonValue::MakeObject();
			entry.Set("name"_s, type->GetName());
			SetNamespace(entry, type->GetNamespace());
			entry.Set("kind"_s, "enum"_s);
			if (fromScript) {
				entry.Set("script"_s, true);
			}
			JsonValue& values = entry.Set("values"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < type->GetEnumValueCount(); i++) {
				asINT64 value = 0;
				const char* name = type->GetEnumValueByIndex(i, &value);
				JsonValue item = JsonValue::MakeObject();
				item.Set("name"_s, name);
				item.Set("value"_s, value);
				values.Append(Death::move(item));
			}
			return entry;
		}

		JsonValue DescribeVariable(asIScriptEngine* engine, const char* name, const char* nameSpace, std::int32_t typeId, bool isConst, bool fromScript)
		{
			JsonValue entry = JsonValue::MakeObject();
			entry.Set("name"_s, name);
			SetNamespace(entry, nameSpace);
			entry.Set("type"_s, engine->GetTypeDeclaration(typeId, true));
			if (isConst) {
				entry.Set("const"_s, true);
			}
			if (fromScript) {
				entry.Set("script"_s, true);
			}
			return entry;
		}

		// What the engine has registered and what the game declared in the module in script code
		JsonValue DescribeContext(asIScriptEngine* engine, asIScriptModule* module)
		{
			JsonValue context = JsonValue::MakeObject();

			JsonValue& types = context.Set("types"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < engine->GetObjectTypeCount(); i++) {
				types.Append(DescribeObjectType(engine, engine->GetObjectTypeByIndex(i), false));
			}
			for (asUINT i = 0; i < module->GetObjectTypeCount(); i++) {
				types.Append(DescribeObjectType(engine, module->GetObjectTypeByIndex(i), true));
			}
			for (asUINT i = 0; i < engine->GetEnumCount(); i++) {
				types.Append(DescribeEnum(engine->GetEnumByIndex(i), false));
			}
			for (asUINT i = 0; i < module->GetEnumCount(); i++) {
				types.Append(DescribeEnum(module->GetEnumByIndex(i), true));
			}
			for (asUINT i = 0; i < engine->GetFuncdefCount(); i++) {
				asITypeInfo* type = engine->GetFuncdefByIndex(i);
				// Funcdefs of classes are written with their classes
				if (type->GetParentType() != nullptr) {
					continue;
				}
				JsonValue entry = JsonValue::MakeObject();
				entry.Set("name"_s, type->GetName());
				SetNamespace(entry, type->GetNamespace());
				entry.Set("kind"_s, "funcdef"_s);
				entry.Set("signature"_s, DescribeFunction(engine, type->GetFuncdefSignature()));
				types.Append(Death::move(entry));
			}
			for (asUINT i = 0; i < engine->GetTypedefCount(); i++) {
				asITypeInfo* type = engine->GetTypedefByIndex(i);
				JsonValue entry = JsonValue::MakeObject();
				entry.Set("name"_s, type->GetName());
				entry.Set("kind"_s, "typedef"_s);
				entry.Set("aliasOf"_s, engine->GetTypeDeclaration(type->GetUnderlyingTypeId(), true));
				types.Append(Death::move(entry));
			}

			JsonValue& functions = context.Set("functions"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < engine->GetGlobalFunctionCount(); i++) {
				functions.Append(DescribeFunction(engine, engine->GetGlobalFunctionByIndex(i)));
			}
			for (asUINT i = 0; i < module->GetFunctionCount(); i++) {
				asIScriptFunction* func = module->GetFunctionByIndex(i);
				// Anonymous functions of the code of the game
				if (func->GetName()[0] != '$') {
					functions.Append(DescribeFunction(engine, func));
				}
			}

			JsonValue& variables = context.Set("variables"_s, JsonValue::MakeArray());
			for (asUINT i = 0; i < engine->GetGlobalPropertyCount(); i++) {
				const char* name = nullptr;
				const char* nameSpace = nullptr;
				int typeId = 0;
				bool isConst = false;
				engine->GetGlobalPropertyByIndex(i, &name, &nameSpace, &typeId, &isConst);
				variables.Append(DescribeVariable(engine, name, nameSpace, typeId, isConst, false));
			}
			for (asUINT i = 0; i < module->GetGlobalVarCount(); i++) {
				const char* name = nullptr;
				const char* nameSpace = nullptr;
				int typeId = 0;
				bool isConst = false;
				module->GetGlobalVar(i, &name, &nameSpace, &typeId, &isConst);
				variables.Append(DescribeVariable(engine, name, nameSpace, typeId, isConst, true));
			}
			return context;
		}
	}

	bool LevelScriptLoader::HandleCommandLine(const AppConfiguration& config)
	{
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
		std::int32_t debugPort = -1;
		bool debugWait = false;
#endif
		for (std::size_t i = 0; i < config.GetArgc(); i++) {
			StringView arg = config.GetArgv(i);
			if (arg == "/script-api"_s && i + 1 < config.GetArgc()) {
				WriteScriptApi(config.GetArgv(i + 1));
				return true;
			}
			if (arg == "/script-check"_s && i + 2 < config.GetArgc()) {
				CheckScript(config.GetArgv(i + 1), config.GetArgv(i + 2));
				return true;
			}
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
			if (arg == "/script-debug"_s) {
				debugPort = ScriptDebugger::DefaultPort;
			} else if (arg.hasPrefix("/script-debug:"_s)) {
				StringView portText = arg.exceptPrefix(14);
				debugPort = std::int32_t(stou32(portText.data(), portText.size()));
			} else if (arg == "/script-debug-wait"_s) {
				debugWait = true;
			}
#endif
		}

#if defined(WITH_ANGELSCRIPT_DEBUGGER)
		// Waiting for an editor debugs too, on the default port unless another one is given
		if (debugWait && debugPort < 0) {
			debugPort = ScriptDebugger::DefaultPort;
		}
		if (debugPort > 0 && debugPort < 65536) {
			ScriptDebugger::Start(std::uint16_t(debugPort), debugWait);
		} else if (debugPort >= 0) {
			LOGE("Script debugger needs a port from 1 to 65535");
		}
#endif
		return false;
	}

	bool LevelScriptLoader::WriteScriptApi(StringView outputPath)
	{
		JsonValue root = JsonValue::MakeObject();
		root.Set("format"_s, 1);
		JsonValue& contexts = root.Set("contexts"_s, JsonValue::MakeObject());
		for (ScriptContextType contextType : { ScriptContextType::Legacy, ScriptContextType::Standard }) {
			LevelScriptLoader loader(nullptr);
			loader.PrepareEngine(contextType);
			// The classes the game declares in script code, e.g. the base classes of actors
			ScriptBuildInput input;
			input.ContextType = contextType;
			if (loader.Build(input) != ScriptBuildResult::Success) {
				LOGE("Cannot build the code of the game for \"{}\" context", contextType == ScriptContextType::Legacy ? "Legacy" : "Standard");
				return false;
			}
			contexts.Set(contextType == ScriptContextType::Legacy ? "legacy"_s : "resurrection"_s, DescribeContext(loader.GetEngine(), loader.GetMainModule()));
		}

		if (!Utils::JsonFile::Write(outputPath, root)) {
			LOGE("Cannot write the API of scripts to \"{}\"", outputPath);
			return false;
		}
		LOGI("The API of scripts was written to \"{}\"", outputPath);
		return true;
	}

	bool LevelScriptLoader::CheckScript(StringView scriptPath, StringView outputPath)
	{
		SmallVector<ScriptMessage, 16> messages;
		bool success = false;
		ScriptContextType contextType;
		{
			LevelScriptLoader loader(nullptr);
			loader.SetMessageSink(&messages);
			ScriptBuildInput input;
			contextType = loader.Collect(scriptPath, GetDefinedSymbols(), input);
			if (contextType == ScriptContextType::Unknown) {
				messages.push_back({ String(scriptPath), 0, 0, asMSGTYPE_ERROR, "Cannot read the script"_s });
			} else {
				loader.PrepareEngine(contextType);
				success = (loader.Build(input) == ScriptBuildResult::Success);
			}
			loader.SetMessageSink(nullptr);
		}

		JsonValue root = JsonValue::MakeObject();
		root.Set("format"_s, 1);
		root.Set("context"_s, contextType == ScriptContextType::Standard ? "resurrection"_s : "legacy"_s);
		root.Set("success"_s, success);
		JsonValue& entries = root.Set("messages"_s, JsonValue::MakeArray());
		for (const ScriptMessage& message : messages) {
			JsonValue entry = JsonValue::MakeObject();
			entry.Set("section"_s, message.Section);
			entry.Set("row"_s, message.Row);
			entry.Set("column"_s, message.Column);
			entry.Set("type"_s, message.Type == asMSGTYPE_ERROR ? "error"_s : message.Type == asMSGTYPE_WARNING ? "warning"_s : "information"_s);
			entry.Set("text"_s, message.Text);
			entries.Append(Death::move(entry));
		}

		if (!Utils::JsonFile::Write(outputPath, root)) {
			LOGE("Cannot write the result of the check to \"{}\"", outputPath);
			return false;
		}
		return success;
	}
}

#endif
