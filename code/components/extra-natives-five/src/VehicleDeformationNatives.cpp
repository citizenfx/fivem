#include <StdInc.h>

#include <DrawCommands.h>
#include <EntitySystem.h>
#include <grcTexture.h>
#include <Hooking.h>
#include <ScriptEngine.h>
#include <ScriptSerialization.h>

#include <mutex>

#include <wrl.h>
#include <zlib.h>

// The game stores bodywork deformation as a 128x128 RGBA8_SNORM map: every texel is a direction around the
// vehicle, RGB is the displacement. Maps live in a small shared pool, a vehicle only owns one once damaged.
//
// Every slot has the map twice: a render target in which the game accumulates impacts, and CPU readable textures
// which get a copy of that render target after each impact. Both have to be written, or the next impact would
// bring back the previous deformation.
static constexpr size_t kMapTexels = 128 * 128;
static constexpr size_t kMapSize = kMapTexels * 4;
static constexpr size_t kMapDataSize = kMapTexels * 3;

// Impact strength received by each side of the vehicle. This is all the game sends to other players, who then
// make up their own dents from it.
using SideDamage = std::array<float, 6>;

static constexpr size_t kDataSize = kMapDataSize + sizeof(SideDamage);

static constexpr int kLockRead = 1;
static constexpr int kLockReadWrite = 3;

static uint32_t VehicleDeformationOffset;
static uint32_t DeformationSlotOffset;
static uint32_t SideDamageOffset;
static uint32_t SlotSize;
static uint32_t SlotRenderTargetOffset;
static uint32_t SlotIsDeformedOffset;
static char** g_deformationSlots;

static void* (*g_lockDeformation)(void* deformation, int flags);
static void (*g_unlockDeformation)(void* deformation);
static void (*g_acquireDeformationSlot)(void* deformation, bool clear);
static void (*g_cancelPendingImpacts)(void* vehicle);
static void (*g_applyDeformation)(void* deformation, void* pixels, bool isDeformed, bool, bool, bool, bool, bool);

static void* GetDeformation(fx::ScriptContext& context)
{
	auto entity = rage::fwScriptGuid::GetBaseFromGuid(context.GetArgument<int>(0));
	return (entity && entity->IsOfType<CVehicle>()) ? (char*)entity + VehicleDeformationOffset : nullptr;
}

static bool HasSlot(void* deformation)
{
	return *(int*)((char*)deformation + DeformationSlotOffset) >= 0;
}

struct RenderTargetUpdate
{
	char* slot;
	void* deformation;
	std::vector<char> pixels;
};

static std::mutex g_updatesMutex;
static std::vector<RenderTargetUpdate> g_updates;

static char* GetSlot(void* deformation)
{
	return *g_deformationSlots + (size_t)*(int*)((char*)deformation + DeformationSlotOffset) * SlotSize;
}

static void QueueRenderTargetUpdate(void* deformation, const char* pixels)
{
	std::lock_guard lock(g_updatesMutex);
	g_updates.push_back({ GetSlot(deformation), deformation, { pixels, pixels + kMapSize } });
}

static void UpdateRenderTarget(const RenderTargetUpdate& update)
{
	// the slot may have been given to another vehicle in the meantime
	if (*(void**)update.slot != update.deformation)
	{
		return;
	}

	auto target = *(rage::grcTexture**)(update.slot + SlotRenderTargetOffset);
	Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;

	if (!target || !target->texture || FAILED(target->texture->QueryInterface(IID_PPV_ARGS(&texture))))
	{
		return;
	}

	D3D11_TEXTURE2D_DESC desc;
	texture->GetDesc(&desc);

	if (desc.Width * desc.Height == kMapTexels && desc.Format == DXGI_FORMAT_R8G8B8A8_SNORM)
	{
		GetD3D11DeviceContext()->UpdateSubresource(texture.Get(), 0, nullptr, update.pixels.data(), desc.Width * 4, 0);
	}
}

static InitFunction initFunction([]()
{
	OnPostFrontendRender.Connect([]()
	{
		std::lock_guard lock(g_updatesMutex);

		if (g_updates.empty())
		{
			return;
		}

		uintptr_t updates = (uintptr_t) new std::vector<RenderTargetUpdate>(std::move(g_updates));
		uintptr_t unused = 0;
		g_updates.clear();

		EnqueueGenericDrawCommand([](uintptr_t arg, uintptr_t)
		{
			std::unique_ptr<std::vector<RenderTargetUpdate>> updates((std::vector<RenderTargetUpdate>*)arg);

			for (auto& update : *updates)
			{
				UpdateRenderTarget(update);
			}
		},
		&updates, &unused);
	});
});

static HookFunction hookFunction([]()
{
	{
		auto location = hook::get_pattern<char>("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 44 8B 81 ? ? ? ? 8B F2 45 85 C0 78");
		DeformationSlotOffset = *(uint32_t*)(location + 18);
		SlotSize = *(uint32_t*)(location + 0x2F);
		g_deformationSlots = hook::get_address<char**>(location + 0x36);
		g_lockDeformation = (decltype(g_lockDeformation))location;
	}

	g_unlockDeformation = hook::get_pattern<void(void*)>("40 53 48 83 EC 20 8B 91 ? ? ? ? 85 D2 78 ? 0F B7 05");
	g_acquireDeformationSlot = hook::get_pattern<void(void*, bool)>("4C 8B 81 ? ? ? ? 44 8A ? 48 8B F9 4D 85 C0 74 ? 49 8B 40", -0x18);
	SlotIsDeformedOffset = *hook::get_pattern<uint32_t>("C6 84 01 ? ? ? ? 00 BA 03 00 00 00", 3);

	hook::set_call(&g_applyDeformation, hook::get_pattern("C6 44 24 38 00 C6 44 24 30 01 41 B1 01 45 33 C0 48 8B D7 48 8B CB C6 44 24 28 00 C6 44 24 20 01 E8", 32));
	hook::set_call(&g_cancelPendingImpacts, hook::get_pattern("48 8B CB E8 ? ? ? ? 48 8B CB E8 ? ? ? ? C6 83 ? ? ? ? 00 80 3D", 11));
	SlotRenderTargetOffset = *hook::get_pattern<uint32_t>("48 8B 8C 01 ? ? ? ? 48 89 8F ? ? ? ?", 4);
	SideDamageOffset = *hook::get_pattern<uint32_t>("33 D2 48 81 C1 ? ? ? ? 44 8D 42 18 E8", 5);
	VehicleDeformationOffset = *hook::get_pattern<uint32_t>("48 8D B8 ? ? ? ? BA 01 00 00 00 48 8B CF E8 ? ? ? ? 48 85 C0 74", 3);

	// returns the zlib compressed x, y, z bytes of the map, or nothing for an undamaged body
	fx::ScriptEngine::RegisterNativeHandler("GET_VEHICLE_DEFORMATION_DATA", [](fx::ScriptContext& context)
	{
		// a vector of char is serialized as binary, a string would get mangled by JS and C#
		std::vector<char> result;

		if (auto deformation = GetDeformation(context); deformation && HasSlot(deformation))
		{
			if (auto pixels = (const char*)g_lockDeformation(deformation, kLockRead))
			{
				std::vector<char> data(kDataSize);
				for (size_t i = 0; i < kMapTexels; i++)
				{
					memcpy(&data[i * 3], &pixels[i * 4], 3);
				}

				g_unlockDeformation(deformation);
				memcpy(&data[kMapDataSize], (char*)deformation + SideDamageOffset, sizeof(SideDamage));

				// a repaired vehicle keeps its map, filled with zeros
				if (std::any_of(data.begin(), data.begin() + kMapDataSize, [](char value) { return value != 0; }))
				{
					uLongf length = compressBound(kDataSize);
					result.resize(length);

					if (compress((Bytef*)result.data(), &length, (const Bytef*)data.data(), kDataSize) != Z_OK)
					{
						length = 0;
					}

					result.resize(length);
				}
			}
		}

		context.SetResult(fx::SerializeObject(result));
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_VEHICLE_DEFORMATION_DATA", [](fx::ScriptContext& context)
	{
		context.SetResult<bool>(false);

		auto deformation = GetDeformation(context);
		auto compressed = context.GetArgument<const char*>(1);
		auto length = context.GetArgument<uint32_t>(2);

		if (!deformation || !compressed)
		{
			return;
		}

		// the data usually comes from another player: it has to be exactly one map, and it can't expand beyond that
		std::vector<char> data(kDataSize);
		uLongf dataLength = kDataSize;

		if (uncompress((Bytef*)data.data(), &dataLength, (const Bytef*)compressed, length) != Z_OK || dataLength != kDataSize)
		{
			return;
		}

		// impacts (or a repair) that are still queued would otherwise be drawn on top of the new map
		g_cancelPendingImpacts((char*)deformation - VehicleDeformationOffset);

		if (!HasSlot(deformation))
		{
			// not asking for a clear: the game does that a few frames later
			g_acquireDeformationSlot(deformation, false);

			if (!HasSlot(deformation))
			{
				return;
			}
		}

		if (auto pixels = (char*)g_lockDeformation(deformation, kLockReadWrite))
		{
			for (size_t i = 0; i < kMapTexels; i++)
			{
				memcpy(&pixels[i * 4], &data[i * 3], 3);
				pixels[i * 4 + 3] = 127;
			}

			QueueRenderTargetUpdate(deformation, pixels);

			// the game only draws the deformation when this is set
			GetSlot(deformation)[SlotIsDeformedOffset] = 1;

			SideDamage sideDamage;
			memcpy(&sideDamage, &data[kMapDataSize], sizeof(sideDamage));
			for (auto& damage : sideDamage)
			{
				damage = std::isfinite(damage) ? std::clamp(damage, 0.0f, 1000.0f) : 0.0f;
			}
			memcpy((char*)deformation + SideDamageOffset, &sideDamage, sizeof(sideDamage));

			g_applyDeformation(deformation, pixels, true, true, true, false, true, false);
			g_unlockDeformation(deformation);

			context.SetResult<bool>(true);
		}
	});
});
