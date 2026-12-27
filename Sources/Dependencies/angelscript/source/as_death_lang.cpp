/*
   Death™: language extensions of the fork, not a part of AngelScript

   Format strings f"text {expr}" and f"""text {expr}""": the tokenizer scans one as a single token, the parser splits
   its text into the literal parts and the fields, and the compiler appends them all to one temporary string.
   {expr=} also writes the text of the expression, {expr:spec} formats the value with format(value, "spec").

   Mixin functions (asEP_ALLOW_MIXIN_FUNCTIONS): `mixin void f(T@ self, ...)` is called as obj.f(...) when the type
   of obj has no member f.

   Limits of a build (asSetBuildLimits()): every function that calls itself for the nested parts of a script checks how
   much of the stack is already taken, and how long the build takes.

   Upstream files only call these and declare them, the calls are marked "Death™" there.
*/

#include "as_config.h"
#include "as_scriptengine.h"
#include "as_tokenizer.h"
#include "as_tokendef.h"
#include "../include/angelscript_death.h"

BEGIN_AS_NAMESPACE

int asSetBuildLimits(asIScriptEngine *engine, asUINT maxStackSize, asSTOPBUILDFUNC_t shouldStop, void *param)
{
	if( engine == 0 )
		return asINVALID_ARG;

	asCScriptEngine *e = reinterpret_cast<asCScriptEngine*>(engine);
	e->buildMaxStackSize    = maxStackSize;
	e->buildShouldStop      = shouldStop;
	e->buildShouldStopParam = param;
	return asSUCCESS;
}

// The fields of a format string may hold strings, comments and braces of their own, also used without the compiler
size_t asCTokenizer::ScanFormatString(const char *source, size_t sourceLength) const
{
	bool heredoc = (sourceLength >= 7 && source[2] == '"' && source[3] == '"');
	size_t n = (heredoc ? 4 : 2);
	int depth = 0;
	while( n < sourceLength )
	{
		char c = source[n];
		if( depth == 0 )
		{
			if( heredoc )
			{
				if( c == '"' && n + 2 < sourceLength && source[n + 1] == '"' && source[n + 2] == '"' )
					return n + 3;
			}
			else
			{
				if( c == '\\' )
				{
					n += 2;
					continue;
				}
				if( c == '"' )
					return n + 1;
			}

			if( c == '{' )
			{
				if( n + 1 < sourceLength && source[n + 1] == '{' )
				{
					n += 2;
					continue;
				}
				depth = 1;
			}
			n++;
			continue;
		}

		bool isPrefixed = (c == 'f' && n + 1 < sourceLength && source[n + 1] == '"' &&
			!((source[n - 1] >= 'a' && source[n - 1] <= 'z') || (source[n - 1] >= 'A' && source[n - 1] <= 'Z') ||
			  (source[n - 1] >= '0' && source[n - 1] <= '9') || source[n - 1] == '_'));
		size_t length;
		eTokenType type;
		if( c == '"' || c == '\'' || isPrefixed )
		{
			IsConstant(&source[n], sourceLength - n, length, type);
			if( type == ttNonTerminatedStringConstant )
				return 0;
			n += length;
			continue;
		}
		if( c == '/' && IsComment(&source[n], sourceLength - n, length, type) )
		{
			n += length;
			continue;
		}

		if( c == '{' )
			depth++;
		else if( c == '}' )
			depth--;
		n++;
	}

	return 0;
}

END_AS_NAMESPACE

#ifndef AS_NO_COMPILER

#include "as_parser.h"
#include "as_compiler.h"
#include "as_builder.h"
#include "as_scriptfunction.h"
#include "as_objecttype.h"
#include "as_texts.h"

#define TXT_FORMAT_STRING_UNMATCHED_BRACE  "Single '}' in a format string, use '}}' to write a brace"
#define TXT_FORMAT_STRING_EMPTY_FIELD      "Empty field in a format string, use '{{' to write a brace"
#define TXT_FORMAT_STRING_NO_FORMAT_s      "No function '%s' to format the value with, a format specification needs one"

BEGIN_AS_NAMESPACE

// See asSetBuildLimits(), the stack is measured from the place where the build started
bool asCBuilder::IsTooDeep() const
{
	char top = 0;
	asPWORD here = asPWORD(&top);
	asPWORD size = (here < stackBase ? stackBase - here : here - stackBase);
	return (engine->buildMaxStackSize != 0 && size > engine->buildMaxStackSize);
}

// Once it returns true, everything that is left is skipped and the build fails
bool asCBuilder::IsStopped()
{
	// Reporting of errors is slow, and nobody reads that many of them
	enum { MaxErrors = 1000 };

	if( !isStopped && engine->buildShouldStop && (numErrors >= MaxErrors || engine->buildShouldStop(engine->buildShouldStopParam)) )
		isStopped = true;

	// The error is written only once at the end
	if( isStopped )
		numErrors++;
	return isStopped;
}

bool asCParser::IsOverLimit()
{
	if( builder->IsTooDeep() )
	{
		sToken t;
		GetToken(&t);
		Error(TXT_NESTED_TOO_DEEP, &t);
		return true;
	}
	if( builder->IsStopped() )
	{
		isSyntaxError     = true;
		errorWhileParsing = true;
		return true;
	}
	return false;
}

bool asCCompiler::IsOverLimit(asCScriptNode *node)
{
	if( builder->IsTooDeep() )
	{
		Error(TXT_NESTED_TOO_DEEP, node);
		return true;
	}
	if( builder->IsStopped() )
	{
		hasCompileErrors = true;
		return true;
	}
	return false;
}

// The function that formats a field with a specification, or of a type that isn't a primitive nor a string
static const char *const FORMAT_FUNCTION_NAME = "format";

// f"text {expr}", {expr=} also writes the text of the expression, {expr:spec} calls format(expr, "spec")
// BNF:17: FORMATSTRING  ::= 'f' STRING                               // single token, the fields are parsed from its text
// BNF:17: FORMATFIELD   ::= '{' CONDITION '='? (':' [^}]*)? '}'
asCScriptNode *asCParser::ParseFormatString()
{
	asCScriptNode *node = CreateNode(snFormatString);
	if( node == 0 ) return 0;

	sToken t;
	GetToken(&t);
	if( t.type != ttFormatStringConstant )
	{
		Error(TXT_EXPECTED_STRING, &t);
		Error(InsteadFound(t), &t);
		return node;
	}

	node->SetToken(&t);
	node->UpdateSourcePos(t.pos, t.length);

	const char *code = script->code;
	bool heredoc = (t.length >= 7 && code[t.pos + 2] == '"' && code[t.pos + 3] == '"');
	eTokenType textKind = (heredoc ? ttHeredocStringConstant : ttStringConstant);
	size_t end = t.pos + t.length - (heredoc ? 3 : 1);
	size_t textStart = t.pos + (heredoc ? 4 : 2);
	size_t n = textStart;
	bool failed = false;
	while( n < end )
	{
		char c = code[n];
		if( c == '\\' && !heredoc )
		{
			n += 2;
			continue;
		}
		if( (c == '{' || c == '}') && n + 1 < end && code[n + 1] == c )
		{
			n += 2;
			continue;
		}
		if( c == '}' )
		{
			sToken brace;
			brace.type = ttEndStatementBlock;
			brace.pos = n;
			brace.length = 1;
			Error(TXT_FORMAT_STRING_UNMATCHED_BRACE, &brace);
			failed = true;
			break;
		}
		if( c != '{' )
		{
			n++;
			continue;
		}

		AddFormatStringText(node, textStart, n - textStart, textKind);

		asCScriptNode *field = CreateNode(snFormatField);
		if( field == 0 )
		{
			failed = true;
			break;
		}
		field->UpdateSourcePos(n, 1);

		SetPos(n + 1);
		sToken first;
		GetToken(&first);
		RewindTo(&first);
		if( first.type == ttEndStatementBlock || first.type == ttColon || first.type == ttAssignment )
		{
			node->AddChildLast(field);
			Error(TXT_FORMAT_STRING_EMPTY_FIELD, &first);
			failed = true;
			break;
		}

		field->AddChildLast(ParseCondition());
		if( isSyntaxError )
		{
			node->AddChildLast(field);
			failed = true;
			break;
		}

		sToken next;
		GetToken(&next);
		bool hasExprText = (next.type == ttAssignment);
		if( hasExprText )
		{
			// The text of the field up to the next token, as it's written
			sToken after;
			GetToken(&after);
			RewindTo(&after);
			AddFormatStringText(node, n + 1, after.pos - (n + 1), ttFormatStringConstant);
			GetToken(&next);
		}

		if( next.type == ttColon )
		{
			size_t specStart = next.pos + 1;
			size_t specEnd = specStart;
			while( specEnd < end && code[specEnd] != '}' )
				specEnd++;

			asCScriptNode *spec = CreateNode(snConstant);
			if( spec == 0 )
			{
				node->AddChildLast(field);
				failed = true;
				break;
			}
			spec->tokenType = ttFormatStringConstant;
			spec->tokenPos = specStart;
			spec->tokenLength = specEnd - specStart;
			field->AddChildLast(spec);
			n = specEnd + 1;
		}
		else if( next.type == ttEndStatementBlock )
			n = next.pos + 1;
		else
		{
			node->AddChildLast(field);
			const char *tokens[] = { "}", ":", "=" };
			Error(ExpectedOneOf(tokens, hasExprText ? 2 : 3), &next);
			Error(InsteadFound(next), &next);
			failed = true;
			break;
		}

		if( n > end )
		{
			node->AddChildLast(field);
			Error(ExpectedToken("}"), &next);
			failed = true;
			break;
		}

		field->UpdateSourcePos(n - 1, 1);
		node->AddChildLast(field);
		textStart = n;
	}

	if( !failed )
		AddFormatStringText(node, textStart, end - textStart, textKind);

	// Continue after the whole format string, also after an error, so the recovery doesn't parse its text as code
	SetPos(t.pos + t.length);

	return node;
}

// A part of the text of a format string, kind is ttFormatStringConstant for text taken as it's written
void asCParser::AddFormatStringText(asCScriptNode *node, size_t pos, size_t length, eTokenType kind)
{
	if( length == 0 ) return;

	asCScriptNode *text = CreateNode(snConstant);
	if( text == 0 ) return;
	text->tokenType = kind;
	text->tokenPos = pos;
	text->tokenLength = length;
	node->AddChildLast(text);
}

// 'mixin' starts a mixin function if the application allows them and no class follows
bool asCParser::IsMixinFunctionDecl()
{
	if( !engine->ep.allowMixinFunctions )
		return false;

	sToken start, t;
	GetToken(&start);
	t = start;
	while( t.type != ttMixin && t.type != ttEnd )
		GetToken(&t);
	GetToken(&t);
	while( IdentifierIs(t, SHARED_TOKEN) || IdentifierIs(t, ABSTRACT_TOKEN) || IdentifierIs(t, FINAL_TOKEN) || IdentifierIs(t, EXTERNAL_TOKEN) )
		GetToken(&t);
	RewindTo(&start);

	return t.type != ttClass;
}

// Whether the first or the last line of a part of a heredoc string holds only whitespace
static bool IsBlankHeredocLine(const char *text, size_t length, bool firstLine)
{
	for( size_t n = 0; n < length; n++ )
	{
		char c = text[firstLine ? n : length - 1 - n];
		if( c == '\n' )
			return true;
		if( c != ' ' && c != '\t' && c != '\r' )
			return false;
	}
	return false;
}

// f"..." appends its parts to one temporary string, fields with a spec or of other types go through format()
int asCCompiler::CompileFormatString(asCScriptNode *node, asCExprContext *ctx)
{
	if( engine->stringFactory == 0 )
	{
		Error(TXT_STRINGS_NOT_RECOGNIZED, node);
		ctx->type.SetDummy();
		return -1;
	}

	asCScriptNode *part = node->firstChild;
	while( part && part->nodeType != snFormatField )
		part = part->next;

	// Only text, the same as a string constant
	if( part == 0 )
		return CompileFormatStringText(node->firstChild ? GetFormatStringText(node->firstChild, false, false) : asCString(), node, ctx);

	// The first and the last line of a heredoc string are removed by the same rules as without fields
	bool heredoc = (node->tokenLength >= 7 && script->code[node->tokenPos + 2] == '"' && script->code[node->tokenPos + 3] == '"');
	bool trimFirst = false, trimLast = false;
	if( heredoc && engine->ep.heredocTrimMode != 0 )
	{
		asCScriptNode *first = node->firstChild, *last = node->lastChild;
		trimFirst = (first->nodeType == snConstant && first->tokenType == ttHeredocStringConstant &&
			IsBlankHeredocLine(&script->code[first->tokenPos], first->tokenLength, true));
		trimLast = ((trimFirst || engine->ep.heredocTrimMode == 2) && last->nodeType == snConstant && last->tokenType == ttHeredocStringConstant &&
			IsBlankHeredocLine(&script->code[last->tokenPos], last->tokenLength, false));
	}

	// The parts are appended with opAddAssign if the string type can append a string, else they're concatenated
	asCObjectType *strType = CastToObjectType(engine->stringType.GetTypeInfo());
	bool canAppend = false;
	if( strType && (strType->flags & asOBJ_VALUE) && (strType->beh.copyconstruct || (strType->beh.construct && strType->beh.copy)) )
	{
		for( asUINT n = 0; n < strType->methods.GetLength() && !canAppend; n++ )
		{
			asCScriptFunction *func = engine->scriptFunctions[strType->methods[n]];
			canAppend = (func->name == "opAddAssign" && !func->IsReadOnly() && func->parameterTypes.GetLength() == 1 &&
				func->parameterTypes[0].GetTypeInfo() == strType && !func->parameterTypes[0].IsObjectHandle() &&
				func->inOutFlags[0] != asTM_OUTREF);
		}
	}

	// The result starts with the text before the first field
	asCExprContext result(engine);
	asCString text;
	for( part = node->firstChild; part->nodeType == snConstant; part = part->next )
		text += GetFormatStringText(part, trimFirst && part == node->firstChild, false);
	int r = CompileFormatStringText(text, node, &result);
	int var = -1;
	if( r >= 0 && canAppend )
	{
		PrepareTemporaryVariable(node, &result, false, true);
		result.bc.Instr(asBC_PopPtr);
		var = result.type.stackOffset;
	}
	text = "";

	bool afterField = false;
	for( ; part && r >= 0; part = part->next )
	{
		if( part->nodeType == snConstant )
		{
			text += GetFormatStringText(part, false, trimLast && part == node->lastChild);
			continue;
		}

		if( text.GetLength() > 0 )
		{
			asCExprContext textCtx(engine);
			r = CompileFormatStringText(text, part, &textCtx);
			if( r >= 0 )
				r = CompileFormatStringAppend(part, &textCtx, &result, var, afterField);
			text = "";
			if( r < 0 )
				break;
		}

		asCScriptNode *exprNode = part->firstChild;
		asCExprContext value(engine);
		value.exprNode = exprNode;
		r = CompileCondition(exprNode, &value);
		if( r >= 0 )
			r = ProcessPropertyGetAccessor(&value, exprNode);
		if( r < 0 )
			break;

		asCDataType &dt = value.type.dataType;
		bool isString = (dt.GetTypeInfo() && dt.GetTypeInfo() == engine->stringType.GetTypeInfo() && !dt.IsObjectHandle());
		if( exprNode->next || (!dt.IsPrimitive() && !isString) )
		{
			asCExprContext formatted(engine);
			r = CompileFormatCall(part, exprNode->next, &value, &formatted);
			if( r >= 0 )
				r = CompileFormatStringAppend(part, &formatted, &result, var, afterField);
		}
		else
			r = CompileFormatStringAppend(part, &value, &result, var, afterField);
		afterField = true;
	}

	if( r >= 0 && text.GetLength() > 0 )
	{
		asCExprContext textCtx(engine);
		r = CompileFormatStringText(text, node, &textCtx);
		if( r >= 0 )
			r = CompileFormatStringAppend(node, &textCtx, &result, var, afterField);
	}

	if( r < 0 )
	{
		ctx->type.SetDummy();
		return -1;
	}

	// The value of the expression is the temporary string
	if( var >= 0 )
		result.bc.InstrSHORT(asBC_PSF, (short)var);
	MergeExprBytecodeAndType(ctx, &result);
	return 0;
}

// A part of a format string as a string constant
int asCCompiler::CompileFormatStringText(const asCString &str, asCScriptNode *node, asCExprContext *ctx)
{
	void *strPtr = const_cast<void*>(engine->stringFactory->GetStringConstant(str.AddressOf(), (asUINT)str.GetLength()));
	if( strPtr == 0 )
	{
		Error(TXT_NULL_POINTER_ACCESS, node);
		ctx->type.SetDummy();
		return -1;
	}

	usedStringConstants.PushLast(strPtr);
	ctx->bc.InstrPTR(asBC_PGA, strPtr);
	ctx->type.Set(engine->stringType);
	ctx->type.isConstant = true;
	ctx->type.isRefSafe = true;
	return 0;
}

// Appends a part to the temporary string var, or to the concatenation so far if var is negative
int asCCompiler::CompileFormatStringAppend(asCScriptNode *node, asCExprContext *value, asCExprContext *result, int var, bool afterField)
{
	if( var < 0 )
	{
		asCExprContext sum(engine);
		int r = CompileOperator(node, result, value, &sum, ttPlus);
		result->Clear();
		MergeExprBytecodeAndType(result, &sum);
		return r;
	}

	// The variable isn't marked as temporary here, so the call doesn't release it
	asCExprContext self(engine);
	self.bc.InstrSHORT(asBC_PSF, (short)var);
	self.type.SetVariable(asCDataType::CreateType(engine->stringType.GetTypeInfo(), false), var, false);
	self.type.dataType.MakeReference(IsVariableOnHeap(var));

	asCExprContext call(engine);
	int r = CompileOverloadedDualOperator2(node, "opAddAssign", &self, value, false, &call);
	if( r == 0 )
	{
		// No opAddAssign takes it, so "" + value, with errors naming the same types as a concatenation would
		asCExprContext empty(engine), converted(engine);
		r = CompileFormatStringText(asCString(), node, &empty);
		if( r >= 0 && afterField )
			PrepareTemporaryVariable(node, &empty, false, true);
		if( r >= 0 )
			r = CompileOperator(node, &empty, value, &converted, ttPlus);
		if( r >= 0 )
			r = CompileOverloadedDualOperator2(node, "opAddAssign", &self, &converted, false, &call);
		if( r == 0 )
		{
			asCString msg;
			msg.Format(TXT_NO_MATCHING_OP_FOUND_FOR_TYPES_s_AND_s, self.type.dataType.Format(outFunc->nameSpace).AddressOf(), converted.type.dataType.Format(outFunc->nameSpace).AddressOf());
			Error(msg, node);
			r = -1;
		}
	}
	if( r < 0 )
		return -1;

	// The returned reference isn't used, as in an expression statement
	if( !call.type.dataType.IsPrimitive() )
		call.bc.Instr(asBC_PopPtr);
	ReleaseTemporaryVariable(call.type, &call.bc);
	ProcessDeferredParams(&call);
	MergeExprBytecode(result, &call);
	return 0;
}

// format(value, "spec"), declared by the application or by the script for the type of the value
int asCCompiler::CompileFormatCall(asCScriptNode *field, asCScriptNode *specNode, asCExprContext *value, asCExprContext *ctx)
{
	asCArray<int> funcs;
	builder->GetFunctionDescriptions(FORMAT_FUNCTION_NAME, funcs, engine->nameSpaces[0]);
	if( funcs.GetLength() == 0 )
	{
		asCString msg;
		msg.Format(TXT_FORMAT_STRING_NO_FORMAT_s, FORMAT_FUNCTION_NAME);
		Error(msg, field);
		return -1;
	}

	asCArray<asCExprContext*> args;
	asCExprContext *valueArg = asNEW(asCExprContext)(engine);
	MergeExprBytecodeAndType(valueArg, value);
	valueArg->exprNode = value->exprNode;
	args.PushLast(valueArg);

	asCExprContext *specArg = asNEW(asCExprContext)(engine);
	args.PushLast(specArg);
	int r = CompileFormatStringText(specNode ? GetFormatStringText(specNode, false, false) : asCString(), field, specArg);

	asCArray<asSNamedArgument> namedArgs;
	if( r >= 0 )
	{
		MatchFunctions(funcs, args, field, FORMAT_FUNCTION_NAME, &namedArgs, 0, false, false, true, "");
		if( funcs.GetLength() == 1 )
		{
			r = CompileDefaultAndNamedArgs(field, args, funcs[0], 0, &namedArgs);
			if( r == asSUCCESS )
				r = MakeFunctionCall(ctx, funcs[0], 0, args, field);
		}
		else
			r = -1;
	}

	for( asUINT n = 0; n < args.GetLength(); n++ )
		if( args[n] )
			asDELETE(args[n], asCExprContext);

	return (r < 0 ? -1 : 0);
}

// The text of a literal part of a format string as it will be in the string
asCString asCCompiler::GetFormatStringText(asCScriptNode *part, bool trimFirstLine, bool trimLastLine)
{
	asCString str(&script->code[part->tokenPos], part->tokenLength);

	// The text of a field before '=' and a specification are taken as they're written
	if( part->tokenType == ttFormatStringConstant )
	{
		ProcessStringConstant(str, part, false);
		return str;
	}

	// {{ and }} are single braces
	asCString text;
	for( asUINT n = 0; n < str.GetLength(); n++ )
	{
		text += str[n];
		if( (str[n] == '{' || str[n] == '}') && n + 1 < str.GetLength() && str[n + 1] == str[n] )
			n++;
	}

	if( part->tokenType == ttHeredocStringConstant )
	{
		// The whole string without fields, exactly as a heredoc string
		if( part->prev == 0 && part->next == 0 )
		{
			ProcessHeredocStringConstant(text, part);
			return text;
		}

		asUINT start = 0, end = (asUINT)text.GetLength();
		if( trimFirstLine )
		{
			while( start < end && text[start] != '\n' )
				start++;
			if( start < end )
				start++;
		}
		if( trimLastLine )
		{
			while( end > start && text[end - 1] != '\n' )
				end--;
		}
		asCString trimmed = text.SubString(start, end - start);
		ProcessStringConstant(trimmed, part, false);
		return trimmed;
	}

	if( !engine->ep.allowMultilineStrings )
	{
		for( asUINT n = 0; n < text.GetLength(); n++ )
		{
			if( text[n] == '\n' )
			{
				Error(TXT_MULTILINE_STRINGS_NOT_ALLOWED, part);
				break;
			}
		}
	}

	ProcessStringConstant(text, part);
	return text;
}

// obj.f(args) as the mixin f(obj, args); 0 if there's no such mixin, 1 if compiled, negative on error
int asCCompiler::CompileMixinCall(asCScriptNode *node, const asCString &name, asCObjectType *objectType, asCExprContext *ctx)
{
	// Namespaces are searched as for global functions in SymbolLookup()
	asCArray<int> funcs;
	asCArray<asSNameSpace*> visited, pending = m_namespaceVisibility;
	asSNameSpace *ns = DetermineNameSpace("");
	asSNameSpace *parent = engine->GetParentNameSpace(ns);
	while( ns )
	{
		if( !visited.Exists(ns) )
		{
			visited.PushLast(ns);
			asCArray<int> candidates;
			builder->GetFunctionDescriptions(name.AddressOf(), candidates, ns);
			for( asUINT c = 0; c < candidates.GetLength(); c++ )
			{
				asCScriptFunction *func = builder->GetFunctionDescription(candidates[c]);
				if( !func->IsMixin() || func->parameterTypes.GetLength() == 0 )
					continue;
				asCTypeInfo *selfType = func->parameterTypes[0].GetTypeInfo();
				if( selfType && (selfType == objectType || objectType->DerivesFrom(selfType) || objectType->Implements(selfType)) )
					funcs.PushLast(candidates[c]);
			}
		}

		builder->AddVisibleNamespaces(ns, visited, pending);
		ns = builder->FindNextVisibleNamespace(visited, pending, parent);
		if( ns == parent )
		{
			if( funcs.GetLength() > 0 )
				break;
			parent = engine->GetParentNameSpace(ns);
		}
	}
	if( funcs.GetLength() == 0 )
		return 0;

	asCArray<asCExprContext*> parsedArgs;
	asCArray<asSNamedArgument> namedArgs;
	int r = CompileArgumentList(node->lastChild, parsedArgs, namedArgs);

	asCArray<asCExprContext*> args;
	asCExprContext *self = asNEW(asCExprContext)(engine);
	MergeExprBytecodeAndType(self, ctx);
	self->exprNode = ctx->exprNode;
	ctx->Clear();
	args.PushLast(self);
	for( asUINT n = 0; n < parsedArgs.GetLength(); n++ )
		args.PushLast(parsedArgs[n]);

	if( r >= 0 )
	{
		MatchFunctions(funcs, args, node, name.AddressOf(), &namedArgs, 0, false, false, true, "");
		if( funcs.GetLength() == 1 )
		{
			r = CompileDefaultAndNamedArgs(node, args, funcs[0], 0, &namedArgs);
			if( r == asSUCCESS )
				r = MakeFunctionCall(ctx, funcs[0], 0, args, node);
		}
		else
			r = -1;
	}

	for( asUINT n = 0; n < args.GetLength(); n++ )
		if( args[n] )
			asDELETE(args[n], asCExprContext);
	for( asUINT n = 0; n < namedArgs.GetLength(); n++ )
		if( namedArgs[n].ctx )
			asDELETE(namedArgs[n].ctx, asCExprContext);

	if( r < 0 )
	{
		ctx->type.SetDummy();
		return -1;
	}
	return 1;
}

END_AS_NAMESPACE

#endif
