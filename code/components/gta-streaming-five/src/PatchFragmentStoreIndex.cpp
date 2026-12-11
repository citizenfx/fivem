#include <StdInc.h>
#include <Hooking.h>

static HookFunction hookFunction([]()
{
	// GH-3812
	auto matches = hook::pattern("41 0F B7 00 41 C6 42 60 01 41 89 42 64");

	if (matches.size() == 1)
	{
		hook::put<uint32_t>(matches.get_first<uint8_t>(), 0x90008B41); // mov eax, dword ptr [r8]; nop
	}
});
