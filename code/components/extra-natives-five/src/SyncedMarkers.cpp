#include "StdInc.h"

#include <NetLibrary.h>
#include <ResourceManager.h>
#include <ResourceEventComponent.h>
#include <scrEngine.h>

#include <msgpack.hpp>

#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace
{
constexpr uint64_t kPlayerPedIdHash = 0xD80958FC74E988A6;
constexpr uint64_t kGetEntityCoordsHash = 0x3FEF770D40960D5A;
constexpr uint64_t kDrawMarkerHash = 0x28477EC23D892089;

struct ClientMarker
{
	int type = 1;
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float radius = 1.0f;
	float height = 1.0f;
	int red = 255;
	int green = 255;
	int blue = 255;
	int alpha = 255;
	float drawDistance = 100.0f;
	bool inside = false;
};

std::mutex g_markersMutex;
std::map<int, ClientMarker> g_markers;
bool g_snapshotRequested = false;
NetLibrary* g_netLibrary;

void ResetMarkers()
{
	std::lock_guard _(g_markersMutex);
	g_markers.clear();
	g_snapshotRequested = false;
}

void HandleMarkerSet(const std::vector<msgpack::object>& arguments)
{
	if (arguments.size() < 12)
	{
		return;
	}

	int id = arguments[0].as<int>();

	ClientMarker marker;
	marker.type = arguments[1].as<int>();
	marker.x = arguments[2].as<float>();
	marker.y = arguments[3].as<float>();
	marker.z = arguments[4].as<float>();
	marker.radius = arguments[5].as<float>();
	marker.height = arguments[6].as<float>();
	marker.red = arguments[7].as<int>();
	marker.green = arguments[8].as<int>();
	marker.blue = arguments[9].as<int>();
	marker.alpha = arguments[10].as<int>();
	marker.drawDistance = arguments[11].as<float>();

	std::lock_guard _(g_markersMutex);

	if (auto it = g_markers.find(id); it != g_markers.end())
	{
		marker.inside = it->second.inside;
		it->second = marker;
	}
	else
	{
		g_markers.emplace(id, marker);
	}
}

void HandleMarkerRemove(const std::vector<msgpack::object>& arguments)
{
	if (arguments.empty())
	{
		return;
	}

	std::lock_guard _(g_markersMutex);
	g_markers.erase(arguments[0].as<int>());
}

void HandleMarkerEvent(const std::string& eventName, const std::string& eventPayload)
{
	try
	{
		msgpack::unpacked unpacked = msgpack::unpack(eventPayload.data(), eventPayload.size());
		auto arguments = unpacked.get().as<std::vector<msgpack::object>>();

		if (eventName == "__cfx_internal:syncedMarkerSet")
		{
			HandleMarkerSet(arguments);
		}
		else
		{
			HandleMarkerRemove(arguments);
		}
	}
	catch (std::exception& e)
	{
		trace("Failed to read a synced marker update: %s\n", e.what());
	}
}

bool HookMarkerEvents()
{
	static bool hooked = false;

	if (hooked)
	{
		return true;
	}

	auto resourceManager = fx::ResourceManager::GetCurrent();

	if (!resourceManager)
	{
		return false;
	}

	auto eventComponent = resourceManager->GetComponent<fx::ResourceEventManagerComponent>();

	if (!eventComponent.GetRef())
	{
		return false;
	}

	eventComponent->OnTriggerEvent.Connect([](const std::string& eventName, const std::string& eventPayload, const std::string& eventSource, bool* eventCanceled)
	{
		if ((eventName == "__cfx_internal:syncedMarkerSet" || eventName == "__cfx_internal:syncedMarkerRemove") && eventSource.rfind("net:", 0) == 0)
		{
			HandleMarkerEvent(eventName, eventPayload);
		}
	});

	hooked = true;
	return true;
}

void RequestSnapshot()
{
	msgpack::sbuffer buffer;
	msgpack::packer<msgpack::sbuffer> packer(buffer);
	packer.pack_array(0);

	g_netLibrary->SendNetEvent("__cfx_internal:syncedMarkersRequest", std::string(buffer.data(), buffer.size()));}

class SyncedMarkerThread : public CfxThread
{
public:
	virtual void DoRun() override
	{
		if (!g_netLibrary || g_netLibrary->GetConnectionState() != NetLibrary::CS_ACTIVE || !HookMarkerEvents())
		{
			return;
		}

		std::vector<std::pair<const char*, int>> events;

		{
			std::lock_guard _(g_markersMutex);

			if (!g_snapshotRequested)
			{
				g_snapshotRequested = true;
				RequestSnapshot();
			}

			if (g_markers.empty())
			{
				return;
			}

			int ped = NativeInvoke::Invoke<kPlayerPedIdHash, int>();
			auto coords = NativeInvoke::Invoke<kGetEntityCoordsHash, scrVector>(ped, true);

			for (auto& [id, marker] : g_markers)
			{
				float dx = coords.x - marker.x;
				float dy = coords.y - marker.y;
				float dz = coords.z - marker.z;
				float horizontalSq = dx * dx + dy * dy;

				if (horizontalSq + dz * dz <= marker.drawDistance * marker.drawDistance)
				{
					NativeInvoke::Invoke<kDrawMarkerHash, void>(marker.type,
						marker.x, marker.y, marker.z,
						0.0f, 0.0f, 0.0f,
						0.0f, 0.0f, 0.0f,
						marker.radius * 2.0f, marker.radius * 2.0f, marker.height,
						marker.red, marker.green, marker.blue, marker.alpha,
						false, false, 2, false,
						static_cast<const char*>(nullptr), static_cast<const char*>(nullptr),
						false);
				}

				bool inside = horizontalSq <= marker.radius * marker.radius && dz >= 0.0f && dz <= marker.height;

				if (inside != marker.inside)
				{
					marker.inside = inside;
					events.emplace_back(inside ? "onClientSyncedMarkerEnter" : "onClientSyncedMarkerExit", id);
				}
			}
		}

		if (events.empty())
		{
			return;
		}

		if (auto resourceManager = fx::ResourceManager::GetCurrent())
		{
			auto eventManager = resourceManager->GetComponent<fx::ResourceEventManagerComponent>();

			for (const auto& [eventName, id] : events)
			{
				eventManager->QueueEvent2(eventName, {}, id);
			}
		}
	}
};

SyncedMarkerThread g_markerThread;
}

static InitFunction initFunction([]()
{
	NetLibrary::OnNetLibraryCreate.Connect([](NetLibrary* netLibrary)
	{
		g_netLibrary = netLibrary;

		netLibrary->OnFinalizeDisconnect.Connect([](NetAddress)
		{
			ResetMarkers();
		});
	});

	rage::scrEngine::OnScriptInit.Connect([]()
	{
		rage::scrEngine::CreateThread(g_markerThread.GetThread());
	});
});
