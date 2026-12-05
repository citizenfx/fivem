#include "StdInc.h"

#include <jitasm.h>
#include <Hooking.h>
#include <Hooking.Patterns.h>

namespace
{
constexpr int32_t kMaxExpressionMods = 5;

struct ExpressionModsStub : jitasm::Frontend
{
	uintptr_t contAddr = 0;
	uintptr_t skipAddr = 0;

	void Init(uintptr_t cont, uintptr_t skip)
	{
		contAddr = cont;
		skipAddr = skip;
	}

	void JumpTo(uintptr_t target)
	{
		lea(rsp, qword_ptr[rsp - 8]);
		mov(dword_ptr[rsp], static_cast<int32_t>(target & 0xFFFFFFFFu));
		mov(dword_ptr[rsp + 4], static_cast<int32_t>(target >> 32));
		ret();
	}
};

struct PropExpressionStub : ExpressionModsStub
{
	void InternalMain() override
	{
		mov(ecx, dword_ptr[rdi + 0x10]);
		cmp(ecx, kMaxExpressionMods);
		jae("skip");
		mov(esi, r10d);
		movss(xmm6, dword_ptr[rax + rcx * 4]);
		JumpTo(contAddr);

		L("skip");
		JumpTo(skipAddr);
	}
};

struct CompExpressionStub : ExpressionModsStub
{
	void InternalMain() override
	{
		mov(eax, dword_ptr[rdi + 0x10]);
		cmp(eax, kMaxExpressionMods);
		jae("skip");
		mov(esi, r10d);
		movss(xmm6, dword_ptr[rcx + rax * 4]);
		JumpTo(contAddr);

		L("skip");
		JumpTo(skipAddr);
	}
};
}

static HookFunction hookFunction([]()
{
	{
		auto pattern = hook::pattern("48 85 C0 0F 84 ? ? ? ? 8B 4F 10 41 8B F2 F3 0F 10 34 88 66 44 3B 57 20");
		if (pattern.size() == 1)
		{
			auto* loc = pattern.get(0).get<uint8_t>();
			const int32_t rel = *reinterpret_cast<const int32_t*>(loc + 5);
			const uintptr_t skipTarget = reinterpret_cast<uintptr_t>(loc + 9 + rel);
			const uintptr_t contTarget = reinterpret_cast<uintptr_t>(loc + 20);

			static PropExpressionStub propExprStub;
			propExprStub.Init(contTarget, skipTarget);
			hook::nop(loc + 9, 11);
			hook::jump_rcx(loc + 9, propExprStub.GetCode());
		}
	}

	{
		auto pattern = hook::pattern("48 85 C9 0F 84 ? ? ? ? 8B 47 10 41 8B F2 F3 0F 10 34 81 66 44 3B 57 20");
		if (pattern.size() == 1)
		{
			auto* loc = pattern.get(0).get<uint8_t>();
			const int32_t rel = *reinterpret_cast<const int32_t*>(loc + 5);
			const uintptr_t skipTarget = reinterpret_cast<uintptr_t>(loc + 9 + rel);
			const uintptr_t contTarget = reinterpret_cast<uintptr_t>(loc + 20);

			static CompExpressionStub compExprStub;
			compExprStub.Init(contTarget, skipTarget);
			hook::nop(loc + 9, 11);
			hook::jump(loc + 9, compExprStub.GetCode());
		}
	}
});
