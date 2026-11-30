#include <StdInc.h>

#include <ResourceAdvisory.h>

#include <CoreConsole.h>

#include <GameServer.h>
#include <GameServerComms.h>
#include <HttpClient.h>

#include <Resource.h>
#include <ResourceManager.h>
#include <ResourceMetaDataComponent.h>

#include <ServerInstanceBase.h>

#include <StructuredTrace.h>
#include <VFSManager.h>

#include <cfx_version.h>

#include <boost/algorithm/string/case_conv.hpp>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>

namespace advisories = fx::resources::advisories;

using namespace std::chrono_literals;

static constexpr const char* kAdvisoryUrl = "https://gss.cfx-services.net/v1/public/advisories";
static constexpr const char* kChannel = "resources:advisories";
static constexpr const char* kCacheFile = "cache:/resource_advisories.json";

// 1 MiB
static constexpr size_t kMaxResponseSize = 1024 * 1024;

static constexpr auto kRefreshInterval = 1h;
static constexpr auto kRefreshJitter = 10min;
static constexpr auto kInitialRetryDelay = 30s;
static constexpr auto kMaxRetryDelay = 30min;
static constexpr auto kRequestTimeout = 30s;
static constexpr auto kRequestWatchdog = 5min;

// reminder interval for running resources with an upcoming block
static constexpr auto kPendingBlockReminderInterval = 6h;

// how often running resources are checked for blocks
static constexpr auto kEnforceInterval = 30min;

namespace
{
int64_t UnixNow()
{
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

const char* SeverityColor(advisories::Severity severity)
{
	switch (severity)
	{
		case advisories::Severity::Critical:
		case advisories::Severity::High:
			return "^1";
		case advisories::Severity::Medium:
			return "^3";
		case advisories::Severity::Low:
			return "^5";
		default:
			return "^3";
	}
}

std::string SeverityLabel(advisories::Severity severity)
{
	if (severity == advisories::Severity::Unknown)
	{
		return "ADVISORY";
	}

	return boost::algorithm::to_upper_copy(std::string{ advisories::SeverityToString(severity) });
}

std::string FormatAge(std::chrono::milliseconds age)
{
	using namespace std::chrono;

	if (age < 2min)
	{
		return fmt::sprintf("%d seconds ago", duration_cast<seconds>(age).count());
	}
	else if (age < 2h)
	{
		return fmt::sprintf("%d minutes ago", duration_cast<minutes>(age).count());
	}

	return fmt::sprintf("%d hours ago", duration_cast<hours>(age).count());
}

std::string FormatDays(int64_t days)
{
	return (days == 1) ? "1 day" : fmt::sprintf("%d days", days);
}

std::string DisplayName(const advisories::ResourceInfo& info)
{
	return advisories::SanitizeText(info.name, advisories::kMaxResourceNameLength);
}

using AdvisoryList = advisories::AdvisoryIndex;

class ResourceAdvisoryChecker
{
public:
	explicit ResourceAdvisoryChecker(fx::ServerInstanceBase* instance)
		: m_instance(instance)
	{
		m_httpClient = new HttpClient(ToWide(fmt::sprintf("FXServer/%s (ResourceAdvisories)", GIT_DESCRIPTION)).c_str());

		m_command = instance->AddCommand("resource_advisories", [this](const ProgramArguments& args)
		{
			HandleCommand(args);
		});
	}

	fx::ResourceManager* GetResourceManager()
	{
		return m_instance->GetComponent<fx::ResourceManager>().GetRef();
	}

	void LoadCache()
	{
		std::string error;
		auto result = ReadAdvisoryFile(kCacheFile, &error);

		if (!result)
		{
			if (!error.empty())
			{
				console::DPrintf(kChannel, "Ignoring invalid advisory cache: %s\n", advisories::SanitizeText(error, 512));
			}

			return;
		}

		SetAdvisories(std::move(result->advisories));
		console::DPrintf(kChannel, "Loaded %d resource advisories from cache.\n", GetAdvisories()->size());
	}

	void Start()
	{
		m_started = true;
		m_nextFetch = msec();
	}

	void Tick()
	{
		if (!m_started)
		{
			return;
		}

		if (msec() >= m_nextEnforce)
		{
			m_nextEnforce = msec() + kEnforceInterval;
			EnforceBlocks();
		}

		if (m_requestInFlight)
		{
			// don't stay stuck forever!
			if (msec() - m_requestStarted < kRequestWatchdog)
			{
				return;
			}

			console::DPrintf(kChannel, "Resource advisory request did not complete, retrying.\n");

			m_requestId++;
			m_requestInFlight = false;
		}

		if (msec() < m_nextFetch)
		{
			return;
		}

		Fetch(false);
	}

	bool OnResourceBeforeStart(fx::Resource* resource)
	{
		auto list = GetAdvisories();

		if (!list || list->empty())
		{
			return true;
		}

		auto info = GetResourceInfo(resource);
		auto matches = list->FindMatches(info);
		auto block = advisories::GetBlockStatus(matches, UnixNow());

		if (block.state != advisories::BlockState::Blocked)
		{
			return true;
		}

		PrintBlocked(info, matches, block);

		StructuredTrace({ "type", "resource_advisory_blocked" },
			{ "resource", info.name },
			{ "version", info.version.value_or("") },
			{ "advisoryResource", block.advisory->resourceName },
			{ "affectedVersions", block.advisory->affectedVersions },
			{ "severity", advisories::SeverityToString(block.advisory->severity) });

		return false;
	}

	void OnResourceStart(fx::Resource* resource)
	{
		auto list = GetAdvisories();

		if (!list || list->empty())
		{
			return;
		}

		auto info = GetResourceInfo(resource);
		auto matches = list->FindMatches(info);

		if (matches.empty())
		{
			return;
		}

		PrintResourceMatches(info, matches);
		MarkReported(info, matches);

		console::Printf(kChannel, "^3Use `resource_advisories` to list all running resources with known vulnerabilities.^7\n");
	}

private:
	std::shared_ptr<const AdvisoryList> GetAdvisories()
	{
		std::lock_guard<std::mutex> _(m_advisoriesMutex);
		return m_advisories;
	}

	void SetAdvisories(std::vector<advisories::Advisory>&& list)
	{
		auto index = std::make_shared<const AdvisoryList>(std::move(list));

		std::lock_guard<std::mutex> _(m_advisoriesMutex);
		m_advisories = std::move(index);
	}

	std::optional<advisories::ParseResult> ReadAdvisoryFile(const std::string& path, std::string* error)
	{
		fwRefContainer<vfs::Device> device = vfs::GetDevice(path);

		if (!device.GetRef())
		{
			return std::nullopt;
		}

		auto attributes = device->GetAttributes(path);

		if (attributes == static_cast<uint32_t>(-1))
		{
			return std::nullopt;
		}

		if (attributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			*error = "path is a directory";
			return std::nullopt;
		}

		fwRefContainer<vfs::Stream> stream = vfs::OpenRead(path);

		if (!stream.GetRef())
		{
			*error = "could not open the file";
			return std::nullopt;
		}

		auto length = stream->GetLength();

		if (length > kMaxResponseSize)
		{
			*error = "file is too large";
			return std::nullopt;
		}

		std::string data(length, '\0');
		size_t total = 0;

		while (total < data.size())
		{
			size_t read = stream->Read(data.data() + total, data.size() - total);

			if (read == static_cast<size_t>(-1))
			{
				*error = "could not read the file";
				return std::nullopt;
			}

			if (read == 0)
			{
				break;
			}

			total += std::min(read, data.size() - total);
		}

		data.resize(total);
		return advisories::ParseAdvisories(data, error);
	}

	void Fetch(bool manual)
	{
		if (m_requestInFlight.exchange(true))
		{
			if (manual)
			{
				console::Printf(kChannel, "An advisory request is already in progress.\n");
			}

			return;
		}

		m_requestStarted = msec();
		m_nextFetch = m_requestStarted;

		HttpRequestOptions options;
		options.maxFilesize = kMaxResponseSize;
		options.timeoutNoResponse = kRequestTimeout;
		options.headers["Accept"] = "application/json";

		auto requestId = ++m_requestId;

		m_httpClient->DoGetRequest(kAdvisoryUrl, options, [this, manual, requestId](bool success, const char* data, size_t length)
		{
			// parse on the HTTP thread
			std::string error;
			std::optional<advisories::ParseResult> result;
			std::string body;

			if (!success)
			{
				error = std::string(data, length);
			}
			else if (length > kMaxResponseSize)
			{
				error = "response is too large";
			}
			else
			{
				body = std::string(data, length);
				result = advisories::ParseAdvisories(body, &error);
			}

			auto resultPtr = std::make_shared<std::optional<advisories::ParseResult>>(std::move(result));
			auto bodyPtr = std::make_shared<std::string>(std::move(body));

			gscomms_execute_callback_on_main_thread([this, manual, requestId, resultPtr, bodyPtr, error]()
			{
				if (requestId != m_requestId)
				{
					return;
				}

				OnFetchComplete(manual, std::move(*resultPtr), *bodyPtr, error);
			});
		});
	}

	void SaveCache(const std::string& body)
	{
		fwRefContainer<vfs::Stream> stream = vfs::Create(kCacheFile);

		if (!stream.GetRef() || stream->Write(body.data(), body.size()) != body.size())
		{
			console::DPrintf(kChannel, "Could not write the advisory cache (%s).\n", kCacheFile);
		}
	}

	void OnFetchComplete(bool manual, std::optional<advisories::ParseResult> result, const std::string& body, const std::string& error)
	{
		m_requestInFlight = false;

		if (!result)
		{
			m_lastError = advisories::SanitizeText(error, 512);
			m_consecutiveFailures++;

			auto delay = std::min<std::chrono::milliseconds>(kInitialRetryDelay * (1 << std::min(m_consecutiveFailures - 1, 10)), kMaxRetryDelay);
			m_nextFetch = msec() + delay;

			if (manual)
			{
				console::PrintWarning(kChannel, "Failed to fetch resource advisories: %s\n", m_lastError);
			}
			else
			{
				console::DPrintf(kChannel, "Failed to fetch resource advisories (attempt %d, retrying in %d seconds): %s\n",
					m_consecutiveFailures, std::chrono::duration_cast<std::chrono::seconds>(delay).count(), m_lastError);
			}

			return;
		}

		for (const auto& warning : result->warnings)
		{
			console::DPrintf(kChannel, "Advisory list: %s\n", warning);
		}

		m_lastError.clear();
		m_consecutiveFailures = 0;
		m_lastSuccess = msec();
		m_nextFetch = m_lastSuccess + kRefreshInterval + GetJitter();

		SetAdvisories(std::move(result->advisories));
		SaveCache(body);

		auto list = GetAdvisories();
		console::DPrintf(kChannel, "Loaded %d resource advisories.\n", list->size());

		EnforceBlocks();

		int reported = CheckAllResources(/* onlyNew = */ !manual);

		if (manual)
		{
			console::Printf(kChannel, "Fetched %d resource advisories.\n", list->size());

			if (reported == 0)
			{
				console::Printf(kChannel, "^2No running resources are affected by known advisories.^7\n");
			}
		}
	}

	std::chrono::milliseconds GetJitter()
	{
		static std::mt19937 rng{ std::random_device{}() };
		std::uniform_int_distribution<int64_t> dist(0, std::chrono::duration_cast<std::chrono::milliseconds>(kRefreshJitter).count());

		return std::chrono::milliseconds{ dist(rng) };
	}

	advisories::ResourceInfo GetResourceInfo(fx::Resource* resource)
	{
		advisories::ResourceInfo info;
		info.name = resource->GetName();

		auto metaData = resource->GetComponent<fx::ResourceMetaDataComponent>();

		if (metaData.GetRef())
		{
			for (const auto& entry : metaData->GetEntries("version"))
			{
				if (auto version = advisories::NormalizeResourceVersion(entry.second))
				{
					info.version = version;
					break;
				}
			}

			for (const auto& entry : metaData->GetEntries("name"))
			{
				if (!entry.second.empty())
				{
					info.aliases.push_back(entry.second);
				}
			}
		}

		return info;
	}

	std::string GetReportKey(const advisories::ResourceInfo& info, const advisories::AdvisoryMatch& match)
	{
		return fmt::sprintf("%s|%s|%s", info.name, info.version.value_or(""), match.advisory->GetKey());
	}

	void MarkReported(const advisories::ResourceInfo& info, const std::vector<advisories::AdvisoryMatch>& matches)
	{
		for (const auto& match : matches)
		{
			m_reported[GetReportKey(info, match)] = msec();
		}
	}

	bool WasReportedRecently(const advisories::ResourceInfo& info, const advisories::AdvisoryMatch& match)
	{
		auto it = m_reported.find(GetReportKey(info, match));

		if (it == m_reported.end())
		{
			return false;
		}

		auto block = advisories::GetBlockStatus({ match }, UnixNow());

		if (block.state == advisories::BlockState::Pending)
		{
			return (msec() - it->second) < kPendingBlockReminderInterval;
		}

		return true;
	}

	void EnforceBlocks()
	{
		auto list = GetAdvisories();

		if (!list || list->empty())
		{
			return;
		}

		auto now = UnixNow();
		std::vector<fwRefContainer<fx::Resource>> toStop;

		GetResourceManager()->ForAllResources([&](const fwRefContainer<fx::Resource>& resource)
		{
			if (resource->GetState() != fx::ResourceState::Started && resource->GetState() != fx::ResourceState::Starting)
			{
				return;
			}

			auto info = GetResourceInfo(resource.GetRef());
			auto matches = list->FindMatches(info);
			auto block = advisories::GetBlockStatus(matches, now);

			if (block.state == advisories::BlockState::Blocked)
			{
				PrintBlocked(info, matches, block, /* running = */ true);
				toStop.push_back(resource);
			}
		});

		for (auto& resource : toStop)
		{
			if (resource->GetState() == fx::ResourceState::Started)
			{
				resource->Stop();
			}

			StructuredTrace({ "type", "resource_advisory_stopped" }, { "resource", resource->GetName() });
		}
	}

	int CheckAllResources(bool onlyNew)
	{
		auto list = GetAdvisories();

		if (!list || list->empty())
		{
			return 0;
		}

		int numResources = 0;
		int numAffected = 0;

		GetResourceManager()->ForAllResources([&](const fwRefContainer<fx::Resource>& resource)
		{
			if (resource->GetState() != fx::ResourceState::Started)
			{
				return;
			}

			auto info = GetResourceInfo(resource.GetRef());
			auto matches = list->FindMatches(info);

			if (onlyNew)
			{
				matches.erase(std::remove_if(matches.begin(), matches.end(), [&](const advisories::AdvisoryMatch& match)
				{
					return WasReportedRecently(info, match);
				}), matches.end());
			}

			if (matches.empty())
			{
				return;
			}

			numResources++;

			if (matches.front().result == advisories::MatchResult::Affected)
			{
				numAffected++;
			}

			PrintResourceMatches(info, matches);
			MarkReported(info, matches);
		});

		if (numResources > 0)
		{
			if (numAffected > 0)
			{
				console::Printf(kChannel, "^1%d running resource%s known security vulnerabilities. Update %s as soon as possible.^7\n",
					numAffected,
					numAffected == 1 ? " has" : "s have",
					numAffected == 1 ? "it" : "them");
			}

			if (numResources > numAffected)
			{
				console::Printf(kChannel, "^3%d running resource%s could not be checked against known vulnerabilities, and should be verified manually.^7\n",
					numResources - numAffected,
					(numResources - numAffected) == 1 ? "" : "s");
			}

			console::Printf(kChannel, "^3Use `resource_advisories` to list these again.^7\n");
		}

		return numResources;
	}

	void PrintBlockNotice(const advisories::ResourceInfo& info, const std::vector<advisories::AdvisoryMatch>& matches)
	{
		auto now = UnixNow();
		auto block = advisories::GetBlockStatus(matches, now);

		if (block.state == advisories::BlockState::None)
		{
			return;
		}

		if (block.state == advisories::BlockState::Blocked)
		{
			console::Printf(kChannel, "  ^1%s is blocked since %s, and will be stopped.^7\n",
				DisplayName(info), advisories::FormatTimestamp(block.blockTime));
		}
		else
		{
			console::Printf(kChannel, "  ^1%s will be blocked in %s (on %s): it will be stopped and won't start anymore, unless it is updated.^7\n",
				DisplayName(info), FormatDays(advisories::DaysUntil(block.blockTime, now)), advisories::FormatTimestamp(block.blockTime));
		}
	}

	void PrintBlocked(const advisories::ResourceInfo& info, const std::vector<advisories::AdvisoryMatch>& matches, const advisories::BlockStatus& block, bool running = false)
	{
		std::string versionText = info.version ? fmt::sprintf("version %s", *info.version) : "no version specified";

		console::Printf(kChannel, "^1-- [resource advisory] -------------------------------------------^7\n");
		console::PrintError(kChannel, "Resource %s (%s) %s, as it is affected by a %s security vulnerability:\n",
			DisplayName(info), versionText, running ? "is being stopped" : "was blocked from starting", advisories::SeverityToString(block.advisory->severity));

		for (const auto& match : matches)
		{
			if (match.advisory == block.advisory)
			{
				PrintAdvisory(info, match);
			}
		}

		console::Printf(kChannel, "  This advisory was published on %s, and blocks affected versions since %s.\n",
			block.advisory->createdTime ? advisories::FormatTimestamp(*block.advisory->createdTime) : std::string("(unknown)"),
			advisories::FormatTimestamp(block.blockTime));
		console::Printf(kChannel, "  Update ^3%s^7 to a version that is not affected to start it again.\n", DisplayName(info));
	}

	void PrintResourceMatches(const advisories::ResourceInfo& info, const std::vector<advisories::AdvisoryMatch>& matches)
	{
		std::vector<const advisories::AdvisoryMatch*> affected;
		std::vector<const advisories::AdvisoryMatch*> unknown;

		for (const auto& match : matches)
		{
			(match.result == advisories::MatchResult::Affected ? affected : unknown).push_back(&match);
		}

		std::string versionText = info.version ? fmt::sprintf("version %s", *info.version) : "no version specified";

		console::Printf(kChannel, "^1-- [resource advisory] -------------------------------------------^7\n");

		if (!affected.empty())
		{
			console::Printf(kChannel, "^1Resource ^3%s^1 (%s) is affected by %s:^7\n",
				DisplayName(info),
				versionText,
				affected.size() == 1 ? "a known security vulnerability" : fmt::sprintf("%d known security vulnerabilities", affected.size()));

			for (auto match : affected)
			{
				PrintAdvisory(info, *match);
			}

			console::Printf(kChannel, "  Update ^3%s^7 to a version that is not affected as soon as possible, or stop using it.\n", DisplayName(info));

			PrintBlockNotice(info, matches);
		}

		if (!unknown.empty())
		{
			bool onlyMissingVersion = std::all_of(unknown.begin(), unknown.end(), [](const advisories::AdvisoryMatch* match)
			{
				return match->reason == advisories::MatchReason::VersionMissing;
			});

			if (!affected.empty())
			{
				console::Printf(kChannel, "Resource ^3%s^7 may additionally be affected by:\n", DisplayName(info));
			}
			else if (onlyMissingVersion)
			{
				console::Printf(kChannel, "^3Resource ^7%s^3 does not specify a `version` in its fxmanifest.lua, so it could not be determined whether it is affected by %s:^7\n",
					DisplayName(info),
					unknown.size() == 1 ? "a known security vulnerability" : "known security vulnerabilities");
			}
			else
			{
				console::Printf(kChannel, "^3Resource ^7%s^3 (%s) could not be checked automatically against %s:^7\n",
					DisplayName(info),
					versionText,
					unknown.size() == 1 ? "a known security vulnerability" : "known security vulnerabilities");
			}

			for (auto match : unknown)
			{
				PrintAdvisory(info, *match);
			}

			console::Printf(kChannel, "  Verify that you are using a version of ^3%s^7 that is not affected%s.\n", DisplayName(info),
				info.version ? "" : ", and make sure its fxmanifest.lua specifies a `version`");
		}

		for (auto& match : matches)
		{
			StructuredTrace({ "type", "resource_advisory" },
				{ "resource", info.name },
				{ "version", info.version.value_or("") },
				{ "advisoryResource", match.advisory->resourceName },
				{ "affectedVersions", match.advisory->affectedVersions },
				{ "severity", advisories::SeverityToString(match.advisory->severity) },
				{ "summary", match.advisory->summary },
				{ "link", match.advisory->link },
				{ "result", advisories::MatchResultToString(match.result) });
		}
	}

	void PrintAdvisory(const advisories::ResourceInfo& info, const advisories::AdvisoryMatch& match)
	{
		const auto& advisory = *match.advisory;

		auto summary = advisory.summary.empty()
			? fmt::sprintf("A security vulnerability was reported in %s.", advisory.resourceName)
			: advisory.summary;

		console::Printf(kChannel, "  %s[%s]^7 %s\n", SeverityColor(advisory.severity), SeverityLabel(advisory.severity), summary);

		switch (match.reason)
		{
			case advisories::MatchReason::AllVersions:
				console::Printf(kChannel, "      Affected versions: all versions\n");
				break;
			case advisories::MatchReason::InvalidAdvisoryRange:
				console::Printf(kChannel, "      Affected versions: %s\n", advisory.affectedVersions.empty() ? "(not specified in the advisory)" : fmt::sprintf("%s (could not be interpreted)", advisory.affectedVersions));
				break;
			case advisories::MatchReason::VersionIncomparable:
				console::Printf(kChannel, "      Affected versions: %s (the installed version '%s' could not be compared)\n", advisory.affectedVersions, info.version.value_or(""));
				break;
			default:
				console::Printf(kChannel, "      Affected versions: %s\n", advisory.affectedVersions);
				break;
		}

		if (!advisory.link.empty())
		{
			console::Printf(kChannel, "      More information: %s\n", advisory.link);
		}
	}

	std::string DescribeBlockPolicy(const advisories::Advisory& advisory)
	{
		auto blockTime = advisories::GetBlockTime(advisory);

		if (!blockTime)
		{
			return "";
		}

		auto now = UnixNow();

		if (now >= *blockTime)
		{
			return fmt::sprintf(" [blocking since %s]", advisories::FormatTimestamp(*blockTime));
		}

		return fmt::sprintf(" [blocks in %s]", FormatDays(advisories::DaysUntil(*blockTime, now)));
	}

	int PrintBlockedResources()
	{
		auto list = GetAdvisories();

		if (!list || list->empty())
		{
			return 0;
		}

		int count = 0;
		auto now = UnixNow();

		GetResourceManager()->ForAllResources([&](const fwRefContainer<fx::Resource>& resource)
		{
			if (resource->GetState() == fx::ResourceState::Started)
			{
				return;
			}

			auto info = GetResourceInfo(resource.GetRef());
			auto block = advisories::GetBlockStatus(list->FindMatches(info), now);

			if (block.state != advisories::BlockState::Blocked)
			{
				return;
			}

			if (count == 0)
			{
				console::Printf(kChannel, "^1Resources that are blocked from starting:^7\n");
			}

			console::Printf(kChannel, "  ^3%s^7 (%s): %s[%s]^7 %s (affected versions: %s)\n",
				DisplayName(info),
				info.version.value_or("no version"),
				SeverityColor(block.advisory->severity),
				SeverityLabel(block.advisory->severity),
				block.advisory->summary.empty() ? std::string("security vulnerability") : block.advisory->summary,
				block.advisory->affectedVersions);

			count++;
		});

		return count;
	}

	void HandleCommand(const ProgramArguments& args)
	{
		std::string subCommand = (args.Count() > 0) ? boost::algorithm::to_lower_copy(args[0]) : "";

		if (subCommand == "refresh" || subCommand == "update")
		{
			console::Printf(kChannel, "Fetching resource advisories...\n");
			Fetch(true);
			return;
		}

		auto list = GetAdvisories();

		if (subCommand == "list")
		{
			if (!list)
			{
				console::Printf(kChannel, "No advisories have been loaded yet.\n");
				return;
			}

			console::Printf(kChannel, "%d known resource advisories:\n", list->size());

			for (const auto& advisory : list->GetAdvisories())
			{
				console::Printf(kChannel, "  %s[%s]^7 %s (%s)%s%s%s\n",
					SeverityColor(advisory.severity),
					SeverityLabel(advisory.severity),
					advisory.resourceName,
					advisory.range && advisory.range->MatchesAllVersions() ? "all versions" : advisory.affectedVersions,
					DescribeBlockPolicy(advisory),
					advisory.summary.empty() ? "" : ": ",
					advisory.summary);
			}

			return;
		}

		if (!subCommand.empty() && subCommand != "status")
		{
			console::Printf(kChannel, "Usage: resource_advisories [status|list|refresh]\n");
			return;
		}

		if (!list)
		{
			if (!m_lastError.empty())
			{
				console::Printf(kChannel, "Resource advisories could not be fetched: %s\n", m_lastError);
			}
			else
			{
				console::Printf(kChannel, "Resource advisories have not been fetched yet.\n");
			}

			return;
		}

		if (m_lastSuccess.count() > 0)
		{
			console::Printf(kChannel, "%d resource advisories loaded (fetched %s).\n", list->size(), FormatAge(msec() - m_lastSuccess));
		}
		else
		{
			console::Printf(kChannel, "%d resource advisories loaded (from cache).\n", list->size());
		}

		if (!m_lastError.empty())
		{
			console::Printf(kChannel, "The last update attempt failed: %s\n", m_lastError);
		}

		int reported = CheckAllResources(/* onlyNew = */ false);
		reported += PrintBlockedResources();

		if (reported == 0)
		{
			console::Printf(kChannel, "^2No running resources are affected by known advisories.^7\n");
		}
	}

private:
	fx::ServerInstanceBase* m_instance;

	HttpClient* m_httpClient;

	std::shared_ptr<ConsoleCommand> m_command;

	std::mutex m_advisoriesMutex;
	std::shared_ptr<const AdvisoryList> m_advisories;

	// main thread access only
	bool m_started = false;
	std::atomic<bool> m_requestInFlight{ false };
	std::chrono::milliseconds m_nextFetch{ 0 };
	std::chrono::milliseconds m_nextEnforce{ 0 };
	std::chrono::milliseconds m_requestStarted{ 0 };
	uint64_t m_requestId = 0;
	std::chrono::milliseconds m_lastSuccess{ 0 };
	int m_consecutiveFailures = 0;
	std::string m_lastError;

	std::map<std::string, std::chrono::milliseconds> m_reported;
};

ResourceAdvisoryChecker* g_advisoryChecker;

bool IsCheckedResource(fx::Resource* resource)
{
	return g_advisoryChecker && resource->GetManager() == g_advisoryChecker->GetResourceManager();
}
}

static InitFunction initFunction([]()
{
	fx::Resource::OnInitializeInstance.Connect([](fx::Resource* resource)
	{
		resource->OnBeforeStart.Connect([resource]()
		{
			if (!IsCheckedResource(resource))
			{
				return true;
			}

			return g_advisoryChecker->OnResourceBeforeStart(resource);
		},
		-20000);

		resource->OnStart.Connect([resource]()
		{
			if (!IsCheckedResource(resource))
			{
				return;
			}

			g_advisoryChecker->OnResourceStart(resource);
		},
		INT32_MAX);
	});

	fx::ServerInstanceBase::OnServerCreate.Connect([](fx::ServerInstanceBase* instance)
	{
		auto checker = new ResourceAdvisoryChecker(instance);
		g_advisoryChecker = checker;

		checker->LoadCache();

		instance->OnInitialConfiguration.Connect([checker]()
		{
			checker->Start();
		});

		instance->GetComponent<fx::GameServer>()->OnTick.Connect([checker]()
		{
			checker->Tick();
		});
	},
	INT32_MAX);
});
