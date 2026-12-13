/*
 * This file is part of the Cfx project - https://cfx.re/
 *
 * See LICENSE in the root of the source tree for information
 * regarding licensing.
 */

#include <StdInc.h>
#include <Hooking.h>
#include <Resource.h>
#include <ScriptEngine.h>
#include <fxScripting.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace
{
struct MaterialManager
{
	char pad[0x18];
	uint32_t count;
	uint32_t stride;
	char* entries;
};

struct Field
{
	const char* name;
	size_t offset;
	bool signedValue = false;
};

// Only expose known floating point columns of the 0x70-byte GTA V material.
constexpr Field fields[] = {
	{ "RAGE_FRICTION", 0x18 },
	{ "RAGE_ELASTICITY", 0x1C },
	{ "DENSITY", 0x40 },
	{ "TYRE_GRIP", 0x44 },
	{ "WET_GRIP", 0x48, true },
	{ "TYRE_DRAG", 0x4C },
	{ "TOP_SPEED_MULT", 0x50 },
	{ "SOFTNESS", 0x58 },
	{ "NOISINESS", 0x5C }
};

MaterialManager** FindManager()
{
	// Same wheel surface lookup used by GET_VEHICLE_WHEEL_SURFACE_MATERIAL.
	auto matches = hook::pattern("48 8B 4A 10 0F 28 CF F3 0F 59 05");
	if (matches.size() != 1)
	{
		return nullptr;
	}
	auto load = matches.get(0).get<uint8_t>(-22);
	if (load[0] != 0x48 || load[1] != 0x8B || load[2] != 0x15)
	{
		return nullptr;
	}
	return hook::get_address<MaterialManager**>(load + 3);
}

using Key = std::pair<int, size_t>;

float* Resolve(const Key& key)
{
	static auto manager = FindManager();
	auto table = manager ? *manager : nullptr;
	if (!table || !table->entries || table->stride != 0x70 ||
		key.first < 0 || static_cast<uint32_t>(key.first) >= table->count || key.second >= std::size(fields))
	{
		return nullptr;
	}
	return reinterpret_cast<float*>(table->entries + size_t(key.first) * table->stride + fields[key.second].offset);
}

Key GetKey(fx::ScriptContext& context)
{
	if (context.GetArgumentCount() >= 2)
	{
		auto name = context.GetArgument<const char*>(1);
		for (size_t i = 0; name && i < std::size(fields); ++i)
		{
			if (_stricmp(name, fields[i].name) == 0)
			{
				return { context.GetArgument<int>(0), i };
			}
		}
	}
	return { -1, 0 };
}

fx::Resource* GetOwner()
{
	fx::OMPtr<IScriptRuntime> runtime;
	if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
	{
		return reinterpret_cast<fx::Resource*>(runtime->GetParentObject());
	}
	return nullptr;
}

struct Change
{
	fx::Resource* resource;
	float value;
};

struct Overrides
{
	float original;
	std::vector<Change> changes;

	bool Remove(fx::Resource* resource)
	{
		auto it = std::find_if(changes.begin(), changes.end(), [resource](const Change& change)
		{
			return change.resource == resource;
		});
		if (it == changes.end())
		{
			return false;
		}
		changes.erase(it);
		return true;
	}
};

std::map<Key, Overrides> overrides;

bool Reset(const Key& key, fx::Resource* owner)
{
	auto it = overrides.find(key);
	if (it == overrides.end() || !it->second.Remove(owner))
	{
		return false;
	}

	auto& state = it->second;
	auto target = Resolve(key);
	if (target)
	{
		*target = state.changes.empty() ? state.original : state.changes.back().value;
	}
	if (state.changes.empty())
	{
		overrides.erase(it);
	}
	return target != nullptr;
}
}

static InitFunction initFunction([]()
{
	fx::Resource::OnInitializeInstance.Connect([](fx::Resource* resource)
	{
		resource->OnStop.Connect([resource]()
		{
			for (auto it = overrides.begin(); it != overrides.end();)
			{
				auto key = (it++)->first;
				Reset(key, resource);
			}
		});
	});

	fx::ScriptEngine::RegisterNativeHandler("GET_SURFACE_MATERIAL_FLOAT", [](fx::ScriptContext& context)
	{
		auto target = Resolve(GetKey(context));
		context.SetResult<float>(target ? *target : 0.0f);
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_SURFACE_MATERIAL_FLOAT", [](fx::ScriptContext& context)
	{
		auto key = GetKey(context);
		auto target = Resolve(key);
		auto owner = GetOwner();
		auto value = context.GetArgumentCount() >= 3 ? context.GetArgument<float>(2) : NAN;
		if (!target || !owner || !std::isfinite(value) || (value < 0 && !fields[key.second].signedValue))
		{
			context.SetResult<bool>(false);
			return;
		}

		auto& state = overrides.try_emplace(key, Overrides{ *target, {} }).first->second;
		state.Remove(owner);
		state.changes.push_back({ owner, value });
		*target = value;
		context.SetResult<bool>(true);
	});

	fx::ScriptEngine::RegisterNativeHandler("RESET_SURFACE_MATERIAL_FLOAT", [](fx::ScriptContext& context)
	{
		context.SetResult<bool>(Reset(GetKey(context), GetOwner()));
	});
});
