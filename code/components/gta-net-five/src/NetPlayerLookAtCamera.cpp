#include <StdInc.h>

#include <Hooking.h>
#include <Hooking.Stubs.h>

#include <EntitySystem.h>
#include <netObject.h>

#include <cmath>

struct CPlayerCameraData
{
	char m_Padding[0xF0];
	float m_LookAtPosition[4];
	float m_EulersX;
	float m_EulersZ;
	char m_Padding2[0xB];
	bool m_IsLooking;
};

static_assert(offsetof(CPlayerCameraData, m_LookAtPosition) == 0xF0);
static_assert(offsetof(CPlayerCameraData, m_EulersX) == 0x100);
static_assert(offsetof(CPlayerCameraData, m_IsLooking) == 0x113);

static constexpr float kLookAtDistance = 5.0f;
static constexpr float kHeadHeight = 0.6f;
static constexpr float kMaxHeadYaw = DirectX::XMConvertToRadians(70.0f);
static constexpr float kMaxCameraYaw = DirectX::XMConvertToRadians(145.0f);

static constexpr int32_t kGameObjectOffset = 0x50;

static ptrdiff_t g_netObjectOffset;
static int32_t g_syncLookAtOffset;

static void (*g_origGetPlayerCameraData)(void* self, CPlayerCameraData* data);

static void GetPlayerCameraData(void* self, CPlayerCameraData* data)
{
	g_origGetPlayerCameraData(self, data);

	if (!*(static_cast<bool*>(self) + g_syncLookAtOffset))
	{
		return;
	}

	auto netObject = reinterpret_cast<rage::netObject*>(static_cast<char*>(self) + g_netObjectOffset);

	if (netObject->syncData.isRemote)
	{
		return;
	}

	auto ped = static_cast<fwEntity*>(netObject->GetGameObject());

	if (!ped)
	{
		return;
	}

	const float pitch = data->m_EulersX - DirectX::XM_PIDIV2;
	const float cosPitch = std::cos(pitch);
	const float worldDir[3] = { -std::sin(data->m_EulersZ) * cosPitch, std::cos(data->m_EulersZ) * cosPitch, std::sin(pitch) };

	const auto& transform = ped->GetTransform();
	float x = worldDir[0] * transform._11 + worldDir[1] * transform._12 + worldDir[2] * transform._13;
	float y = worldDir[0] * transform._21 + worldDir[1] * transform._22 + worldDir[2] * transform._23;
	const float z = worldDir[0] * transform._31 + worldDir[1] * transform._32 + worldDir[2] * transform._33;

	const float yaw = std::atan2(x, y);

	if (std::abs(yaw) > kMaxCameraYaw)
	{
		return;
	}

	if (std::abs(yaw) > kMaxHeadYaw)
	{
		const float length = std::sqrt(x * x + y * y);
		const float clampedYaw = std::copysign(kMaxHeadYaw, yaw);

		x = length * std::sin(clampedYaw);
		y = length * std::cos(clampedYaw);
	}

	data->m_LookAtPosition[0] = x * kLookAtDistance;
	data->m_LookAtPosition[1] = y * kLookAtDistance;
	data->m_LookAtPosition[2] = kHeadHeight + z * kLookAtDistance;
	data->m_IsLooking = true;
}

static HookFunction hookFunction([]()
{
	auto location = hook::get_pattern<char>("48 8B C4 48 89 58 20 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 B0 48 81 EC ? ? 00 00 4C 8B B1");

	g_netObjectOffset = *reinterpret_cast<int32_t*>(location + 0x21) - kGameObjectOffset;
	g_syncLookAtOffset = *hook::get_pattern<int32_t>("C1 E8 1E A8 01 74 ? B8 01 00 00 00 4D 39 A6 ? ? 00 00 75 ? 41 8B C4 0A 87 ? ? 00 00 74 ? 41 8A 86 ? ? 00 00 A8", 26);
	g_origGetPlayerCameraData = hook::trampoline(location, GetPlayerCameraData);
});
