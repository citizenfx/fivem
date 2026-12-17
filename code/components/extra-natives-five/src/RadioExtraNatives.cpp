#include "StdInc.h"

#include <Hooking.h>
#include <ScriptEngine.h>

#include <botan/base64.h>

static uint32_t* g_radioStationCount;
static hook::FlexStruct* (*g_getRadioStationByIndex)(uint32_t index);
static hook::FlexStruct* (*g_findRadioStation)(uint32_t nameHash);
static void (*g_packRadioStationSyncState)(hook::FlexStruct* station, uint8_t* state);
static void (*g_applyRadioStationSyncState)(hook::FlexStruct* station, const uint8_t* state);

static size_t g_radioStationSyncStateSize;
static int g_radioStationSyncStatePositionOffset;

static int _radioStationNotSyncedOffset;
static int _radioStationInitialisedOffset;

static HookFunction hookFunction([]()
{
	{
		auto location = hook::get_pattern<char>("3B 0D ? ? ? ? 73 ? 48 8B 05 ? ? ? ? 8B C9");
		g_radioStationCount = hook::get_address<uint32_t*>(location + 2);
		g_getRadioStationByIndex = (decltype(g_getRadioStationByIndex))location;
	}

	// the game's own loop that packs every station for a joining player
	{
		auto location = hook::get_pattern<char>("80 B8 ? ? 00 00 00 0F 85 ? ? ? ? 0F B6 4D 20 48 8D 55 24 48 6B C9 ? 48 03 D1 48 8B C8 E8");
		_radioStationNotSyncedOffset = *(int32_t*)(location + 2);
		g_radioStationSyncStateSize = *(uint8_t*)(location + 24);
		hook::set_call(&g_packRadioStationSyncState, location + 31);
	}

	// the game's own loop that applies the received states
	{
		auto location = hook::get_pattern<char>("48 6B C0 ? 48 03 F8 8B 0F E8 ? ? ? ? 48 85 C0 74 ? 48 8B D7 48 8B C8 E8");
		hook::set_call(&g_findRadioStation, location + 9);
		hook::set_call(&g_applyRadioStationSyncState, location + 25);
	}

	_radioStationInitialisedOffset = *hook::get_pattern<int32_t>("44 38 9B ? ? 00 00 0F 85 ? ? ? ? 8B 8B ? ? 00 00 81 F9 09 AB 6E 52", 3);
	g_radioStationSyncStatePositionOffset = *hook::get_pattern<uint8_t>("F3 41 0F 10 46 ? 44 8B 4F 04 89 44 24 38", 5);

	fx::ScriptEngine::RegisterNativeHandler("GET_RADIO_STATIONS_SYNC_STATE", [](fx::ScriptContext& context)
	{
		std::vector<uint8_t> states;

		for (uint32_t i = 0; i < *g_radioStationCount; i++)
		{
			auto station = g_getRadioStationByIndex(i);

			if (!station || station->Get<bool>(_radioStationNotSyncedOffset))
			{
				continue;
			}

			size_t offset = states.size();
			states.resize(offset + g_radioStationSyncStateSize);
			g_packRadioStationSyncState(station, &states[offset]);
		}

		static std::string result;
		result = Botan::base64_encode(states);

		context.SetResult<const char*>(result.c_str());
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_RADIO_STATIONS_SYNC_STATE", [](fx::ScriptContext& context)
	{
		const char* encoded = context.GetArgument<const char*>(0);

		if (!encoded || !encoded[0])
		{
			context.SetResult<bool>(false);
			return;
		}

		Botan::secure_vector<uint8_t> states;

		try
		{
			states = Botan::base64_decode(encoded, strlen(encoded));
		}
		catch (const std::exception&)
		{
			context.SetResult<bool>(false);
			return;
		}

		if (states.empty() || states.size() % g_radioStationSyncStateSize != 0)
		{
			context.SetResult<bool>(false);
			return;
		}

		// the game checks the playback position when packing a state but not when applying one
		for (size_t offset = 0; offset < states.size(); offset += g_radioStationSyncStateSize)
		{
			float& position = *(float*)&states[offset + g_radioStationSyncStatePositionOffset];

			if (!std::isfinite(position) || position < 0.0f)
			{
				context.SetResult<bool>(false);
				return;
			}

			position = std::min(position, 1.0f);
		}

		for (size_t offset = 0; offset < states.size(); offset += g_radioStationSyncStateSize)
		{
			const uint8_t* state = &states[offset];
			auto station = g_findRadioStation(*(uint32_t*)state);

			if (!station || station->Get<bool>(_radioStationNotSyncedOffset))
			{
				continue;
			}

			// the game only applies a synced state to a station that hasn't been initialised yet
			station->Set<bool>(_radioStationInitialisedOffset, false);
			g_applyRadioStationSyncState(station, state);
		}

		context.SetResult<bool>(true);
	});
});
