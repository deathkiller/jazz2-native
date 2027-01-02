/*
   Death™: hot reload of a module, not a part of AngelScript

   asHotSwapModule() takes the same script built again into another module and makes the functions of the target
   module run the new code. The functions keep their identity, so whatever holds them (the application, function
   handles, delegates, virtual tables of objects) runs the new code too, and the global variables and the objects keep
   their values. The new bytecode is translated to the types, functions and global variables of the target first.

   Supported: changed bodies of functions, methods, constructors and lambdas, added global functions (also with a
   changed signature), added global variables (initialized when they're added, in the order of declaration), removed
   global functions (they're no longer found in the module, whatever holds them keeps them with their old code),
   changed values of enums (the new code uses the new values, the enum type keeps the old ones), removed enums,
   typedefs and funcdefs (they stay).
   Not supported, nothing is changed then: added, removed or changed classes and interfaces, added enums, added or
   changed typedefs and funcdefs, a changed type of a global variable, shared code (compiled only once).
*/

#include "as_config.h"
#include "../include/angelscript_death.h"

#ifndef AS_NO_COMPILER

#include "as_module.h"
#include "as_scriptengine.h"
#include "as_scriptfunction.h"
#include "as_objecttype.h"
#include "as_property.h"
#include "as_context.h"

#define TXT_HOT_SWAP_TYPE_ADDED_s      "Type '%s' was added or its declaration changed, it can't be reloaded"
#define TXT_HOT_SWAP_TYPE_CHANGED_s    "Type '%s' changed, it can't be reloaded"
#define TXT_HOT_SWAP_TYPE_REMOVED_s    "Type '%s' was removed, it can't be reloaded"
#define TXT_HOT_SWAP_FUNC_CHANGED_s    "Function '%s' was added to a type or its declaration changed, it can't be reloaded"
#define TXT_HOT_SWAP_GLOBAL_CHANGED_s  "Type of global variable '%s' changed, it can't be reloaded"

BEGIN_AS_NAMESPACE

class asCHotSwap
{
public:
	asCHotSwap(asCModule *target, asCModule *source);
	~asCHotSwap();

	int Run(asUINT *outChanged, asUINT *outAdded);

private:
	struct SPair
	{
		asCScriptFunction *target;
		asCScriptFunction *source;
	};

	struct SPrepared
	{
		asCScriptFunction             *source;
		asCScriptFunction             *target;
		asCArray<asDWORD>              byteCode;
		asCArray<asSScriptVariable*>   variables;
		// The signature of an adopted function, translated too
		asCDataType                    returnType;
		asCArray<asCDataType>          parameterTypes;
	};

	asCScriptEngine *engine;
	asCModule       *target;
	asCModule       *source;
	bool             failed;

	asCMap<asCTypeInfo*, asCTypeInfo*>             typeMap;
	asCMap<asCScriptFunction*, asCScriptFunction*> funcMap;
	asCMap<asCString, asCScriptFunction*>          targetFunctions;
	asCArray<asCScriptFunction*>                   addedFunctions;
	asCArray<asCGlobalProperty*>                   addedGlobals;
	asCArray<asCDataType>                          addedGlobalTypes;
	asCArray<SPrepared*>                           prepared;

	void        Error(const asCString &message, asCTypeInfo *type = 0, asCScriptFunction *func = 0);
	asCString   GetKey(asCScriptFunction *func) const;
	void        AddTargetFunction(int funcId);
	void        IndexTargetFunctions();
	bool        DependsOnSource(asCTypeInfo *type);
	bool        IsOfSource(asCTypeInfo *type);
	asCTypeInfo *MapType(asCTypeInfo *type);
	asCDataType MapDataType(const asCDataType &dt);
	int         MapTypeId(int typeId);
	asCScriptFunction *MapFunction(asCScriptFunction *func);
	int         MapFunctionId(int funcId);
	int         FindInType(asCObjectType *from, int funcId, asCObjectType *to);
	void       *MapGlobal(void *address);
	bool        CompareClass(asCObjectType *s, asCObjectType *t);
	bool        CompareTypes();
	void        CompareGlobals();
	SPrepared  *Prepare(asCScriptFunction *sourceFunc, asCScriptFunction *targetFunc);
	void        Apply(SPrepared *p);
};

asCHotSwap::asCHotSwap(asCModule *in_target, asCModule *in_source)
{
	engine = in_target->m_engine;
	target = in_target;
	source = in_source;
	failed = false;
}

asCHotSwap::~asCHotSwap()
{
	for( asUINT n = 0; n < prepared.GetLength(); n++ )
	{
		for( asUINT v = 0; v < prepared[n]->variables.GetLength(); v++ )
			asDELETE(prepared[n]->variables[v], asSScriptVariable);
		asDELETE(prepared[n], SPrepared);
	}
}

void asCHotSwap::Error(const asCString &message, asCTypeInfo *type, asCScriptFunction *func)
{
	failed = true;

	const char *section = "";
	int row = 0, col = 0;
	if( func )
		func->GetDeclaredAt(&section, &row, &col);
	else if( type && type->scriptSectionIdx >= 0 )
	{
		section = engine->scriptSectionNames[type->scriptSectionIdx]->AddressOf();
		row = type->declaredAt & 0xFFFFF;
		col = type->declaredAt >> 20;
	}
	else if( CastToObjectType(type) )
	{
		// Classes don't keep where they're declared, their methods do, the first one declared is the nearest
		asCObjectType *ot = CastToObjectType(type);
		for( asUINT n = 0; n < ot->virtualFunctionTable.GetLength(); n++ )
		{
			asCScriptFunction *f = ot->virtualFunctionTable[n];
			const char *s = 0;
			int r = 0, c = 0;
			if( f && f->objectType == ot && f->scriptData && f->GetDeclaredAt(&s, &r, &c) >= 0 && r > 0 && (row == 0 || r < row) )
			{
				section = s;
				row = r;
				col = c;
			}
		}
	}
	engine->WriteMessage(section ? section : "", row, col, asMSGTYPE_ERROR, message.AddressOf());
}

asCString asCHotSwap::GetKey(asCScriptFunction *func) const
{
	asCString key = func->GetDeclarationStr(true, true, false);
	key += "#";
	key += char('0' + func->funcType);
	return key;
}

void asCHotSwap::AddTargetFunction(int funcId)
{
	if( funcId <= 0 || funcId >= (int)engine->scriptFunctions.GetLength() )
		return;
	asCScriptFunction *func = engine->scriptFunctions[funcId];
	if( func == 0 )
		return;

	asCString key = GetKey(func);
	asSMapNode<asCString, asCScriptFunction*> *cursor;
	if( !targetFunctions.MoveTo(&cursor, key) )
		targetFunctions.Insert(key, func);
}

void asCHotSwap::IndexTargetFunctions()
{
	for( asUINT n = 0; n < target->m_scriptFunctions.GetLength(); n++ )
		if( target->m_scriptFunctions[n] )
			AddTargetFunction(target->m_scriptFunctions[n]->id);

	for( asUINT n = 0; n < target->m_classTypes.GetLength(); n++ )
	{
		asCObjectType *ot = target->m_classTypes[n];
		for( asUINT m = 0; m < ot->methods.GetLength(); m++ )
			AddTargetFunction(ot->methods[m]);
		for( asUINT m = 0; m < ot->virtualFunctionTable.GetLength(); m++ )
			if( ot->virtualFunctionTable[m] )
				AddTargetFunction(ot->virtualFunctionTable[m]->id);
		for( asUINT m = 0; m < ot->beh.constructors.GetLength(); m++ )
			AddTargetFunction(ot->beh.constructors[m]);
		for( asUINT m = 0; m < ot->beh.factories.GetLength(); m++ )
			AddTargetFunction(ot->beh.factories[m]);
		AddTargetFunction(ot->beh.destruct);
		AddTargetFunction(ot->beh.copy);
		AddTargetFunction(ot->beh.listFactory);
	}
}

// Types declared by the source module, and the template instances it created for them
bool asCHotSwap::IsOfSource(asCTypeInfo *type)
{
	return type && type->module == source;
}

bool asCHotSwap::DependsOnSource(asCTypeInfo *type)
{
	if( type == 0 )
		return false;
	if( IsOfSource(type) )
		return true;

	asCObjectType *ot = CastToObjectType(type);
	if( ot )
	{
		for( asUINT n = 0; n < ot->templateSubTypes.GetLength(); n++ )
			if( DependsOnSource(ot->templateSubTypes[n].GetTypeInfo()) )
				return true;
	}
	return false;
}

asCTypeInfo *asCHotSwap::MapType(asCTypeInfo *type)
{
	if( type == 0 || !DependsOnSource(type) )
		return type;

	asSMapNode<asCTypeInfo*, asCTypeInfo*> *cursor;
	if( typeMap.MoveTo(&cursor, type) )
		return typeMap.GetValue(cursor);

	asCTypeInfo *result = 0;
	asCObjectType *ot = CastToObjectType(type);
	asCFuncdefType *fd = CastToFuncdefType(type);
	if( ot && (ot->flags & asOBJ_LIST_PATTERN) )
	{
		asCObjectType *owner = CastToObjectType(MapType(ot->templateSubTypes[0].GetTypeInfo()));
		if( owner && owner->beh.listFactory )
			result = engine->GetListPatternType(owner->beh.listFactory);
	}
	else if( ot && (ot->flags & asOBJ_TEMPLATE) && ot->templateSubTypes.GetLength() > 0 )
	{
		asCArray<asCDataType> subTypes;
		for( asUINT n = 0; n < ot->templateSubTypes.GetLength(); n++ )
			subTypes.PushLast(MapDataType(ot->templateSubTypes[n]));

		asCObjectType *base = 0;
		for( asUINT n = 0; n < engine->registeredTemplateTypes.GetLength(); n++ )
		{
			asCObjectType *t = engine->registeredTemplateTypes[n];
			if( t && t->name == ot->name && t->nameSpace == ot->nameSpace )
			{
				base = t;
				break;
			}
		}
		if( base && !failed )
			result = engine->GetTemplateInstanceType(base, subTypes, target);
	}
	else if( fd && fd->parentClass )
	{
		asCObjectType *parent = CastToObjectType(MapType(fd->parentClass));
		for( asUINT n = 0; parent && n < parent->childFuncDefs.GetLength(); n++ )
		{
			if( parent->childFuncDefs[n]->name == fd->name )
			{
				result = parent->childFuncDefs[n];
				break;
			}
		}
	}
	else
		result = target->GetType(type->name, type->nameSpace);

	if( result == 0 )
	{
		asCString msg;
		msg.Format(TXT_HOT_SWAP_TYPE_ADDED_s, type->name.AddressOf());
		Error(msg, type);
	}

	typeMap.Insert(type, result);
	return result;
}

asCDataType asCHotSwap::MapDataType(const asCDataType &dt)
{
	asCDataType result = dt;
	asCTypeInfo *ti = dt.GetTypeInfo();
	asCTypeInfo *mapped = MapType(ti);
	if( mapped != ti )
		result.SetTypeInfo(mapped);
	return result;
}

int asCHotSwap::MapTypeId(int typeId)
{
	if( (typeId & asTYPEID_MASK_SEQNBR) <= asTYPEID_DOUBLE )
		return typeId;

	asCDataType dt = engine->GetDataTypeFromTypeId(typeId);
	if( !dt.IsValid() || dt.GetTypeInfo() == 0 )
		return typeId;

	asCDataType mapped = MapDataType(dt);
	if( mapped.GetTypeInfo() == dt.GetTypeInfo() || mapped.GetTypeInfo() == 0 )
		return typeId;
	return engine->GetTypeIdFromDataType(mapped);
}

// The function of the same type and slot, for the functions of a template instance
int asCHotSwap::FindInType(asCObjectType *from, int funcId, asCObjectType *to)
{
	for( asUINT n = 0; n < from->methods.GetLength() && n < to->methods.GetLength(); n++ )
		if( from->methods[n] == funcId ) return to->methods[n];
	for( asUINT n = 0; n < from->beh.factories.GetLength() && n < to->beh.factories.GetLength(); n++ )
		if( from->beh.factories[n] == funcId ) return to->beh.factories[n];
	for( asUINT n = 0; n < from->beh.constructors.GetLength() && n < to->beh.constructors.GetLength(); n++ )
		if( from->beh.constructors[n] == funcId ) return to->beh.constructors[n];

	const asSTypeBehaviour &f = from->beh, &t = to->beh;
	if( f.factory == funcId ) return t.factory;
	if( f.listFactory == funcId ) return t.listFactory;
	if( f.copyfactory == funcId ) return t.copyfactory;
	if( f.construct == funcId ) return t.construct;
	if( f.copyconstruct == funcId ) return t.copyconstruct;
	if( f.destruct == funcId ) return t.destruct;
	if( f.copy == funcId ) return t.copy;
	if( f.addref == funcId ) return t.addref;
	if( f.release == funcId ) return t.release;
	if( f.gcGetRefCount == funcId ) return t.gcGetRefCount;
	if( f.gcSetFlag == funcId ) return t.gcSetFlag;
	if( f.gcGetFlag == funcId ) return t.gcGetFlag;
	if( f.gcEnumReferences == funcId ) return t.gcEnumReferences;
	if( f.gcReleaseAllReferences == funcId ) return t.gcReleaseAllReferences;
	if( f.templateCallback == funcId ) return t.templateCallback;
	if( f.getWeakRefFlag == funcId ) return t.getWeakRefFlag;
	return 0;
}

asCScriptFunction *asCHotSwap::MapFunction(asCScriptFunction *func)
{
	if( func == 0 )
		return 0;

	asSMapNode<asCScriptFunction*, asCScriptFunction*> *cursor;
	if( funcMap.MoveTo(&cursor, func) )
		return funcMap.GetValue(cursor);

	asCScriptFunction *result = func;

	// The functions of a template instance for a type of the source, also its factory stubs, which have no object type
	asCObjectType *owner = func->objectType;
	if( owner == 0 && func->IsShared() && func->name.GetLength() > 0 && func->name[0] == '$' && func->returnType.GetTypeInfo() )
		owner = CastToObjectType(func->returnType.GetTypeInfo());

	if( owner && (owner->flags & asOBJ_TEMPLATE) && owner->templateSubTypes.GetLength() > 0 && DependsOnSource(owner) )
	{
		asCObjectType *mappedOwner = CastToObjectType(MapType(owner));
		int id = (mappedOwner ? FindInType(owner, func->id, mappedOwner) : 0);
		result = (id > 0 ? engine->scriptFunctions[id] : 0);
		if( result == 0 && !failed )
		{
			asCString msg;
			msg.Format(TXT_HOT_SWAP_FUNC_CHANGED_s, func->GetDeclaration(true, true));
			Error(msg, owner);
		}
	}
	else if( func->module == source || IsOfSource(func->objectType) )
	{
		asSMapNode<asCString, asCScriptFunction*> *it;
		if( targetFunctions.MoveTo(&it, GetKey(func)) )
			result = targetFunctions.GetValue(it);
		else if( func->objectType == 0 && func->funcType == asFUNC_SCRIPT && !func->IsShared() && func->module == source )
		{
			// A new global function, it's moved to the target
			addedFunctions.PushLast(func);
			result = func;
		}
		else
		{
			asCString msg;
			msg.Format(TXT_HOT_SWAP_FUNC_CHANGED_s, func->GetDeclaration(true, true));
			Error(msg, 0, func);
			result = 0;
		}
	}

	funcMap.Insert(func, result);
	return result;
}

int asCHotSwap::MapFunctionId(int funcId)
{
	if( funcId <= 0 )
		return funcId;
	if( funcId & FUNC_IMPORTED )
	{
		// The imported function of the same declaration and module
		asCScriptFunction *imported = source->GetImportedFunction(funcId);
		for( asUINT n = 0; imported && n < target->m_bindInformations.GetLength(); n++ )
		{
			sBindInfo *bi = target->m_bindInformations[n];
			if( bi && bi->importedFunctionSignature->GetDeclarationStr(true, true) == imported->GetDeclarationStr(true, true) )
				return bi->importedFunctionSignature->id;
		}
		if( imported )
		{
			asCString msg;
			msg.Format(TXT_HOT_SWAP_FUNC_CHANGED_s, imported->GetDeclaration(true, true));
			Error(msg);
		}
		return funcId;
	}

	asCScriptFunction *mapped = MapFunction(engine->scriptFunctions[funcId]);
	return mapped ? mapped->id : funcId;
}

void *asCHotSwap::MapGlobal(void *address)
{
	asSMapNode<void*, asCGlobalProperty*> *cursor;
	if( !engine->varAddressMap.MoveTo(&cursor, address) )
	{
		// A string constant
		return address;
	}

	asCGlobalProperty *prop = engine->varAddressMap.GetValue(cursor);
	if( source->m_scriptGlobals.GetIndex(prop) < 0 )
		return address;

	// A new global variable is moved to the target, see CompareGlobals()
	asCGlobalProperty *existing = target->m_scriptGlobals.GetFirst(prop->nameSpace, prop->name);
	return existing ? existing->GetAddressOfValue() : address;
}

bool asCHotSwap::CompareClass(asCObjectType *s, asCObjectType *t)
{
	bool same = (s->flags == t->flags && s->size == t->size &&
		MapType(s->derivedFrom) == t->derivedFrom &&
		s->interfaces.GetLength() == t->interfaces.GetLength() &&
		s->properties.GetLength() == t->properties.GetLength() &&
		s->methods.GetLength() == t->methods.GetLength() &&
		s->virtualFunctionTable.GetLength() == t->virtualFunctionTable.GetLength() &&
		s->beh.constructors.GetLength() == t->beh.constructors.GetLength() &&
		s->beh.factories.GetLength() == t->beh.factories.GetLength() &&
		(s->beh.destruct != 0) == (t->beh.destruct != 0));

	for( asUINT n = 0; same && n < s->interfaces.GetLength(); n++ )
		same = (MapType(s->interfaces[n]) == t->interfaces[n]);

	// The methods list holds the base class' method also when it's overridden, only the table tells the difference
	for( asUINT n = 0; same && n < s->virtualFunctionTable.GetLength(); n++ )
	{
		asCScriptFunction *a = s->virtualFunctionTable[n], *b = t->virtualFunctionTable[n];
		same = (a == 0 || b == 0) ? a == b : GetKey(a) == GetKey(b);
	}

	for( asUINT n = 0; same && n < s->properties.GetLength(); n++ )
	{
		asCObjectProperty *a = s->properties[n], *b = t->properties[n];
		same = (a->name == b->name && MapDataType(a->type) == b->type && a->byteOffset == b->byteOffset &&
			a->compositeOffset == b->compositeOffset && a->isCompositeIndirect == b->isCompositeIndirect &&
			a->isPrivate == b->isPrivate && a->isProtected == b->isProtected);
	}

	// The same methods, in any order, as they're matched by their declarations
	asCArray<int> *lists[3][2] = {
		{ &s->methods, &t->methods },
		{ &s->beh.constructors, &t->beh.constructors },
		{ &s->beh.factories, &t->beh.factories }
	};
	for( int l = 0; same && l < 3; l++ )
	{
		asCArray<int> &sl = *lists[l][0], &tl = *lists[l][1];
		asCMap<int, bool> targetIds;
		for( asUINT n = 0; n < tl.GetLength(); n++ )
			targetIds.Insert(tl[n], true);
		for( asUINT n = 0; same && n < sl.GetLength(); n++ )
		{
			asSMapNode<asCString, asCScriptFunction*> *found;
			asSMapNode<int, bool> *id;
			same = (targetFunctions.MoveTo(&found, GetKey(engine->scriptFunctions[sl[n]])) &&
				targetIds.MoveTo(&id, targetFunctions.GetValue(found)->id));
		}
	}

	if( !same && !failed )
	{
		asCString msg;
		msg.Format(TXT_HOT_SWAP_TYPE_CHANGED_s, s->name.AddressOf());
		Error(msg, s);
	}
	return same;
}

bool asCHotSwap::CompareTypes()
{
	for( asUINT n = 0; n < source->m_classTypes.GetLength(); n++ )
	{
		asCObjectType *s = source->m_classTypes[n];
		if( !IsOfSource(s) || s->IsShared() )
			continue;
		asCObjectType *t = CastToObjectType(MapType(s));
		if( t && !CompareClass(s, t) )
			return false;
	}
	for( asUINT n = 0; n < target->m_classTypes.GetLength(); n++ )
	{
		asCObjectType *t = target->m_classTypes[n];
		if( !t->IsShared() && source->GetType(t->name, t->nameSpace) == 0 )
		{
			asCString msg;
			msg.Format(TXT_HOT_SWAP_TYPE_REMOVED_s, t->name.AddressOf());
			Error(msg, t);
		}
	}
	for( asUINT n = 0; n < source->m_enumTypes.GetLength(); n++ )
		if( IsOfSource(source->m_enumTypes[n]) )
			MapType(source->m_enumTypes[n]);
	for( asUINT n = 0; n < source->m_typeDefs.GetLength(); n++ )
	{
		asCTypedefType *s = source->m_typeDefs[n];
		asCTypedefType *t = CastToTypedefType(MapType(s));
		if( t && t->aliasForType != MapDataType(s->aliasForType) )
		{
			asCString msg;
			msg.Format(TXT_HOT_SWAP_TYPE_CHANGED_s, s->name.AddressOf());
			Error(msg, s);
		}
	}
	for( asUINT n = 0; n < source->m_funcDefs.GetLength(); n++ )
	{
		asCFuncdefType *s = source->m_funcDefs[n];
		if( !IsOfSource(s) )
			continue;
		asCFuncdefType *t = CastToFuncdefType(MapType(s));
		if( t && s->funcdef->GetDeclarationStr(true, true) != t->funcdef->GetDeclarationStr(true, true) )
		{
			asCString msg;
			msg.Format(TXT_HOT_SWAP_TYPE_CHANGED_s, s->name.AddressOf());
			Error(msg, s);
		}
	}
	return !failed;
}

// Globals the target lacks are adopted in initialization order, as a fresh load would, the others keep their types
void asCHotSwap::CompareGlobals()
{
	for( asCSymbolTableIterator<asCGlobalProperty> it = source->m_scriptGlobals.List(); it; it++ )
	{
		asCGlobalProperty *prop = *it;
		asCGlobalProperty *existing = target->m_scriptGlobals.GetFirst(prop->nameSpace, prop->name);
		asCDataType type = MapDataType(prop->type);
		if( existing == 0 )
		{
			addedGlobals.PushLast(prop);
			addedGlobalTypes.PushLast(type);
		}
		else if( type != existing->type )
		{
			asCString msg;
			msg.Format(TXT_HOT_SWAP_GLOBAL_CHANGED_s, prop->name.AddressOf());
			Error(msg, 0, prop->GetInitFunc());
		}
	}
}

// The bytecode of the source function translated to the entities of the target, nothing is changed yet
asCHotSwap::SPrepared *asCHotSwap::Prepare(asCScriptFunction *sourceFunc, asCScriptFunction *targetFunc)
{
	SPrepared *p = asNEW(SPrepared);
	p->source = sourceFunc;
	p->target = targetFunc;
	p->byteCode = sourceFunc->scriptData->byteCode;
	prepared.PushLast(p);

	asDWORD *bc = p->byteCode.AddressOf();
	asUINT length = p->byteCode.GetLength();
	for( asUINT n = 0; n < length; n += asBCTypeSize[asBCInfo[*(asBYTE*)&bc[n]].type] )
	{
		switch( *(asBYTE*)&bc[n] )
		{
		case asBC_OBJTYPE:
		case asBC_FREE:
		case asBC_REFCPY:
		case asBC_RefCpyV:
			asBC_PTRARG(&bc[n]) = (asPWORD)MapType((asCObjectType*)asBC_PTRARG(&bc[n]));
			break;

		case asBC_ALLOC:
			asBC_PTRARG(&bc[n]) = (asPWORD)MapType((asCObjectType*)asBC_PTRARG(&bc[n]));
			asBC_INTARG(&bc[n] + AS_PTR_SIZE) = MapFunctionId(asBC_INTARG(&bc[n] + AS_PTR_SIZE));
			break;

		case asBC_TYPEID:
		case asBC_Cast:
		case asBC_ADDSi:
		case asBC_LoadThisR:
		case asBC_COPY:
			*(int*)&bc[n + 1] = MapTypeId(*(int*)&bc[n + 1]);
			break;

		case asBC_LoadRObjR:
		case asBC_LoadVObjR:
		case asBC_SetListType:
			*(int*)&bc[n + 2] = MapTypeId(*(int*)&bc[n + 2]);
			break;

		case asBC_CALL:
		case asBC_CALLINTF:
		case asBC_CALLSYS:
		case asBC_Thiscall1:
		case asBC_CALLBND:
			asBC_INTARG(&bc[n]) = MapFunctionId(asBC_INTARG(&bc[n]));
			break;

		case asBC_FuncPtr:
			asBC_PTRARG(&bc[n]) = (asPWORD)MapFunction((asCScriptFunction*)asBC_PTRARG(&bc[n]));
			break;

		case asBC_PGA:
		case asBC_PshGPtr:
		case asBC_LDG:
		case asBC_PshG4:
		case asBC_LdGRdR4:
		case asBC_CpyGtoV4:
		case asBC_CpyVtoG4:
		case asBC_SetG4:
			if( asBC_PTRARG(&bc[n]) )
				asBC_PTRARG(&bc[n]) = (asPWORD)MapGlobal((void*)asBC_PTRARG(&bc[n]));
			break;
		}
	}

	for( asUINT v = 0; v < sourceFunc->scriptData->variables.GetLength(); v++ )
	{
		asSScriptVariable *var = asNEW(asSScriptVariable);
		*var = *sourceFunc->scriptData->variables[v];
		var->type = MapDataType(var->type);
		p->variables.PushLast(var);
	}

	if( targetFunc == sourceFunc )
	{
		p->returnType = MapDataType(sourceFunc->returnType);
		for( asUINT n = 0; n < sourceFunc->parameterTypes.GetLength(); n++ )
			p->parameterTypes.PushLast(MapDataType(sourceFunc->parameterTypes[n]));
	}

	return p;
}

void asCHotSwap::Apply(SPrepared *p)
{
	asCScriptFunction *f = p->target;
	asCScriptFunction::ScriptFunctionData *dst = f->scriptData;
	asCScriptFunction::ScriptFunctionData *src = p->source->scriptData;
	bool adopted = (f == p->source);

	// An adopted function releases the string constants its new bytecode uses too, they're held meanwhile
	asCArray<void*> strings;
	asDWORD *bc = p->byteCode.AddressOf();
	for( asUINT n = 0; adopted && engine->stringFactory && n < p->byteCode.GetLength(); n += asBCTypeSize[asBCInfo[*(asBYTE*)&bc[n]].type] )
	{
		asBYTE op = *(asBYTE*)&bc[n];
		if( op != asBC_PGA && op != asBC_PshGPtr )
			continue;
		void *ptr = (void*)asBC_PTRARG(&bc[n]);
		asSMapNode<void*, asCGlobalProperty*> *cursor;
		if( ptr == 0 || engine->varAddressMap.MoveTo(&cursor, ptr) )
			continue;

		asUINT length = 0;
		if( engine->stringFactory->GetRawStringData(ptr, 0, &length) < 0 )
			continue;
		asCString str;
		str.SetLength(length);
		engine->stringFactory->GetRawStringData(ptr, str.AddressOf(), &length);
		void *held = const_cast<void*>(engine->stringFactory->GetStringConstant(str.AddressOf(), length));
		if( held )
		{
			asBC_PTRARG(&bc[n]) = (asPWORD)held;
			strings.PushLast(held);
		}
	}

	f->ReleaseReferences();

	dst->byteCode = p->byteCode;
	if( dst != src )
	{
		dst->variableSpace = src->variableSpace;
		dst->objVariableInfo = src->objVariableInfo;
		dst->tryCatchInfo = src->tryCatchInfo;
		dst->stackNeeded = src->stackNeeded;
		dst->lineNumbers = src->lineNumbers;
		dst->sectionIdxs = src->sectionIdxs;
		dst->scriptSectionIdx = src->scriptSectionIdx;
		dst->declaredAt = src->declaredAt;
	}
	dst->jitFunction = 0;
	for( asUINT v = 0; v < dst->variables.GetLength(); v++ )
		asDELETE(dst->variables[v], asSScriptVariable);
	dst->variables = p->variables;
	dst->FindObjectOffsets();
	p->variables.SetLength(0);
	if( adopted )
	{
		f->returnType = p->returnType;
		f->parameterTypes = p->parameterTypes;
	}

	f->AddReferences();

	for( asUINT n = 0; n < strings.GetLength(); n++ )
		engine->stringFactory->ReleaseStringConstant(strings[n]);

	if( !adopted )
	{
		// The default arguments are compiled where the function is called, the new ones for the new code
		f->parameterNames = p->source->parameterNames;
		for( asUINT n = 0; n < f->defaultArgs.GetLength() && n < p->source->defaultArgs.GetLength(); n++ )
		{
			if( f->defaultArgs[n] )
				asDELETE(f->defaultArgs[n], asCString);
			f->defaultArgs[n] = p->source->defaultArgs[n] ? asNEW(asCString)(*p->source->defaultArgs[n]) : 0;
		}
	}
}

int asCHotSwap::Run(asUINT *outChanged, asUINT *outAdded)
{
	IndexTargetFunctions();
	if( !CompareTypes() )
		return asNOT_SUPPORTED;

	// Pair the functions of the source with those of the target, the new global functions are moved there
	asCArray<SPair> pairs;
	for( asUINT n = 0; n < source->m_scriptFunctions.GetLength(); n++ )
	{
		asCScriptFunction *s = source->m_scriptFunctions[n];
		if( s == 0 || s->module != source || s->funcType != asFUNC_SCRIPT || s->IsShared() || s->scriptData == 0 || s->scriptData->byteCode.GetLength() == 0 )
			continue;
		asCScriptFunction *t = MapFunction(s);
		if( t == 0 )
			continue;
		SPair pair = { t, s };
		pairs.PushLast(pair);
	}
	if( failed )
		return asNOT_SUPPORTED;

	asUINT changed = 0;
	for( asUINT n = 0; n < pairs.GetLength(); n++ )
	{
		SPrepared *p = Prepare(pairs[n].source, pairs[n].target);
		if( p->target != p->source && p->target->scriptData &&
			(p->target->scriptData->byteCode.GetLength() != p->byteCode.GetLength() ||
			 memcmp(p->target->scriptData->byteCode.AddressOf(), p->byteCode.AddressOf(), p->byteCode.GetLength() * sizeof(asDWORD)) != 0) )
			changed++;
	}

	// The initializers of the new global variables run with the new code too
	CompareGlobals();
	for( asUINT n = 0; n < addedGlobals.GetLength(); n++ )
	{
		asCScriptFunction *init = addedGlobals[n]->GetInitFunc();
		if( init && init->scriptData && init->scriptData->byteCode.GetLength() > 0 )
			Prepare(init, init);
	}
	if( failed )
		return asNOT_SUPPORTED;

	// Nothing failed, so nothing can fail from here on
	for( asUINT n = 0; n < prepared.GetLength(); n++ )
		Apply(prepared[n]);

	for( asUINT n = 0; n < addedFunctions.GetLength(); n++ )
	{
		asCScriptFunction *func = addedFunctions[n];
		source->m_scriptFunctions.RemoveValue(func);
		int idx = source->m_globalFunctions.GetIndex(func);
		if( idx >= 0 )
			source->m_globalFunctions.Erase(idx);
		func->module = target;
		target->m_scriptFunctions.PushLast(func);
		target->m_globalFunctions.Put(func);
	}

	// Global functions the new code doesn't have aren't found in the module anymore, whoever holds them keeps them
	asCMap<asCScriptFunction*, bool> kept;
	for( asUINT n = 0; n < pairs.GetLength(); n++ )
		kept.Insert(pairs[n].target, true);
	asCArray<asCScriptFunction*> removed;
	for( asCSymbolTableIterator<asCScriptFunction> it = target->m_globalFunctions.List(); it; it++ )
	{
		asCScriptFunction *func = *it;
		asSMapNode<asCScriptFunction*, bool> *cursor;
		if( func && func->module == target && func->funcType == asFUNC_SCRIPT && !func->IsShared() && !kept.MoveTo(&cursor, func) )
			removed.PushLast(func);
	}
	for( asUINT n = 0; n < removed.GetLength(); n++ )
	{
		// Owned by no module, it's destroyed when its last reference is released, maybe right in RemoveFunction()
		removed[n]->module = 0;
		target->RemoveFunction(removed[n]);
	}

	asIScriptContext *ctx = 0;
	for( asUINT n = 0; n < addedGlobals.GetLength(); n++ )
	{
		asCGlobalProperty *prop = addedGlobals[n];
		int idx = source->m_scriptGlobals.GetIndex(prop);
		if( idx >= 0 )
			source->m_scriptGlobals.Erase(idx);
		target->m_scriptGlobals.Put(prop);
		if( prop->GetInitFunc() )
			prop->GetInitFunc()->module = target;

		// The variable doesn't hold its type, the type of the target is used, which the target keeps alive
		prop->type = addedGlobalTypes[n];
		asCObjectType *ot = CastToObjectType(prop->type.GetTypeInfo());
		if( ot && engine->generatedTemplateTypes.Exists(ot) && !target->m_templateInstances.Exists(ot) )
		{
			target->m_templateInstances.PushLast(ot);
			ot->AddRefInternal();
		}

		memset(prop->GetAddressOfValue(), 0, sizeof(asDWORD) * prop->type.GetSizeOnStackDWords());
		if( prop->GetInitFunc() )
		{
			if( ctx == 0 )
				ctx = engine->RequestContext();
			if( ctx )
				target->InitGlobalProp(prop, ctx);
		}
	}
	if( ctx )
		engine->ReturnContext(ctx);

	if( outChanged ) *outChanged = changed;
	if( outAdded ) *outAdded = addedFunctions.GetLength() + addedGlobals.GetLength();
	return asSUCCESS;
}

// interface
int asHotSwapModule(asIScriptModule *target, asIScriptModule *rebuilt, asUINT *outChangedFunctions, asUINT *outAddedEntities)
{
	if( outChangedFunctions ) *outChangedFunctions = 0;
	if( outAddedEntities ) *outAddedEntities = 0;

	asCModule *dst = static_cast<asCModule*>(target);
	asCModule *src = static_cast<asCModule*>(rebuilt);
	if( dst == 0 || src == 0 || src == dst || src->m_engine != dst->m_engine || src->m_builder )
		return asINVALID_ARG;

	// Its initialized variables would leak, the adopted ones are initialized by the swap
	if( src->m_isGlobalVarInitialized )
		return asINVALID_ARG;

	// Only the running context is checked, a suspended one resuming in replaced bytecode isn't supported
	asIScriptContext *active = asGetActiveContext();
	if( active && active->GetEngine() == dst->m_engine )
		return asCONTEXT_ACTIVE;

	asCHotSwap swap(dst, src);
	return swap.Run(outChangedFunctions, outAddedEntities);
}

END_AS_NAMESPACE

#else

BEGIN_AS_NAMESPACE

// interface
int asHotSwapModule(asIScriptModule *, asIScriptModule *, asUINT *outChangedFunctions, asUINT *outAddedEntities)
{
	if( outChangedFunctions ) *outChangedFunctions = 0;
	if( outAddedEntities ) *outAddedEntities = 0;
	return asNOT_SUPPORTED;
}

END_AS_NAMESPACE

#endif
