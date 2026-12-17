#include "StdInc.h"

#include <ClientRegistry.h>
#include <GameServer.h>
#include <Resource.h>
#include <ResourceManager.h>
#include <ResourceEventComponent.h>
#include <ScriptEngine.h>
#include <ServerEventComponent.h>
#include <ServerInstanceBase.h>
#include <fxScripting.h>

#include <state/ServerGameStatePublic.h>

#include <chrono>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>

namespace
{
struct SyncedMarker
{
	std::string owner;
	int type = 1;
	glm::vec3 position{ 0.0f };
	float radius = 1.0f;
	float height = 1.0f;
	int red = 255;
	int green = 255;
	int blue = 255;
	int alpha = 255;
	float drawDistance = 100.0f;
	std::set<uint32_t> playersInside;
};

constexpr int kMaxMarkerType = 43;
constexpr float kMaxMarkerSize = 1000.0f;
constexpr float kMaxDrawDistance = 1000.0f;
constexpr auto kHitInterval = std::chrono::milliseconds{ 100 };
constexpr const char* kSnapshotSentKey = "syncedMarkersSnapshotSent";

std::map<int, SyncedMarker> g_markers;
int g_nextMarkerId = 1;
fx::ServerInstanceBase* g_instance;

std::string GetInvokingResourceName()
{
	fx::OMPtr<IScriptRuntime> runtime;

	if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
	{
		if (auto resource = reinterpret_cast<fx::Resource*>(runtime->GetParentObject()))
		{
			return resource->GetName();
		}
	}

	return {};
}

bool IsInside(const SyncedMarker& marker, const glm::vec3& position)
{
	float dx = position.x - marker.position.x;
	float dy = position.y - marker.position.y;

	if (dx * dx + dy * dy > marker.radius * marker.radius)
	{
		return false;
	}

	return position.z >= marker.position.z && position.z <= marker.position.z + marker.height;
}

void SendMarker(int id, const SyncedMarker& marker, const std::optional<std::string>& target = std::nullopt)
{
	auto events = g_instance->GetComponent<fx::ServerEventComponent>();
	std::optional<std::string_view> targetView;

	if (target)
	{
		targetView = *target;
	}

	events->TriggerClientEvent("__cfx_internal:syncedMarkerSet", targetView, id, marker.type, marker.position.x, marker.position.y, marker.position.z, marker.radius, marker.height, marker.red, marker.green, marker.blue, marker.alpha, marker.drawDistance);
}

void SendMarkerRemoval(int id)
{
	g_instance->GetComponent<fx::ServerEventComponent>()->TriggerClientEvent("__cfx_internal:syncedMarkerRemove", std::nullopt, id);
}

SyncedMarker& GetMarker(int id)
{
	auto it = g_markers.find(id);

	if (it == g_markers.end())
	{
		throw std::runtime_error(va("Synced marker %d does not exist.", id));
	}

	return it->second;
}

int CheckColorComponent(fx::ScriptContext& context, int index)
{
	int value = context.GetArgument<int>(index);

	if (value < 0 || value > 255)
	{
		throw std::runtime_error(va("Argument %d must be a colour component between 0 and 255, got %d.", index, value));
	}

	return value;
}

float CheckSize(fx::ScriptContext& context, int index, float maximum)
{
	float value = context.GetArgument<float>(index);

	if (!std::isfinite(value) || value <= 0.0f || value > maximum)
	{
		throw std::runtime_error(va("Argument %d must be greater than 0 and at most %.0f, got %f.", index, maximum, value));
	}

	return value;
}

glm::vec3 CheckPosition(fx::ScriptContext& context, int index)
{
	glm::vec3 position{ context.GetArgument<float>(index), context.GetArgument<float>(index + 1), context.GetArgument<float>(index + 2) };

	if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
	{
		throw std::runtime_error("Synced marker coordinates must be finite numbers.");
	}

	return position;
}

void QueueMarkerEvent(const char* eventName, uint32_t netId, int markerId)
{
	auto eventManager = g_instance->GetComponent<fx::ResourceManager>()->GetComponent<fx::ResourceEventManagerComponent>();
	eventManager->QueueEvent2(eventName, { fmt::sprintf("internal-net:%d", netId) }, markerId);
}

void UpdateMarkerHits()
{
	if (g_markers.empty())
	{
		return;
	}

	auto gameState = g_instance->GetComponent<fx::ServerGameStatePublic>();

	if (!gameState.GetRef())
	{
		return;
	}

	std::unordered_map<uint32_t, glm::vec3> playerPositions;

	gameState->ForAllEntities([&playerPositions](fx::sync::Entity* entity)
	{
		if (!entity->IsPlayer())
		{
			return;
		}

		if (auto owner = entity->GetOwner())
		{
			playerPositions[owner->GetNetId()] = entity->GetPosition();
		}
	});

	auto clientRegistry = g_instance->GetComponent<fx::ClientRegistry>();

	for (auto& [id, marker] : g_markers)
	{
		std::set<uint32_t> inside;

		for (const auto& [netId, position] : playerPositions)
		{
			if (IsInside(marker, position))
			{
				inside.insert(netId);
			}
		}

		for (uint32_t netId : inside)
		{
			if (marker.playersInside.find(netId) == marker.playersInside.end())
			{
				QueueMarkerEvent("onSyncedMarkerEnter", netId, id);
			}
		}

		for (uint32_t netId : marker.playersInside)
		{
			if (inside.find(netId) == inside.end() && clientRegistry->GetClientByNetID(netId))
			{
				QueueMarkerEvent("onSyncedMarkerExit", netId, id);
			}
		}

		marker.playersInside = std::move(inside);
	}
}

void DeleteMarker(int id)
{
	if (g_markers.erase(id) > 0)
	{
		SendMarkerRemoval(id);
	}
}
}

static InitFunction initFunction([]()
{
	fx::ServerInstanceBase::OnServerCreate.Connect([](fx::ServerInstanceBase* instance)
	{
		g_instance = instance;

		instance->GetComponent<fx::GameServer>()->OnTick.Connect([]()
		{
			static auto lastUpdate = std::chrono::steady_clock::now();
			auto now = std::chrono::steady_clock::now();

			if (now - lastUpdate < kHitInterval)
			{
				return;
			}

			lastUpdate = now;
			UpdateMarkerHits();
		});

		auto eventManager = instance->GetComponent<fx::ResourceManager>()->GetComponent<fx::ResourceEventManagerComponent>();
		auto clientRegistry = instance->GetComponent<fx::ClientRegistry>();

		eventManager->OnTriggerEvent.Connect([clientRegistry](const std::string& eventName, const std::string& eventPayload, const std::string& eventSource, bool* eventCanceled)
		{
			if (eventName != "__cfx_internal:syncedMarkersRequest" || eventSource.rfind("net:", 0) != 0)
			{
				return;
			}

			auto client = clientRegistry->GetClientByNetID(strtoul(eventSource.c_str() + 4, nullptr, 10));

			if (!client || client->GetData(kSnapshotSentKey))
			{
				return;
			}

			client->SetData(kSnapshotSentKey, true);

			auto target = fmt::sprintf("%d", client->GetNetId());

			for (const auto& [id, marker] : g_markers)
			{
				SendMarker(id, marker, target);
			}
		});
	}, 100);

	fx::Resource::OnInitializeInstance.Connect([](fx::Resource* resource)
	{
		std::string resourceName = resource->GetName();

		resource->OnStop.Connect([resourceName]()
		{
			for (auto it = g_markers.begin(); it != g_markers.end();)
			{
				if (it->second.owner == resourceName)
				{
					int id = it->first;
					it = g_markers.erase(it);
					SendMarkerRemoval(id);
				}
				else
				{
					++it;
				}
			}
		});
	});

	fx::ScriptEngine::RegisterNativeHandler("CREATE_SYNCED_MARKER", [](fx::ScriptContext& context)
	{
		int type = context.GetArgument<int>(0);

		if (type < 0 || type > kMaxMarkerType)
		{
			throw std::runtime_error(va("Marker type must be between 0 and %d, got %d.", kMaxMarkerType, type));
		}

		SyncedMarker marker;
		marker.owner = GetInvokingResourceName();
		marker.type = type;
		marker.position = CheckPosition(context, 1);
		marker.radius = CheckSize(context, 4, kMaxMarkerSize);
		marker.height = CheckSize(context, 5, kMaxMarkerSize);
		marker.red = CheckColorComponent(context, 6);
		marker.green = CheckColorComponent(context, 7);
		marker.blue = CheckColorComponent(context, 8);
		marker.alpha = CheckColorComponent(context, 9);

		int id = g_nextMarkerId++;
		auto& stored = g_markers.emplace(id, std::move(marker)).first->second;

		SendMarker(id, stored);
		context.SetResult<int>(id);
	});

	fx::ScriptEngine::RegisterNativeHandler("DELETE_SYNCED_MARKER", [](fx::ScriptContext& context)
	{
		DeleteMarker(context.GetArgument<int>(0));
	});

	fx::ScriptEngine::RegisterNativeHandler("DOES_SYNCED_MARKER_EXIST", [](fx::ScriptContext& context)
	{
		context.SetResult<bool>(g_markers.find(context.GetArgument<int>(0)) != g_markers.end());
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_SYNCED_MARKER_COORDS", [](fx::ScriptContext& context)
	{
		auto& marker = GetMarker(context.GetArgument<int>(0));
		marker.position = CheckPosition(context, 1);

		SendMarker(context.GetArgument<int>(0), marker);
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_SYNCED_MARKER_COLOR", [](fx::ScriptContext& context)
	{
		auto& marker = GetMarker(context.GetArgument<int>(0));
		marker.red = CheckColorComponent(context, 1);
		marker.green = CheckColorComponent(context, 2);
		marker.blue = CheckColorComponent(context, 3);
		marker.alpha = CheckColorComponent(context, 4);

		SendMarker(context.GetArgument<int>(0), marker);
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_SYNCED_MARKER_DRAW_DISTANCE", [](fx::ScriptContext& context)
	{
		auto& marker = GetMarker(context.GetArgument<int>(0));
		marker.drawDistance = CheckSize(context, 1, kMaxDrawDistance);

		SendMarker(context.GetArgument<int>(0), marker);
	});

	fx::ScriptEngine::RegisterNativeHandler("IS_PLAYER_IN_SYNCED_MARKER", [](fx::ScriptContext& context)
	{
		uint32_t netId = static_cast<uint32_t>(atoi(context.CheckArgument<const char*>(0)));
		auto& marker = GetMarker(context.GetArgument<int>(1));

		context.SetResult<bool>(marker.playersInside.find(netId) != marker.playersInside.end());
	});
});
