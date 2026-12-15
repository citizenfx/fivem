/*
* This file is part of the Cfx project - https://cfx.re/
*
* See LICENSE in the root of the source tree for information
* regarding licensing.
*/

#include <StdInc.h>
#include <ResourceManager.h>
#include <ResourceEventComponent.h>
#include <EventReassemblyComponent.h>

#include "fxScripting.h"
#include "Resource.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <queue>

#include <ScriptEngine.h>

#include <CachedResourceMounter.h>
#include <CachedResourceMounterWrap.h>
#include <HttpClient.h>

#include <NetLibrary.h>

#include <nutsnbolts.h>

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/error/error.h>

#include <boost/algorithm/string.hpp>

#include <skyr/percent_encode.hpp>
#include <skyr/url.hpp>

#include <CoreConsole.h>

#include <Error.h>

#include <ICoreGameInit.h>

#include <ResourceGameLifetimeEvents.h>

#include <tbb/concurrent_queue.h>

#include <pplawait.h>
#include <experimental/resumable>

#include <json.hpp>

#include "NetBitVersion.h"
#include "NetEvent.h"
#include "NetEventPacketHandler.h"
#include "ReassembledEventPacketHandler.h"
#include "ResourceStartPacketHandler.h"
#include "ResourceStopPacketHandler.h"
#include "ScriptWarnings.h"
#include "ServerCommand.h"

#include "NetLibraryResourcesComponent.h"

static tbb::concurrent_queue<std::function<void()>> executeNextGameFrame;
static NetAddress g_netAddress;

static std::mutex g_resourceStartRequestMutex;
static std::set<std::string> g_resourceStartRequestSet;

using ResultTuple = std::tuple<tl::expected<fwRefContainer<fx::Resource>, fx::ResourceManagerError>, std::string>;

namespace
{
class JoinTiming
{
public:
	void Begin()
	{
		std::lock_guard _(m_mutex);
		m_start = std::chrono::steady_clock::now();
		m_active = true;
	}

	void Mark(const std::string& label, const std::string& detail = {})
	{
		std::lock_guard _(m_mutex);

		if (!m_active)
		{
			return;
		}

		auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_start).count();
		trace("[JoinTiming] +%7lld ms  %s%s%s\n", static_cast<long long>(elapsed), label, detail.empty() ? "" : "  ", detail);
	}

private:
	std::mutex m_mutex;
	std::chrono::steady_clock::time_point m_start;
	bool m_active = false;
};

JoinTiming g_joinTiming;

class DownloadSlots
{
public:
	explicit DownloadSlots(int count)
		: m_free(count)
	{
	}

	pplx::task<void> Acquire()
	{
		std::lock_guard _(m_mutex);

		if (m_free > 0)
		{
			--m_free;
			return pplx::task_from_result();
		}

		pplx::task_completion_event<void> waiter;
		m_waiters.push(waiter);

		return pplx::task<void>{ waiter };
	}

	void Release()
	{
		pplx::task_completion_event<void> next;

		{
			std::lock_guard _(m_mutex);

			if (m_waiters.empty())
			{
				++m_free;
				return;
			}

			next = m_waiters.front();
			m_waiters.pop();
		}

		next.set();
	}

private:
	std::mutex m_mutex;
	int m_free;
	std::queue<pplx::task_completion_event<void>> m_waiters;
};

ConVar<int> g_resourceDownloadConcurrency("cl_resourceDownloadConcurrency", ConVar_Archive, 8);
ConVar<int> g_deferredDownloadConcurrency("cl_deferredDownloadConcurrency", ConVar_Archive, 2);
ConVar<int> g_deferredStartBudgetMs("cl_deferredStartBudgetMs", ConVar_Archive, 4);

const char* ConnectionStateName(NetLibrary::ConnectionState state)
{
	switch (state)
	{
		case NetLibrary::CS_IDLE: return "idle";
		case NetLibrary::CS_INITING: return "initing";
		case NetLibrary::CS_INITRECEIVED: return "init received";
		case NetLibrary::CS_DOWNLOADING: return "downloading";
		case NetLibrary::CS_DOWNLOADCOMPLETE: return "download complete";
		case NetLibrary::CS_FETCHING: return "fetching";
		case NetLibrary::CS_CONNECTING: return "connecting";
		case NetLibrary::CS_CONNECTED: return "connected";
		case NetLibrary::CS_ACTIVE: return "active";
	}

	return "unknown";
}
}

static std::string CrackResourceName(const std::string& uri)
{
	auto parsed = skyr::make_url(uri);

	if (parsed)
	{
		if (!parsed->host().empty())
		{
			return parsed->host();
		}
	}

	assert(!"Should not be reached.");
	return "MISSING";
}

// helper to UrlEncode for server releases that support this
static auto UrlEncodeWrap(const std::string& base, const std::string& str)
{
	auto baseUrl = skyr::make_url(base);

	if (baseUrl)
	{
		std::string strCopy(str);
		boost::algorithm::replace_all(strCopy, "+", "%2B");

		auto url = skyr::make_url(strCopy, *baseUrl);

		if (url)
		{
			return url->href();
		}
	}

	return base + str;
};

static std::mutex progressMutex;
static std::optional<std::tuple<std::string, int, int, bool>> nextProgress;
static pplx::cancellation_token_source cts;

static void ThrottledConnectionProgress(const std::string& string, int count, int total, bool cancelable)
{
	std::lock_guard<std::mutex> _(progressMutex);
	nextProgress = { string, count, total, cancelable };
}

static void QueueDeferredProgressEvent(const std::string& resourceName, int mounted, int total)
{
	executeNextGameFrame.push([resourceName, mounted, total]()
	{
		auto eventManager = Instance<fx::ResourceManager>::Get()->GetComponent<fx::ResourceEventManagerComponent>();
		eventManager->QueueEvent2("onClientDeferredResourceProgress", {}, resourceName, mounted, total);
	});
}

static pplx::task<std::vector<ResultTuple>> DownloadResources(std::vector<std::string> requiredResources, pplx::cancellation_token token, int concurrency, bool background)
{
	struct ProgressData
	{
		std::atomic<int> current;
		std::atomic<int> downloaded;
		int total;
	};

	using ResourceResult = tl::expected<fwRefContainer<fx::Resource>, fx::ResourceManagerError>;

	fx::ResourceManager* manager = Instance<fx::ResourceManager>::Get();

	auto progressCounter = std::make_shared<ProgressData>();
	progressCounter->current = 0;
	progressCounter->downloaded = 0;
	progressCounter->total = requiredResources.size();

	std::vector<fwRefContainer<fx::Resource>> oldResources;

	for (const auto& resourceUri : requiredResources)
	{
		if (auto oldResource = manager->GetResource(CrackResourceName(resourceUri), false); oldResource.GetRef())
		{
			oldResources.push_back(oldResource);
		}
	}

	if (!oldResources.empty())
	{
		// removing resources should happen on the main thread to prevent deadlocks in odd ScRTs
		static auto icgi = Instance<ICoreGameInit>::Get();
		if (icgi->GetGameLoaded())
		{
			pplx::task_completion_event<void> tce;

			executeNextGameFrame.push([tce, manager, oldResources]()
			{
				for (const auto& oldResource : oldResources)
				{
					manager->RemoveResource(oldResource);
				}

				tce.set();
			});

			co_await pplx::task<void>{ tce };
		}
		else
		{
			for (const auto& oldResource : oldResources)
			{
				manager->RemoveResource(oldResource);
			}
		}
	}

	concurrency = std::clamp(concurrency, 1, 32);
	auto slots = std::make_shared<DownloadSlots>(concurrency);

	std::vector<pplx::task<ResultTuple>> downloads;
	downloads.reserve(requiredResources.size());

	for (const auto& resourceUri : requiredResources)
	{
		auto resourceName = CrackResourceName(resourceUri);

		downloads.push_back(slots->Acquire().then([manager, slots, token, background, progressCounter, resourceUri, resourceName]() -> pplx::task<ResultTuple>
		{
			if (token.is_canceled())
			{
				slots->Release();

				return pplx::task_from_result(ResultTuple{ tl::make_unexpected(fx::ResourceManagerError{ "Resource download was canceled." }), resourceName });
			}

			auto mounterRef = manager->GetMounterForUri(resourceUri);
			static_cast<fx::CachedResourceMounter*>(mounterRef.GetRef())->AddStatusCallback(resourceName, [resourceName, token, background, progressCounter, countedDownload = std::make_shared<std::atomic<bool>>(false)](fx::CachedResourceMounter::StatusType statusType, int downloadCurrent, int downloadTotal)
			{
				if (token.is_canceled())
				{
					return;
				}

				if (statusType == fx::CachedResourceMounter::StatusType::Downloading && !countedDownload->exchange(true))
				{
					progressCounter->downloaded++;
				}

				if (background)
				{
					return;
				}

				std::string_view statusTypeString = (statusType == fx::CachedResourceMounter::StatusType::Downloading) ? "Downloading" : "Verifying";

				ThrottledConnectionProgress(fmt::sprintf("%s %s (%d of %d - %.2f/%.2f MiB)", statusTypeString, resourceName, progressCounter->current, progressCounter->total,
					downloadCurrent / 1024.0f / 1024.0f, downloadTotal / 1024.0f / 1024.0f), progressCounter->current, progressCounter->total, true);
			});

			return manager->AddResourceWithError(resourceUri).then([slots, background, progressCounter, resourceName](pplx::task<ResourceResult> task)
			{
				slots->Release();

				ResourceResult resource = tl::make_unexpected(fx::ResourceManagerError{ "Unknown error." });

				try
				{
					resource = task.get();
				}
				catch (const std::exception& e)
				{
					resource = tl::make_unexpected(fx::ResourceManagerError{ e.what() });
				}

				int currentCount = progressCounter->current.fetch_add(1) + 1;

				if (background)
				{
					QueueDeferredProgressEvent(resourceName, currentCount, progressCounter->total);
				}
				else
				{
					ThrottledConnectionProgress(fmt::sprintf("Mounted %s (%d of %d)", resourceName, currentCount, progressCounter->total), currentCount, progressCounter->total, true);
				}

				return ResultTuple{ resource, resourceName };
			});
		}));
	}

	std::vector<ResultTuple> list;

	if (!downloads.empty())
	{
		list = co_await pplx::when_all(downloads.begin(), downloads.end());
	}

	g_joinTiming.Mark(background ? "deferred download loop done" : "resource download loop done", fmt::sprintf("%d of %d resource.rpf downloaded, rest verified from cache, concurrency %d", progressCounter->downloaded.load(), progressCounter->total, concurrency));

	co_return list;
}

struct DeferredStartBatch
{
	std::vector<fwRefContainer<fx::Resource>> resources;
	pplx::cancellation_token token = pplx::cancellation_token::none();
	size_t next = 0;
	int started = 0;
};

static std::mutex g_deferredMutex;
static pplx::cancellation_token_source g_deferredCts;
static std::optional<DeferredStartBatch> g_deferredStartBatch;

static pplx::cancellation_token ResetDeferredDownloads()
{
	std::lock_guard _(g_deferredMutex);

	g_deferredCts.cancel();
	g_deferredCts = pplx::cancellation_token_source();

	return g_deferredCts.get_token();
}

static void DownloadDeferredResources(std::vector<std::string> deferredResources)
{
	auto token = ResetDeferredDownloads();

	g_joinTiming.Mark("deferred downloads begin", fmt::sprintf("%d resources", deferredResources.size()));

	DownloadResources(std::move(deferredResources), token, g_deferredDownloadConcurrency.GetValue(), true).then([token](std::vector<ResultTuple> results)
	{
		if (token.is_canceled())
		{
			return;
		}

		DeferredStartBatch batch;
		batch.token = token;

		for (auto& [result, resourceName] : results)
		{
			if (!result)
			{
				trace("Deferred resource %s could not be loaded: %s\n", resourceName, result.error().Get());
				continue;
			}

			batch.resources.push_back(*result);
		}

		executeNextGameFrame.push([batch]()
		{
			g_deferredStartBatch = batch;
		});
	});
}

static void StartDeferredResourcesStep(NetLibrary* netLibrary)
{
	if (!g_deferredStartBatch)
	{
		return;
	}

	auto& batch = *g_deferredStartBatch;

	if (batch.token.is_canceled())
	{
		g_deferredStartBatch.reset();
		return;
	}

	if (!Instance<ICoreGameInit>::Get()->GetGameLoaded() || netLibrary->GetConnectionState() != NetLibrary::CS_ACTIVE)
	{
		return;
	}

	if (batch.next == 0)
	{
		g_joinTiming.Mark("deferred resource start begin", fmt::sprintf("%d resources", batch.resources.size()));
	}

	fx::ResourceManager* manager = Instance<fx::ResourceManager>::Get();
	const auto budgetEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(g_deferredStartBudgetMs.GetValue());

	while (batch.next < batch.resources.size())
	{
		const auto& resource = batch.resources[batch.next++];

		if (manager->GetResource(resource->GetName(), false).GetRef() != resource.GetRef())
		{
			continue;
		}

		if (resource->GetState() == fx::ResourceState::Started || resource->Start())
		{
			batch.started++;
		}
		else
		{
			trace("Couldn't start deferred resource %s.\n", resource->GetName());
		}

		if (std::chrono::steady_clock::now() >= budgetEnd)
		{
			break;
		}
	}

	if (batch.next < batch.resources.size())
	{
		return;
	}

	const int started = batch.started;
	const int total = static_cast<int>(batch.resources.size());
	g_deferredStartBatch.reset();

	g_joinTiming.Mark("deferred resources started", fmt::sprintf("%d of %d", started, total));
	manager->GetComponent<fx::ResourceEventManagerComponent>()->QueueEvent2("onClientDeferredResourcesStarted", {}, started, total);
}

namespace fx
{
	size_t g_eventReassemblyGameFrameCookie = -1;
	
	void TriggerLatentServerEventInternal(fx::ScriptContext& context)
	{
		std::string eventName = context.GetArgument<const char*>(0);
		size_t payloadSize = context.GetArgument<uint32_t>(2);

		std::string_view eventPayload = std::string_view(context.GetArgument<const char*>(1), payloadSize);

		int bps = context.GetArgument<int>(3);

		auto reassembler = Instance<fx::ResourceManager>::Get()->GetComponent<fx::EventReassemblyComponent>();
		if (Instance<ICoreGameInit>::Get()->IsNetVersionOrHigher(net::NetBitVersion::netVersion5))
		{
			reassembler->TriggerEventV2(0, eventName, eventPayload, bps);
		}
		else
		{
			reassembler->TriggerEvent(0, std::string_view{ eventName.c_str(), eventName.size() + 1 }, eventPayload, bps);
		}
	}

	void TriggerDisabledLatentServerEventInternal(fx::ScriptContext& context)
	{
		fx::scripting::Warningf("natives", "TRIGGER_LATENT_SERVER_EVENT_INTERNAL requires setr sv_enableNetEventReassembly true\n");
	}

	void EnableEventReassemblyChanged(internal::ConsoleVariableEntry<bool>* variableEntry)
	{
		OnGameFrame.Disconnect(g_eventReassemblyGameFrameCookie);

		g_eventReassemblyGameFrameCookie = -1;

		if (variableEntry->GetRawValue())
		{
			g_eventReassemblyGameFrameCookie = OnGameFrame.Connect([]()
			{
				auto reassembler = Instance<fx::ResourceManager>::Get()->GetComponent<fx::EventReassemblyComponent>();
				reassembler->NetworkTick();
			});
		}
	}

	ConVar<bool> g_enableEventReassembly("sv_enableNetEventReassembly", ConVar_Replicated, true, EnableEventReassemblyChanged);
}

void NetLibraryResourcesComponent::UpdateOneResource()
{
	if (!m_resourceUpdateQueue.empty())
	{
		auto resource = m_resourceUpdateQueue.front();
		m_resourceUpdateQueue.pop();

		UpdateResources(resource, [this, resource]()
		{
			std::lock_guard _(g_resourceStartRequestMutex);
			g_resourceStartRequestSet.erase(resource);

			executeNextGameFrame.push([this]()
			{
				UpdateOneResource();
			});
		});
	}
}

void NetLibraryResourcesComponent::UpdateResources(const std::string& updateList, const std::function<void()>& doneCb)
{
	NetAddress address = g_netAddress;

	// fetch configuration
	HttpClient* httpClient = Instance<HttpClient>::Get();

	// build request
	std::map<std::string, std::string> postMap;
	postMap["method"] = "getConfiguration";

	if (!updateList.empty())
	{
		postMap["resources"] = updateList;
	}

	HttpRequestOptions options;

	std::string connectionToken;
	if (Instance<ICoreGameInit>::Get()->GetData("connectionToken", &connectionToken))
	{
		options.headers["X-CitizenFX-Token"] = connectionToken;
	}

	std::string addressAddress = address.GetAddress();
	uint32_t addressPort = address.GetPort();

	auto curServerUrl = fmt::sprintf("https://%s/", m_netLibrary->GetCurrentPeer().ToString());

	// #TODO: remove this once server version with `18d5259f60dd203b5705130491ddda4e95665171` becomes mandatory
	auto curServerUrlNonTls = fmt::sprintf("http://%s/", m_netLibrary->GetCurrentPeer().ToString());

	options.progressCallback = [](const ProgressInfo& progress)
	{
		if (progress.downloadTotal != 0)
		{
			ThrottledConnectionProgress(fmt::sprintf("Downloading content manifest (%.2f/%.2f kB)",
										progress.downloadNow / 1000.0, progress.downloadTotal / 1000.0),
			0, 1, false);
		}
		else if (progress.downloadNow != 0)
		{
			ThrottledConnectionProgress(fmt::sprintf("Downloading content manifest (%.2f kB)",
										progress.downloadNow / 1000.0),
			0, 1, false);
		}
	};

	ThrottledConnectionProgress("Downloading content manifest...", 0, 1, false);

	const bool fullUpdate = updateList.empty();

	if (fullUpdate)
	{
		g_joinTiming.Mark("manifest request sent");
	}

	httpClient->DoPostRequest(fmt::sprintf("%sclient", curServerUrlNonTls), httpClient->BuildPostString(postMap), options,
		[this, httpClient, address, curServerUrl, updateList, doneCb, fullUpdate](bool result, const char* data, size_t size)
	{
		if (fullUpdate)
		{
			g_joinTiming.Mark("manifest received", fmt::sprintf("%.1f KiB", size / 1024.0));
		}

		// keep a reference to the HTTP client
		auto httpClientRef = httpClient;
		auto addressClone = address; // due to non-const-safety

		// handle failure
		if (!result)
		{
			m_netLibrary->SetRichError(nlohmann::json::object({
															{ "fault", "server" },
															{ "action", "#ErrorAction_TryAgainContactOwner" },
															})
									 .dump());

			static ConVar<bool> streamerMode("ui_streamerMode", ConVar_UserPref, false);
			std::string errorData = fmt::sprintf(" Error state: %s", std::string{ data, size });

			if (streamerMode.GetValue())
			{
				errorData = "";
			}

			GlobalError("Obtaining configuration from server failed.%s", errorData);
			return;
		}

		ThrottledConnectionProgress("Loading content manifest...", 0, 1, false);

		// 'get' the server host
		std::string serverHost = addressClone.GetAddress() + va(":%d", addressClone.GetPort());

		// start parsing the result
		rapidjson::Document node;
		node.Parse(data, size);

		if (node.HasParseError())
		{
			auto err = node.GetParseError();

			m_netLibrary->SetRichError(nlohmann::json::object({
															{ "fault", "server" },
															{ "action", "#ErrorAction_TryAgainContactOwner" },
															})
									 .dump());

			trace("Failed to parse content manifest:\n%s\nError code: %s (offset: %d)\n", data, rapidjson::GetParseError_En(err), node.GetErrorOffset());
			GlobalError("Failed to parse content manifest: %s (at offset %d) - see the console log for details", rapidjson::GetParseError_En(err), node.GetErrorOffset());

			return;
		}

		if (!node.IsObject())
		{
			GlobalError("Obtaining configuration from server failed. JSON data was not an object.");

			return;
		}

		if (node.HasMember("error") && node["error"].IsString())
		{
			m_netLibrary->SetRichError(nlohmann::json::object({
															{ "fault", "server" },
															{ "action", "#ErrorAction_TryAgainContactOwner" },
															})
									 .dump());

			GlobalError("Obtaining configuration from server failed. Error text: %s", node["error"].GetString());

			return;
		}

		// more stuff from downloadmgr
		bool hasValidResources = true;

		if (!node.HasMember("resources") || !node["resources"].IsArray())
		{
			hasValidResources = false;
		}

		if (hasValidResources)
		{
			if (!node.HasMember("fileServer") || !node["fileServer"].IsString())
			{
				hasValidResources = false;
			}
		}

		fx::ResourceManager* manager = Instance<fx::ResourceManager>::Get();

		std::vector<std::string> requiredResources;
		std::vector<std::string> deferredResources;
		size_t manifestFileCount = 0;
		size_t manifestStreamFileCount = 0;

		manager->OnContentManifestDownloaded(node);

		fx::OnLockStreaming();

		if (hasValidResources)
		{
			auto& resources = node["resources"];

			std::string origBaseUrl = node["fileServer"].GetString();
			std::stringstream formattedResources;
			size_t formatCount = 0;

			for (auto it = resources.Begin(); it != resources.End(); it++)
			{
				auto& resource = *it;

				std::string baseUrl = origBaseUrl;

				if (it->HasMember("fileServer") && (*it)["fileServer"].IsString())
				{
					baseUrl = (*it)["fileServer"].GetString();
				}

				boost::algorithm::replace_all(baseUrl, "http://%s/", curServerUrl);
				boost::algorithm::replace_all(baseUrl, "https://%s/", curServerUrl);

				// define the resource in the mounter
				std::string resourceName = resource["name"].GetString();

				// get the mounter, first
				auto uri = "global://" + resourceName;

				{
					auto rit = resource.FindMember("uri");

					if (rit != resource.MemberEnd())
					{
						const auto& value = rit->value;

						if (value.IsString())
						{
							uri = value.GetString();
						}
					}
				}

				fwRefContainer<fx::CachedResourceMounter> mounter = manager->GetMounterForUri(uri);

				if (!mounter.GetRef())
				{
					trace("Resource URI %s has no mounter.\n", uri);
					GlobalError("Could not get resource mounter for resource %s.", resourceName);
					break;
				}

				// ok
				std::string resourceBaseUrl = fmt::sprintf("%s/%s/", baseUrl, resourceName);

				mounter->RemoveResourceEntries(resourceName);

				auto& files = resource["files"];
				manifestFileCount += files.MemberCount();

				for (auto i = files.MemberBegin(); i != files.MemberEnd(); i++)
				{
					fwString filename = i->name.GetString();

					mounter->AddResourceEntry(resourceName, filename, i->value.GetString(), UrlEncodeWrap(resourceBaseUrl, filename));
				}

				if (resource.HasMember("streamFiles"))
				{
					auto& streamFiles = resource["streamFiles"];
					manifestStreamFileCount += streamFiles.MemberCount();

					for (auto i = streamFiles.MemberBegin(); i != streamFiles.MemberEnd(); i++)
					{
						fwString filename = i->name.GetString();
						fwString hash = i->value["hash"].GetString();

						fx::StreamingEntryData entry;

						if (i->value.HasMember("rscPagesPhysical"))
						{
							uint32_t rscPagesPhysical = i->value["rscPagesPhysical"].GetUint();
							uint32_t rscPagesVirtual = i->value["rscPagesVirtual"].GetUint();
							uint32_t rscVersion = i->value["rscVersion"].GetUint();

							entry.rscVersion = rscVersion;
							entry.rscPagesPhysical = rscPagesPhysical;
							entry.rscPagesVirtual = rscPagesVirtual;
						}
						else
						{
							entry.rscVersion = 0;
							entry.rscPagesVirtual = i->value["size"].GetUint();
							entry.rscPagesPhysical = 0;
						}

						if (i->value.HasMember("e"))
						{
							entry.e = i->value["e"].GetBool();
						}

						uint32_t size = i->value["size"].GetUint();
						auto rawSize = size;

						// handle >16 MiB resources
						if (size >= (16 * 1024 * 1024))
						{
#ifdef GTA_FIVE
							// marker size (for pgStreamer) to indicate that this will be read from the file header
							size = 0xFFFFFF;
#else
							// not supported (or at least - not known how to support)
							continue;
#endif
						}

						mounter->AddResourceEntry(resourceName, filename, hash, UrlEncodeWrap(resourceBaseUrl, filename), size, {
																																{ "rscVersion", std::to_string(entry.rscVersion) },
																																{ "rscPagesPhysical", std::to_string(entry.rscPagesPhysical) },
																																{ "rscPagesVirtual", std::to_string(entry.rscPagesVirtual) },
																																{ "rawSize", std::to_string(rawSize) },
																																{ "e", std::to_string(entry.e) },
																																});

						entry.filePath = mounter->FormatPath(resourceName, filename);
						entry.resourceName = resourceName;

						fx::OnAddStreamingResource(entry);
					}
				}

				auto deferredIt = resource.FindMember("deferred");

				if (fullUpdate && deferredIt != resource.MemberEnd() && deferredIt->value.IsBool() && deferredIt->value.GetBool())
				{
					deferredResources.push_back(uri);
					continue;
				}

				formattedResources << resourceName << " ";

				if (formatCount >= 10)
				{
					formattedResources << "\n";
					formatCount = 0;
				}

				requiredResources.push_back(uri);
			}

			trace("Required resources: %s\n", formattedResources.str());

			if (!deferredResources.empty())
			{
				trace("Deferred resources: %d, downloaded after the critical set has started\n", deferredResources.size());
			}
		}

		// failure should reset the requested resource, instead
		if (requiredResources.empty() && !updateList.empty())
		{
			std::lock_guard _(g_resourceStartRequestMutex);
			g_resourceStartRequestSet.erase(updateList);
		}

		if (fullUpdate)
		{
			g_joinTiming.Mark("manifest parsed", fmt::sprintf("%d resources (%d deferred), %d files, %d stream files", requiredResources.size(), deferredResources.size(), manifestFileCount, manifestStreamFileCount));
		}

		// create download task cancellation token, so we can cancel downloads if we want
		cts = pplx::cancellation_token_source();

		DownloadResources(requiredResources, cts.get_token(), g_resourceDownloadConcurrency.GetValue(), false).then([this, doneCb, fullUpdate, deferredResources](std::vector<ResultTuple> resources)
		{
			if (fullUpdate)
			{
				g_joinTiming.Mark("resources mounted", fmt::sprintf("%d resources", resources.size()));

				executeNextGameFrame.push([]()
				{
					g_joinTiming.Mark("resource start begin");
				});
			}

			for (auto& resourceData : resources)
			{
				auto resource = std::get<0>(resourceData);

				if (!resource)
				{
					m_netLibrary->SetRichError(nlohmann::json::object({
																	{ "fault", "server" },
																	{ "action", "#ErrorAction_TryAgainContactOwner" },
																	})
											 .dump());

					GlobalError("Couldn't load resource %s: %s", std::get<std::string>(resourceData), resource.error().Get());

					executeNextGameFrame.push([]
					{
						fx::OnUnlockStreaming();
					});

					return;
				}
			}

			for (auto& resourceData : resources)
			{
				auto resource = std::get<0>(resourceData).value_or(nullptr);

				if (resource.GetRef())
				{
					std::string resourceName = resource->GetName();

					executeNextGameFrame.push([this, resource, resourceName]()
					{
						if (!resource->Start())
						{
							m_netLibrary->SetRichError(nlohmann::json::object({
																			{ "fault", "server" },
																			{ "action", "#ErrorAction_TryAgainContactOwner" },
																			})
													 .dump());

							GlobalError("Couldn't start resource %s.", resourceName.c_str());
						}
					});
				}
			}

			// mark DownloadsComplete on the next frame so all resources will have started
			{
				executeNextGameFrame.push([this, fullUpdate]()
				{
					if (fullUpdate)
					{
						g_joinTiming.Mark("resources started");
					}

					m_netLibrary->DownloadsComplete();
				});
			}

			executeNextGameFrame.push([]
			{
				fx::OnUnlockStreaming();
			});

			if (!deferredResources.empty())
			{
				executeNextGameFrame.push([deferredResources]()
				{
					DownloadDeferredResources(deferredResources);
				});
			}

			doneCb();
		},
		cts.get_token());
	});
}

bool NetLibraryResourcesComponent::RequestResourceFileSet(fx::Resource* resource, const std::string& setName)
{
	auto mounter = resource->GetComponent<fx::CachedResourceMounterWrap>();

	std::string error;
	bool result = mounter->MountOverlay(setName, &error);

	if (!error.empty())
	{
		throw std::runtime_error(va("%s", error));
	}

	return result;
}

void NetLibraryResourcesComponent::AttachToObject(NetLibrary* netLibrary)
{
	m_netLibrary = netLibrary;

	netLibrary->OnStateChanged.Connect([](NetLibrary::ConnectionState currentState, NetLibrary::ConnectionState previousState)
	{
		if (previousState == NetLibrary::CS_IDLE && currentState != NetLibrary::CS_IDLE)
		{
			g_joinTiming.Begin();
		}

		g_joinTiming.Mark(fmt::sprintf("state: %s", ConnectionStateName(currentState)));
	});

	// download trigger
	netLibrary->OnInitReceived.Connect([this](NetAddress address)
	{
		g_netAddress = address;

		ResetDeferredDownloads();

		ThrottledConnectionProgress("Unloading content...", 0, 1, false);

		fx::ResourceManager* resourceManager = Instance<fx::ResourceManager>::Get();
		resourceManager->ResetResources();

		UpdateResources("", []() {});

		// reinit the reassembler
		auto reassembler = Instance<fx::ResourceManager>::Get()->GetComponent<fx::EventReassemblyComponent>();
		// cleanup old server event reassembly target
		reassembler->UnregisterTarget(0);
		// registers the server as a target for the event reassembly
		// 0xFF sets the maximum amount of pending events to infinite
		reassembler->RegisterTarget(0, 0xFF);
	});

	netLibrary->OnConnectionErrorEvent.Connect([](const char* error)
	{
		{
			std::lock_guard<std::mutex> _(progressMutex);
			nextProgress = {};
		}

		executeNextGameFrame.push([]()
		{
			fx::ResourceManager* resourceManager = Instance<fx::ResourceManager>::Get();
			resourceManager->ResetResources();
		});
	},
	-500);

	auto& earlyGameFrame =
#if defined(HAS_EARLY_GAME_FRAME)
	OnEarlyGameFrame
#else
	OnGameFrame
#endif
	;

	earlyGameFrame.Connect([this]()
	{
		std::function<void()> func;

		while (executeNextGameFrame.try_pop(func))
		{
			if (func)
			{
				func();
			}
		}

		StartDeferredResourcesStep(m_netLibrary);

		static uint64_t lastDownloadTime;

		if ((GetTickCount64() - lastDownloadTime) > 33)
		{
			std::lock_guard<std::mutex> _(progressMutex);

			if (nextProgress)
			{
				auto [string, count, total, cancelable] = *nextProgress;
				m_netLibrary->OnConnectionProgress(string, count, total, cancelable);

				nextProgress = {};
			}

			lastDownloadTime = GetTickCount64();
		}
	});

	// Used to enable the EventReassemblyComponent when the setr sv_enableNetEventReassembly is not inside the server config
	fx::EnableEventReassemblyChanged(fx::g_enableEventReassembly.GetHelper().get());

	netLibrary->AddPacketHandler<fx::ReassembledEventPacketHandler>(true);
	netLibrary->AddPacketHandler<fx::ReassembledEventPacketV2Handler>(true);
	netLibrary->AddPacketHandler<fx::NetEventPacketHandler>(false);
	netLibrary->AddPacketHandler<fx::ResourceStopPacketHandler>(false);
	netLibrary->AddPacketHandler<fx::ResourceStartPacketHandler>(false);

	fx::ScriptEngine::RegisterNativeHandler("TRIGGER_LATENT_SERVER_EVENT_INTERNAL", [](fx::ScriptContext& context)
	{
		if (fx::g_enableEventReassembly.GetValue())
		{
			TriggerLatentServerEventInternal(context);
		} 
		else
		{
			TriggerDisabledLatentServerEventInternal(context);
		}
	});

	fx::ScriptEngine::RegisterNativeHandler("TRIGGER_SERVER_EVENT_INTERNAL", [netLibrary](fx::ScriptContext& context)
	{
		std::string_view eventName = context.GetArgument<const char*>(0);
		size_t payloadSize = context.GetArgument<uint32_t>(2);

		std::string_view eventPayload = std::string_view(context.GetArgument<const char*>(1), payloadSize);

		netLibrary->OnTriggerServerEvent(eventName, eventPayload);

		net::packet::ClientServerEventPacket clientServerEventPacket;
		// null terminated event name
		clientServerEventPacket.data.eventName = {reinterpret_cast<uint8_t*>(const_cast<char*>(context.GetArgument<const char*>(0))), eventName.size() + 1};
		clientServerEventPacket.data.eventData = {reinterpret_cast<uint8_t*>(const_cast<char*>(eventPayload.data())), eventPayload.size()};
		netLibrary->SendNetPacket(clientServerEventPacket);
	});

	fx::ScriptEngine::RegisterNativeHandler("REQUEST_RESOURCE_FILE_SET", [this](fx::ScriptContext& context)
	{
		std::string setName = context.CheckArgument<const char*>(0);

		bool result = false;
		fx::OMPtr<IScriptRuntime> runtime;

		if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
		{
			fx::Resource* resource = reinterpret_cast<fx::Resource*>(runtime->GetParentObject());
			result = RequestResourceFileSet(resource, setName);
		}

		context.SetResult(result);
	});

	netLibrary->OnFinalizeDisconnect.Connect([](NetAddress)
	{
		// cancel download tasks
		cts.cancel();
		ResetDeferredDownloads();

		executeNextGameFrame.push([]()
		{
			Instance<fx::ResourceManager>::Get()->ForAllResources([](fwRefContainer<fx::Resource> resource)
			{
				resource->GetComponent<fx::ResourceGameLifetimeEvents>()->OnGameDisconnect();
			});
		});
	});

	static bool gameLoaded = false;

	Instance<ICoreGameInit>::Get()->OnGameFinalizeLoad.Connect([]()
	{
		gameLoaded = true;

		g_joinTiming.Mark("game finalize load");
	});

	static bool inSessionReset = false;

	Instance<ICoreGameInit>::Get()->OnShutdownSession.Connect([]()
	{
		gameLoaded = false;

		AddCrashometry("reset_resources", "true");

		inSessionReset = true;
		Instance<fx::ResourceManager>::Get()->ResetResources();
		inSessionReset = false;
	});

	fx::ResourceManager::OnInitializeInstance.Connect([](fx::ResourceManager* resman)
	{
		resman->GetComponent<fx::ResourceEventManagerComponent>()->OnTriggerEvent.Connect([](const std::string& eventName, const std::string&, const std::string&, bool*)
		{
			// onResourceStop doesn't make sense during shutdown since user scripts can't do anything of note
			// and will probably crash/otherwise error out
			if (inSessionReset && eventName == "onResourceStop")
			{
				return false;
			}

			return true;
		});
	},
	INT32_MAX);

	console::GetDefaultContext()->GetCommandManager()->FallbackEvent.Connect([netLibrary](const std::string& cmd, const ProgramArguments& args, const std::string& context)
	{
		if (netLibrary->GetConnectionState() != NetLibrary::CS_ACTIVE || !gameLoaded)
		{
			return true;
		}

		net::packet::ClientServerCommandPacket serverCommand;
		const std::string& commandName = console::GetDefaultContext()->GetCommandManager()->GetRawCommand();
		serverCommand.data.command = std::string_view{commandName.data(), commandName.size()};
		netLibrary->SendNetPacket(serverCommand);
		return false;
	},
	99999);
}

static NetLibrary* g_netLibrary;

static class : public fx::EventReassemblySink
{
	void SendPacket(int target, std::string_view packet) override
	{
		net::packet::ReassembledEventPacket reassembled;
		reassembled.data.data = net::Span{reinterpret_cast<uint8_t*>(const_cast<char*>(packet.data())), packet.size()};
		g_netLibrary->SendNetPacket(reassembled, false);
	}

	void SendPacketV2(int target, net::packet::ReassembledEventV2Packet& packet) override
	{
		g_netLibrary->SendNetPacket(packet, false);
	}
} g_eventSink;

static InitFunction initFunction([]()
{
	fx::ResourceManager::OnInitializeInstance.Connect([](fx::ResourceManager* manager)
	{
		manager->AddMounter(fx::GetCachedResourceMounter(manager, "rescache:/"));

		manager->SetComponent(fx::EventReassemblyComponent::Create());

		manager->GetComponent<fx::EventReassemblyComponent>()->SetSink(&g_eventSink);
	});

	NetLibrary::OnNetLibraryCreate.Connect([](NetLibrary* netLibrary)
	{
		netLibrary->SetComponent(new NetLibraryResourcesComponent);

		g_netLibrary = netLibrary;
	});
});
