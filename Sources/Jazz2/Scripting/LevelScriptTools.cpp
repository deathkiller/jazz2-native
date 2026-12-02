#if defined(WITH_ANGELSCRIPT_TOOLS)

#include "LevelScriptLoader.h"
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
#	include "ScriptDebugger.h"
#endif
#include "../Utils/JsonFile.h"
#include "../../nCine/AppConfiguration.h"
#include "../../nCine/Base/Algorithms.h"

#include <Containers/StringConcatenable.h>

#include <jsoncpp/json.h>

namespace Jazz2::Scripting
{
	namespace
	{
		Json::Value Text(StringView value)
		{
			return Json::Value(value.data(), value.data() + value.size());
		}

		// The namespace of a declaration, only if it's in one
		void SetNamespace(Json::Value& entry, const char* nameSpace)
		{
			if (nameSpace != nullptr && nameSpace[0] != '\0') {
				entry["namespace"] = nameSpace;
			}
		}

		Json::Value DescribeFunction(asIScriptEngine* engine, asIScriptFunction* func)
		{
			Json::Value entry(Json::objectValue);
			entry["name"] = Text(func->GetName());
			SetNamespace(entry, func->GetNamespace());
			entry["declaration"] = Text(func->GetDeclaration(false, false, true));

			asDWORD returnFlags = 0;
			std::int32_t returnTypeId = func->GetReturnTypeId(&returnFlags);
			String returnType = engine->GetTypeDeclaration(returnTypeId, true);
			if ((returnFlags & asTM_CONST) != 0) {
				returnType = "const "_s + returnType;
			}
			if ((returnFlags & asTM_INOUTREF) != 0) {
				returnType += "&"_s;
			}
			entry["returnType"] = Text(returnType);

			Json::Value& params = (entry["params"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < func->GetParamCount(); i++) {
				std::int32_t typeId = 0;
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
				Json::Value param(Json::objectValue);
				param["type"] = Text(type);
				if (name != nullptr && name[0] != '\0') {
					param["name"] = name;
				}
				if (defaultArg != nullptr && defaultArg[0] != '\0') {
					param["default"] = defaultArg;
				}
				params.append(Death::move(param));
			}

			if (func->IsReadOnly()) {
				entry["const"] = true;
			}
			if (func->IsProperty()) {
				entry["property"] = true;
			}
			return entry;
		}

		Json::Value DescribeObjectType(asIScriptEngine* engine, asITypeInfo* type, bool fromScript)
		{
			asQWORD flags = type->GetFlags();
			Json::Value entry(Json::objectValue);
			entry["name"] = Text(type->GetName());
			SetNamespace(entry, type->GetNamespace());
			const char* kind = ((flags & asOBJ_VALUE) != 0 ? "value" : "class");
			if (fromScript && (flags & asOBJ_SCRIPT_OBJECT) != 0 && type->GetSize() == 0) {
				kind = "interface";
			}
			entry["kind"] = kind;
			if (fromScript) {
				entry["script"] = true;
			}

			if ((flags & asOBJ_TEMPLATE) != 0 && type->GetSubTypeCount() > 0) {
				Json::Value& subTypes = (entry["subTypes"] = Json::Value(Json::arrayValue));
				for (asUINT i = 0; i < type->GetSubTypeCount(); i++) {
					asITypeInfo* subType = type->GetSubType(i);
					subTypes.append(Text(subType != nullptr ? subType->GetName() : "T"));
				}
			}
			if (asITypeInfo* baseType = type->GetBaseType()) {
				entry["base"] = Text(baseType->GetName());
			}
			if (type->GetInterfaceCount() > 0) {
				Json::Value& interfaces = (entry["interfaces"] = Json::Value(Json::arrayValue));
				for (asUINT i = 0; i < type->GetInterfaceCount(); i++) {
					interfaces.append(Text(type->GetInterface(i)->GetName()));
				}
			}

			Json::Value& properties = (entry["properties"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < type->GetPropertyCount(); i++) {
				const char* name = nullptr;
				std::int32_t typeId = 0;
				bool isPrivate = false, isProtected = false, isReference = false, isConst = false;
				type->GetProperty(i, &name, &typeId, &isPrivate, &isProtected, nullptr, &isReference, nullptr, nullptr, nullptr, &isConst);
				Json::Value property(Json::objectValue);
				property["name"] = Text(name);
				String propertyType = engine->GetTypeDeclaration(typeId, true);
				if (isReference) {
					propertyType += "&"_s;
				}
				property["type"] = Text(propertyType);
				if (isConst) {
					property["readOnly"] = true;
				}
				if (isPrivate || isProtected) {
					property["access"] = (isPrivate ? "private" : "protected");
				}
				properties.append(Death::move(property));
			}

			Json::Value& methods = (entry["methods"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < type->GetMethodCount(); i++) {
				// Operators too, an editor tells by `opIndex` what indexing gives
				if (asIScriptFunction* method = type->GetMethodByIndex(i, false)) {
					methods.append(DescribeFunction(engine, method));
				}
			}

			Json::Value& constructors = (entry["constructors"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < type->GetFactoryCount(); i++) {
				constructors.append(DescribeFunction(engine, type->GetFactoryByIndex(i)));
			}
			for (asUINT i = 0; i < type->GetBehaviourCount(); i++) {
				asEBehaviours behaviour;
				asIScriptFunction* func = type->GetBehaviourByIndex(i, &behaviour);
				if (behaviour == asBEHAVE_CONSTRUCT || behaviour == asBEHAVE_LIST_CONSTRUCT || behaviour == asBEHAVE_LIST_FACTORY) {
					constructors.append(DescribeFunction(engine, func));
				}
			}

			if (type->GetChildFuncdefCount() > 0) {
				Json::Value& funcdefs = (entry["funcdefs"] = Json::Value(Json::arrayValue));
				for (asUINT i = 0; i < type->GetChildFuncdefCount(); i++) {
					funcdefs.append(DescribeFunction(engine, type->GetChildFuncdef(i)->GetFuncdefSignature()));
				}
			}
			return entry;
		}

		Json::Value DescribeEnum(asITypeInfo* type, bool fromScript)
		{
			Json::Value entry(Json::objectValue);
			entry["name"] = Text(type->GetName());
			SetNamespace(entry, type->GetNamespace());
			entry["kind"] = "enum";
			if (fromScript) {
				entry["script"] = true;
			}
			Json::Value& values = (entry["values"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < type->GetEnumValueCount(); i++) {
				asINT64 value = 0;
				const char* name = type->GetEnumValueByIndex(i, &value);
				Json::Value item(Json::objectValue);
				item["name"] = Text(name);
				item["value"] = Json::Int64(value);
				values.append(Death::move(item));
			}
			return entry;
		}

		Json::Value DescribeVariable(asIScriptEngine* engine, const char* name, const char* nameSpace, std::int32_t typeId, bool isConst, bool fromScript)
		{
			Json::Value entry(Json::objectValue);
			entry["name"] = Text(name);
			SetNamespace(entry, nameSpace);
			entry["type"] = Text(engine->GetTypeDeclaration(typeId, true));
			if (isConst) {
				entry["const"] = true;
			}
			if (fromScript) {
				entry["script"] = true;
			}
			return entry;
		}

		// What the engine has registered and what the game declared in the module in script code
		Json::Value DescribeContext(asIScriptEngine* engine, asIScriptModule* module)
		{
			Json::Value context(Json::objectValue);

			Json::Value& types = (context["types"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < engine->GetObjectTypeCount(); i++) {
				types.append(DescribeObjectType(engine, engine->GetObjectTypeByIndex(i), false));
			}
			for (asUINT i = 0; i < module->GetObjectTypeCount(); i++) {
				types.append(DescribeObjectType(engine, module->GetObjectTypeByIndex(i), true));
			}
			for (asUINT i = 0; i < engine->GetEnumCount(); i++) {
				types.append(DescribeEnum(engine->GetEnumByIndex(i), false));
			}
			for (asUINT i = 0; i < module->GetEnumCount(); i++) {
				types.append(DescribeEnum(module->GetEnumByIndex(i), true));
			}
			for (asUINT i = 0; i < engine->GetFuncdefCount(); i++) {
				asITypeInfo* type = engine->GetFuncdefByIndex(i);
				// Funcdefs of classes are written with their classes
				if (type->GetParentType() != nullptr) {
					continue;
				}
				Json::Value entry(Json::objectValue);
				entry["name"] = Text(type->GetName());
				SetNamespace(entry, type->GetNamespace());
				entry["kind"] = "funcdef";
				entry["signature"] = DescribeFunction(engine, type->GetFuncdefSignature());
				types.append(Death::move(entry));
			}
			for (asUINT i = 0; i < engine->GetTypedefCount(); i++) {
				asITypeInfo* type = engine->GetTypedefByIndex(i);
				Json::Value entry(Json::objectValue);
				entry["name"] = Text(type->GetName());
				entry["kind"] = "typedef";
				entry["aliasOf"] = Text(engine->GetTypeDeclaration(type->GetUnderlyingTypeId(), true));
				types.append(Death::move(entry));
			}

			Json::Value& functions = (context["functions"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < engine->GetGlobalFunctionCount(); i++) {
				functions.append(DescribeFunction(engine, engine->GetGlobalFunctionByIndex(i)));
			}
			for (asUINT i = 0; i < module->GetFunctionCount(); i++) {
				asIScriptFunction* func = module->GetFunctionByIndex(i);
				// Anonymous functions of the code of the game
				if (func->GetName()[0] != '$') {
					functions.append(DescribeFunction(engine, func));
				}
			}

			Json::Value& variables = (context["variables"] = Json::Value(Json::arrayValue));
			for (asUINT i = 0; i < engine->GetGlobalPropertyCount(); i++) {
				const char* name = nullptr;
				const char* nameSpace = nullptr;
				std::int32_t typeId = 0;
				bool isConst = false;
				engine->GetGlobalPropertyByIndex(i, &name, &nameSpace, &typeId, &isConst);
				variables.append(DescribeVariable(engine, name, nameSpace, typeId, isConst, false));
			}
			for (asUINT i = 0; i < module->GetGlobalVarCount(); i++) {
				const char* name = nullptr;
				const char* nameSpace = nullptr;
				std::int32_t typeId = 0;
				bool isConst = false;
				module->GetGlobalVar(i, &name, &nameSpace, &typeId, &isConst);
				variables.append(DescribeVariable(engine, name, nameSpace, typeId, isConst, true));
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
		Json::Value root(Json::objectValue);
		root["format"] = 1;
		Json::Value& contexts = (root["contexts"] = Json::Value(Json::objectValue));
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
			contexts[contextType == ScriptContextType::Legacy ? "legacy" : "resurrection"] = DescribeContext(loader.GetEngine(), loader.GetMainModule());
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

		Json::Value root(Json::objectValue);
		root["format"] = 1;
		root["context"] = (contextType == ScriptContextType::Standard ? "resurrection" : "legacy");
		root["success"] = success;
		Json::Value& entries = (root["messages"] = Json::Value(Json::arrayValue));
		for (const ScriptMessage& message : messages) {
			Json::Value entry(Json::objectValue);
			entry["section"] = Text(message.Section);
			entry["row"] = message.Row;
			entry["column"] = message.Column;
			entry["type"] = (message.Type == asMSGTYPE_ERROR ? "error" : message.Type == asMSGTYPE_WARNING ? "warning" : "information");
			entry["text"] = Text(message.Text);
			entries.append(Death::move(entry));
		}

		if (!Utils::JsonFile::Write(outputPath, root)) {
			LOGE("Cannot write the result of the check to \"{}\"", outputPath);
			return false;
		}
		return success;
	}
}

#endif
