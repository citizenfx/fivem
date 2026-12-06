#include "StdInc.h"
#include "ComponentLoader.h"
#include <om/OMComponent.h>
#include <CoreConsole.h>

// FatalErrorRealV / FatalErrorNoExceptRealV come from the shared Error.obj
// (code/client/shared/Error.cpp) that every component links — defining our own
// here duplicates them (LNK2005). The earlier hand-written stubs were never
// actually built in this tree (the DLL was an inherited prebuilt binary).

class EXPORTED_TYPE ComponentInstance : public OMComponentBase<Component>
{
public:
	bool Initialize() override
	{
		InitFunctionBase::RunAll();
		return true;
	}

	bool DoGameLoad(void* module) override
	{
		HookFunction::RunAll();
		return true;
	}

	bool Shutdown() override
	{
		return true;
	}
};

extern "C" DLL_EXPORT Component* CreateComponent()
{
	return new ComponentInstance();
}

OMComponentBaseImpl* OMComponentBaseImpl::ms_instance;
