#include <StdInc.h>

#include <catch_amalgamated.hpp>

#include <ResourceAdvisory.h>

#include <algorithm>
#include <limits>
#include <random>
#include <set>

using namespace fx::resources::advisories;

namespace
{
MatchResult MatchRange(const std::string& range, const std::optional<std::string>& version)
{
	std::string error;
	auto parsed = VersionRange::Parse(range, &error);

	INFO("range: " << range << " error: " << error);
	REQUIRE(parsed.has_value());

	return parsed->Match(version);
}

bool Affected(const std::string& range, const std::string& version)
{
	return MatchRange(range, version) == MatchResult::Affected;
}

bool NotAffected(const std::string& range, const std::string& version)
{
	return MatchRange(range, version) == MatchResult::NotAffected;
}

bool Unknown(const std::string& range, const std::optional<std::string>& version)
{
	return MatchRange(range, version) == MatchResult::Unknown;
}

bool Invalid(const std::string& range)
{
	return !VersionRange::Parse(range).has_value();
}

ResourceInfo MakeResource(const std::string& name, std::optional<std::string> version, std::vector<std::string> aliases = {})
{
	ResourceInfo info;
	info.name = name;
	info.version = std::move(version);
	info.aliases = std::move(aliases);
	return info;
}
}

TEST_CASE("Resource advisory: version parsing")
{
	auto v = Version::Parse("1.3.2");
	REQUIRE(v);
	REQUIRE(v->components == std::vector<uint64_t>{ 1, 3, 2 });
	REQUIRE(v->prerelease.empty());

	REQUIRE(Version::Parse("v1.3.2")->ToString() == "1.3.2");
	REQUIRE(Version::Parse(" 1.3.2 ")->ToString() == "1.3.2");
	REQUIRE(Version::Parse("1.3.2-beta.1")->ToString() == "1.3.2-beta.1");
	REQUIRE(Version::Parse("1.3.2+build.5")->ToString() == "1.3.2");
	REQUIRE(Version::Parse("1")->ToString() == "1");
	REQUIRE(Version::Parse("1.0.0.4")->ToString() == "1.0.0.4");

	REQUIRE_FALSE(Version::Parse(""));
	REQUIRE_FALSE(Version::Parse("abc"));
	REQUIRE_FALSE(Version::Parse("38e7e01"));
	REQUIRE_FALSE(Version::Parse("1..2"));
	REQUIRE_FALSE(Version::Parse("1.2."));
	REQUIRE_FALSE(Version::Parse("1.x"));
	REQUIRE_FALSE(Version::Parse("1.2.3-"));
	REQUIRE_FALSE(Version::Parse("-1.2.3"));
	REQUIRE_FALSE(Version::Parse("99999999999999999999"));
}

TEST_CASE("Resource advisory: version comparison")
{
	auto cmp = [](const char* a, const char* b)
	{
		return Version::Parse(a)->Compare(*Version::Parse(b));
	};

	REQUIRE(cmp("1.3.2", "1.3.2") == 0);
	REQUIRE(cmp("1.3.1", "1.3.2") < 0);
	REQUIRE(cmp("1.10.0", "1.9.0") > 0);
	REQUIRE(cmp("2.0.0", "1.99.99") > 0);

	// missing components are zero
	REQUIRE(cmp("1.2", "1.2.0") == 0);
	REQUIRE(cmp("1", "1.0.0.0") == 0);
	REQUIRE(cmp("1.0.0.1", "1.0.0") > 0);

	// pre-release precedence (semver 2.0 §11)
	REQUIRE(cmp("1.0.0-alpha", "1.0.0") < 0);
	REQUIRE(cmp("1.0.0-alpha", "1.0.0-alpha.1") < 0);
	REQUIRE(cmp("1.0.0-alpha.1", "1.0.0-alpha.beta") < 0);
	REQUIRE(cmp("1.0.0-alpha.beta", "1.0.0-beta") < 0);
	REQUIRE(cmp("1.0.0-beta.2", "1.0.0-beta.11") < 0);
	REQUIRE(cmp("1.0.0-rc.1", "1.0.0") < 0);

	// build metadata is ignored
	REQUIRE(cmp("1.0.0+a", "1.0.0+b") == 0);
}

TEST_CASE("Resource advisory: single version")
{
	REQUIRE(Affected("1.3.1", "1.3.1"));
	REQUIRE(Affected("1.3.1", "v1.3.1"));
	REQUIRE(Affected("v1.3.1", "1.3.1"));
	REQUIRE(Affected("=1.3.1", "1.3.1"));
	REQUIRE(Affected("1.3", "1.3.0"));
	REQUIRE(NotAffected("1.3.1", "1.3.2"));
	REQUIRE(NotAffected("1.3.1", "1.3.10"));
	REQUIRE(NotAffected("1.3.1", "1.3.1-beta"));
}

TEST_CASE("Resource advisory: multiple versions")
{
	const std::string range = "1.3.1 || 1.3.2 || 1.3.3";

	REQUIRE(Affected(range, "1.3.1"));
	REQUIRE(Affected(range, "1.3.2"));
	REQUIRE(Affected(range, "1.3.3"));
	REQUIRE(NotAffected(range, "1.3.0"));
	REQUIRE(NotAffected(range, "1.3.4"));

	// whitespace variations
	REQUIRE(Affected("1.3.1||1.3.2", "1.3.2"));
	REQUIRE(Affected("  1.3.1   ||   1.3.2  ", "1.3.2"));
}

TEST_CASE("Resource advisory: ranges")
{
	const std::string range = ">=1.2.0 <1.3.2";

	REQUIRE(NotAffected(range, "1.1.9"));
	REQUIRE(Affected(range, "1.2.0"));
	REQUIRE(Affected(range, "1.2.5"));
	REQUIRE(Affected(range, "1.3.1"));
	REQUIRE(NotAffected(range, "1.3.2"));
	REQUIRE(NotAffected(range, "2.0.0"));

	// the real-world advisories
	REQUIRE(Affected("<1.3.2", "1.3.1"));
	REQUIRE(Affected("<1.3.2", "0.0.1"));
	REQUIRE(NotAffected("<1.3.2", "1.3.2"));
	REQUIRE(NotAffected("<1.3.2", "1.4.0"));

	REQUIRE(NotAffected(">=3.32.1 <3.37.2", "3.32.0"));
	REQUIRE(Affected(">=3.32.1 <3.37.2", "3.32.1"));
	REQUIRE(Affected(">=3.32.1 <3.37.2", "3.37.1"));
	REQUIRE(NotAffected(">=3.32.1 <3.37.2", "3.37.2"));
	REQUIRE(NotAffected(">=3.32.1 <3.37.2", "3.40.0"));

	// all operators
	REQUIRE(Affected("<=1.3.2", "1.3.2"));
	REQUIRE(NotAffected("<=1.3.2", "1.3.3"));
	REQUIRE(Affected(">1.3.2", "1.3.3"));
	REQUIRE(NotAffected(">1.3.2", "1.3.2"));
	REQUIRE(Affected(">=1.3.2", "1.3.2"));

	// whitespace between operator and version
	REQUIRE(Affected(">= 1.2.0 < 1.3.2", "1.2.5"));
	REQUIRE(NotAffected(">= 1.2.0 < 1.3.2", "1.3.2"));

	// pre-releases of a fixed version are still considered vulnerable
	REQUIRE(Affected("<1.3.2", "1.3.2-beta"));
	REQUIRE(Affected(">=1.2.0 <1.3.2", "1.3.2-rc.1"));
	REQUIRE(NotAffected(">=1.2.0 <1.3.2", "1.2.0-rc.1"));

	// shorter/longer versions
	REQUIRE(Affected("<1.3", "1.2.9"));
	REQUIRE(NotAffected("<1.3", "1.3"));
	REQUIRE(Affected("<1.3.2", "1.3.1.9"));
}

TEST_CASE("Resource advisory: combined")
{
	const std::string range = "1.6.0 || >=1.0.0 <1.4.2";

	REQUIRE(Affected(range, "1.6.0"));
	REQUIRE(Affected(range, "1.0.0"));
	REQUIRE(Affected(range, "1.4.1"));
	REQUIRE(NotAffected(range, "1.4.2"));
	REQUIRE(NotAffected(range, "1.5.0"));
	REQUIRE(NotAffected(range, "1.6.1"));
	REQUIRE(NotAffected(range, "0.9.0"));
}

TEST_CASE("Resource advisory: non-semver versions")
{
	const std::string range = "38e7e01 || e70439d";

	REQUIRE(Affected(range, "38e7e01"));
	REQUIRE(Affected(range, "e70439d"));
	REQUIRE(Affected(range, "E70439D"));
	REQUIRE(NotAffected(range, "abcdef0"));
	REQUIRE(NotAffected(range, "1.0.0"));

	// short hashes match full hashes
	REQUIRE(Affected(range, "38e7e01a5b8c1d2e3f4a5b6c7d8e9f0a1b2c3d4e"));
	REQUIRE(Affected("38e7e01a5b8c1d2e3f4a5b6c7d8e9f0a1b2c3d4e", "38e7e01"));
	REQUIRE(NotAffected(range, "38e7e02a5b8c1d2e3f4a5b6c7d8e9f0a1b2c3d4e"));

	// a hash starting with digits is not a version
	REQUIRE(Affected("1234abc", "1234abc"));
	REQUIRE(NotAffected("1234abc", "1234.0"));

	// other free-form versions
	REQUIRE(Affected("release-2023 || legacy", "legacy"));
	REQUIRE(Affected("release-2023 || legacy", "Release-2023"));
	REQUIRE(NotAffected("release-2023 || legacy", "release-2024"));

	// mixed semver and non-semver
	REQUIRE(Affected("38e7e01 || <1.3.2", "1.0.0"));
	REQUIRE(Affected("38e7e01 || <1.3.2", "38e7e01"));
	REQUIRE(NotAffected("38e7e01 || <1.3.2", "1.3.2"));

	// a non-semver resource version is never *equal* to a numeric version
	REQUIRE(NotAffected("1.3.1 || 1.3.2", "e70439d"));
}

TEST_CASE("Resource advisory: indeterminate results")
{
	// resource has no version
	REQUIRE(Unknown("<1.3.2", std::nullopt));
	REQUIRE(Unknown("1.3.1", std::nullopt));
	REQUIRE(Unknown("38e7e01", std::nullopt));
	REQUIRE(Unknown("<1.3.2", std::string("")));
	REQUIRE(Unknown("<1.3.2", std::string("   ")));

	// a non-semver resource version against a numeric range can't be determined
	REQUIRE(Unknown("<1.3.2", "e70439d"));
	REQUIRE(Unknown(">=1.2.0 <1.3.2", "latest"));

	// ...unless a definite match on another branch exists
	REQUIRE(Affected("e70439d || <1.3.2", "e70439d"));

	// ...or a branch definitely excludes it
	REQUIRE(NotAffected("e70439d", "latest"));
}

TEST_CASE("Resource advisory: loose resource versions")
{
	// known pre-release tags are older than the plain version
	REQUIRE(Affected("<1.3.2", "1.3.1 beta"));
	REQUIRE(Affected("<1.3.2", "1.3.2 beta"));
	REQUIRE(Affected("<1.3.2", "1.3.2b"));
	REQUIRE(Affected("<1.3.2", "1.3.2 RC2"));
	REQUIRE(Affected("<1.3.2", "1.3.2-alpha"));
	REQUIRE(NotAffected("<1.3.2", "1.3.3 (stable)"));
	REQUIRE(Affected("<1.3.2", "V1.3.1"));
}

TEST_CASE("Resource advisory: ambiguous version suffixes are never false positives")
{
	// "fixed in 1.2.0" must not flag resources that are on 1.2.0 with some free-form suffix
	for (const char* version : { "1.2.0 stable", "1.2.0 (ESX Legacy)", "1.2.0 - Final", "1.2.0-hotfix", "1.2.0-1", "1.2.0_fix", "1.2.0 by Author" })
	{
		INFO("version: " << version);
		REQUIRE(Unknown("<1.2.0", version));
		REQUIRE(Unknown(">=1.2.0", version));

		// another branch can still decide it
		REQUIRE(Affected("<1.2.0 || 1.x", version));
		REQUIRE(NotAffected("<1.2.0 || 2.x", version) == false);

		// still definite when every interpretation agrees
		REQUIRE(Affected("<1.3.0", version));
		REQUIRE(NotAffected("<1.1.0", version));
		REQUIRE(NotAffected(">=1.3.0", version));
		REQUIRE(Affected(">=1.1.0 <2.0.0", version));
		REQUIRE(NotAffected("~1.1.0", version));
		REQUIRE(Affected("~1.1.0 || ~1.2.0 || ~1.3.0", version) == false);
		REQUIRE(Affected("1.x", version));
		REQUIRE(NotAffected("1.3.x", version));

		// the lower bound of `~1.2.0` (>=1.2.0) is the same release: a "1.2.0 <suffix>" pre-release would be below it
		REQUIRE(Unknown("~1.2.0", version));

		// exact versions follow the same rule as ranges (`1.2.0` == `1.2.0 - 1.2.0`)
		REQUIRE(Unknown("1.2.0", version));
		REQUIRE(Unknown("1.2.0 - 1.2.0", version));
		REQUIRE(NotAffected("1.2.1", version));
		REQUIRE(NotAffected("1.1.9", version));
	}

	// never blocked, but reported as "couldn't be checked"
	auto result = ParseAdvisories(R"json({"advisories":[{"resource_name":"r","affected_versions":"<1.2.0","severity":"critical","created_at":"2020-01-01T00:00:00Z"}]})json");
	auto matches = FindMatches(result->advisories, MakeResource("r", "1.2.0 stable"));

	REQUIRE(matches.size() == 1);
	REQUIRE(matches[0].result == MatchResult::Unknown);
	REQUIRE(matches[0].reason == MatchReason::VersionIncomparable);
	REQUIRE(GetBlockStatus(matches, 1900000000).state == BlockState::None);

	// strict SemVer numeric pre-releases are still pre-releases
	REQUIRE(Affected("<2.0.0", "2.0.0-0"));
}

TEST_CASE("Resource advisory: all versions")
{
	for (const auto& range : { "*", "x", "X", " * ", ">=0.0.0" })
	{
		INFO(range);
		REQUIRE(Affected(range, "1.0.0"));
		REQUIRE(Affected(range, "0.0.0"));
	}

	// wildcard ranges match even without a version
	REQUIRE(MatchRange("*", std::nullopt) == MatchResult::Affected);
	REQUIRE(MatchRange("*", std::string("e70439d")) == MatchResult::Affected);

	REQUIRE(VersionRange::Parse("*")->MatchesAllVersions());
	REQUIRE(VersionRange::Parse("1.0.0 || *")->MatchesAllVersions());
	REQUIRE_FALSE(VersionRange::Parse("<1.0.0")->MatchesAllVersions());

	// "all versions" must be explicit: empty expressions are invalid
	std::string error;
	REQUIRE_FALSE(VersionRange::Parse("", &error));
	REQUIRE(error.find("'*'") != std::string::npos);
	REQUIRE(Invalid("   "));
	REQUIRE(Invalid("\t\n"));
}

TEST_CASE("Resource advisory: x-ranges, tilde, caret and hyphen ranges")
{
	REQUIRE(Affected("1.2.x", "1.2.0"));
	REQUIRE(Affected("1.2.x", "1.2.99"));
	REQUIRE(NotAffected("1.2.x", "1.3.0"));
	REQUIRE(NotAffected("1.2.x", "1.1.9"));
	REQUIRE(Affected("1.x", "1.9.9"));
	REQUIRE(NotAffected("1.x", "2.0.0"));
	REQUIRE(Affected("1.2.*", "1.2.5"));
	REQUIRE(Affected("<2.x", "1.9.0"));
	REQUIRE(NotAffected("<2.x", "2.0.0"));
	REQUIRE(Affected("<=2.x", "2.9.0"));
	REQUIRE(NotAffected("<=2.x", "3.0.0"));
	REQUIRE(Affected(">1.x", "2.0.0"));
	REQUIRE(NotAffected(">1.x", "1.9.0"));

	REQUIRE(Affected("~1.2.3", "1.2.3"));
	REQUIRE(Affected("~1.2.3", "1.2.9"));
	REQUIRE(NotAffected("~1.2.3", "1.3.0"));
	REQUIRE(NotAffected("~1.2.3", "1.2.2"));
	REQUIRE(Affected("~1", "1.9.0"));
	REQUIRE(NotAffected("~1", "2.0.0"));

	REQUIRE(Affected("^1.2.3", "1.9.0"));
	REQUIRE(NotAffected("^1.2.3", "2.0.0"));
	REQUIRE(NotAffected("^1.2.3", "1.2.2"));
	REQUIRE(Affected("^0.2.3", "0.2.9"));
	REQUIRE(NotAffected("^0.2.3", "0.3.0"));
	REQUIRE(Affected("^0.0.3", "0.0.3"));
	REQUIRE(NotAffected("^0.0.3", "0.0.4"));

	REQUIRE(Affected("1.2.3 - 2.3.4", "1.2.3"));
	REQUIRE(Affected("1.2.3 - 2.3.4", "2.3.4"));
	REQUIRE(NotAffected("1.2.3 - 2.3.4", "2.3.5"));
	REQUIRE(NotAffected("1.2.3 - 2.3.4", "1.2.2"));
	REQUIRE(Affected("1.2.3 - 2.x", "2.9.0"));
	REQUIRE(NotAffected("1.2.3 - 2.x", "3.0.0"));
}

TEST_CASE("Resource advisory: invalid expressions")
{
	REQUIRE(Invalid(">="));
	REQUIRE(Invalid("< "));
	REQUIRE(Invalid("<abc"));
	REQUIRE(Invalid(">=38e7e01"));
	REQUIRE(Invalid("=>1.2.3"));
	REQUIRE(Invalid("<<1.2.3"));
	REQUIRE(Invalid("1.2.3 |"));
	REQUIRE(Invalid("1.2.3 | 1.2.4"));
	REQUIRE(Invalid("1.2.3 ||| 1.2.4"));
	REQUIRE(Invalid("1.2.3 ||"));
	REQUIRE(Invalid("|| 1.2.3"));
	REQUIRE(Invalid("1.2.3 || || 1.2.4"));
	REQUIRE(Invalid("- 1.2.3"));
	REQUIRE(Invalid("1.2.3 -"));
	REQUIRE(Invalid(">1.2.3 - 2.0.0"));
	REQUIRE(Invalid("1.x.3 <2"));
	REQUIRE(Invalid("1..2"));
	REQUIRE(Invalid("v1.2."));
	REQUIRE(Invalid("1.2.3, 1.2.4"));
	REQUIRE(Invalid("1.2.3 or 1.2.4"));
	REQUIRE(Invalid("1.2.3 1.2.4"));
	REQUIRE(Invalid("38e7e01 e70439d"));
	REQUIRE(Invalid("38e7e01 <1.0.0"));
	REQUIRE(Invalid("<1.2.3 >"));
	REQUIRE(Invalid("1.2.3 ~"));
	REQUIRE(Invalid(std::string(kMaxAffectedVersionsLength + 1, '1')));

	std::string error;
	REQUIRE_FALSE(VersionRange::Parse("<abc", &error));
	REQUIRE_FALSE(error.empty());
}

TEST_CASE("Resource advisory: parse endpoint response")
{
	// the actual endpoint response format
	const std::string json = R"json({"advisories":[{"resource_name":"test_resource2","affected_versions":"\u003c1.3.2","summary":"A vulnerability in test_resource2 allows cross-site scripting (XSS) in the radar UI.","severity":"critical","created_at":"2026-10-28T13:41:32.315255Z"},{"resource_name":"test_resource1","affected_versions":"\u003e=3.32.1 \u003c3.37.2","summary":"A vulnerability in test_resource1 could allow malicious actors or cheaters to cause nearby players to crash. A patch is available in v3.37.2 and later.","severity":"high","created_at":"2026-10-28T13:46:31.285118Z"}]})json";

	std::string error;
	auto result = ParseAdvisories(json, &error);

	INFO(error);
	REQUIRE(result);
	REQUIRE(result->warnings.empty());
	REQUIRE(result->advisories.size() == 2);

	const auto& wk = result->advisories[0];
	REQUIRE(wk.resourceName == "test_resource2");
	REQUIRE(wk.affectedVersions == "<1.3.2");
	REQUIRE(wk.range);
	REQUIRE(wk.severity == Severity::Critical);
	REQUIRE(wk.link.empty());
	REQUIRE(wk.createdAt == "2026-10-28T13:41:32.315255Z");

	const auto& ox = result->advisories[1];
	REQUIRE(ox.resourceName == "test_resource1");
	REQUIRE(ox.affectedVersions == ">=3.32.1 <3.37.2");
	REQUIRE(ox.severity == Severity::High);

	// end-to-end
	REQUIRE(FindMatches(result->advisories, MakeResource("test_resource2", "1.3.1")).size() == 1);
	REQUIRE(FindMatches(result->advisories, MakeResource("test_resource2", "1.3.2")).empty());
	REQUIRE(FindMatches(result->advisories, MakeResource("test_resource1", "3.30.0")).empty());
	REQUIRE(FindMatches(result->advisories, MakeResource("test_resource1", "3.37.1")).size() == 1);
	REQUIRE(FindMatches(result->advisories, MakeResource("test_resource1", "3.37.2")).empty());
	REQUIRE(FindMatches(result->advisories, MakeResource("ox_inventory", "3.37.1")).empty());
}

TEST_CASE("Resource advisory: parse with link and proposal format")
{
	const std::string json = R"json({
		"advisories": [
			{
				"resource_name": "test_resource2",
				"affected_versions": "<1.3.2",
				"summary": "Cross-site-scripting (XSS) vulnerability in radar",
				"link": "https://forum.cfx.re/t/12345",
				"created_at": "2012-04-23T18:25:43.511Z",
				"updated_at": "2012-04-24T18:25:43.511Z"
			}
		]
	})json";

	auto result = ParseAdvisories(json);
	REQUIRE(result);
	REQUIRE(result->advisories.size() == 1);
	REQUIRE(result->advisories[0].link == "https://forum.cfx.re/t/12345");
	REQUIRE(result->advisories[0].severity == Severity::Unknown);
	REQUIRE(result->advisories[0].updatedAt == "2012-04-24T18:25:43.511Z");
}

TEST_CASE("Resource advisory: malformed responses")
{
	std::string error;

	REQUIRE_FALSE(ParseAdvisories("", &error));
	REQUIRE_FALSE(ParseAdvisories("not json", &error));
	REQUIRE_FALSE(ParseAdvisories("<html>502 Bad Gateway</html>", &error));
	REQUIRE_FALSE(ParseAdvisories("{\"advisories\": [", &error));
	REQUIRE_FALSE(ParseAdvisories("\"advisories\"", &error));
	REQUIRE_FALSE(ParseAdvisories("{}", &error));
	REQUIRE_FALSE(ParseAdvisories("{\"advisories\": {}}", &error));
	REQUIRE_FALSE(ParseAdvisories("{\"advisories\": \"x\"}", &error));
	REQUIRE_FALSE(error.empty());

	// empty lists are fine
	REQUIRE(ParseAdvisories("{\"advisories\": []}")->advisories.empty());
	REQUIRE(ParseAdvisories("{\"advisories\": null}")->advisories.empty());

	// a bare array is accepted too
	REQUIRE(ParseAdvisories("[{\"resource_name\": \"a\", \"affected_versions\": \"1.0.0\"}]")->advisories.size() == 1);
}

TEST_CASE("Resource advisory: malformed entries are skipped or degraded")
{
	const std::string json = R"json({"advisories":[
		1,
		"string",
		null,
		{},
		{"resource_name": ""},
		{"resource_name": "   "},
		{"resource_name": 123},
		{"resource_name": "has space"},
		{"resource_name": "^1colored"},
		{"resource_name": "missing_versions"},
		{"resource_name": "null_versions", "affected_versions": null},
		{"resource_name": "empty_versions", "affected_versions": ""},
		{"resource_name": "blank_versions", "affected_versions": "   "},
		{"resource_name": "empty_array_versions", "affected_versions": []},
		{"resource_name": "blank_array_versions", "affected_versions": ["", "  "]},
		{"resource_name": "ok_array_versions", "affected_versions": ["1.0.0", ">=2.0.0 <2.1.0"]},
		{"resource_name": "bad_versions", "affected_versions": ">=banana"},
		{"resource_name": "bad_type_versions", "affected_versions": {"a": 1}},
		{"resource_name": "bad_link", "affected_versions": "1.0.0", "link": "javascript:alert(1)"},
		{"resource_name": "extra_fields", "affected_versions": "1.0.0", "unknown": {"nested": true}, "severity": 5, "summary": null},
		{"resource_name": "  trimmed  ", "affected_versions": "1.0.0"}
	]})json";

	auto result = ParseAdvisories(json);
	REQUIRE(result);

	std::map<std::string, const Advisory*> byName;
	for (const auto& advisory : result->advisories)
	{
		byName[advisory.resourceName] = &advisory;
	}

	REQUIRE(byName.size() == 13);
	REQUIRE_FALSE(result->warnings.empty());

	// missing/null/empty affected_versions makes an advisory invalid (it is kept, so it is still
	// warned about, but has no range and can't block anything)
	for (const auto& name : { "missing_versions", "null_versions", "empty_versions", "blank_versions", "empty_array_versions", "blank_array_versions" })
	{
		INFO(name);
		REQUIRE(byName.count(name) == 1);
		REQUIRE_FALSE(byName[name]->range);
		REQUIRE_FALSE(byName[name]->rangeError.empty());
	}

	REQUIRE(byName["missing_versions"]->rangeError.find("missing") != std::string::npos);
	REQUIRE(byName["null_versions"]->rangeError.find("missing") != std::string::npos);

	// arrays are joined with ||
	REQUIRE(byName["ok_array_versions"]->affectedVersions == "1.0.0 || >=2.0.0 <2.1.0");
	REQUIRE(byName["ok_array_versions"]->range->Match(std::string("2.0.5")) == MatchResult::Affected);

	// unparseable ranges are kept, but without a range
	REQUIRE_FALSE(byName["bad_versions"]->range);
	REQUIRE_FALSE(byName["bad_versions"]->rangeError.empty());
	REQUIRE_FALSE(byName["bad_type_versions"]->range);

	// invalid links are dropped
	REQUIRE(byName["bad_link"]->link.empty());

	REQUIRE(byName["extra_fields"]->severity == Severity::Unknown);
	REQUIRE(byName["extra_fields"]->summary.empty());

	REQUIRE(byName.count("trimmed") == 1);
}

TEST_CASE("Resource advisory: matching")
{
	auto result = ParseAdvisories(R"json({"advisories":[
		{"resource_name": "test_resource2", "affected_versions": "<1.3.2", "severity": "critical", "created_at": "2020-01-01T00:00:00Z"},
		{"resource_name": "test_resource2", "affected_versions": "1.3.2", "severity": "low"},
		{"resource_name": "all_bad", "affected_versions": "*", "severity": "medium"},
		{"resource_name": "no_versions", "severity": "critical", "created_at": "2020-01-01T00:00:00Z"},
		{"resource_name": "broken_range", "affected_versions": ">=nope"},
		{"resource_name": "hashed", "affected_versions": "38e7e01 || e70439d"}
	]})json");

	REQUIRE(result);
	const auto& list = result->advisories;

	SECTION("affected version")
	{
		auto matches = FindMatches(list, MakeResource("test_resource2", "1.3.1"));
		REQUIRE(matches.size() == 1);
		REQUIRE(matches[0].result == MatchResult::Affected);
		REQUIRE(matches[0].reason == MatchReason::VersionAffected);
		REQUIRE(matches[0].advisory->severity == Severity::Critical);
	}

	SECTION("fixed version")
	{
		REQUIRE(FindMatches(list, MakeResource("test_resource2", "1.3.3")).empty());
	}

	SECTION("resource name is case-insensitive")
	{
		REQUIRE(FindMatches(list, MakeResource("TEST_RESOURCE2", "1.3.1")).size() == 1);
	}

	SECTION("missing version is reported as unknown for every advisory")
	{
		auto matches = FindMatches(list, MakeResource("test_resource2", std::nullopt));
		REQUIRE(matches.size() == 2);

		for (const auto& match : matches)
		{
			REQUIRE(match.result == MatchResult::Unknown);
			REQUIRE(match.reason == MatchReason::VersionMissing);
		}

		// sorted by severity
		REQUIRE(matches[0].advisory->severity == Severity::Critical);
		REQUIRE(matches[1].advisory->severity == Severity::Low);
	}

	SECTION("non-comparable version")
	{
		auto matches = FindMatches(list, MakeResource("test_resource2", "e70439d"));
		REQUIRE(matches.size() == 1);
		REQUIRE(matches[0].result == MatchResult::Unknown);
		REQUIRE(matches[0].reason == MatchReason::VersionIncomparable);
	}

	SECTION("explicit all versions, with or without a version")
	{
		for (const auto& version : { std::optional<std::string>{}, std::optional<std::string>{ "1.0" }, std::optional<std::string>{ "abc" } })
		{
			auto matches = FindMatches(list, MakeResource("all_bad", version));
			REQUIRE(matches.size() == 1);
			REQUIRE(matches[0].result == MatchResult::Affected);
			REQUIRE(matches[0].reason == MatchReason::AllVersions);
		}
	}

	SECTION("advisory without affected_versions: warned about, never blocked")
	{
		const auto farFuture = *ParseTimestamp("2100-01-01T00:00:00Z");

		for (const auto& version : { std::optional<std::string>{}, std::optional<std::string>{ "1.0" }, std::optional<std::string>{ "abc" } })
		{
			auto matches = FindMatches(list, MakeResource("no_versions", version));
			REQUIRE(matches.size() == 1);
			REQUIRE(matches[0].result == MatchResult::Unknown);
			REQUIRE(matches[0].reason == MatchReason::InvalidAdvisoryRange);

			// critical, created long ago, but still not blocking
			REQUIRE(GetBlockStatus(matches, farFuture).state == BlockState::None);
		}
	}

	SECTION("resource without a version: warned about, never blocked")
	{
		const auto farFuture = *ParseTimestamp("2100-01-01T00:00:00Z");

		auto matches = FindMatches(list, MakeResource("test_resource2", std::nullopt));
		REQUIRE(matches.size() == 2);
		REQUIRE(GetBlockStatus(matches, farFuture).state == BlockState::None);

		// ...while the same advisory does block a resource that has an affected version
		REQUIRE(GetBlockStatus(FindMatches(list, MakeResource("test_resource2", "1.3.1")), farFuture).state == BlockState::Blocked);

		// an explicit '*' advisory still applies to resources without a version
		auto allMatches = FindMatches(list, MakeResource("all_bad", std::nullopt));
		REQUIRE(allMatches.size() == 1);
		REQUIRE(allMatches[0].result == MatchResult::Affected);
	}

	SECTION("broken advisory range is reported as unknown")
	{
		auto matches = FindMatches(list, MakeResource("broken_range", "1.0.0"));
		REQUIRE(matches.size() == 1);
		REQUIRE(matches[0].result == MatchResult::Unknown);
		REQUIRE(matches[0].reason == MatchReason::InvalidAdvisoryRange);
	}

	SECTION("hash versions")
	{
		REQUIRE(FindMatches(list, MakeResource("hashed", "e70439d")).size() == 1);
		REQUIRE(FindMatches(list, MakeResource("hashed", "aaaaaaa")).empty());
	}

	SECTION("affected matches come before unknown matches")
	{
		auto more = list;
		Advisory unknownHigh;
		unknownHigh.resourceName = "test_resource2";
		unknownHigh.severity = Severity::Critical;
		more.push_back(unknownHigh); // no range -> unknown

		Advisory affectedLow = more[1];
		affectedLow.affectedVersions = "<9";
		affectedLow.range = VersionRange::Parse("<9");
		more.push_back(affectedLow);

		auto matches = FindMatches(more, MakeResource("test_resource2", "1.3.1"));
		REQUIRE(matches.size() == 3);
		REQUIRE(matches[0].result == MatchResult::Affected);
		REQUIRE(matches[0].advisory->severity == Severity::Critical);
		REQUIRE(matches[1].result == MatchResult::Affected);
		REQUIRE(matches[1].advisory->severity == Severity::Low);
		REQUIRE(matches[2].result == MatchResult::Unknown);
	}

	SECTION("unrelated resources")
	{
		REQUIRE(FindMatches(list, MakeResource("test_resource2_addon", "1.0.0")).empty());
		REQUIRE(FindMatches(list, MakeResource("my_test_resource2", "1.0.0")).empty());
		REQUIRE(FindMatches(list, MakeResource("", "1.0.0")).empty());
	}
}

TEST_CASE("Resource advisory: resource name aliases")
{
	REQUIRE(ResourceNameMatches("test_resource1", MakeResource("test_resource1", "1.0")));
	REQUIRE(ResourceNameMatches("TEST_RESOURCE1", MakeResource("test_resource1", "1.0")));

	// GitHub archive folder names
	REQUIRE(ResourceNameMatches("test_resource1", MakeResource("test_resource1-main", "1.0")));
	REQUIRE(ResourceNameMatches("test_resource1", MakeResource("test_resource1-master", "1.0")));
	REQUIRE(ResourceNameMatches("test_resource1", MakeResource("test_resource1-3.37.1", "1.0")));
	REQUIRE(ResourceNameMatches("test_resource1", MakeResource("test_resource1-v3.37.1", "1.0")));
	REQUIRE(ResourceNameMatches("test_resource2", MakeResource("test_resource2-1.3.1", "1.0")));

	// manifest `name` entry
	REQUIRE(ResourceNameMatches("test_resource2", MakeResource("radar", "1.0", { "test_resource2" })));

	REQUIRE_FALSE(ResourceNameMatches("test_resource1", MakeResource("test_resource1-dev", "1.0")));
	REQUIRE_FALSE(ResourceNameMatches("test_resource1", MakeResource("test_resource12", "1.0")));
	REQUIRE_FALSE(ResourceNameMatches("test_resource1", MakeResource("test_resource1s", "1.0")));
	REQUIRE_FALSE(ResourceNameMatches("test_resource1", MakeResource("test_resource1-2", "1.0")));
	REQUIRE_FALSE(ResourceNameMatches("", MakeResource("test_resource1", "1.0")));
	REQUIRE_FALSE(ResourceNameMatches("radar", MakeResource("test_resource2", "1.0", { "" })));
}

TEST_CASE("Resource advisory: indexed matching is equivalent to a full scan")
{
	auto result = ParseAdvisories(R"json({"advisories":[
		{"id":"1","resource_name":"Test_Resource","affected_versions":"<2.0","severity":"high","created_at":"2026-10-28T13:41:32Z"},
		{"id":"2","resource_name":"  test_resource ","affected_versions":"*","severity":"low"},
		{"id":"3","resource_name":"test_resource","affected_versions":">=3.0","severity":"critical","created_at":"2026-10-28T13:41:32Z"},
		{"id":"4","resource_name":"radar","affected_versions":"1.x","severity":"medium"},
		{"id":"5","resource_name":"test_resource-main","affected_versions":"*","severity":"high"},
		{"id":"6","resource_name":"other","affected_versions":"!!","severity":"critical"},
		{"id":"7","resource_name":"test_resource","severity":"critical"},
		{"id":"8","resource_name":"RADAR","affected_versions":"<=1.0.0","severity":"critical"},
		{"id":"9","resource_name":"\t","affected_versions":"*"}
	]})json");

	REQUIRE(result.has_value());

	const auto list = result->advisories;
	AdvisoryIndex index{ result->advisories };

	REQUIRE(index.size() == list.size());

	const std::vector<std::string> names = { "test_resource", "TEST_RESOURCE", "test_resource-main", "test_resource-master", "test_resource-v1.0.0", "test_resource-1.0",
		"test_resource-dev", "radar", "Radar-main", "other", "unrelated", "", " ", "test_resource-main-main" };
	const std::vector<std::vector<std::string>> aliasSets = { {}, { "radar" }, { " RADAR ", "test_resource" }, { "", "  " }, { "other", "other", "test_resource-main" } };
	const std::vector<std::optional<std::string>> versions = { std::nullopt, "1.0.0", "1.5", "2.0", "3.1", "abc", "" };

	for (const auto& name : names)
	{
		for (const auto& aliases : aliasSets)
		{
			for (const auto& version : versions)
			{
				auto resource = MakeResource(name, version, aliases);
				auto expected = FindMatches(list, resource);
				auto actual = index.FindMatches(resource);

				INFO("resource: '" << name << "' version: " << version.value_or("<none>") << " aliases: " << aliases.size());
				REQUIRE(actual.size() == expected.size());

				for (size_t i = 0; i < actual.size(); i++)
				{
					// same advisory (by position in the feed), result and reason, in the same order
					REQUIRE(actual[i].advisory - index.GetAdvisories().data() == expected[i].advisory - list.data());
					REQUIRE(actual[i].result == expected[i].result);
					REQUIRE(actual[i].reason == expected[i].reason);
				}

				REQUIRE(GetBlockStatus(actual, 1900000000).state == GetBlockStatus(expected, 1900000000).state);
			}
		}
	}

	// an advisory reachable through several keys is only reported once
	auto matches = index.FindMatches(MakeResource("test_resource-main", "1.0", { "test_resource", "TEST_RESOURCE-main" }));
	std::set<const Advisory*> unique;

	for (const auto& match : matches)
	{
		REQUIRE(unique.insert(match.advisory).second);
	}

	REQUIRE(AdvisoryIndex{}.FindMatches(MakeResource("test_resource", "1.0")).empty());
}

TEST_CASE("Resource advisory: robustness against arbitrary input")
{
	// none of this should crash or hang; results are irrelevant
	std::mt19937 rng(1234);
	const std::string alphabet = "0123456789.xX*<>=~^|- abcdefv+\t\"\\{}[]:,\x01\xff";

	for (int i = 0; i < 20000; i++)
	{
		std::string range, version;
		auto len = rng() % 24;

		for (size_t j = 0; j < len; j++)
		{
			range += alphabet[rng() % alphabet.size()];
		}

		len = rng() % 12;
		for (size_t j = 0; j < len; j++)
		{
			version += alphabet[rng() % alphabet.size()];
		}

		if (auto parsed = VersionRange::Parse(range))
		{
			parsed->Match(version);
			parsed->Match(std::nullopt);
		}

		ParseAdvisories(range);
		ParseAdvisories(fmt::sprintf(R"json({"advisories":[{"resource_name":"r","affected_versions":"%s"}]})json", range));
		SanitizeText(range, rng() % 8);
		Version::Parse(range);
	}
}

TEST_CASE("Resource advisory: timestamps")
{
	// 2026-10-28T13:41:32Z
	constexpr int64_t t = 1793194892;

	REQUIRE(ParseTimestamp("2026-10-28T13:41:32Z") == t);
	REQUIRE(ParseTimestamp("2026-10-28T13:41:32.315255Z") == t);
	REQUIRE(ParseTimestamp("2026-10-28T13:41:32.3Z") == t);
	REQUIRE(ParseTimestamp("2026-10-28t13:41:32z") == t);
	REQUIRE(ParseTimestamp("2026-10-28 13:41:32") == t);
	REQUIRE(ParseTimestamp("2026-10-28T13:41:32") == t);
	REQUIRE(ParseTimestamp("  2026-10-28T13:41:32Z ") == t);
	REQUIRE(ParseTimestamp("2026-10-28T15:41:32+02:00") == t);
	REQUIRE(ParseTimestamp("2026-10-28T15:41:32+0200") == t);
	REQUIRE(ParseTimestamp("2026-10-28T15:41:32+02") == t);
	REQUIRE(ParseTimestamp("2026-10-28T08:11:32-05:30") == t);
	REQUIRE(ParseTimestamp("2026-10-28T13:41Z") == t - 32);
	REQUIRE(ParseTimestamp("2026-10-28") == t - (13 * 3600 + 41 * 60 + 32));

	REQUIRE(ParseTimestamp("1970-01-01T00:00:00Z") == 0);
	REQUIRE(ParseTimestamp("2000-03-01T00:00:00Z") == 951868800);
	REQUIRE(ParseTimestamp("2024-02-29T00:00:00Z") == 1709164800);
	REQUIRE(ParseTimestamp("2012-04-23T18:25:43.511Z") == 1335205543);

	REQUIRE_FALSE(ParseTimestamp(""));
	REQUIRE_FALSE(ParseTimestamp("yesterday"));
	REQUIRE_FALSE(ParseTimestamp("2026-13-01"));
	REQUIRE_FALSE(ParseTimestamp("2026-02-29"));
	REQUIRE_FALSE(ParseTimestamp("2026-04-31"));
	REQUIRE_FALSE(ParseTimestamp("2026-10-28T24:00:00Z"));
	REQUIRE_FALSE(ParseTimestamp("2026-10-28T13:41:32X"));
	REQUIRE_FALSE(ParseTimestamp("2026-10-28T13:41:32."));
	REQUIRE_FALSE(ParseTimestamp("2026-10-28T13"));
	REQUIRE_FALSE(ParseTimestamp("2026-10-28T13:41:32Z trailing"));
	REQUIRE_FALSE(ParseTimestamp("1969-12-31"));
	REQUIRE_FALSE(ParseTimestamp("26-10-28"));
	REQUIRE_FALSE(ParseTimestamp("1793194892"));

	REQUIRE(FormatTimestamp(t) == "2026-10-28 13:41 UTC");
	REQUIRE(FormatTimestamp(0) == "1970-01-01 00:00 UTC");
	REQUIRE(FormatTimestamp(1709164800) == "2024-02-29 00:00 UTC");

	// limits of the supported date range: never throw, results stay consistent
	REQUIRE(ParseTimestamp("9999-12-31T23:59:59Z") == 253402300799);
	REQUIRE(ParseTimestamp("9999-12-31T23:59:59-23:59").has_value());
	REQUIRE(ParseTimestamp("1970-01-01T00:00:00+23:59") == -86340);
	REQUIRE(FormatTimestamp(253402300799) == "9999-12-31 23:59 UTC");
	REQUIRE(FormatTimestamp(*ParseTimestamp("9999-12-31T23:59:59-23:59")).find("unix time") == 0);
	REQUIRE(FormatTimestamp(-86340) == "1969-12-31 00:01 UTC");
	REQUIRE_FALSE(ParseTimestamp("10000-01-01"));
	REQUIRE_FALSE(ParseTimestamp("2100-02-29"));
	REQUIRE(ParseTimestamp("2000-02-29").has_value());
}

namespace
{
Advisory MakeAdvisory(Severity severity, const std::string& createdAt, const std::string& blockAt = {})
{
	Advisory a;
	a.resourceName = "res";
	a.affectedVersions = "<2.0.0";
	a.range = VersionRange::Parse(a.affectedVersions);
	a.severity = severity;
	a.createdAt = createdAt;
	a.createdTime = ParseTimestamp(createdAt);
	a.blockAt = blockAt;

	if (!blockAt.empty())
	{
		a.explicitBlockTime = ParseTimestamp(blockAt);
	}

	return a;
}

AdvisoryMatch MakeMatch(const Advisory& advisory, MatchResult result = MatchResult::Affected)
{
	AdvisoryMatch m;
	m.advisory = &advisory;
	m.result = result;
	m.reason = (result == MatchResult::Affected) ? MatchReason::VersionAffected : MatchReason::VersionMissing;
	return m;
}
}

TEST_CASE("Resource advisory: block policy")
{
	const auto created = *ParseTimestamp("2026-10-28T13:41:32Z");

	REQUIRE(GetBlockDelay(Severity::Critical) == 7 * kSecondsPerDay);
	REQUIRE(GetBlockDelay(Severity::High) == 30 * kSecondsPerDay);
	REQUIRE_FALSE(GetBlockDelay(Severity::Medium));
	REQUIRE_FALSE(GetBlockDelay(Severity::Low));
	REQUIRE_FALSE(GetBlockDelay(Severity::Unknown));

	REQUIRE(GetBlockTime(MakeAdvisory(Severity::Critical, "2026-10-28T13:41:32Z")) == created + 7 * kSecondsPerDay);
	REQUIRE(GetBlockTime(MakeAdvisory(Severity::High, "2026-10-28T13:41:32Z")) == created + 30 * kSecondsPerDay);
	REQUIRE_FALSE(GetBlockTime(MakeAdvisory(Severity::Medium, "2026-10-28T13:41:32Z")));
	REQUIRE_FALSE(GetBlockTime(MakeAdvisory(Severity::Low, "2026-10-28T13:41:32Z")));

	// no or invalid created_at: never blocks (nothing to count from)
	REQUIRE_FALSE(GetBlockTime(MakeAdvisory(Severity::Critical, "")));
	REQUIRE_FALSE(GetBlockTime(MakeAdvisory(Severity::Critical, "soon")));

	// explicit block_at takes precedence, also without created_at
	REQUIRE(GetBlockTime(MakeAdvisory(Severity::Critical, "2026-10-28T13:41:32Z", "2027-01-01T00:00:00Z")) == *ParseTimestamp("2027-01-01T00:00:00Z"));
	REQUIRE(GetBlockTime(MakeAdvisory(Severity::High, "", "2027-01-01T00:00:00Z")) == *ParseTimestamp("2027-01-01T00:00:00Z"));
	REQUIRE(GetBlockTime(MakeAdvisory(Severity::High, "2026-10-28T13:41:32Z", "2026-10-29T00:00:00Z")) == *ParseTimestamp("2026-10-29T00:00:00Z"));

	// ...but doesn't make low severity advisories blocking
	REQUIRE_FALSE(GetBlockTime(MakeAdvisory(Severity::Medium, "2026-10-28T13:41:32Z", "2026-10-29T00:00:00Z")));

	// an invalid block_at falls back to the default policy
	REQUIRE(GetBlockTime(MakeAdvisory(Severity::Critical, "2026-10-28T13:41:32Z", "never")) == created + 7 * kSecondsPerDay);
}

TEST_CASE("Resource advisory: block status")
{
	const auto created = *ParseTimestamp("2026-10-28T13:41:32Z");
	const auto critical = MakeAdvisory(Severity::Critical, "2026-10-28T13:41:32Z");
	const auto high = MakeAdvisory(Severity::High, "2026-10-28T13:41:32Z");
	const auto medium = MakeAdvisory(Severity::Medium, "2026-10-28T13:41:32Z");

	SECTION("critical: pending for a week, then blocked")
	{
		std::vector<AdvisoryMatch> matches{ MakeMatch(critical) };

		auto status = GetBlockStatus(matches, created);
		REQUIRE(status.state == BlockState::Pending);
		REQUIRE(status.advisory == &critical);
		REQUIRE(status.blockTime == created + 7 * kSecondsPerDay);

		REQUIRE(GetBlockStatus(matches, created + 7 * kSecondsPerDay - 1).state == BlockState::Pending);
		REQUIRE(GetBlockStatus(matches, created + 7 * kSecondsPerDay).state == BlockState::Blocked);
		REQUIRE(GetBlockStatus(matches, created + 365 * kSecondsPerDay).state == BlockState::Blocked);
	}

	SECTION("high: pending for a month, then blocked")
	{
		std::vector<AdvisoryMatch> matches{ MakeMatch(high) };

		REQUIRE(GetBlockStatus(matches, created + 7 * kSecondsPerDay).state == BlockState::Pending);
		REQUIRE(GetBlockStatus(matches, created + 30 * kSecondsPerDay - 1).state == BlockState::Pending);
		REQUIRE(GetBlockStatus(matches, created + 30 * kSecondsPerDay).state == BlockState::Blocked);
	}

	SECTION("medium never blocks")
	{
		REQUIRE(GetBlockStatus({ MakeMatch(medium) }, created + 3650 * kSecondsPerDay).state == BlockState::None);
	}

	SECTION("possible matches never block")
	{
		std::vector<AdvisoryMatch> matches{ MakeMatch(critical, MatchResult::Unknown) };
		REQUIRE(GetBlockStatus(matches, created + 365 * kSecondsPerDay).state == BlockState::None);
	}

	SECTION("blocked wins over pending, earliest block wins")
	{
		std::vector<AdvisoryMatch> matches{ MakeMatch(medium), MakeMatch(high), MakeMatch(critical) };

		auto pending = GetBlockStatus(matches, created + kSecondsPerDay);
		REQUIRE(pending.state == BlockState::Pending);
		REQUIRE(pending.advisory == &critical);

		auto blockedCritical = GetBlockStatus(matches, created + 10 * kSecondsPerDay);
		REQUIRE(blockedCritical.state == BlockState::Blocked);
		REQUIRE(blockedCritical.advisory == &critical);

		auto blockedBoth = GetBlockStatus(matches, created + 40 * kSecondsPerDay);
		REQUIRE(blockedBoth.state == BlockState::Blocked);
		REQUIRE(blockedBoth.advisory == &critical);
		REQUIRE(blockedBoth.blockTime == created + 7 * kSecondsPerDay);
	}

	SECTION("no matches")
	{
		REQUIRE(GetBlockStatus({}, created).state == BlockState::None);
	}

	SECTION("days until")
	{
		REQUIRE(DaysUntil(created + 7 * kSecondsPerDay, created) == 7);
		REQUIRE(DaysUntil(created + 7 * kSecondsPerDay, created + 1) == 7);
		REQUIRE(DaysUntil(created + 1, created) == 1);
		REQUIRE(DaysUntil(created, created) == 0);
		REQUIRE(DaysUntil(created, created + 100) == 0);
	}
}

TEST_CASE("Resource advisory: end-to-end blocking with the endpoint response")
{
	auto result = ParseAdvisories(R"json({"advisories":[{"resource_name":"test_resource2","affected_versions":"\u003c1.3.2","summary":"XSS","severity":"critical","created_at":"2026-10-28T13:41:32.315255Z"},{"resource_name":"test_resource1","affected_versions":"\u003e=3.32.1 \u003c3.37.2","summary":"crash","severity":"high","created_at":"2026-10-28T13:46:31.285118Z"},{"resource_name":"scheduled","affected_versions":"<2","severity":"critical","created_at":"2026-10-28T00:00:00Z","block_at":"2027-01-01T00:00:00Z"}]})json");

	REQUIRE(result);
	REQUIRE(result->warnings.empty());

	const auto& list = result->advisories;
	REQUIRE(list[0].createdTime);
	REQUIRE(list[2].explicitBlockTime == *ParseTimestamp("2027-01-01T00:00:00Z"));

	const auto nov1 = *ParseTimestamp("2026-11-01T00:00:00Z");
	const auto nov5 = *ParseTimestamp("2026-11-05T00:00:00Z");
	const auto dec1 = *ParseTimestamp("2026-12-01T00:00:00Z");

	auto status = [&](const char* name, std::optional<std::string> version, int64_t now)
	{
		auto matches = FindMatches(list, MakeResource(name, version));
		return GetBlockStatus(matches, now).state;
	};

	// test_resource2 (critical, created Oct 28): blocked from Nov 4
	REQUIRE(status("test_resource2", "1.3.1", nov1) == BlockState::Pending);
	REQUIRE(status("test_resource2", "1.3.1", nov5) == BlockState::Blocked);
	REQUIRE(status("test_resource2", "1.3.2", nov5) == BlockState::None);
	REQUIRE(status("test_resource2", std::nullopt, nov5) == BlockState::None);

	// test_resource1 (high, created Oct 28): blocked from Nov 27
	REQUIRE(status("test_resource1", "3.37.1", nov5) == BlockState::Pending);
	REQUIRE(status("test_resource1", "3.37.1", dec1) == BlockState::Blocked);
	REQUIRE(status("test_resource1", "3.30.0", dec1) == BlockState::None);
	REQUIRE(status("test_resource1", "3.37.2", dec1) == BlockState::None);

	// explicit block_at
	REQUIRE(status("scheduled", "1.0.0", dec1) == BlockState::Pending);
	REQUIRE(status("scheduled", "1.0.0", *ParseTimestamp("2027-01-01T00:00:00Z")) == BlockState::Blocked);
}

TEST_CASE("Resource advisory: missing versions on either side never block")
{
	auto result = ParseAdvisories(R"json({"advisories":[
		{"resource_name":"no_range","severity":"critical","created_at":"2020-01-01T00:00:00Z"},
		{"resource_name":"null_range","affected_versions":null,"severity":"critical","created_at":"2020-01-01T00:00:00Z"},
		{"resource_name":"empty_range","affected_versions":"","severity":"high","created_at":"2020-01-01T00:00:00Z","block_at":"2020-01-02T00:00:00Z"},
		{"resource_name":"ranged","affected_versions":"<2.0.0","severity":"critical","created_at":"2020-01-01T00:00:00Z"},
		{"resource_name":"everything","affected_versions":"*","severity":"critical","created_at":"2020-01-01T00:00:00Z"}
	]})json");

	REQUIRE(result);
	const auto now = *ParseTimestamp("2030-01-01T00:00:00Z");

	auto check = [&](const char* name, std::optional<std::string> version)
	{
		auto matches = FindMatches(result->advisories, MakeResource(name, version));
		REQUIRE(matches.size() == 1);
		return std::make_pair(matches[0].result, GetBlockStatus(matches, now).state);
	};

	// advisory without versions, resource with or without a version: warn only
	for (const auto& name : { "no_range", "null_range", "empty_range" })
	{
		INFO(name);
		REQUIRE(check(name, "1.0.0") == std::make_pair(MatchResult::Unknown, BlockState::None));
		REQUIRE(check(name, std::nullopt) == std::make_pair(MatchResult::Unknown, BlockState::None));
	}

	// advisory with versions, resource without a version: warn only
	REQUIRE(check("ranged", std::nullopt) == std::make_pair(MatchResult::Unknown, BlockState::None));
	REQUIRE(check("ranged", std::string("")) == std::make_pair(MatchResult::Unknown, BlockState::None));

	// for comparison: a definite match blocks
	REQUIRE(check("ranged", "1.0.0") == std::make_pair(MatchResult::Affected, BlockState::Blocked));

	// an explicit '*' affects (and blocks) every version, including unversioned resources
	REQUIRE(check("everything", std::nullopt) == std::make_pair(MatchResult::Affected, BlockState::Blocked));
}

TEST_CASE("Resource advisory: invalid timestamps in responses")
{
	auto result = ParseAdvisories(R"json({"advisories":[
		{"resource_name":"a","affected_versions":"<2","severity":"critical","created_at":"not a date"},
		{"resource_name":"b","affected_versions":"<2","severity":"critical","created_at":"2026-10-28T00:00:00Z","block_at":"later"},
		{"resource_name":"c","affected_versions":"<2","severity":"critical","created_at":1793194892}
	]})json");

	REQUIRE(result);
	REQUIRE(result->advisories.size() == 3);
	REQUIRE(result->warnings.size() == 3);

	REQUIRE_FALSE(result->advisories[0].createdTime);
	REQUIRE_FALSE(GetBlockTime(result->advisories[0]));

	REQUIRE_FALSE(result->advisories[1].explicitBlockTime);
	REQUIRE(GetBlockTime(result->advisories[1]) == *ParseTimestamp("2026-11-04T00:00:00Z"));

	// numeric timestamps aren't part of the format
	REQUIRE_FALSE(result->advisories[2].createdTime);
}

TEST_CASE("Resource advisory: text sanitizing")
{
	REQUIRE(SanitizeText("hello world", 100) == "hello world");
	REQUIRE(SanitizeText("  hello \n\t world  ", 100) == "hello world");
	REQUIRE(SanitizeText("^1red^7 text", 100) == "red text");
	REQUIRE(SanitizeText("\x1b[2Jcleared", 100) == "[2Jcleared");
	REQUIRE(SanitizeText("a\x7f" "b", 100) == "a b");
	REQUIRE(SanitizeText("caf\xc3\xa9", 100) == "caf\xc3\xa9");
	REQUIRE(SanitizeText("a\xc2\x9b" "b", 100) == "ab");
	REQUIRE(SanitizeText("^", 100) == "^");

	REQUIRE(SanitizeText("abcdefghij", 5) == "abcde...");

	// truncation doesn't split multi-byte sequences
	auto truncated = SanitizeText("ab\xc3\xa9", 3);
	REQUIRE(truncated == "ab...");

	REQUIRE(NormalizeResourceVersion("  1.0.0 ") == std::optional<std::string>{ "1.0.0" });
	REQUIRE_FALSE(NormalizeResourceVersion(""));
	REQUIRE_FALSE(NormalizeResourceVersion("   "));
}

TEST_CASE("Resource advisory: sanitizing can't be bypassed by nesting")
{
	// stripping one sequence must not create a new one out of its surroundings
	REQUIRE(SanitizeText("^^11red", 100) == "red");
	REQUIRE(SanitizeText("x^^22y", 100) == "xy");
	REQUIRE(SanitizeText("^^^111", 100) == "");
	REQUIRE(SanitizeText("\xc2\xc2\x85\x85", 100) == "");
	REQUIRE(SanitizeText("^\xc2\x85" "1", 100) == "");
	REQUIRE(SanitizeText("^^", 100) == "^^");
	REQUIRE(SanitizeText("^ 1", 100) == "^ 1");

	const std::string alphabet = "^1\xc2\x85\x9f\x80 \x01a";
	std::mt19937 rng(42);

	for (int i = 0; i < 100000; i++)
	{
		std::string input;
		int length = rng() % 12;

		for (int k = 0; k < length; k++)
		{
			input += alphabet[rng() % alphabet.size()];
		}

		auto out = SanitizeText(input, rng() % 16);
		INFO("input: " << input << " output: " << out);

		for (size_t k = 0; k + 1 < out.size(); k++)
		{
			REQUIRE_FALSE((out[k] == '^' && out[k + 1] >= '0' && out[k + 1] <= '9'));
			REQUIRE_FALSE((static_cast<unsigned char>(out[k]) == 0xC2 && static_cast<unsigned char>(out[k + 1]) >= 0x80 && static_cast<unsigned char>(out[k + 1]) <= 0x9F));
		}

		REQUIRE(std::none_of(out.begin(), out.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; }));
	}
}

TEST_CASE("Resource advisory: hostile response values")
{
	// error messages that quote the input are sanitized as well
	auto result = ParseAdvisories(R"({"advisories":[{"resource_name":"r","affected_versions":"1.0\u001b]0;title\u0007 ^1x","link":"https://example.com/\u00e9"}]})");
	REQUIRE(result.has_value());
	REQUIRE(result->advisories.size() == 1);
	REQUIRE(result->advisories[0].rangeError.find('\x1b') == std::string::npos);
	REQUIRE(result->advisories[0].rangeError.find("^1") == std::string::npos);

	// links must be printable ASCII
	REQUIRE(result->advisories[0].link.empty());

	// extreme values don't overflow
	Advisory a;
	a.severity = Severity::Critical;
	a.createdTime = std::numeric_limits<int64_t>::max() - 1;
	REQUIRE(GetBlockTime(a) == std::numeric_limits<int64_t>::max());

	REQUIRE(DaysUntil(std::numeric_limits<int64_t>::max(), std::numeric_limits<int64_t>::min()) == 213503982334602);
	REQUIRE(DaysUntil(std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max()) == 0);

	REQUIRE(FormatTimestamp(std::numeric_limits<int64_t>::min()).find("unix time") == 0);
	REQUIRE(FormatTimestamp(std::numeric_limits<int64_t>::max()).find("unix time") == 0);

	// deeply nested JSON is handled without recursion issues
	REQUIRE(ParseAdvisories(std::string(100000, '[') + std::string(100000, ']')).has_value());
	REQUIRE_FALSE(ParseAdvisories(std::string(100000, '[')).has_value());
}

TEST_CASE("Resource advisory: advisory keys")
{
	Advisory a;
	a.resourceName = "test_resource1";
	a.affectedVersions = "<1.0.0";
	a.createdAt = "2026-01-01";

	Advisory b = a;
	REQUIRE(a.GetKey() == b.GetKey());

	b.updatedAt = "2026-01-02";
	REQUIRE(a.GetKey() != b.GetKey());

	b = a;
	b.affectedVersions = "<1.0.1";
	REQUIRE(a.GetKey() != b.GetKey());

	b = a;
	b.id = "5";
	REQUIRE(a.GetKey() != b.GetKey());
}
