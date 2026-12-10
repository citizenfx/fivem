#include "StdInc.h"

#include <Local.h>
#include <Hooking.h>
#include <jitasm.h>

#include <CrossBuildRuntime.h>
#include <PoolSizesState.h>

class CWeaponComponentInfo
{
public:
	char pad_0[0x10]; // +0
	uint32_t name; // +16
	uint32_t model; // +20
	uint32_t locName; // +24
	uint32_t locDesc; // +28
	char pad_1[0x4]; // +36
	float accuracyModifier; // +40
	char pad_2[0x4]; // +44
	float damageModifier; // +48
	char pad_3[0x4]; // +52
	float rangeModifier; // +56
	char pad_4[0x4]; // +60
	bool shownOnWheel; // +64
	bool createObject; // +65
	bool applyWeaponTint; // +66
	int8_t hudDamage; // +67
	int8_t hudSpeed; // +68
	int8_t hudCapacity; // +69
	int8_t hudAccuracy; // +70
	int8_t hudRange; // +71
	char pad_5[0x78]; // +72
}; // 192

struct PatternPair
{
	std::string_view pattern;
	int count;
	int index;
	int offset;
};

// should be synced with CWeaponComponentInfo in gameconfig.xml
constexpr uint32_t kBaseNumWeaponComponentInfos = 2048;

static uint32_t g_numWeaponComponentInfos;

static CWeaponComponentInfo** weaponComponentInfoCollection;

static uint32_t GetPoolSizeIncrease(const char* name)
{
	const auto& req = fx::PoolSizeManager::GetIncreaseRequest();
	auto it = req.find(name);

	return (it != req.end()) ? it->second : 0;
}

uint32_t GetNumWeaponInfoBlobs()
{
	return static_cast<uint32_t>(std::min<uint64_t>(uint64_t(kBaseNumWeaponInfoBlobs) + GetPoolSizeIncrease("CWeaponInfoBlob"), 0xFFFF));
}

static void RelocateRelative(std::initializer_list<PatternPair> list)
{
	void* oldAddress = nullptr;
	auto index = 0;

	for (auto& entry : list)
	{
		auto location = hook::pattern(entry.pattern).count(entry.count).get(entry.index).get<int32_t>(entry.offset);

		if (!oldAddress)
		{
			oldAddress = hook::get_address<void*>(location);
		}

		auto curTarget = hook::get_address<void*>(location);
		assert(curTarget == oldAddress);

		hook::put<int32_t>(location, (intptr_t)weaponComponentInfoCollection - (intptr_t)location - 4);
		++index;
	}
}

static void PatchComponentInfoBlobCapacity()
{
	const uint32_t countOffset = 0x10 + g_numWeaponComponentInfos * sizeof(CWeaponComponentInfo*);
	const uint32_t nameOffset = countOffset + 8;
	const uint32_t blobSize = countOffset + 0x18;

	auto load = hook::get_pattern<char>("40 53 48 83 EC 20 E8 ? ? ? ? 48 8B 0D ? ? ? ? BA 4F 00 00 00 E8 ? ? ? ? EB ? 80 BB ? ? 00 00 00 75 ? 48 8B CB E8");
	auto unloadBlobs = hook::get_call(load + 6);
	auto loadBlob = hook::get_call(load + 42);
	auto destroyInfos = hook::get_call(unloadBlobs + 41);

	// allocation and initialization of a new blob
	hook::put<uint32_t>(loadBlob + 0x13, blobSize);
	hook::put<uint32_t>(loadBlob + 0x2E, countOffset);
	hook::put<uint32_t>(loadBlob + 0x35, nameOffset);
	hook::put<uint32_t>(loadBlob + 0x3B, nameOffset + 8);

	// m_InfoBlobName release when unloading all blobs
	hook::put<uint32_t>(unloadBlobs + 0x41, nameOffset);
	hook::put<uint32_t>(unloadBlobs + 0x51, nameOffset + 8);
	hook::put<uint32_t>(unloadBlobs + 0x58, nameOffset);

	// m_Infos release
	hook::put<uint32_t>(destroyInfos + 0x1D, countOffset);

	if (xbr::IsGameBuildOrGreater<2944>())
	{
		hook::put<uint32_t>(destroyInfos + 0x42, countOffset);
		hook::put<uint32_t>(destroyInfos + 0x75, countOffset);
	}
	else
	{
		hook::put<uint32_t>(destroyInfos + 0x41, countOffset);
		hook::put<uint32_t>(destroyInfos + 0x74, countOffset);
	}

	// collecting all blob infos into the sorted collection
	auto collectInfos = hook::get_pattern<char>("41 39 9A ? ? 00 00 7E ? 4D 8D 42 10");
	hook::put<uint32_t>(collectInfos + 3, countOffset);
	hook::put<uint32_t>(collectInfos + 0x2F, countOffset);

	// info lookup by name
	hook::put<uint32_t>(hook::get_pattern("4C 63 89 ? ? 00 00 4D 85 C9 7E ? 48 83 C1 10", 3), countOffset);

	auto structureData = hook::get_address<char*>(loadBlob + 0x67) - 0x10;
	auto members = *(char***)(structureData + 0x18);
	auto memberOffsets = *(uint32_t**)(structureData + 0x20);

	// members are m_Data, m_Infos, m_InfoBlobName
	hook::put<uint32_t>(members[1] + 0x28, g_numWeaponComponentInfos);
	hook::put<uint32_t>(&memberOffsets[2], nameOffset);
}

static HookFunction initFunction([]()
{
	// adjust CWeaponInfoBlob limit
	hook::put<uint32_t>(hook::get_pattern("44 89 40 FE 48 8D 40 10 79 ? 44 89 83", 0x12), GetNumWeaponInfoBlobs());
	g_numWeaponComponentInfos = kBaseNumWeaponComponentInfos + GetPoolSizeIncrease("CWeaponComponentInfo");

	weaponComponentInfoCollection = (CWeaponComponentInfo**)hook::AllocateStubMemory(sizeof(CWeaponComponentInfo*) * g_numWeaponComponentInfos);

	RelocateRelative({
		{ "42 8D 0C 02 4C 8D 0D ? ? ? ? D1 F9", 1, 0, 7 },
		{ "45 8D 1C 1A 4C 8D 0D ? ? ? ? 41 D1 FB", 1, 0, 7 },
		{ "42 8D 14 01 4C 8D 0D ? ? ? ? D1 FA", 1, 0, 7 },
		{ "47 8D 0C 1A 4C 8D 05 ? ? ? ? 41 D1 F9", 1, 0, 7 },
		{ "43 8D 0C 08 48 8D 35 ? ? ? ? D1 F9", 1, 0, 7 },
		{ "43 8D 14 1A 48 8D 0D ? ? ? ? D1 FA", 1, 0, 7 },
		{ "42 8D 14 01 48 8D 1D ? ? ? ? D1 FA", 1, 0, 7 },
		{ "46 8D 04 0A 4C 8D 15 ? ? ? ? 41 D1 F8", 1, 0, 7 }, // 0x6CF598A2957C2BF8
		{ "46 8D 04 11 48 8D 15 ? ? ? ? 41 D1 F8", 1, 0, 7 }, // 0x5CEE3DF569CECAB0
		{ "47 8D 0C 10 48 8D 0D ? ? ? ? 41 D1 F9", 1, 0, 7 }, // 0xB3CAF387AE12E9F8
		{ "46 8D 04 0A 48 8D 1D ? ? ? ? 41 D1 F8 49 63 C0", 2, 0, 7 }, // 0x0DB57B41EC1DB083
		{ "46 8D 04 0A 48 8D 1D ? ? ? ? 41 D1 F8 49 63 C0", 2, 1, 7 }, // 0x6558AC7C17BFEF58
		{ "43 8D 14 08 48 8D 1D ? ? ? ? D1 FA", 1, 0, 7 }, // 0x4D1CB8DC40208A17
		{ "46 8D 04 0A 48 8D 0D ? ? ? ? 41 D1 F8", 1, 0, 7 }, // 0x3133B907D8B32053
		{ "33 DB 48 8D 3D ? ? ? ? 8B D3", 1, 0, 5 } // _loadWeaponComponentInfos
	});

	if (xbr::IsGameBuildOrGreater<2060>())
	{
		RelocateRelative({
			{ "48 8D 1D ? ? ? ? 41 39 BE ? 01 00 00", 1, 0, 3 },
			{ "48 8D 1D ? ? ? ? 45 3B C8 7E", 1, 0, 3 },
			{ "48 8D 1D ? ? ? ? 41 3B BE ? ? ? ? 72", 1, 0, 3 },
			{ "48 8D 1D ? ? ? ? 33 FF 41 39 BE", 1, 0, 3 },
			{ "48 8D 1D ? ? ? ? 41 3B BE ? ? ? ? 0F", 1, 0, 3 },
		});
	}
	else
	{
		RelocateRelative({
			{ "47 8D 14 0B 4C 8D 05 ? ? ? ? 41 D1 FA", 1, 0, 7 },
		});
	}

	if (uint32_t increase = GetPoolSizeIncrease("MaxExtraWeaponModelInfos"); increase > 0)
	{
		auto location = hook::get_pattern<char>("8B D7 48 8B 48 20 44 8B 83 ? ? 00 00 48 8B 01 FF 50 20");

		static struct MaxExtraWeaponModelInfosStub : jitasm::Frontend
		{
			int32_t disp;
			int32_t increase;

			virtual void InternalMain() override
			{
				mov(r8d, dword_ptr[rbx + disp]);
				add(r8d, increase);
				ret();
			}
		} stub;

		stub.disp = *(int32_t*)(location + 9);
		stub.increase = (int32_t)increase;

		hook::nop(location + 6, 7);
		hook::call(location + 6, stub.GetCode());
	}

	PatchComponentInfoBlobCapacity();
});
