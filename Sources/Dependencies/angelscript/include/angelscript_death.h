// Death™: public API of the fork, kept out of angelscript.h

#ifndef ANGELSCRIPT_DEATH_H
#define ANGELSCRIPT_DEATH_H

#include "angelscript.h"

BEGIN_AS_NAMESPACE

// Makes the functions of target run the code of rebuilt (the same script built again, its globals not initialized);
// asNOT_SUPPORTED if the types differ (nothing is changed then), asCONTEXT_ACTIVE inside a running script
AS_API int asHotSwapModule(asIScriptModule *target, asIScriptModule *rebuilt, asUINT *outChangedFunctions = 0, asUINT *outAddedEntities = 0);

END_AS_NAMESPACE

#endif
