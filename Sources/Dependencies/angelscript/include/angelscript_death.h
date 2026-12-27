// Death™: public API of the fork, kept out of angelscript.h

#ifndef ANGELSCRIPT_DEATH_H
#define ANGELSCRIPT_DEATH_H

#include "angelscript.h"

// Commit of https://github.com/anjo76/angelscript the fork is based on (master, 2026-12-23), change it when a newer one is
// merged. The sources were first imported from a4a4eb80eb815d44bf0bca479913c735b8ee268a (2.39.0 WIP, 2026-10-26).
#define ANGELSCRIPT_UPSTREAM_COMMIT "33c8932f4e9b7690d6af0ab26bd1f077e3d2e75a"

BEGIN_AS_NAMESPACE

// Makes the functions of target run the code of rebuilt (the same script built again, its globals not initialized);
// asNOT_SUPPORTED if the types differ (nothing is changed then), asCONTEXT_ACTIVE inside a running script
AS_API int asHotSwapModule(asIScriptModule *target, asIScriptModule *rebuilt, asUINT *outChangedFunctions = 0, asUINT *outAddedEntities = 0);

// Call of a function of the application from a script, see asSetSystemCallHook()
struct asSSystemCall
{
	asIScriptFunction *function;
	// Object of a method, 0 for a function
	void              *object;
	// Parameters as the script has them on its stack, a pointer takes AS_PTR_SIZE of them
	asDWORD           *args;
	// What a skipped function returns, or the address of what a called one returned: a value (the first eight bytes),
	// an object handle or a reference
	asQWORD            result;
};

enum asESystemCallAction
{
	// Call the function
	asSYSTEMCALL_RUN  = 0,
	// Don't call it, the script goes on with asSSystemCall::result
	asSYSTEMCALL_SKIP = 1,
	// Don't call it and raise an exception in the script
	asSYSTEMCALL_FAIL = 2
};

typedef asESystemCallAction (*asSYSTEMCALLBEFOREFUNC_t)(asIScriptContext *ctx, asSSystemCall *call, void *param);
typedef void (*asSYSTEMCALLAFTERFUNC_t)(asIScriptContext *ctx, const asSSystemCall *call, void *param);

// Sets functions called before and after every function of the application the context calls, 0 for none. It stays set
// when the context is prepared again. A function that returns an object by value or that has the generic calling
// convention can't be skipped, it fails then.
AS_API int asSetSystemCallHook(asIScriptContext *ctx, asSYSTEMCALLBEFOREFUNC_t before, asSYSTEMCALLAFTERFUNC_t after, void *param);

// Called from time to time while a script is being built, returns true if the build should be stopped
typedef bool (*asSTOPBUILDFUNC_t)(void *param);

// Limits all builds of the engine, because even a short script can take forever to compile or exhaust the stack. When it
// reaches one, the build fails with an error. maxStackSize is the number of bytes of the stack the build can take, 0 for
// no limit - functions called between two places where it's checked need some more. shouldStop can be 0, otherwise the
// build is also stopped after too many errors.
AS_API int asSetBuildLimits(asIScriptEngine *engine, asUINT maxStackSize, asSTOPBUILDFUNC_t shouldStop, void *param);

END_AS_NAMESPACE

#endif
