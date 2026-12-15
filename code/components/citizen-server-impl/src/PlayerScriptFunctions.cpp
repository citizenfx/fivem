#include "StdInc.h"

#include <ResourceManager.h>

#include <GameServer.h>

#include <ClientRegistry.h>
#include <ServerInstanceBaseRef.h>

#include <ResourceEventComponent.h>
#include <ServerEventComponent.h>

#include <PlayerName.h>

#include <ScriptEngine.h>

#include <se/Security.h>

#include <MakeClientFunction.h>

#include "fxScripting.h"

static void CreatePlayerCommands();
static void HandlePlayerTransferResponses(fx::ServerInstanceBase* instance);

static InitFunction initFunction([]()
{
	fx::ServerInstanceBase::OnServerCreate.Connect([](fx::ServerInstanceBase*)
	{
		CreatePlayerCommands();
	});

	fx::ServerInstanceBase::OnServerCreate.Connect([](fx::ServerInstanceBase* instance)
	{
		HandlePlayerTransferResponses(instance);
	}, 100);
});

static constexpr const char* kPendingTransferKey = "pendingTransfer";

static void HandlePlayerTransferResponses(fx::ServerInstanceBase* instance)
{
	auto resourceManager = instance->GetComponent<fx::ResourceManager>();
	auto eventManager = resourceManager->GetComponent<fx::ResourceEventManagerComponent>();
	auto clientRegistry = instance->GetComponent<fx::ClientRegistry>();

	eventManager->OnTriggerEvent.Connect([eventManager, clientRegistry](const std::string& eventName, const std::string& eventPayload, const std::string& eventSource, bool* eventCanceled)
	{
		if (eventName != "__cfx_internal:transferResponse" || eventSource.rfind("net:", 0) != 0)
		{
			return;
		}

		auto client = clientRegistry->GetClientByNetID(strtoul(eventSource.c_str() + 4, nullptr, 10));

		if (!client)
		{
			return;
		}

		std::string target;

		try
		{
			target = fx::AnyCast<std::string>(client->GetData(kPendingTransferKey));
		}
		catch (std::bad_any_cast&)
		{
			return;
		}

		client->SetData(kPendingTransferKey, nullptr);

		bool accepted = false;

		try
		{
			msgpack::unpacked unpacked = msgpack::unpack(eventPayload.data(), eventPayload.size());
			auto arguments = unpacked.get().as<std::vector<msgpack::object>>();

			if (!arguments.empty() && arguments[0].type == msgpack::type::BOOLEAN)
			{
				accepted = arguments[0].as<bool>();
			}
		}
		catch (std::exception&)
		{
		}

		eventManager->QueueEvent2("playerTransferResponse", { fmt::sprintf("internal-net:%d", client->GetNetId()) }, accepted, target);
	});
}

static void CreatePlayerCommands()
{
	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_NAME", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		return client->GetName().c_str();
	}));

	fx::ScriptEngine::RegisterNativeHandler("SET_PLAYER_NAME", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		std::string name = context.CheckArgument<const char*>(1);

		if (!fx::NormalizePlayerName(name) || name.empty())
		{
			return false;
		}

		std::string oldName = client->GetName();

		if (oldName == name)
		{
			return false;
		}

		client->SetName(name);

		std::string resourceName;

		fx::OMPtr<IScriptRuntime> runtime;
		if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
		{
			fx::Resource* resource = reinterpret_cast<fx::Resource*>(runtime->GetParentObject());

			if (resource)
			{
				resourceName = resource->GetName();
			}
		}

		auto resourceManager = fx::ResourceManager::GetCurrent();

		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// joining clients get their name as part of onPlayerJoining
		if (client->HasConnected())
		{
			instance->GetComponent<fx::ServerEventComponent>()->TriggerClientEvent("onPlayerNameChanged", std::optional<std::string_view>(), client->GetNetId(), oldName, name, resourceName);
		}

		/*NETEV onPlayerNameChanged SERVER
		/#*
		 * A server-side event that is triggered when a player's name is changed using SET_PLAYER_NAME.
		 *
		 * @param source - The player's NetID (a number in Lua/JS), **not a real argument, use [FromSource] or source**.
		 * @param oldName - The name the player had before the change.
		 * @param newName - The name the player has after the change, as normalized by the server.
		 * @param resourceName - The name of the resource that changed the name, or an empty string if it wasn't changed by a resource.
		 #/
		declare function onPlayerNameChanged(source: string, oldName: string, newName: string, resourceName: string): void;
		*/
		resourceManager->GetComponent<fx::ResourceEventManagerComponent>()->QueueEvent2("onPlayerNameChanged", { fmt::sprintf("internal-net:%d", client->GetNetId()) }, oldName, name, resourceName);

		return true;
	}));

	fx::ScriptEngine::RegisterNativeHandler("DOES_PLAYER_EXIST", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		auto matchID = atoi(context.CheckArgument<const char*>(0));

		return client->GetNetId() == matchID;
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_GUID", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		return client->GetGuid().c_str();
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_NUM_PLAYER_IDENTIFIERS", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		return client->GetIdentifiers().size();
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_IDENTIFIER", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		int idx = context.GetArgument<int>(1);

		if (idx < 0 || idx >= client->GetIdentifiers().size())
		{
			return (const char*)nullptr;
		}

		return client->GetIdentifiers()[idx].c_str();
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_IDENTIFIER_BY_TYPE", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		const std::vector<std::string>& identifiers = client->GetIdentifiers();
		std::string_view identifierType = context.CheckArgument<const char*>(1);

		for (int i = 0; i < identifiers.size(); ++i)
		{
			if (identifiers[i].rfind(identifierType, 0) != std::string::npos)
			{
				return identifiers[i].c_str();
			}
		}

		return (const char*)nullptr;
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_NUM_PLAYER_TOKENS", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		return client->GetTokens().size();
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_TOKEN", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		int idx = context.GetArgument<int>(1);

		if (idx < 0 || idx >= client->GetTokens().size())
		{
			return (const char*)nullptr;
		}

		return client->GetTokens()[idx].c_str();
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_ENDPOINT", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		static thread_local std::string str;
		str = client->GetTcpEndPoint();

		return str.c_str();
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_PING", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		fx::NetPeerStackBuffer stackBuffer;
		gscomms_get_peer(client->GetPeer(), stackBuffer);
		auto peer = stackBuffer.GetBase();

		if (!peer)
		{
			return -1;
		}

		return int(peer->GetPing());
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_PEER_STATISTICS", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		const int peerStatistic = context.GetArgument<uint8_t>(1);

		if (peerStatistic >= fx::ENetPeerStatistics::MAX)
		{
			throw std::runtime_error(va("Argument 1 is out of range, max peer statistics is %d, got %d", fx::ENetPeerStatistics::MAX - 1, peerStatistic));
		}

		fx::NetPeerStackBuffer stackBuffer;
		gscomms_get_peer(client->GetPeer(), stackBuffer);
		auto peer = stackBuffer.GetBase();

		if (!peer)
		{
			return 0;
		}

		return static_cast<int>(peer->GetENetStatistics(static_cast<fx::ENetPeerStatistics>(peerStatistic)));
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_LAST_MSG", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		return (msec() - client->GetLastSeen()).count();
	}, 0x7fffffff));

	fx::ScriptEngine::RegisterNativeHandler("DROP_PLAYER", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		// don't allow dropping of a player that hasn't finished connecting/configuring
		if (!client->HasConnected())
		{
			return false;
		}

		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the game server
		auto server = instance->GetComponent<fx::GameServer>();

		std::string resourceName;
		
		fx::OMPtr<IScriptRuntime> runtime;
		if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
		{
			fx::Resource* resource = reinterpret_cast<fx::Resource*>(runtime->GetParentObject());

			if (resource)
			{
				resourceName = resource->GetName();
			}
		}

		server->DropClientWithReason(client, resourceName, fx::ClientDropReason::RESOURCE, context.CheckArgument<const char*>(1));

		return true;
	}));

	fx::ScriptEngine::RegisterNativeHandler("REQUEST_PLAYER_TRANSFER", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		if (!client->HasConnected())
		{
			return false;
		}

		std::string target = context.CheckArgument<const char*>(1);
		const char* messageArgument = context.GetArgument<const char*>(2);
		std::string message = messageArgument ? messageArgument : "";

		if (target.empty() || target.size() > 255 || message.size() > 512)
		{
			return false;
		}

		auto resourceManager = fx::ResourceManager::GetCurrent();
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();
		auto hostname = instance->GetComponent<fx::GameServer>()->GetVariable("sv_hostname");

		client->SetData(kPendingTransferKey, target);

		instance->GetComponent<fx::ServerEventComponent>()->TriggerClientEvent("__cfx_internal:transferRequest", fmt::sprintf("%d", client->GetNetId()), target, message, hostname);

		return true;
	}));

	fx::ScriptEngine::RegisterNativeHandler("IS_PLAYER_ACE_ALLOWED", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		const char* object = context.CheckArgument<const char*>(1);

		se::ScopedPrincipalReset reset;
		auto principalScope = client->EnterPrincipalScope();

		return seCheckPrivilege(object);
	}));

	static thread_local std::vector<fx::ClientWeakPtr> clients;

	fx::ScriptEngine::RegisterNativeHandler("GET_NUM_PLAYER_INDICES", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// clear the old list
		clients.clear();

		// get the client registry
		auto registry = instance->GetComponent<fx::ClientRegistry>();

		registry->ForAllClients([&](const fx::ClientSharedPtr& client)
		{
			if (!client->HasConnected())
			{
				return;
			}

			clients.push_back(client);
		});

		context.SetResult(clients.size());
	});

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_FROM_INDEX", [](fx::ScriptContext& context)
	{
		int i = context.GetArgument<int>(0);
		if (i < 0 || i >= clients.size())
		{
			context.SetResult(nullptr);
			return;
		}

		auto lc = clients[i].lock();
		if (!lc)
		{
			context.SetResult(nullptr);
			return;
		}

		static thread_local std::string clientId;
		clientId = fmt::sprintf("%d", lc->GetNetId());

		context.SetResult(clientId.c_str());
	});

	fx::ScriptEngine::RegisterNativeHandler("GET_HOST_ID", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the client registry
		auto registry = instance->GetComponent<fx::ClientRegistry>();

		// get the host
		auto host = registry->GetHost();

		if (!host)
		{
			context.SetResult(nullptr);
		}
		else
		{
			static thread_local std::string id;
			id = std::to_string(host->GetNetId());

			context.SetResult(id.c_str());
		}
	});

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_PED", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client) -> uint32_t
	{
		try
		{
			return fx::AnyCast<uint32_t>(client->GetData("playerEntity"));
		}
		catch (std::bad_any_cast&)
		{
			return 0;
		}
	}));

	fx::ScriptEngine::RegisterNativeHandler("GET_PLAYER_TIME_ONLINE", MakeClientFunction([](fx::ScriptContext& context, const fx::ClientSharedPtr& client)
	{
		return client->GetSecondsOnline();
	}));
}
