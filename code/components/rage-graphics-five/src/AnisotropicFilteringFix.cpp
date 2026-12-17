/*
 * This file is part of the Cfx project - https://cfx.re/
 *
 * See LICENSE in the root of the source tree for information
 * regarding licensing.
 */

#include <StdInc.h>
#include <Hooking.h>

#include <CoreConsole.h>

#include <d3d11.h>

#include <algorithm>
#include <atomic>

// rage only applies the anisotropic filtering setting to its own copy of a sampler state, the D3D11 object
// is created from the shader's description (MaxAnisotropy 1 on PC) so the setting has no effect until it's changed
using CreateSamplerStateFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device* self, const D3D11_SAMPLER_DESC* desc, ID3D11SamplerState** samplerState);

static constexpr size_t kCreateSamplerStateIndex = 23;

// rage::grcStateBlock uOverrideAnisotropic
static const volatile uint32_t* g_anisotropyOverride;

static CreateSamplerStateFn g_origCreateSamplerState;
static std::atomic<ID3D11Device*> g_gameDevice;
static bool g_fixEnabled = true;

static HRESULT STDMETHODCALLTYPE CreateSamplerStateHook(ID3D11Device* self, const D3D11_SAMPLER_DESC* desc, ID3D11SamplerState** samplerState)
{
	if (desc && g_fixEnabled && self == g_gameDevice.load(std::memory_order_acquire) && D3D11_DECODE_IS_ANISOTROPIC_FILTER(desc->Filter))
	{
		const UINT level = *g_anisotropyOverride;
		const UINT configured = std::min<UINT>(level, D3D11_REQ_MAXANISOTROPY);

		// only raise, so 'off' (0) and rage's own recreation of samplers are left alone
		if (desc->MaxAnisotropy != 0 && desc->MaxAnisotropy < configured)
		{
			D3D11_SAMPLER_DESC fixedDesc = *desc;
			fixedDesc.MaxAnisotropy = configured;

			return g_origCreateSamplerState(self, &fixedDesc, samplerState);
		}
	}

	return g_origCreateSamplerState(self, desc, samplerState);
}

void InstallAnisotropicFilteringFix(ID3D11Device* device)
{
	if (!g_anisotropyOverride || !device)
	{
		return;
	}

	// patched in place as the vtable is shared by every device of the same class, hence the device check in the hook
	auto slot = &(*reinterpret_cast<uintptr_t**>(device))[kCreateSamplerStateIndex];
	const auto hookFn = reinterpret_cast<uintptr_t>(&CreateSamplerStateHook);

	if (*slot != hookFn)
	{
		if (g_origCreateSamplerState)
		{
			return;
		}

		g_origCreateSamplerState = reinterpret_cast<CreateSamplerStateFn>(*slot);
		g_gameDevice.store(device, std::memory_order_release);

		hook::putVP(slot, hookFn);
	}
	else
	{
		g_gameDevice.store(device, std::memory_order_release);
	}
}

static InitFunction initFunction([]()
{
	static ConVar<bool> fixVar("r_fixAnisotropicFiltering", ConVar_Archive | ConVar_UserPref, true, &g_fixEnabled);
});

static HookFunction hookFunction([]()
{
	auto pattern = hook::pattern("8B 05 ? ? ? ? 85 C0 74 05 39 4B 14 75 03 8B 43 14").count_hint(1);

	if (pattern.size() != 1)
	{
		return;
	}

	g_anisotropyOverride = hook::get_address<uint32_t*>(pattern.get_first(), 2, 6);
});
