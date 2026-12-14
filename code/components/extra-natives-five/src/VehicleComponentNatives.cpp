#include "StdInc.h"

#include <Hooking.h>
#include <Hooking.Stubs.h>

#include <ScriptEngine.h>
#include <ScriptSerialization.h>

#include <EntitySystem.h>
#include <DirectXMath.h>

#include <mutex>
#include <string>
#include <vector>

#include "EntityExtensions.h"

namespace rage
{
using Mat34V = DirectX::XMMATRIX;

class crSkeleton
{
public:
	char* m_skeletonData;
	Mat34V* m_parent;
	Mat34V* m_locals;
	Mat34V* m_objects;
	uint32_t m_boneCount;
};
}

static constexpr size_t kSkeletonDataBonesOffset = 0x20;
static constexpr size_t kSkeletonDataBoneCountOffset = 0x5E;
static constexpr size_t kBoneStride = 0x50;
static constexpr size_t kBoneParentIndexOffset = 0x32;
static constexpr size_t kBoneNameOffset = 0x38;

static uint32_t g_getFragInstVtblOffset;
static uint32_t g_fragInstCacheEntryOffset;
static uint32_t g_fragInstTypeOffset;
static uint32_t g_cacheEntrySkeletonOffset;
static uint32_t g_dynamicComponentOffset;
static uint32_t g_dynamicComponentSkeletonOffset;

static std::recursive_mutex g_componentMutex;

class VehicleComponentVisibilityExtension : public rage::fwExtension
{
public:
	virtual ~VehicleComponentVisibilityExtension() = default;

	virtual int GetExtensionId() const override
	{
		return GetClassId();
	}

	static int GetClassId()
	{
		return (int)EntityExtensionClassId::VehicleComponentVisibility;
	}

	/// @param boneIndex skeleton bone index
	/// @param hidden whether the bone should be hidden
	void SetHidden(uint32_t boneIndex, bool hidden)
	{
		if (boneIndex >= m_hidden.size())
		{
			if (!hidden)
			{
				return;
			}

			m_hidden.resize(boneIndex + 1, false);
		}

		if (m_hidden[boneIndex] != hidden)
		{
			m_hidden[boneIndex] = hidden;
			m_hiddenCount += hidden ? 1 : -1;
		}
	}

	/// @param boneIndex skeleton bone index
	/// @return true if this bone itself was hidden
	bool IsHidden(uint32_t boneIndex) const
	{
		return boneIndex < m_hidden.size() && m_hidden[boneIndex];
	}

	bool HasHidden() const
	{
		return m_hiddenCount > 0;
	}

	void Reset()
	{
		m_hidden.clear();
		m_hiddenCount = 0;
	}

private:
	std::vector<bool> m_hidden;
	int m_hiddenCount = 0;
};

/// @param entity vehicle entity
/// @return the entity's skeleton, resolved the same way the game's fragment draw path does
static rage::crSkeleton* GetEntitySkeleton(fwEntity* entity)
{
	using GetFragInstFn = char* (*)(fwEntity*);

	auto vtable = *reinterpret_cast<char**>(entity);
	auto getFragInst = *reinterpret_cast<GetFragInstFn*>(vtable + g_getFragInstVtblOffset);

	if (auto fragInst = getFragInst(entity))
	{
		auto cacheEntry = *reinterpret_cast<char**>(fragInst + g_fragInstCacheEntryOffset);

		if (!cacheEntry || !*reinterpret_cast<void**>(fragInst + g_fragInstTypeOffset))
		{
			return nullptr;
		}

		return *reinterpret_cast<rage::crSkeleton**>(cacheEntry + g_cacheEntrySkeletonOffset);
	}

	auto dynamicComponent = *reinterpret_cast<char**>(reinterpret_cast<char*>(entity) + g_dynamicComponentOffset);

	if (!dynamicComponent)
	{
		return nullptr;
	}

	return *reinterpret_cast<rage::crSkeleton**>(dynamicComponent + g_dynamicComponentSkeletonOffset);
}

/// @param skeleton skeleton to validate
/// @return the skeleton's bone count, or 0 when its data does not match the expected layout
static uint32_t GetValidatedBoneCount(rage::crSkeleton* skeleton)
{
	if (!skeleton || !skeleton->m_skeletonData || !skeleton->m_objects)
	{
		return 0;
	}

	auto dataBoneCount = *reinterpret_cast<uint16_t*>(skeleton->m_skeletonData + kSkeletonDataBoneCountOffset);

	if (dataBoneCount == 0 || dataBoneCount != skeleton->m_boneCount)
	{
		return 0;
	}

	if (!*reinterpret_cast<char**>(skeleton->m_skeletonData + kSkeletonDataBonesOffset))
	{
		return 0;
	}

	return dataBoneCount;
}

/// @param skeleton validated skeleton
/// @param boneIndex bone index below the bone count
/// @return pointer to the crBone entry
static char* GetBone(rage::crSkeleton* skeleton, uint32_t boneIndex)
{
	auto bones = *reinterpret_cast<char**>(skeleton->m_skeletonData + kSkeletonDataBonesOffset);
	return bones + (boneIndex * kBoneStride);
}

/// @param skeleton validated skeleton
/// @param boneIndex bone index below the bone count
/// @return the bone name, or nullptr
static const char* GetBoneName(rage::crSkeleton* skeleton, uint32_t boneIndex)
{
	return *reinterpret_cast<const char**>(GetBone(skeleton, boneIndex) + kBoneNameOffset);
}

/// @param skeleton validated skeleton
/// @param boneIndex bone index below the bone count
/// @return the parent bone index, or -1 for the root
static int GetBoneParent(rage::crSkeleton* skeleton, uint32_t boneIndex)
{
	return *reinterpret_cast<int16_t*>(GetBone(skeleton, boneIndex) + kBoneParentIndexOffset);
}

/// @param skeleton validated skeleton
/// @param boneCount validated bone count
/// @param name bone name, compared case-insensitively
/// @return the bone index, or -1 when not found
static int FindBoneByName(rage::crSkeleton* skeleton, uint32_t boneCount, const char* name)
{
	for (uint32_t i = 0; i < boneCount; i++)
	{
		auto boneName = GetBoneName(skeleton, i);

		if (boneName && _stricmp(boneName, name) == 0)
		{
			return static_cast<int>(i);
		}
	}

	return -1;
}

struct SavedBoneMatrix
{
	uint32_t index;
	rage::Mat34V matrix;
};

/// @param skeleton validated skeleton
/// @param boneCount validated bone count
/// @param extension visibility state of the vehicle
/// @param saved receives the original matrices of every zeroed bone
static void HideBones(rage::crSkeleton* skeleton, uint32_t boneCount, const VehicleComponentVisibilityExtension* extension, std::vector<SavedBoneMatrix>& saved)
{
	thread_local std::vector<bool> hidden;
	hidden.assign(boneCount, false);

	for (uint32_t i = 0; i < boneCount; i++)
	{
		int parent = GetBoneParent(skeleton, i);
		bool parentHidden = parent >= 0 && static_cast<uint32_t>(parent) < i && hidden[parent];

		if (!parentHidden && !extension->IsHidden(i))
		{
			continue;
		}

		hidden[i] = true;
		saved.push_back({ i, skeleton->m_objects[i] });
		skeleton->m_objects[i] = DirectX::XMMATRIX{ DirectX::g_XMZero, DirectX::g_XMZero, DirectX::g_XMZero, DirectX::g_XMZero };
	}
}

static void* (*g_origVehicleAddToDrawList)(void* drawHandler, fwEntity* entity, void* params);

static void* VehicleAddToDrawList(void* drawHandler, fwEntity* entity, void* params)
{
	auto extension = entity ? entity->GetExtension<VehicleComponentVisibilityExtension>() : nullptr;

	if (!extension)
	{
		return g_origVehicleAddToDrawList(drawHandler, entity, params);
	}

	std::unique_lock lock(g_componentMutex);

	if (!extension->HasHidden())
	{
		lock.unlock();
		return g_origVehicleAddToDrawList(drawHandler, entity, params);
	}

	auto skeleton = GetEntitySkeleton(entity);
	auto boneCount = GetValidatedBoneCount(skeleton);

	if (boneCount == 0)
	{
		lock.unlock();
		return g_origVehicleAddToDrawList(drawHandler, entity, params);
	}

	thread_local std::vector<SavedBoneMatrix> saved;
	size_t savedStart = saved.size();

	HideBones(skeleton, boneCount, extension, saved);

	auto result = g_origVehicleAddToDrawList(drawHandler, entity, params);

	for (size_t i = saved.size(); i > savedStart; i--)
	{
		const auto& entry = saved[i - 1];
		skeleton->m_objects[entry.index] = entry.matrix;
	}

	saved.resize(savedStart);

	return result;
}

/// @param context script context whose first argument is a vehicle handle
/// @return the vehicle entity, or nullptr when the handle is not a vehicle
static fwEntity* GetVehicleArgument(fx::ScriptContext& context)
{
	auto entity = rage::fwScriptGuid::GetBaseFromGuid(context.GetArgument<int>(0));

	if (!entity || !entity->IsOfType<CVehicle>())
	{
		return nullptr;
	}

	return entity;
}

static HookFunction hookFunction([]()
{
	{
		auto location = hook::pattern("48 8B 03 48 8B CB FF 50 ? 48 85 C0 74 ? 48 8B 48 ? 48 85 C9 74 ? 48 83 78 ? 00 74 ? 48 8B 81 ? ? ? ? EB ? 48 8B 43 ? 48 85 C0 74 ? 48 8B 40 ?").count_hint(1).get(0).get<uint8_t>(0);

		g_getFragInstVtblOffset = location[8];
		g_fragInstCacheEntryOffset = location[17];
		g_fragInstTypeOffset = location[26];
		g_cacheEntrySkeletonOffset = *reinterpret_cast<uint32_t*>(location + 33);
		g_dynamicComponentOffset = location[42];
		g_dynamicComponentSkeletonOffset = location[51];
	}

	{
		auto location = hook::get_pattern<char>("48 8D 05 ? ? ? ? 48 8B D9 48 89 01 48 8B 49 30 48 85 C9 74 06 48 8B 01 FF 50 38 48 8D 4B 40 E8");
		auto vehicleDrawHandlerVtable = hook::get_address<void**>(location, 3, 7);

		g_origVehicleAddToDrawList = hook::trampoline(vehicleDrawHandlerVtable[2], VehicleAddToDrawList);
	}
});

static InitFunction initFunction([]()
{
	fx::ScriptEngine::RegisterNativeHandler("SET_VEHICLE_COMPONENT_VISIBLE", [](fx::ScriptContext& context)
	{
		auto vehicle = GetVehicleArgument(context);
		auto name = context.CheckArgument<const char*>(1);
		bool visible = context.GetArgument<bool>(2);

		if (!vehicle)
		{
			context.SetResult<bool>(false);
			return;
		}

		auto skeleton = GetEntitySkeleton(vehicle);
		auto boneCount = GetValidatedBoneCount(skeleton);
		int boneIndex = boneCount ? FindBoneByName(skeleton, boneCount, name) : -1;

		if (boneIndex < 0)
		{
			context.SetResult<bool>(false);
			return;
		}

		std::unique_lock lock(g_componentMutex);

		auto extension = vehicle->GetExtension<VehicleComponentVisibilityExtension>();

		if (!extension)
		{
			if (visible)
			{
				context.SetResult<bool>(true);
				return;
			}

			extension = new VehicleComponentVisibilityExtension();
			vehicle->AddExtension(extension);
		}

		extension->SetHidden(static_cast<uint32_t>(boneIndex), !visible);
		context.SetResult<bool>(true);
	});

	fx::ScriptEngine::RegisterNativeHandler("IS_VEHICLE_COMPONENT_VISIBLE", [](fx::ScriptContext& context)
	{
		auto vehicle = GetVehicleArgument(context);
		auto name = context.CheckArgument<const char*>(1);

		if (!vehicle)
		{
			context.SetResult<bool>(false);
			return;
		}

		auto skeleton = GetEntitySkeleton(vehicle);
		auto boneCount = GetValidatedBoneCount(skeleton);
		int boneIndex = boneCount ? FindBoneByName(skeleton, boneCount, name) : -1;

		if (boneIndex < 0)
		{
			context.SetResult<bool>(false);
			return;
		}

		std::unique_lock lock(g_componentMutex);

		auto extension = vehicle->GetExtension<VehicleComponentVisibilityExtension>();
		context.SetResult<bool>(!extension || !extension->IsHidden(static_cast<uint32_t>(boneIndex)));
	});

	fx::ScriptEngine::RegisterNativeHandler("GET_VEHICLE_COMPONENTS", [](fx::ScriptContext& context)
	{
		std::vector<std::string> components;

		if (auto vehicle = GetVehicleArgument(context))
		{
			auto skeleton = GetEntitySkeleton(vehicle);
			auto boneCount = GetValidatedBoneCount(skeleton);

			components.reserve(boneCount);

			for (uint32_t i = 0; i < boneCount; i++)
			{
				if (auto boneName = GetBoneName(skeleton, i))
				{
					components.emplace_back(boneName);
				}
			}
		}

		context.SetResult(fx::SerializeObject(components));
	});

	fx::ScriptEngine::RegisterNativeHandler("RESET_VEHICLE_COMPONENTS_VISIBILITY", [](fx::ScriptContext& context)
	{
		auto vehicle = GetVehicleArgument(context);

		if (!vehicle)
		{
			return;
		}

		std::unique_lock lock(g_componentMutex);

		if (auto extension = vehicle->GetExtension<VehicleComponentVisibilityExtension>())
		{
			extension->Reset();
		}
	});
});
