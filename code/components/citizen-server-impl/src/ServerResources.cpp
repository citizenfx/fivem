#include "StdInc.h"

#include <ResourceManager.h>
#include <ResourceEventComponent.h>
#include <ResourceMetaDataComponent.h>
#include <ResourceManagerConstraintsComponent.h>
#include <ResourceScriptingComponent.h>

#include <fxScripting.h>

#include <ServerInstanceBase.h>
#include <ServerInstanceBaseRef.h>

#include "ServerResourceList.h"

#include <GameServer.h>
#include <ServerEventComponent.h>

#include <GameBuilds.h>

#include <RelativeDevice.h>

#include <VFSManager.h>
#include <zlib.h>
#include <filesystem>
#include <fstream>
#include <unordered_map>

#include <PrintListener.h>

#include <ResourceStreamComponent.h>
#include <ResourceConfigurationCacheComponent.h>
#include <EventReassemblyComponent.h>

#include <KeyedRateLimiter.h>

#include <StructuredTrace.h>

#include <ScriptEngine.h>

#include <cfx_version.h>

#include <boost/algorithm/string.hpp>

#if defined(_DEBUG) && defined(_WIN32)
#include <shellapi.h>
#endif

#include <utf8.h>

#include "ByteWriter.h"
#include "ResourcePacket.h"
#include "ScriptDeprecations.h"
#include "SerializableComponent.h"

// a set of resources that are system-managed and should not be stopped from script
static std::set<std::string> g_managedResources = {
	"spawnmanager",
	"mapmanager",
	"baseevents",
	"chat",
	"sessionmanager",
	"monitor" // txAdmin
};

static void CheckResourceGlobs(fx::Resource* resource, int* numWarnings)
{
	auto metaDataComponent = resource->GetComponent<fx::ResourceMetaDataComponent>();

	for (auto type : { "client_script", "server_script", "shared_script", "file" })
	{
		metaDataComponent->GlobMissingEntries(type, [resource, type, numWarnings](const fx::ResourceMetaDataComponent::MissingEntry& entry)
		{
			if (entry.wasPrefix)
			{
				auto channel = fmt::sprintf("resources:%s", resource->GetName());
				auto file = entry.source.file;

				if (auto slash = file.rfind('/'); slash != std::string::npos)
				{
					file = file.substr(slash + 1);
				}

				console::PrintWarning(channel, "could not find %s `%s` (defined in %s:%d)\n", type, entry.value, file, entry.source.line);
				++*numWarnings;
			}
		});
	}
}

namespace
{
	std::shared_ptr<ConVar<bool>> g_enableNetEventReassemblyConVar;
	std::shared_ptr<ConVar<uint16_t>> g_netEventReassemblyMaxPendingEventsConVar;
	std::shared_ptr<ConVar<bool>> g_netEventReassemblyUnlimitedPendingEventsConVar;
	size_t g_eventReassemblyNetworkCookie = -1;
	
	std::shared_ptr<ConVar<std::string>> g_citizenDir;

	void TriggerLatentClientEventInternal(fx::ScriptContext& context)
	{
		const std::string eventName = context.CheckArgument<const char*>(0);
		const auto targetSrcIdx = context.CheckArgument<const char*>(1);

		const void* data = context.GetArgument<const void*>(2);
		const uint32_t dataLen = context.GetArgument<uint32_t>(3);

		const int bps = context.GetArgument<int>(4);

		// get the current resource manager
		const auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		const auto rac = resourceManager->GetComponent<fx::EventReassemblyComponent>();

		rac->TriggerEventV2(std::stoi(targetSrcIdx), std::string_view{ eventName.c_str(), eventName.size() }, std::string_view{ reinterpret_cast<const char*>(data), dataLen }, bps);
	}

	void TriggerDisabledLatentClientEventInternal(fx::ScriptContext& context)
	{
		fx::scripting::Warningf("natives", "TRIGGER_LATENT_CLIENT_EVENT_INTERNAL requires setr sv_enableNetEventReassembly true\n");
	}

	void EnableEventReassemblyChangedWithInstance(internal::ConsoleVariableEntry<bool>* variableEntry, fx::ServerInstanceBase* instance, const fwRefContainer<fx::EventReassemblyComponent>& rac)
	{
		instance->GetComponent<fx::GameServer>()->OnNetworkTick.Disconnect(g_eventReassemblyNetworkCookie);

		g_eventReassemblyNetworkCookie = -1;

		if (variableEntry->GetRawValue())
		{
			g_eventReassemblyNetworkCookie = instance->GetComponent<fx::GameServer>()->OnNetworkTick.Connect([rac]()
			{
				rac->NetworkTick();
			});

			fx::ScriptEngine::RegisterNativeHandler("TRIGGER_LATENT_CLIENT_EVENT_INTERNAL", TriggerLatentClientEventInternal);
		}
		else
		{
			fx::ScriptEngine::RegisterNativeHandler("TRIGGER_LATENT_CLIENT_EVENT_INTERNAL", TriggerDisabledLatentClientEventInternal);
		}
	}

	void EnableEventReassemblyChanged(internal::ConsoleVariableEntry<bool>* variableEntry)
	{
		const auto resourceManager = fx::ResourceManager::GetCurrent();

		// null when the convar is declared before any resource is started
		if (!resourceManager)
		{
			return;
		}

		const auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();
		const auto rac = resourceManager->GetComponent<fx::EventReassemblyComponent>();

		EnableEventReassemblyChangedWithInstance(variableEntry, instance, rac);
	}
}

static bool IsStreamableDlcExt(const std::string& extLower)
{
	static const std::unordered_set<std::string> kStreamExts = {
		".yft", ".ytd", ".ydr", ".ydd", ".ymap", ".ytyp", ".ybn",
		".ymf", ".ynd", ".ynv", ".ycd", ".awc", ".rel", ".ypt", ".yld"
	};
	return kStreamExts.count(extLower) > 0;
}

static std::string MapMetaToDataFile(const std::string& filenameLower)
{
	static const std::unordered_map<std::string, std::string> kMetaMap = {
		{ "handling.meta", "HANDLING_FILE" },
		{ "vehicles.meta", "VEHICLE_METADATA_FILE" },
		{ "carcols.meta", "CARCOLS_FILE" },
		{ "carvariations.meta", "VEHICLE_VARIATION_FILE" },
		{ "vehiclelayouts.meta", "VEHICLE_LAYOUTS_FILE" },
		{ "peds.meta", "PED_METADATA_FILE" },
		{ "dlctext.meta", "TEXTFILE_METAFILE" },
		{ "shop_vehicle.meta", "VEHICLE_SHOP_DLC_FILE" },
		{ "weapons.meta", "WEAPONINFO_FILE" },
		{ "weaponanimations.meta", "WEAPON_ANIMATIONS_FILE" },
		{ "weaponarchetypes.meta", "WEAPON_METADATA_FILE" },
		{ "explosion.meta", "EXPLOSION_INFO_FILE" },
		{ "ptfxassetinfo.meta", "PTFXASSETINFO_FILE" }
	};
	auto it = kMetaMap.find(filenameLower);
	if (it != kMetaMap.end())
	{
		return it->second;
	}
	if (filenameLower.find("weapon") == 0 && boost::algorithm::ends_with(filenameLower, ".meta"))
	{
		return "WEAPONINFO_FILE";
	}
	return {};
}

static bool WriteBytesToDisk(const std::filesystem::path& outPath, const uint8_t* data, size_t size)
{
	std::error_code ec;
	std::filesystem::create_directories(outPath.parent_path(), ec);
	std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
	if (!out)
	{
		return false;
	}
	out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
	return static_cast<bool>(out);
}

static bool IsSafeRelPath(const std::string& p)
{
	if (p.empty() || p.find("..") != std::string::npos || p.find(':') != std::string::npos || p.find('\\') != std::string::npos || p[0] == '/')
	{
		return false;
	}
	return true;
}

static bool InflateRawZlib(const uint8_t* src, size_t srcLen, size_t dstLen, std::vector<uint8_t>& dst)
{
	constexpr size_t kMaxInflateBytes = 256ULL * 1024ULL * 1024ULL;
	if (dstLen == 0 || dstLen > kMaxInflateBytes)
	{
		return false;
	}
	dst.resize(dstLen);
	z_stream zs{};
	zs.next_in = const_cast<Bytef*>(src);
	zs.avail_in = static_cast<uInt>(srcLen);
	zs.next_out = dst.data();
	zs.avail_out = static_cast<uInt>(dstLen);
	if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
	{
		return false;
	}
	int rc = inflate(&zs, Z_FINISH);
	size_t actualOut = zs.total_out;
	inflateEnd(&zs);
	if (rc != Z_STREAM_END && rc != Z_OK)
	{
		return false;
	}
	dst.resize(actualOut);
	return true;
}

static bool ExtractRpf7Memory(
	const uint8_t* rpfData,
	size_t rpfSize,
	const std::string& relPrefix,
	const std::filesystem::path& outBase,
	int depth,
	std::vector<std::pair<std::string, std::string>>& dataFiles,
	int& streamCount,
	int& metaCount)
{
	if (depth > 4 || rpfSize < 16)
	{
		return false;
	}

	uint32_t magic = 0, entryCount = 0, nameLen = 0, encryption = 0;
	std::memcpy(&magic, rpfData + 0, 4);
	std::memcpy(&entryCount, rpfData + 4, 4);
	std::memcpy(&nameLen, rpfData + 8, 4);
	std::memcpy(&encryption, rpfData + 12, 4);

	if (magic != 0x52504637 || encryption != 0x4E45504F) // RPF7 + OPEN
	{
		return false;
	}

	size_t tocOffset = 16;
	size_t namesOffset = tocOffset + static_cast<size_t>(entryCount) * 16;
	if (entryCount == 0 || entryCount > 100000 || namesOffset > rpfSize || nameLen > rpfSize - namesOffset)
	{
		return false;
	}

	auto readEntry = [&](uint32_t idx, uint32_t& dw0, uint32_t& dw1, uint32_t& dw2, uint32_t& dw3)
	{
		const uint8_t* p = rpfData + tocOffset + static_cast<size_t>(idx) * 16;
		std::memcpy(&dw0, p + 0, 4);
		std::memcpy(&dw1, p + 4, 4);
		std::memcpy(&dw2, p + 8, 4);
		std::memcpy(&dw3, p + 12, 4);
	};

	auto getName = [&](uint32_t dw0) -> std::string
	{
		uint32_t off = dw0 & 0xFFFF;
		if (off >= nameLen)
		{
			return {};
		}
		const char* s = reinterpret_cast<const char*>(rpfData + namesOffset + off);
		size_t maxLen = nameLen - off;
		size_t len = strnlen(s, maxLen);
		return std::string(s, len);
	};

	std::function<void(uint32_t, const std::string&)> walkDir = [&](uint32_t dirIdx, const std::string& path)
	{
		if (dirIdx >= entryCount)
		{
			return;
		}
		uint32_t dw0, dw1, dw2, dw3;
		readEntry(dirIdx, dw0, dw1, dw2, dw3);
		for (uint32_t i = 0; i < dw3; ++i)
		{
			uint32_t ci = dw2 + i;
			if (ci >= entryCount)
			{
				break;
			}
			uint32_t cdw0, cdw1, cdw2, cdw3;
			readEntry(ci, cdw0, cdw1, cdw2, cdw3);
			std::string name = getName(cdw0);
			if (!IsSafeRelPath(name))
			{
				continue;
			}
			std::string childRel = path.empty() ? name : (path + "/" + name);

			if ((cdw1 >> 8) == 0x7FFFFF)
			{
				walkDir(ci, childRel);
				continue;
			}

			uint64_t compSize = (cdw0 >> 16) | (static_cast<uint64_t>(cdw1 & 0xFF) << 16);
			uint64_t offset = static_cast<uint64_t>((cdw1 >> 8) & 0xFFFF) * 512ULL;
			uint64_t uncompSize = cdw2;
			uint64_t rawLen = (compSize > 0) ? compSize : uncompSize;
			if (offset + rawLen > rpfSize)
			{
				continue;
			}

			const uint8_t* rawPtr = rpfData + offset;
			std::vector<uint8_t> inflated;
			const uint8_t* finalPtr = rawPtr;
			size_t finalLen = static_cast<size_t>(rawLen);

			if (compSize > 0 && uncompSize > 0)
			{
				if (InflateRawZlib(rawPtr, static_cast<size_t>(compSize), static_cast<size_t>(uncompSize), inflated))
				{
					finalPtr = inflated.data();
					finalLen = inflated.size();
				}
			}

			std::string lowerName = boost::algorithm::to_lower_copy(name);
			std::string extLower = std::filesystem::path(lowerName).extension().string();

			if (extLower == ".rpf")
			{
				ExtractRpf7Memory(finalPtr, finalLen, childRel, outBase, depth + 1, dataFiles, streamCount, metaCount);
			}
			else if (IsStreamableDlcExt(extLower))
			{
				if (WriteBytesToDisk(outBase / "stream" / name, finalPtr, finalLen))
				{
					++streamCount;
				}
			}
			else if (extLower == ".meta" || extLower == ".dat" || extLower == ".xml")
			{
				if (lowerName == "content.xml" || lowerName == "setup2.xml")
				{
					continue;
				}
				std::string dataRel = "data/" + childRel;
				if (WriteBytesToDisk(outBase / "data" / std::filesystem::path(childRel), finalPtr, finalLen))
				{
					++metaCount;
					std::string dfType = MapMetaToDataFile(lowerName);
					if (!dfType.empty())
					{
						dataFiles.emplace_back(dfType, dataRel);
					}
				}
			}
		}
	};

	walkDir(0, relPrefix);
	return true;
}

static void ImportDlcPacks(const std::string& rootPath)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path outGroup = fs::path(rootPath) / "resources" / "[dlcpacks]";

	const std::vector<fs::path> dlcRoots = {
		fs::path(rootPath) / "dlcpacks",
		fs::path(rootPath) / "client_packages" / "dlcpacks",
	};

	if (!fs::exists(dlcRoots[0], ec) && !fs::exists(dlcRoots[1], ec))
	{
		fs::create_directories(dlcRoots[0], ec);
		return;
	}

	for (const auto& dlcRoot : dlcRoots)
	{
		if (!fs::exists(dlcRoot, ec))
		{
			continue;
		}

		for (const auto& dirEntry : fs::directory_iterator(dlcRoot, ec))
	{
		if (!dirEntry.is_directory(ec))
		{
			continue;
		}

		std::string packName = dirEntry.path().filename().string();
		fs::path rpfPath;
		for (const auto& f : fs::directory_iterator(dirEntry.path(), ec))
		{
			if (f.is_regular_file(ec) && boost::iequals(f.path().filename().string(), "dlc.rpf"))
			{
				rpfPath = f.path();
				break;
			}
		}

		if (rpfPath.empty())
		{
			continue;
		}

		auto fileSize = fs::file_size(rpfPath, ec);
		auto mtime = fs::last_write_time(rpfPath, ec).time_since_epoch().count();
		std::string stamp = fmt::sprintf("%llu:%lld", static_cast<unsigned long long>(fileSize), static_cast<long long>(mtime));

		fs::path resDir = outGroup / packName;
		fs::path stampPath = resDir / ".dlcpack_stamp";
		if (fs::exists(stampPath, ec) && fs::exists(resDir / "fxmanifest.lua", ec))
		{
			std::ifstream in(stampPath);
			std::string existing;
			std::getline(in, existing);
			if (existing == stamp)
			{
				continue;
			}
		}

		std::ifstream rpfFile(rpfPath, std::ios::binary | std::ios::ate);
		if (!rpfFile)
		{
			continue;
		}
		std::streamsize sz = rpfFile.tellg();
		rpfFile.seekg(0, std::ios::beg);
		std::vector<uint8_t> rpfBuf(static_cast<size_t>(sz));
		if (sz <= 0 || !rpfFile.read(reinterpret_cast<char*>(rpfBuf.data()), sz))
		{
			continue;
		}

		fs::remove_all(resDir, ec);
		fs::create_directories(resDir, ec);

		std::vector<std::pair<std::string, std::string>> dataFiles;
		int streamCount = 0;
		int metaCount = 0;
		if (!ExtractRpf7Memory(rpfBuf.data(), rpfBuf.size(), "", resDir, 0, dataFiles, streamCount, metaCount))
		{
			console::PrintWarning("dlcpacks", "Failed to open %s (ensure unencrypted RPF7 / OPEN format).\n", rpfPath.string());
			continue;
		}

		std::ofstream manifest(resDir / "fxmanifest.lua", std::ios::trunc);
		manifest << "fx_version 'cerulean'\n";
		manifest << "game 'gta5'\n\n";
		if (metaCount > 0)
		{
			manifest << "files {\n    'data/**/*'\n}\n\n";
		}
		for (const auto& df : dataFiles)
		{
			manifest << "data_file '" << df.first << "' '" << df.second << "'\n";
		}
		manifest.close();

		std::ofstream stampOut(stampPath, std::ios::trunc);
		stampOut << stamp << "\n";

		console::Printf("dlcpacks", "^2Imported dlc.rpf '%s' (%d stream files, %d meta files).^7\n", packName, streamCount, metaCount);
		}
	}
}

static void ScanResources(fx::ServerInstanceBase* instance)
{
	ImportDlcPacks(instance->GetRootPath());
	auto resMan = instance->GetComponent<fx::ResourceManager>();
	auto serverResourceList = resMan->GetComponent<fx::resources::ServerResourceList>();

	std::string resourceRoot(instance->GetRootPath() + "/resources/");
	std::string packagesRoot(instance->GetRootPath() + "/packages/");
	std::string systemResourceRoot(g_citizenDir->GetValue() + "/system_resources/");

	console::Printf("resources", "^2Scanning resources.^7\n");

	fx::resources::ScanResult result;
	serverResourceList->ScanResources(resourceRoot, &result);
	if (std::filesystem::exists(packagesRoot))
	{
		serverResourceList->ScanResources(packagesRoot, &result);
	}
	serverResourceList->ScanResources(systemResourceRoot, &result);

	int errorCount = 0, warningCount = 0;

	for (const auto& message : result.messages)
	{
		auto channel = fmt::sprintf("resources:%s", message.resource);

		if (message.type == fx::resources::ScanMessageType::Error)
		{
			errorCount++;
			console::PrintError(channel, "%s\n", message.Format());
		}
		else if (message.type == fx::resources::ScanMessageType::Warning)
		{
			warningCount++;
			console::PrintWarning(channel, "%s\n", message.Format());
		}
		else
		{
			console::Printf(channel, "%s\n", message.Format());
		}
	}

	if (result.reloadedResources > 0)
	{
		console::Printf("resources", "^2Found %d new resources, and refreshed %d/%d resources.^7\n", result.newResources, result.updatedResources, result.reloadedResources);
	}
	else
	{
		console::Printf("resources", "^2Found %d resources.^7\n", result.newResources);
	}

	auto quickPlural = [](int number, std::string_view singular, std::string_view plural)
	{
		if (number == 1)
		{
			return fmt::sprintf("%d %s", number, singular);
		}
		else
		{
			return fmt::sprintf("%d %s", number, plural);
		}
	};

	if (errorCount > 0 && warningCount > 0)
	{
		console::Printf("resources",
			"^1%s and %s were encountered.^7\n",
			quickPlural(warningCount, "warning", "warnings"),
			quickPlural(errorCount, "error", "errors"));
	}
	else if (errorCount > 0)
	{
		console::Printf("resources", "^1%s encountered.^7\n", quickPlural(errorCount, "error was", "errors were"));
	}
	else if (warningCount > 0)
	{
		console::Printf("resources", "^3%s encountered.^7\n", quickPlural(warningCount, "warning was", "warnings were"));
	}

	// mount discovered resources for later use in VFS (e.g. from `exec`)
	for (const auto& resource : result.resources)
	{
		auto mountPath = fmt::sprintf("@%s/", resource->GetName());

		fwRefContainer<vfs::RelativeDevice> relativeDevice = new vfs::RelativeDevice(resource->GetPath() + "/");
		vfs::Unmount(mountPath);
		vfs::Mount(relativeDevice, mountPath);
	}

	// reset rate limiters for clients downloading stuff in bursts
	auto trl = instance->GetComponent<fx::TokenRateLimiter>();
	trl->Update(1.0, std::max(double(result.newResources + result.reloadedResources), 3.0));

	/*NETEV onResourceListRefresh SERVER
	/#*
	 * A server-side event triggered when the `refresh` command completes.
	 #/
	declare function onResourceListRefresh(): void;
	*/
	instance
		->GetComponent<fx::ResourceManager>()
		->GetComponent<fx::ResourceEventManagerComponent>()
		->TriggerEvent2("onResourceListRefresh", {});
}

static class : public fx::EventReassemblySink
{
public:
	void SendPacket(const int target, std::string_view packet) override
	{
		auto client = instance->GetComponent<fx::ClientRegistry>()->GetClientByNetID(target);

		if (client)
		{
			net::Buffer outPacket;
			outPacket.Write(HashRageString("msgReassembledEvent"));
			outPacket.Write(packet.data(), packet.size());

			client->SendPacket(1, outPacket);
		}
	}

	void SendPacketV2(const int target, net::packet::ReassembledEventV2Packet& packet) override
	{
		auto client = instance->GetComponent<fx::ClientRegistry>()->GetClientByNetID(target);

		if (!client)
		{
			return;
		}

		const size_t kPacketSize = net::SerializableComponent::GetSize(packet);

		net::Buffer responseBuffer(kPacketSize);
		net::ByteWriter writer{ responseBuffer.GetBuffer(), kPacketSize };
		if (!packet.Process(writer))
		{
			trace("Serialization of the server reassembled event failed. Please report this error at https://github.com/citizenfx/fivem.\n");
			return;
		}

		responseBuffer.Seek(writer.GetOffset());

		client->SendPacket(1, responseBuffer, NetPacketType_UnreliableFragment);
	}

	bool LimitEvent(const int source) override
	{
		static fx::RateLimiterStore<uint32_t, false> netEventRateLimiterStore{ instance->GetComponent<console::Context>().GetRef() };
		static auto netEventRateLimiter = netEventRateLimiterStore.GetRateLimiter("netEvent", fx::RateLimiterDefaults{ 50.f, 200.f });
		static auto netFloodRateLimiter = netEventRateLimiterStore.GetRateLimiter("netEventFlood", fx::RateLimiterDefaults{ 75.f, 300.f });

		if (!netEventRateLimiter->Consume(source))
		{
			if (!netFloodRateLimiter->Consume(source))
			{
				if (const auto client = instance->GetComponent<fx::ClientRegistry>()->GetClientByNetID(source))
				{
					instance->GetComponent<fx::GameServer>()->DropClientWithReason(client, fx::serverDropResourceName, fx::ClientDropReason::LATENT_NET_EVENT_RATE_LIMIT, "Unreliable network event overflow.");
				}
			}

			return true;
		}

		return false;
	}

public:
	fx::ServerInstanceBase* instance;
} g_reassemblySink;

inline std::string ToNarrow(const std::string& str)
{
	return str;
}

std::shared_mutex g_resourceStartOrderLock;
std::list<std::string> g_resourceStartOrder;

extern fwRefContainer<fx::ResourceMounter> MakeServerResourceMounter(const fwRefContainer<fx::ResourceManager>& resman);

static InitFunction initFunction([]()
{
	fx::ServerInstanceBase::OnServerCreate.Connect([](fx::ServerInstanceBase* instance)
	{
		{
			g_citizenDir = instance->AddVariable<std::string>("citizen_dir", ConVar_None, ToNarrow(MakeRelativeCitPath(L"citizen")));

			// create cache directory if needed
			auto device = vfs::GetDevice(instance->GetRootPath());
			auto cacheDir = instance->GetRootPath() + "/cache/";

			if (device.GetRef())
			{
				device->CreateDirectory(cacheDir);

				// precreate cache/files/ so that later components won't have to
				device->CreateDirectory(cacheDir + "files/");
			}

			vfs::Mount(new vfs::RelativeDevice(g_citizenDir->GetValue() + "/"), "citizen:/");
			vfs::Mount(new vfs::RelativeDevice(cacheDir), "cache:/");
		}

		instance->SetComponent(fx::CreateResourceManager());
		instance->SetComponent(new fx::ServerEventComponent());
		instance->SetComponent(new fx::TokenRateLimiter(1.0f, 3.0f));

		fwRefContainer<fx::ResourceManager> resman = instance->GetComponent<fx::ResourceManager>();
		resman->SetComponent(new fx::ServerInstanceBaseRef(instance));
		resman->SetComponent(instance->GetComponent<console::Context>());
		resman->SetComponent(fx::EventReassemblyComponent::Create());

		{
			auto concom = resman->GetComponent<fx::ResourceManagerConstraintsComponent>();
			concom->SetEnforcingConstraints(true);

			std::string serverVersion = GIT_TAG;
			constexpr const auto prefixLen = std::string_view{ "v1.0.0." }.length();

			concom->RegisterConstraint("server", atoi((serverVersion.length() > prefixLen) ? (serverVersion.c_str() + prefixLen) : "99999"));
			concom->RegisterConstraint("onesync", [instance](std::string_view onesyncCheck, std::string* error) -> bool
			{
				if (fx::IsOneSync())
				{
					return true;
				}

				if (error)
				{
					*error = "OneSync needs to be enabled";
				}

				return false;
			});

			concom->RegisterConstraint("gameBuild", [instance](std::string_view gameBuildCheck, std::string* error) -> bool
			{
				auto enforcedBuild = fx::GetEnforcedGameBuildNumber();

				if (enforcedBuild)
				{
					fx::GameBuild minBuild;

					if (ConsoleArgumentType<fx::GameBuild>::Parse(std::string(gameBuildCheck), &minBuild))
					{
						int minBuildNum = atoi(minBuild.c_str());

						if (enforcedBuild >= minBuildNum)
						{
							return true;
						}
						else
						{
							if (error)
							{
								*error = fmt::sprintf("sv_enforceGameBuild needs to be at least %d (current is %d)", minBuildNum, enforcedBuild);
							}
						}
					}
				}

				return false;
			});

			concom->RegisterConstraint("native", [](std::string_view nativeHash, std::string* error)
			{
				if (nativeHash.length() > 2 && nativeHash.substr(0, 2) == "0x")
				{
					uint64_t nativeNum = strtoull(std::string(nativeHash.substr(2)).c_str(), nullptr, 16);

					if (fx::ScriptEngine::GetNativeHandler(nativeNum))
					{
						return true;
					}

					if (error)
					{
						*error = fmt::sprintf("native 0x%X isn't supported", nativeNum);
					}
				}

				return false;
			});
		}

		// TODO: not instanceable
		auto rac = resman->GetComponent<fx::EventReassemblyComponent>();

		g_enableNetEventReassemblyConVar = instance->AddVariable<bool>("sv_enableNetEventReassembly", ConVar_None, true, EnableEventReassemblyChanged);
		g_netEventReassemblyMaxPendingEventsConVar = instance->AddVariable<uint16_t>("sv_netEventReassemblyMaxPendingEvents", ConVar_None, 100);
		g_netEventReassemblyUnlimitedPendingEventsConVar = instance->AddVariable<bool>("sv_netEventReassemblyUnlimitedPendingEvents", ConVar_None, false);
		if (g_netEventReassemblyMaxPendingEventsConVar->GetValue() > 254)
		{
			fx::scripting::Warningf("sv_netEventReassemblyMaxPendingEvents", "sv_netEventReassemblyMaxPendingEvents needs to be between [0, 254]. To allow unlimited pending events set sv_netEventReassemblyUnlimitedPendingEvents to true.\n");
		}

		g_reassemblySink.instance = instance;
		rac->SetSink(&g_reassemblySink);

		// Used to enable the EventReassemblyComponent when the setr sv_enableNetEventReassembly is not inside the server config
		EnableEventReassemblyChangedWithInstance(g_enableNetEventReassemblyConVar->GetHelper().get(), instance, rac);

		instance->GetComponent<fx::ClientRegistry>()->OnClientCreated.Connect([rac](const fx::ClientSharedPtr& client)
		{
			//TODO: improve client to use smart pointer and not unsafe ptr
			fx::Client* unsafeClient = client.get();
			unsafeClient->OnAssignNetId.Connect([rac, unsafeClient](const uint32_t previousNetId)
			{
				if (!unsafeClient->HasConnected())
				{
					return;
				}

				rac->RegisterTarget(unsafeClient->GetNetId(), g_netEventReassemblyUnlimitedPendingEventsConVar->GetValue() ? 0xFF : g_netEventReassemblyMaxPendingEventsConVar->GetHelper()->GetRawValue());
	
				unsafeClient->OnDrop.Connect([rac, unsafeClient]()
				{
					rac->UnregisterTarget(unsafeClient->GetNetId());
				});
			});
		});

		resman->AddMounter(MakeServerResourceMounter(resman));
		resman->SetComponent(new fx::resources::ServerResourceList);

		fx::Resource::OnInitializeInstance.Connect([](fx::Resource* resource)
		{
			fx::ServerInstanceBase* instance = resource->GetManager()->GetComponent<fx::ServerInstanceBaseRef>()->Get();
			
			// resource game filtering
			resource->OnStart.Connect([instance, resource]()
			{
				auto gameServer = instance->GetComponent<fx::GameServer>();
				auto md = resource->GetComponent<fx::ResourceMetaDataComponent>();
				auto games = md->GetEntries("game");

				bool allowed = true;

				// store the game name
				std::string gameNameString;
				switch (gameServer->GetGameName())
				{
				case fx::GameName::GTA4:
					gameNameString = "gta4";
					break;
				case fx::GameName::GTA5:
					gameNameString = "gta5";
					break;
				case fx::GameName::RDR3:
					gameNameString = "rdr3";
					break;
				default:
					gameNameString = "unknown";
				}

				// if is FXv2
				auto isCfxV2 = md->GetEntries("is_cfxv2");

				if (isCfxV2.begin() != isCfxV2.end())
				{
					// validate game name
					std::set<std::string> gameSet;

					for (const auto& game : games)
					{
						gameSet.insert(game.second);
					}

					bool isCommon = (gameSet.find("common") != gameSet.end());
					bool isGame = (gameSet.find(gameNameString) != gameSet.end());

					if (isCommon && isGame)
					{
						console::PrintWarning("resources", "Resource %s specifies both `common` and a specific game. This is considered ill-formed.\n", resource->GetName());
						allowed = false;
					}
					else if (!isCommon && !isGame)
					{
						console::PrintWarning("resources", "Resource %s does not support the current game (%s).\n", resource->GetName(), gameNameString);
						allowed = false;
					}

					if (!*md->IsManifestVersionBetween("adamant", ""))
					{
						console::PrintWarning("resources", "Resource %s does not specify an `fx_version` in fxmanifest.lua.\n", resource->GetName());
						allowed = false;
					}

					if (isGame && gameNameString == "rdr3")
					{
						auto warningEntries = md->GetEntries("rdr3_warning");

						static const std::string warningString = "I acknowledge that this is a prerelease build of RedM, and I am aware my resources *will* become incompatible once RedM ships.";

						if (warningEntries.begin() == warningEntries.end() || warningEntries.begin()->second != warningString)
						{
							console::PrintWarning("resources", "Resource %s does not contain the RedM pre-release warning in fxmanifest.lua.\nPlease add ^2rdr3_warning '%s'^3 to fxmanifest.lua in this resource.\n", resource->GetName(), warningString);
							allowed = false;
						}
					}
				}
				else
				{
					// allow non-FXv2 for GTA5 only
					if (gameNameString != "gta5")
					{
						console::PrintWarning("resources", "Resource %s is not using CitizenFXv2 manifest. This is not allowed for the current game (%s).\n", resource->GetName(), gameNameString);
						allowed = false;
					}
				}

				return allowed;
			}, INT32_MIN);

			resource->OnStart.Connect([=]()
			{
				int numWarnings = 0;
				CheckResourceGlobs(resource, &numWarnings);

				auto streamComponent = resource->GetComponent<fx::ResourceStreamComponent>();
				streamComponent->CheckSizes(&numWarnings);
				
				if (numWarnings == 0)
				{
					console::Printf("resources", "Started resource %s\n", resource->GetName());
				}
				else
				{
					console::Printf("resources", "Started resource %s (%d warning%s)\n",
						resource->GetName(), numWarnings, numWarnings == 1 ? "" : "s");
				}

				auto metaData = resource->GetComponent<fx::ResourceMetaDataComponent>();
				auto iv = metaData->GetEntries("server_only");

				if (iv.begin() != iv.end())
				{
					return;
				}

				{
					std::unique_lock<std::shared_mutex> _(g_resourceStartOrderLock);
					g_resourceStartOrder.push_back(resource->GetName());
				}

				auto clientRegistry = instance->GetComponent<fx::ClientRegistry>();
				auto trl = instance->GetComponent<fx::TokenRateLimiter>();

				net::Buffer outBuffer(4 + resource->GetName().size());
				net::ByteWriter writer(outBuffer.GetBuffer(), outBuffer.GetLength());
				net::packet::ServerResourceStartPacket serverResourceStart;
				serverResourceStart.data.resourceName.SetValue({resource->GetName().data(), resource->GetName().size()});
				serverResourceStart.Process(writer);
				outBuffer.Seek(writer.GetOffset());
				clientRegistry->ForAllClients([&](const fx::ClientSharedPtr& client)
				{
					client->SendPacket(0, outBuffer, NetPacketType_Reliable);

					trl->ReturnToken(client->GetConnectionToken());
				});
			}, 99999999);

			resource->OnStop.Connect([=]()
			{
				console::Printf("resources", "Stopping resource %s\n", resource->GetName());

				auto metaData = resource->GetComponent<fx::ResourceMetaDataComponent>();
				auto iv = metaData->GetEntries("server_only");

				if (iv.begin() != iv.end())
				{
					return;
				}

				{
					std::unique_lock<std::shared_mutex> _(g_resourceStartOrderLock);
					g_resourceStartOrder.erase(std::remove_if(g_resourceStartOrder.begin(), g_resourceStartOrder.end(), [&resource](const std::string& name)
											   {
												   return name == resource->GetName();
											   }),
					g_resourceStartOrder.end());
				}

				auto clientRegistry = instance->GetComponent<fx::ClientRegistry>();

				net::Buffer outBuffer(4 + resource->GetName().size());
				net::ByteWriter writer(outBuffer.GetBuffer(), outBuffer.GetLength());
				net::packet::ServerResourceStopPacket serverResourceStop;
				serverResourceStop.data.resourceName.SetValue({resource->GetName().data(), resource->GetName().size()});
				serverResourceStop.Process(writer);
				outBuffer.Seek(writer.GetOffset());

				clientRegistry->ForAllClients([&](const fx::ClientSharedPtr& client)
				{
					client->SendPacket(0, outBuffer, NetPacketType_Reliable);
				});
			}, -1000);
		});

		ScanResources(instance);

		static auto isCategory = [](std::string_view resourceName)
		{
			return (!resourceName.empty() && resourceName[0] == '[' && resourceName[resourceName.size() - 1] == ']');
		};

		static auto findByComponent = [resman](const std::string& resourceName) -> std::set<std::string>
		{
			auto resourceList = resman->GetComponent<fx::resources::ServerResourceList>();
			auto resources = resourceList->FindByPathComponent(resourceName);

			if (resources.empty())
			{
				trace("^3Couldn't find resource category %s.^7\n", resourceName);
			}

			return resources;
		};

		static auto commandRef = instance->AddCommand("start", [=](const std::string& resourceName)
		{
			if (resourceName.empty())
			{
				return;
			}

			if (isCategory(resourceName))
			{
				for (const auto& resource : findByComponent(resourceName))
				{
					auto conCtx = instance->GetComponent<console::Context>();
					conCtx->ExecuteSingleCommandDirect(ProgramArguments{ "start", resource });
				}

				return;
			}

			auto resource = resman->GetResource(resourceName);

			if (!resource.GetRef())
			{
				trace("^3Couldn't find resource %s.^7\n", resourceName);
				return;
			}

			if (!resource->Start())
			{
				if (resource->GetState() == fx::ResourceState::Stopped)
				{
					trace("^3Couldn't start resource %s.^7\n", resourceName);
					return;
				}
			}
		});

		static auto stopCommandRef = instance->AddCommand("stop", [=](const std::string& resourceName)
		{
			if (resourceName.empty())
			{
				return;
			}

			if (isCategory(resourceName))
			{
				for (const auto& resource : findByComponent(resourceName))
				{
					auto conCtx = instance->GetComponent<console::Context>();
					conCtx->ExecuteSingleCommandDirect(ProgramArguments{ "stop", resource });
				}

				return;
			}

			auto resource = resman->GetResource(resourceName);

			if (!resource.GetRef())
			{
				trace("^3Couldn't find resource %s.^7\n", resourceName);
				return;
			}

			if (!resource->Stop())
			{
				if (resource->GetState() != fx::ResourceState::Stopped)
				{
					trace("^3Couldn't stop resource %s.^7\n", resourceName);
					return;
				}
			}
		});

		static auto restartCommandRef = instance->AddCommand("restart", [=](const std::string& resourceName)
		{
			auto resource = resman->GetResource(resourceName);

			if (!resource.GetRef())
			{
				trace("^3Couldn't find resource %s.^7\n", resourceName);
				return;
			}

			if (resource->GetState() != fx::ResourceState::Started)
			{
				trace("Can't restart a stopped resource.\n");
				return;
			}

			auto conCtx = instance->GetComponent<console::Context>();
			conCtx->ExecuteSingleCommandDirect(ProgramArguments{ "stop", resourceName });
			conCtx->ExecuteSingleCommandDirect(ProgramArguments{ "start", resourceName });
		});

#if defined(_DEBUG) && defined(_WIN32)
		static auto openCommandRef = instance->AddCommand("open", [=](const std::string& resourceName)
		{
			auto resource = resman->GetResource(resourceName);

			if (!resource.GetRef())
			{
				trace("^3Couldn't find resource %s.^7\n", resourceName);
				return;
			}

			ShellExecuteW(NULL, L"open", ToWide(resource->GetPath()).c_str(), NULL, NULL, SW_SHOWNORMAL);
		});
#endif

		static bool configured = false;

		static auto ensureCommandRef = instance->AddCommand("ensure", [=](const std::string& resourceName)
		{
			auto doEnsure = [&](const std::string& resourceName)
			{
				auto resource = resman->GetResource(resourceName);

				if (!resource.GetRef())
				{
					trace("^3Couldn't find resource %s.^7\n", resourceName);
					return false;
				}

				auto conCtx = instance->GetComponent<console::Context>();

				// don't allow `ensure` to restart a resource if we're still configuring (e.g. executing a startup script)
				// this'll lead to issues when, say, the following script runs:
				//     ensure res2
				//     ensure res1
				//
				// if res2 depends on res1, res1 restarting will lead to res2 stopping but not being started again
				// #TODO: restarting behavior of stopped dependencies at runtime
				if (configured && resource->GetState() == fx::ResourceState::Started)
				{
					conCtx->ExecuteSingleCommandDirect(ProgramArguments{ "stop", resourceName });
				}

				conCtx->ExecuteSingleCommandDirect(ProgramArguments{ "start", resourceName });

				return true;
			};

			if (isCategory(resourceName))
			{
				for (const auto& resource : findByComponent(resourceName))
				{
					if (!doEnsure(resource))
					{
						// break out of loop if failed
						break;
					}
				}

				return;
			}

			// if not a category, just plain ensure
			doEnsure(resourceName);
		});

		instance->OnInitialConfiguration.Connect([]()
		{
			configured = true;
		});

		static auto refreshCommandRef = instance->AddCommand("refresh", [=]()
		{
			ScanResources(instance);
		});

		auto gameServer = instance->GetComponent<fx::GameServer>();

		gameServer->OnTick.Connect([=]()
		{
			resman->Tick();
		});
	}, 50);
});

#include <ScriptEngine.h>
#include <optional>

void fx::ServerEventComponent::TriggerClientEvent(const std::string_view& eventName, const void* data, size_t dataLen, const std::optional<std::string_view>& targetSrc)
{
	// 1+MB
	if (dataLen >= 1000000)
	{
		auto timeNow = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now().time_since_epoch());
		static std::chrono::milliseconds lastWarning{0};
		if (timeNow - lastWarning >= std::chrono::seconds(5))
		{
			StructuredTrace({ "type", "large_event_warning" }, { "event_type", "regular" }, { "event_name", eventName }, { "event_size", dataLen });
			trace("Warning: sending large event %s (%u bytes). This may cause performance issues. Consider using latent events instead.\n", eventName, dataLen);
			lastWarning = timeNow;
		}
	}

	// build the target event
	net::Buffer outBuffer;
	outBuffer.Write(0x7337FD7A);

	// source netId
	outBuffer.Write<uint16_t>(-1);

	// event name
	outBuffer.Write<uint16_t>(eventName.size() + 1);
	outBuffer.Write(eventName.data(), eventName.size());
	outBuffer.Write<uint8_t>(0);

	// payload
	outBuffer.Write(data, dataLen);

	// get the game server and client registry
	auto gameServer = m_instance->GetComponent<fx::GameServer>();
	auto clientRegistry = m_instance->GetComponent<fx::ClientRegistry>();

	// do we have a specific client to send to?
	if (targetSrc)
	{
		int targetNetId = atoi(targetSrc->data());
		auto client = clientRegistry->GetClientByNetID(targetNetId);

		if (client)
		{
			if (client->GetNetId() != static_cast<uint32_t>(targetNetId))
			{
				fx::WarningDeprecationf<ScriptDeprecations::CLIENT_EVENT_OLD_NET_ID>("natives", "TRIGGER_CLIENT_EVENT_INTERNAL: client %d is not the same as the target %d. This happens when the oldId from the playerJoining event is used. Use source instead.\n", client->GetNetId(), targetNetId);
			}
			// TODO(fxserver): >MTU size?
			client->SendPacket(0, outBuffer, NetPacketType_Reliable);
		}
	}
	else
	{
		clientRegistry->ForAllClients([&](const fx::ClientSharedPtr& client)
		{
			client->SendPacket(0, outBuffer, NetPacketType_Reliable);
		});
	}
}

static InitFunction initFunction2([]()
{
	fx::ScriptEngine::RegisterNativeHandler("PRINT_STRUCTURED_TRACE", [](fx::ScriptContext& context)
	{
		std::string_view jsonData = context.CheckArgument<const char*>(0);

		// Late stage UTF8 input sanitization, not super pretty but we can't afford to drop traces
		std::string revisedJsonData;
		if (!utf8::is_valid(jsonData))
		{
			revisedJsonData = utf8::replace_invalid(jsonData);
			jsonData = revisedJsonData;
		}

		try
		{
			auto j = nlohmann::json::parse(jsonData);

			auto resourceName = nlohmann::json(nullptr);
			fx::OMPtr<IScriptRuntime> runtime;

			if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
			{
				fx::Resource* resource = reinterpret_cast<fx::Resource*>(runtime->GetParentObject());

				if (resource)
				{
					resourceName = resource->GetName();
				}
			}

			StructuredTrace({ "type", "script_structured_trace" }, { "payload", j }, { "resource", resourceName });
		}
		catch (std::exception& e)
		{
			fx::scripting::Warningf("natives", "PRINT_STRUCTURED_TRACE failed: %s\n", e.what());
		}
	});

	fx::ScriptEngine::RegisterNativeHandler("TRIGGER_CLIENT_EVENT_INTERNAL", [](fx::ScriptContext& context)
	{
		std::string_view eventName = context.CheckArgument<const char*>(0);
		std::optional<std::string_view> targetSrc;

		{
			auto targetSrcIdx = context.CheckArgument<const char*>(1);

			if (strcmp(targetSrcIdx, "-1") != 0)
			{
				targetSrc = targetSrcIdx;
			}
		}

		const void* data = context.GetArgument<const void*>(2);
		uint32_t dataLen = context.GetArgument<uint32_t>(3);

		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		instance->GetComponent<fx::ServerEventComponent>()->TriggerClientEvent(eventName, data, dataLen, targetSrc);
	});

	fx::ScriptEngine::RegisterNativeHandler("TRIGGER_LATENT_CLIENT_EVENT_INTERNAL", TriggerDisabledLatentClientEventInternal);

	fx::ScriptEngine::RegisterNativeHandler("START_RESOURCE", [](fx::ScriptContext& context)
	{
		auto resourceManager = fx::ResourceManager::GetCurrent();
		fwRefContainer<fx::Resource> resource = resourceManager->GetResource(context.CheckArgument<const char*>(0));

		bool success = false;

		if (resource.GetRef())
		{
			success = resource->Start();
		}

		context.SetResult(success);
	});

	fx::ScriptEngine::RegisterNativeHandler("STOP_RESOURCE", [](fx::ScriptContext& context)
	{
		auto resourceManager = fx::ResourceManager::GetCurrent();
		fwRefContainer<fx::Resource> resource = resourceManager->GetResource(context.CheckArgument<const char*>(0));

		bool success = false;

		if (resource.GetRef())
		{
			fx::OMPtr<IScriptRuntime> runtime;
			std::string currentResourceName;

			if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
			{
				currentResourceName = reinterpret_cast<fx::Resource*>(runtime->GetParentObject())->GetName();
			}

			if (g_managedResources.find(resource->GetName()) != g_managedResources.end() || resource->GetName() == currentResourceName)
			{
				success = false;
			}
			else
			{
				success = resource->Stop();
			}
		}

		context.SetResult(success);
	});

	fx::ScriptEngine::RegisterNativeHandler("SCHEDULE_RESOURCE_TICK", [](fx::ScriptContext& context)
	{
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// #TODOMONITOR: make helper
		auto monitorVar = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get()->GetComponent<console::Context>()->GetVariableManager()->FindEntryRaw("monitorMode");

		if (monitorVar && monitorVar->GetValue() != "0")
		{
			return;
		}

		fwRefContainer<fx::Resource> resource = resourceManager->GetResource(context.CheckArgument<const char*>(0));

		gscomms_execute_callback_on_main_thread([resource]()
		{
			if (resource.GetRef())
			{
				resource->GetManager()->MakeCurrent();

				// #TODOTICKLESS: handle bookmark-based resources
				resource->GetComponent<fx::ResourceScriptingComponent>()->Tick();
			}
		}, true);
	});

	fx::ScriptEngine::RegisterNativeHandler("REGISTER_RESOURCE_ASSET", [](fx::ScriptContext& context)
	{
		auto resourceManager = fx::ResourceManager::GetCurrent();
		fwRefContainer<fx::Resource> resource = resourceManager->GetResource(context.CheckArgument<const char*>(0));

		if (!resource.GetRef())
		{
			throw std::runtime_error("Invalid resource name passed to REGISTER_RESOURCE_ASSET.");
		}

		auto diskName = context.CheckArgument<const char*>(1);

		auto streamComponent = resource->GetComponent<fx::ResourceStreamComponent>();
		auto sf = streamComponent->AddStreamingFile(resource->GetPath() + "/" + diskName);

		if (!sf)
		{
			throw std::runtime_error("Failed to register streaming file in REGISTER_RESOURCE_ASSET.");
		}

		static std::string tempStr;
		tempStr = sf->GetCacheString();
		
		context.SetResult<const char*>(tempStr.c_str());

		auto& configurationCache = resource->GetComponent<fx::ResourceConfigurationCacheComponent>();
		configurationCache->Invalidate();
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_GAME_TYPE", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the server's console context
		auto consoleContext = instance->GetComponent<console::Context>();

		se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

		// set gametype variable
		consoleContext->ExecuteSingleCommandDirect(ProgramArguments{ "set", "gametype", context.CheckArgument<const char*>(0) });
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_MAP_NAME", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the server's console context
		auto consoleContext = instance->GetComponent<console::Context>();

		se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

		// set mapname variable
		consoleContext->ExecuteSingleCommandDirect(ProgramArguments{ "set", "mapname", context.CheckArgument<const char*>(0) });
	});

	fx::ScriptEngine::RegisterNativeHandler("ENABLE_ENHANCED_HOST_SUPPORT", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the server's console context
		auto consoleContext = instance->GetComponent<console::Context>();

		se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

		// set mapname variable
		consoleContext->ExecuteSingleCommandDirect(ProgramArguments{ "set", "sv_enhancedHostSupport", context.GetArgument<bool>(0) ? "1" : "0" });
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_CONVAR", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the server's console context
		auto consoleContext = instance->GetComponent<console::Context>();

		se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

		// set variable
		consoleContext->ExecuteSingleCommandDirect(ProgramArguments{ "set", context.CheckArgument<const char*>(0), context.CheckArgument<const char*>(1) });
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_CONVAR_SERVER_INFO", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the server's console context
		auto consoleContext = instance->GetComponent<console::Context>();

		se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

		// set variable
		consoleContext->ExecuteSingleCommandDirect(ProgramArguments{ "sets", context.CheckArgument<const char*>(0), context.CheckArgument<const char*>(1) });
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_CONVAR_REPLICATED", [](fx::ScriptContext& context)
	{
		// get the current resource manager
		auto resourceManager = fx::ResourceManager::GetCurrent();

		// get the owning server instance
		auto instance = resourceManager->GetComponent<fx::ServerInstanceBaseRef>()->Get();

		// get the server's console context
		auto consoleContext = instance->GetComponent<console::Context>();

		se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

		// set variable
		consoleContext->ExecuteSingleCommandDirect(ProgramArguments{ "setr", context.CheckArgument<const char*>(0), context.CheckArgument<const char*>(1) });
	});
});
