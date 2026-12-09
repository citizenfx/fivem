#include "StdInc.h"

#include <fiDevice.h>
#include <PoolSizesState.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <optional>

//
// The MaxExtra*ModelInfos limits are CConfigModelInfo values in gameconfig.xml, not pools, so the GetSizeOfPool hook in
// gta-core-five/PoolManagement.cpp never sees them. MaxExtraWeaponModelInfos caps the weapon archetypes registered by every
// weaponarchetypes.meta (an add-on weapon registers one for itself and one for each of its component models), and running
// out of it crashes in the data file mounter with no hint of the cause.
//
// When a server requests an increase for one of these through `increase_pool_size`, a copy of gameconfig.xml with the raised
// values is written to the cache and mounted over common:/ before the game reads it. Without a request nothing is mounted.
//

static constexpr const char* kConfigModelInfoIncreases[] = {
	"MaxExtraWeaponModelInfos",
};

static bool IncreaseConfigValue(std::string& xml, const std::string& name, uint32_t increase, uint32_t& newValue)
{
	const std::string prefix = "<" + name + " value=\"";

	size_t start = xml.find(prefix);
	if (start == std::string::npos)
	{
		return false;
	}

	start += prefix.size();

	size_t end = xml.find('"', start);
	if (end == std::string::npos)
	{
		return false;
	}

	uint32_t value = 0;
	auto [ptr, ec] = std::from_chars(xml.data() + start, xml.data() + end, value);
	if (ec != std::errc{} || ptr != xml.data() + end)
	{
		return false;
	}

	uint64_t increased = uint64_t(value) + increase;
	if (increased > UINT32_MAX)
	{
		return false;
	}

	newValue = static_cast<uint32_t>(increased);
	xml.replace(start, end - start, std::to_string(newValue));
	return true;
}

static std::optional<std::string> ReadGameFile(const char* path)
{
	auto device = rage::fiDevice::GetDevice(path, true);
	if (!device)
	{
		return std::nullopt;
	}

	auto handle = device->Open(path, true);
	if (handle == static_cast<uint64_t>(-1))
	{
		return std::nullopt;
	}

	int length = device->GetFileLength(handle);
	std::string data(std::max(length, 0), '\0');
	bool success = length > 0 && device->ReadFull(handle, data.data(), static_cast<uint32_t>(data.size()));
	device->Close(handle);

	if (!success)
	{
		return std::nullopt;
	}

	return data;
}

static bool WriteFile(const std::wstring& path, const std::string& data)
{
	FILE* f = _wfopen(path.c_str(), L"wb");
	if (!f)
	{
		return false;
	}

	bool written = fwrite(data.data(), 1, data.size(), f) == data.size();
	fclose(f);

	return written;
}

static InitFunction initFunction([]()
{
	rage::fiDevice::OnInitialMount.Connect([]()
	{
		const auto& increaseRequest = fx::PoolSizeManager::GetIncreaseRequest();

		std::vector<std::pair<std::string, uint32_t>> increases;
		for (const char* name : kConfigModelInfoIncreases)
		{
			auto entry = increaseRequest.find(name);
			if (entry != increaseRequest.end() && entry->second > 0)
			{
				increases.emplace_back(name, entry->second);
			}
		}

		if (increases.empty())
		{
			return;
		}

		auto xml = ReadGameFile("common:/data/gameconfig.xml");
		if (!xml)
		{
			trace("Could not read gameconfig.xml, model info size increases will not be applied.\n");
			return;
		}

		std::vector<std::string> applied;
		for (const auto& [name, increase] : increases)
		{
			uint32_t newValue = 0;
			if (!IncreaseConfigValue(*xml, name, increase, newValue))
			{
				trace("Could not find %s in gameconfig.xml, its size increase will not be applied.\n", name);
				continue;
			}

			applied.push_back(fmt::sprintf("%s by %d to %d", name, increase, newValue));
		}

		if (applied.empty())
		{
			return;
		}

		std::wstring overrideRoot = MakeRelativeCitPath(L"data/cache/gameconfig-override/");

		std::error_code ec;
		std::filesystem::create_directories(overrideRoot + L"data", ec);

		if (!WriteFile(overrideRoot + L"data/gameconfig.xml", *xml))
		{
			trace("Could not write the gameconfig.xml override, model info size increases will not be applied.\n");
			return;
		}

		// mounted after the citizen/ mounts (order 1000), so this copy wins and every other file falls through
		for (const char* mount : { "common:/", "commoncrc:/" })
		{
			rage::fiDeviceRelative* device = new rage::fiDeviceRelative();
			device->SetPath(ToNarrow(overrideRoot).c_str(), true);
			device->Mount(mount);
		}

		for (const auto& entry : applied)
		{
			trace("Increased %s.\n", entry);
		}
	},
	1000);
});
