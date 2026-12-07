#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ComponentExport.h"

namespace fx::resources::advisories
{
enum class MatchResult
{
	NotAffected,

	Affected,

	// failure state
	Unknown,
};

COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) const char* MatchResultToString(MatchResult result);

// semver-like versioning (minus build-meta)
struct COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) Version
{
	// numeric components
	std::vector<uint64_t> components;

	// pre-release identifiers
	std::vector<std::string> prerelease;

	static std::optional<Version> Parse(std::string_view input);

	int Compare(const Version& other) const;

	std::string ToString() const;

	inline bool operator==(const Version& other) const
	{
		return Compare(other) == 0;
	}

	inline bool operator<(const Version& other) const
	{
		return Compare(other) < 0;
	}
};

class COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) VersionRange
{
public:
	struct Comparator
	{
		enum class Op
		{
			// all versions affected
			Any,

			// exact version match
			Equal,

			// bare string (non-numeric)
			Literal,

			// exclusions by range
			Less,
			LessEqual,
			Greater,
			GreaterEqual,
		};

		Op op = Op::Any;

		Version version;

		// for literal comparison
		std::string literal;
	};

	using ComparatorSet = std::vector<Comparator>;

public:
	static std::optional<VersionRange> Parse(std::string_view input, std::string* error = nullptr);

	// nullopt when no version is specified
	MatchResult Match(const std::optional<std::string>& version) const;

	// all range match
	bool MatchesAllVersions() const;

	inline const std::vector<ComparatorSet>& GetSets() const
	{
		return m_sets;
	}

	inline const std::string& GetSource() const
	{
		return m_source;
	}

private:
	std::vector<ComparatorSet> m_sets;

	std::string m_source;
};

enum class Severity
{
	Unknown,
	Low,
	Medium,
	High,
	Critical,
};

COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) Severity ParseSeverity(std::string_view severity);
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) const char* SeverityToString(Severity severity);

struct COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) Advisory
{
	// optional: backend id (might be empty)
	std::string id;

	std::string resourceName;

	// only for display (non-parsed)
	std::string affectedVersions;

	// range of affected versions
	std::optional<VersionRange> range;

	std::string rangeError;

	std::string summary;

	// link to advisory context, optional
	std::string link;

	Severity severity = Severity::Unknown;

	// timestamps, might be empty
	std::string createdAt;
	std::string updatedAt;
	std::string blockAt;

	// unix format
	std::optional<int64_t> createdTime;

	std::optional<int64_t> explicitBlockTime;

	// uniquifier, build by context
	std::string GetKey() const;
};

COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::optional<int64_t> ParseTimestamp(std::string_view timestamp);

COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::string FormatTimestamp(int64_t timestamp);

constexpr int64_t kSecondsPerDay = 24 * 60 * 60;

constexpr int64_t kCriticalBlockDelay = 7 * kSecondsPerDay;
constexpr int64_t kHighBlockDelay = 30 * kSecondsPerDay;

// delay until when are we blocking this resource from loading
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::optional<int64_t> GetBlockDelay(Severity severity);

// time from when we're blocking this resource from loading
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::optional<int64_t> GetBlockTime(const Advisory& advisory);

struct ParseResult
{
	std::vector<Advisory> advisories;

	std::vector<std::string> warnings;
};

// these are assumptions, if we ever hit the limit increase here
constexpr size_t kMaxAdvisories = 10000;
constexpr size_t kMaxAffectedVersionsLength = 1024;
constexpr size_t kMaxComparators = 256;
constexpr size_t kMaxResourceNameLength = 256;
constexpr size_t kMaxSummaryLength = 1024;
constexpr size_t kMaxLinkLength = 512;

COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::optional<ParseResult> ParseAdvisories(std::string_view json, std::string* error = nullptr);

struct COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) ResourceInfo
{
	std::string name;

	// alternative names, e.g. the `name` entry from fxmanifest.lua (might be empty)
	std::vector<std::string> aliases;

	// `version` entry from fxmanifest.lua (might be empty)
	std::optional<std::string> version;
};

enum class MatchReason
{
	// the advisory applies to every version of this resource
	AllVersions,

	// the resource version is within affected_versions
	VersionAffected,

	// the resource doesn't specify a `version` in its manifest
	VersionMissing,

	// the resource version couldn't be compared to affected_versions
	VersionIncomparable,

	// the advisory's affected_versions couldn't be parsed
	InvalidAdvisoryRange,
};

struct AdvisoryMatch
{
	const Advisory* advisory = nullptr;

	MatchResult result = MatchResult::Unknown;

	MatchReason reason = MatchReason::VersionAffected;
};

// direct name match between res and advisory
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) bool ResourceNameMatches(std::string_view advisoryResourceName, const ResourceInfo& resource);

// returns all matches, including non-deterministic ones
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::vector<AdvisoryMatch> FindMatches(const std::vector<Advisory>& advisories, const ResourceInfo& resource);

class COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) AdvisoryIndex
{
public:
	AdvisoryIndex() = default;

	explicit AdvisoryIndex(std::vector<Advisory> advisories);

	AdvisoryIndex(const AdvisoryIndex&) = delete;
	AdvisoryIndex& operator=(const AdvisoryIndex&) = delete;

	std::vector<AdvisoryMatch> FindMatches(const ResourceInfo& resource) const;

	inline const std::vector<Advisory>& GetAdvisories() const
	{
		return m_advisories;
	}

	inline size_t size() const
	{
		return m_advisories.size();
	}

	inline bool empty() const
	{
		return m_advisories.empty();
	}

private:
	std::vector<Advisory> m_advisories;

	std::vector<std::pair<std::string, size_t>> m_byName;
};

enum class BlockState
{
	None,

	// not yet blocked (see blockDelay)
	Pending,

	Blocked,
};

struct BlockStatus
{
	BlockState state = BlockState::None;

	const Advisory* advisory = nullptr;

	// (unix)
	int64_t blockTime = 0;
};

// returns if a definitive advisory match blocks this res from loding (as of now)
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) BlockStatus GetBlockStatus(const std::vector<AdvisoryMatch>& matches, int64_t now);

// Days until res is blocked from loading
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) int64_t DaysUntil(int64_t blockTime, int64_t now);

COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::optional<std::string> NormalizeResourceVersion(std::string_view version);

// basic sanitizer to remove control characters
COMPONENT_EXPORT(CITIZEN_SERVER_IMPL) std::string SanitizeText(std::string_view input, size_t maxLength);
}
