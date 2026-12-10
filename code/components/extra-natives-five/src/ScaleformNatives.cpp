#include <StdInc.h>
#include <Hooking.h>

#include <ScriptEngine.h>

// GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING cuts strings to 63 characters, although the game stores the whole
// string: its reader copies the stored value into a static 64-byte buffer, and the native copies the reader's result
// into another one. The reader gets a buffer that fits any stored string, as the stored length is 16-bit, and
// GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING_FULL returns it. The existing native still returns 63 characters.
static const char* (*g_getReturnValueString)(int returnValueId);

static void EnlargeReturnValueStringBuffer()
{
	constexpr uint32_t kBufferSize = 0x10000;

	auto find = [](std::string_view bytes, ptrdiff_t offset) -> char*
	{
		auto pattern = hook::pattern(bytes);
		return (pattern.size() == 1) ? pattern.get(0).get<char>(offset) : nullptr;
	};

	char* reader = find("48 89 5C 24 08 48 89 74 24 18 48 89 7C 24 20 55 41 56 41 57 48 8B EC 48 83 EC 40 33 DB 4C 8D 3D ? ? ? ? 49 8B C7 88 1D", 0);

	// Each points at the 32-bit displacement of a reader instruction that addresses its buffer.
	char* clear = reader ? reader + 41 : nullptr; // mov byte ptr [buffer], bl
	char* copy = find("48 8D 55 28 48 8D 0D ? ? ? ? 41 B8 40 00 00 00 E8", 7); // lea rcx, [buffer]; mov r8d, 40h
	char* result = find("48 8D 05 ? ? ? ? 48 83 C4 40 41 5F 41 5E 5D C3", 3); // lea rax, [buffer]

	if (!clear || !copy || !result)
	{
		return;
	}

	char* oldBuffer = hook::get_address<char*>(copy);
	if (hook::get_address<char*>(clear) != oldBuffer || hook::get_address<char*>(result) != oldBuffer)
	{
		return;
	}

	char* buffer = static_cast<char*>(hook::AllocateStubMemory(kBufferSize));
	for (char* displacement : { clear, copy, result })
	{
		hook::put<int32_t>(displacement, static_cast<int32_t>(buffer - (displacement + 4)));
	}

	hook::put<uint32_t>(copy + 6, kBufferSize);

	g_getReturnValueString = reinterpret_cast<decltype(g_getReturnValueString)>(reader);
}

static HookFunction hookFunction([]()
{
	EnlargeReturnValueStringBuffer();

	fx::ScriptEngine::RegisterNativeHandler("GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING_FULL", [](fx::ScriptContext& context)
	{
		if (g_getReturnValueString)
		{
			context.SetResult<const char*>(g_getReturnValueString(context.GetArgument<int>(0)));
			return;
		}

		// The reader could not be found on this game build, so answer as the existing native does.
		constexpr uint64_t GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING = 0xE1E258829A885245;
		static auto getReturnValueString = fx::ScriptEngine::GetNativeHandler(GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING);
		getReturnValueString(context);
	});
});
