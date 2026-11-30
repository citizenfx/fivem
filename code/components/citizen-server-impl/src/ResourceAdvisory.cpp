#include <StdInc.h>

#include <ResourceAdvisory.h>

#include <json.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/date_time/gregorian/gregorian_types.hpp>
#include <boost/date_time/posix_time/posix_time_types.hpp>

#include <algorithm>
#include <charconv>
#include <iterator>
#include <limits>
#include <regex>
#include <set>

namespace fx::resources::advisories
{
namespace
{
constexpr std::string_view kWhitespace = " \t\n\r\f\v";
constexpr std::string_view kDigits = "0123456789";
constexpr std::string_view kHexDigits = "0123456789abcdefABCDEF";
constexpr std::string_view kOperatorChars = "<>=~^";

inline bool IsDigit(char c)
{
	return c >= '0' && c <= '9';
}

inline bool IsAlnum(char c)
{
	return IsDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

std::string ToLowerCopy(std::string_view s)
{
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), ::ToLower);

	return out;
}

std::string_view TrimLeft(std::string_view s)
{
	s.remove_prefix(std::min(s.find_first_not_of(kWhitespace), s.size()));
	return s;
}

std::string_view TrimRight(std::string_view s)
{
	return s.substr(0, s.find_last_not_of(kWhitespace) + 1);
}

std::string_view Trim(std::string_view s)
{
	return TrimRight(TrimLeft(s));
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b)
{
	return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y)
	{
		return ::ToLower(x) == ::ToLower(y);
	});
}

bool IsWildcard(std::string_view s)
{
	return s == "x" || s == "X" || s == "*";
}

// try to remove commit hashes from version data
bool IsHashLike(std::string_view s)
{
	return s.size() >= 7 && s.size() <= 64
		&& s.find_first_not_of(kHexDigits) == std::string_view::npos
		&& s.find_first_not_of(kDigits) != std::string_view::npos;
}

// if we got no semver: Try a direct string match
bool LiteralMatches(std::string_view advisory, std::string_view version)
{
	if (EqualsIgnoreCase(advisory, version))
	{
		return true;
	}

	if (IsHashLike(advisory) && IsHashLike(version))
	{
		auto shorter = std::min(advisory.size(), version.size());
		return EqualsIgnoreCase(advisory.substr(0, shorter), version.substr(0, shorter));
	}

	return false;
}

std::string_view StripVersionPrefix(std::string_view s)
{
	if (s.size() >= 2 && (s[0] == 'v' || s[0] == 'V') && IsDigit(s[1]))
	{
		s.remove_prefix(1);
	}

	return s;
}

bool ParseNumber(std::string_view s, uint64_t* out)
{
	if (s.empty() || s.size() > 18)
	{
		return false;
	}

	uint64_t value;
	auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);

	if (ec != std::errc{} || end != s.data() + s.size())
	{
		return false;
	}

	*out = value;
	return true;
}

std::vector<std::string> Split(std::string_view s, char sep)
{
	std::vector<std::string> out;
	boost::algorithm::split(out, s, [sep](char c)
	{
		return c == sep;
	});

	return out;
}

bool IsValidIdentifierList(std::string_view s, std::vector<std::string>* out)
{
	auto pieces = Split(s, '.');

	bool valid = !s.empty() && std::all_of(pieces.begin(), pieces.end(), [](const std::string& piece)
	{
		return !piece.empty() && std::all_of(piece.begin(), piece.end(), [](char c)
		{
			return IsAlnum(c) || c == '-';
		});
	});

	if (valid && out)
	{
		std::move(pieces.begin(), pieces.end(), std::back_inserter(*out));
	}

	return valid;
}

struct PartialVersion
{
	// leading non-wildcard components
	std::vector<uint64_t> components;

	std::vector<std::string> prerelease;

	// true if any component was a wildcard (or the version was a bare wildcard)
	bool wildcard = false;

	Version ToVersion() const
	{
		Version v;
		v.components = components;
		v.prerelease = prerelease;

		if (v.components.empty())
		{
			v.components.push_back(0);
		}

		return v;
	}
};

std::optional<PartialVersion> ParsePartial(std::string_view input)
{
	input = StripVersionPrefix(Trim(input));

	if (input.empty())
	{
		return std::nullopt;
	}

	PartialVersion pv;

	if (IsWildcard(input))
	{
		pv.wildcard = true;
		return pv;
	}

	// strip build metadata
	if (auto plus = input.find('+'); plus != std::string_view::npos)
	{
		if (!IsValidIdentifierList(input.substr(plus + 1), nullptr))
		{
			return std::nullopt;
		}

		input = input.substr(0, plus);
	}

	std::string_view core = input;
	std::string_view pre;

	if (auto dash = input.find('-'); dash != std::string_view::npos)
	{
		core = input.substr(0, dash);
		pre = input.substr(dash + 1);

		if (!IsValidIdentifierList(pre, &pv.prerelease))
		{
			return std::nullopt;
		}
	}

	auto pieces = Split(core, '.');

	if (pieces.empty() || pieces.size() > 16)
	{
		return std::nullopt;
	}

	for (const auto& piece : pieces)
	{
		if (IsWildcard(piece))
		{
			pv.wildcard = true;
			continue;
		}

		if (pv.wildcard)
		{
			return std::nullopt;
		}

		uint64_t value;
		if (!ParseNumber(piece, &value))
		{
			return std::nullopt;
		}

		pv.components.push_back(value);
	}

	// pre-release with a wildcard ver is meaningless
	if (pv.wildcard && !pv.prerelease.empty())
	{
		return std::nullopt;
	}

	return pv;
}

int CompareIdentifiers(const std::string& a, const std::string& b)
{
	uint64_t na, nb;
	bool aNum = ParseNumber(a, &na);
	bool bNum = ParseNumber(b, &nb);

	if (aNum && bNum)
	{
		return (na < nb) ? -1 : (na > nb) ? 1 : 0;
	}

	if (aNum)
	{
		return -1;
	}

	if (bNum)
	{
		return 1;
	}

	int c = a.compare(b);
	return (c < 0) ? -1 : (c > 0) ? 1 : 0;
}

Version UpperBoundOfPrefix(std::vector<uint64_t> prefix)
{
	Version v;

	if (prefix.empty())
	{
		// we broke something when we reach this case
		v.components = { std::numeric_limits<uint64_t>::max() };
		return v;
	}

	prefix.back()++;
	v.components = std::move(prefix);
	v.prerelease = { "0" };

	return v;
}

using Comparator = VersionRange::Comparator;
using Op = Comparator::Op;

Comparator MakeComparator(Op op, const Version& version)
{
	Comparator c;
	c.op = op;
	c.version = version;
	return c;
}

Comparator MakeAny()
{
	Comparator c;
	c.op = Op::Any;
	return c;
}

void ExpandXRange(const PartialVersion& pv, std::vector<Comparator>* out)
{
	if (pv.components.empty())
	{
		out->push_back(MakeAny());
		return;
	}

	out->push_back(MakeComparator(Op::GreaterEqual, pv.ToVersion()));
	out->push_back(MakeComparator(Op::Less, UpperBoundOfPrefix(pv.components)));
}

bool ExpandOperator(std::string_view op, const PartialVersion& pv, std::vector<Comparator>* out, std::string* error)
{
	if (op == "~" || op == "~>")
	{
		if (pv.components.empty())
		{
			out->push_back(MakeAny());
			return true;
		}

		// matching: ~1.2.3 := >=1.2.3 <1.3.0-0, ~1.2 := >=1.2.0 <1.3.0-0, ~1 := >=1.0.0 <2.0.0-0
		std::vector<uint64_t> prefix(pv.components.begin(), pv.components.begin() + std::min<size_t>(pv.components.size(), 2));

		out->push_back(MakeComparator(Op::GreaterEqual, pv.ToVersion()));
		out->push_back(MakeComparator(Op::Less, UpperBoundOfPrefix(prefix)));
		return true;
	}

	if (op == "^")
	{
		if (pv.components.empty())
		{
			out->push_back(MakeAny());
			return true;
		}

		// up to (and including) the first non-zero component, or all components if they're all zero
		auto firstNonZero = std::find_if(pv.components.begin(), pv.components.end(), [](uint64_t c)
		{
			return c != 0;
		});

		std::vector<uint64_t> prefix(pv.components.begin(), (firstNonZero == pv.components.end()) ? pv.components.end() : firstNonZero + 1);

		out->push_back(MakeComparator(Op::GreaterEqual, pv.ToVersion()));
		out->push_back(MakeComparator(Op::Less, UpperBoundOfPrefix(prefix)));
		return true;
	}

	if (op.empty() || op == "=" || op == "==")
	{
		if (pv.wildcard)
		{
			ExpandXRange(pv, out);
		}
		else
		{
			out->push_back(MakeComparator(Op::Equal, pv.ToVersion()));
		}

		return true;
	}

	if (pv.wildcard)
	{
		if (pv.components.empty())
		{
			if (op == "<" || op == ">")
			{
				Comparator never = MakeComparator(Op::Less, Version{ { 0 }, { "0" } });
				out->push_back(never);
			}
			else
			{
				out->push_back(MakeAny());
			}

			return true;
		}

		if (op == ">")
		{
			out->push_back(MakeComparator(Op::GreaterEqual, UpperBoundOfPrefix(pv.components)));
		}
		else if (op == ">=")
		{
			out->push_back(MakeComparator(Op::GreaterEqual, pv.ToVersion()));
		}
		else if (op == "<")
		{
			Version lower = pv.ToVersion();
			lower.prerelease = { "0" };
			out->push_back(MakeComparator(Op::Less, lower));
		}
		else if (op == "<=")
		{
			out->push_back(MakeComparator(Op::Less, UpperBoundOfPrefix(pv.components)));
		}
		else
		{
			if (error)
			{
				*error = fmt::sprintf("unknown operator '%s'", op);
			}

			return false;
		}

		return true;
	}

	Op mapped;

	if (op == "<")
	{
		mapped = Op::Less;
	}
	else if (op == "<=")
	{
		mapped = Op::LessEqual;
	}
	else if (op == ">")
	{
		mapped = Op::Greater;
	}
	else if (op == ">=")
	{
		mapped = Op::GreaterEqual;
	}
	else
	{
		if (error)
		{
			*error = fmt::sprintf("unknown operator '%s'", op);
		}

		return false;
	}

	out->push_back(MakeComparator(mapped, pv.ToVersion()));
	return true;
}

bool ValidateLiteral(std::string_view s, std::string* error)
{
	auto invalid = std::find_if(s.begin(), s.end(), [](char c)
	{
		return !IsAlnum(c) && c != '.' && c != '-' && c != '_' && c != '+';
	});

	if (invalid != s.end())
	{
		if (error)
		{
			*error = (*invalid == ',')
				? fmt::sprintf("unexpected ',' in '%s' (use '||' to separate versions)", s)
				: fmt::sprintf("unexpected character '%c' in '%s'", *invalid, s);
		}

		return false;
	}

	// only digits, dots and wildcards, but still not a valid version
	if (StripVersionPrefix(s).find_first_not_of("0123456789.xX*") == std::string_view::npos)
	{
		if (error)
		{
			*error = fmt::sprintf("invalid version '%s'", s);
		}

		return false;
	}

	return true;
}

struct Token
{
	std::string op;
	std::string value;

	bool hyphen = false;
};

std::string_view TakePrefix(std::string_view& s, size_t count)
{
	auto head = s.substr(0, count);
	s.remove_prefix(head.size());

	return head;
}

bool Tokenize(std::string_view input, std::vector<Token>* out, std::string* error)
{
	static constexpr std::string_view kValueTerminators = " \t\n\r\f\v<>=~^";

	std::string_view rest = input;

	while (!(rest = TrimLeft(rest)).empty())
	{
		Token token;
		token.op = TakePrefix(rest, rest.find_first_not_of(kOperatorChars));

		if (!token.op.empty())
		{
			static const std::set<std::string> validOps = { "<", "<=", ">", ">=", "=", "==", "~", "~>", "^" };

			if (validOps.find(token.op) == validOps.end())
			{
				if (error)
				{
					*error = fmt::sprintf("unknown operator '%s'", token.op);
				}

				return false;
			}

			rest = TrimLeft(rest);
		}

		token.value = TakePrefix(rest, rest.find_first_of(kValueTerminators));

		if (token.op.empty() && token.value == "-")
		{
			token.hyphen = true;
		}
		else if (token.value.empty())
		{
			if (error)
			{
				*error = fmt::sprintf("operator '%s' is missing a version", token.op);
			}

			return false;
		}

		out->push_back(std::move(token));

		if (out->size() > kMaxComparators)
		{
			if (error)
			{
				*error = "too many comparators";
			}

			return false;
		}
	}

	return true;
}

bool ParseComparatorSet(std::string_view input, VersionRange::ComparatorSet* out, std::string* error)
{
	std::vector<Token> tokens;

	if (!Tokenize(input, &tokens, error))
	{
		return false;
	}

	if (tokens.empty())
	{
		if (error)
		{
			*error = "no affected versions specified (use '*' for all versions)";
		}

		return false;
	}

	for (size_t i = 0; i < tokens.size(); i++)
	{
		const auto& token = tokens[i];

		if (token.hyphen)
		{
			if (error)
			{
				*error = "unexpected '-'";
			}

			return false;
		}

		if (i + 2 < tokens.size() && tokens[i + 1].hyphen)
		{
			const auto& upperToken = tokens[i + 2];

			if (!token.op.empty() || !upperToken.op.empty() || upperToken.hyphen)
			{
				if (error)
				{
					*error = "invalid hyphen range";
				}

				return false;
			}

			auto lower = ParsePartial(token.value);
			auto upper = ParsePartial(upperToken.value);

			if (!lower || !upper)
			{
				if (error)
				{
					*error = fmt::sprintf("invalid version in hyphen range '%s - %s'", token.value, upperToken.value);
				}

				return false;
			}

			if (!lower->components.empty())
			{
				out->push_back(MakeComparator(Op::GreaterEqual, lower->ToVersion()));
			}

			if (upper->wildcard)
			{
				if (!upper->components.empty())
				{
					out->push_back(MakeComparator(Op::Less, UpperBoundOfPrefix(upper->components)));
				}
			}
			else
			{
				out->push_back(MakeComparator(Op::LessEqual, upper->ToVersion()));
			}

			if (lower->components.empty() && (upper->wildcard && upper->components.empty()))
			{
				out->push_back(MakeAny());
			}

			i += 2;
			continue;
		}

		auto pv = ParsePartial(token.value);

		if (!pv)
		{
			if (token.op.empty() || token.op == "=" || token.op == "==")
			{
				if (!ValidateLiteral(token.value, error))
				{
					return false;
				}

				Comparator c;
				c.op = Op::Literal;
				c.literal = token.value;
				out->push_back(std::move(c));
				continue;
			}

			if (error)
			{
				*error = fmt::sprintf("'%s%s' uses a range operator with a non-numeric version", token.op, token.value);
			}

			return false;
		}

		size_t before = out->size();

		if (!ExpandOperator(token.op, *pv, out, error))
		{
			return false;
		}

		for (size_t j = before; j < out->size(); j++)
		{
			if ((*out)[j].op == Op::Equal)
			{
				(*out)[j].literal = token.value;
			}
		}
	}

	auto exactCount = std::count_if(out->begin(), out->end(), [](const Comparator& c)
	{
		return c.op == Op::Equal || c.op == Op::Literal;
	});

	if (exactCount > 1 || (exactCount == 1 && out->size() > 1 && std::any_of(out->begin(), out->end(), [](const Comparator& c) { return c.op == Op::Literal; })))
	{
		if (error)
		{
			*error = fmt::sprintf("'%s' combines multiple exact versions (use '||' to separate versions)", std::string(Trim(input)));
		}

		return false;
	}

	return true;
}

MatchResult And(MatchResult a, MatchResult b)
{
	if (a == MatchResult::NotAffected || b == MatchResult::NotAffected)
	{
		return MatchResult::NotAffected;
	}

	if (a == MatchResult::Unknown || b == MatchResult::Unknown)
	{
		return MatchResult::Unknown;
	}

	return MatchResult::Affected;
}

MatchResult Or(MatchResult a, MatchResult b)
{
	if (a == MatchResult::Affected || b == MatchResult::Affected)
	{
		return MatchResult::Affected;
	}

	if (a == MatchResult::Unknown || b == MatchResult::Unknown)
	{
		return MatchResult::Unknown;
	}

	return MatchResult::NotAffected;
}

std::optional<Version> ParseResourceVersion(std::string_view input)
{
	input = Trim(input);

	if (auto v = Version::Parse(input))
	{
		return v;
	}

	// commit hashes are never versions
	if (IsHashLike(input))
	{
		return std::nullopt;
	}

	auto s = StripVersionPrefix(input);

	size_t i = 0;
	bool hasDot = false;
	while (i < s.size() && (IsDigit(s[i]) || (s[i] == '.' && i + 1 < s.size() && IsDigit(s[i + 1]))))
	{
		hasDot |= (s[i] == '.');
		i++;
	}

	if (i == 0)
	{
		return std::nullopt;
	}

	if (!hasDot && i < s.size() && IsAlnum(s[i]))
	{
		return std::nullopt;
	}

	auto core = Version::Parse(s.substr(0, i));
	if (!core)
	{
		return std::nullopt;
	}

	std::vector<std::string> identifiers;
	boost::algorithm::split(identifiers, s.substr(i), [](char c)
	{
		return !IsAlnum(c);
	}, boost::algorithm::token_compress_on);

	identifiers.erase(std::remove(identifiers.begin(), identifiers.end(), std::string{}), identifiers.end());

	if (!identifiers.empty())
	{
		core->prerelease = std::move(identifiers);
	}

	return core;
}

bool IsPrereleaseTag(std::string_view identifier)
{
	// "a"/"b" as in "1.3.2b" (beta)
	static constexpr std::string_view kTags[] = { "alpha", "a", "beta", "b", "rc", "pre", "prerelease", "preview", "dev", "snapshot" };

	auto name = identifier.substr(0, identifier.find_first_of(kDigits));

	if (name.empty() || identifier.find_first_not_of(kDigits, name.size()) != std::string_view::npos)
	{
		return false;
	}

	return std::any_of(std::begin(kTags), std::end(kTags), [name](std::string_view tag)
	{
		return EqualsIgnoreCase(name, tag);
	});
}

struct ResourceVersion
{
	std::optional<Version> version;

	bool ambiguous = false;
};

ResourceVersion ParseResourceVersionLoose(std::string_view input)
{
	ResourceVersion result;

	if (auto strict = Version::Parse(Trim(input)); strict && !strict->prerelease.empty()
		&& std::all_of(strict->prerelease.begin(), strict->prerelease.end(), [](const std::string& id)
		{
			return id.find_first_not_of(kDigits) == std::string::npos;
		})
		&& strict->prerelease.front() == "0")
	{
		result.version = std::move(strict);
		return result;
	}

	result.version = ParseResourceVersion(input);

	if (result.version && !result.version->prerelease.empty())
	{
		result.ambiguous = !IsPrereleaseTag(result.version->prerelease.front());
	}

	return result;
}

MatchResult MatchComparator(const Comparator& c, const std::string& raw, const std::optional<Version>& version)
{
	switch (c.op)
	{
		case Op::Any:
			return MatchResult::Affected;

		case Op::Literal:
			return LiteralMatches(c.literal, raw) ? MatchResult::Affected : MatchResult::NotAffected;

		case Op::Equal:
			if (version)
			{
				return (version->Compare(c.version) == 0) ? MatchResult::Affected : MatchResult::NotAffected;
			}

			// a non-version resource version can't be equal to a numeric version
			return LiteralMatches(c.literal, raw) ? MatchResult::Affected : MatchResult::NotAffected;

		default:
			break;
	}

	if (!version)
	{
		return MatchResult::Unknown;
	}

	int cmp = version->Compare(c.version);

	switch (c.op)
	{
		case Op::Less:
			return (cmp < 0) ? MatchResult::Affected : MatchResult::NotAffected;
		case Op::LessEqual:
			return (cmp <= 0) ? MatchResult::Affected : MatchResult::NotAffected;
		case Op::Greater:
			return (cmp > 0) ? MatchResult::Affected : MatchResult::NotAffected;
		case Op::GreaterEqual:
			return (cmp >= 0) ? MatchResult::Affected : MatchResult::NotAffected;
		default:
			return MatchResult::Unknown;
	}
}

int SeverityRank(Severity s)
{
	return static_cast<int>(s);
}

// strips well-known suffixes that come from downloading a resource as a GitHub archive
std::string StripArchiveSuffix(const std::string& name)
{
	for (std::string_view suffix : { "-main", "-master" })
	{
		if (name.size() > suffix.size() && boost::algorithm::ends_with(name, suffix))
		{
			return name.substr(0, name.size() - suffix.size());
		}
	}

	auto dash = name.rfind('-');

	if (dash != std::string::npos && dash > 0 && dash + 1 < name.size())
	{
		auto tail = std::string_view(name).substr(dash + 1);
		tail = StripVersionPrefix(tail);

		if (!tail.empty() && IsDigit(tail[0]) && tail.find('.') != std::string_view::npos)
		{
			if (Version::Parse(tail))
			{
				return name.substr(0, dash);
			}
		}
	}

	return name;
}

// normalized advisory `resource_name` (empty: never matches anything)
std::string NormalizeAdvisoryName(std::string_view name)
{
	return ToLowerCopy(Trim(name));
}

std::vector<std::string> GetResourceNameKeys(const ResourceInfo& resource)
{
	std::vector<std::string> keys;

	auto addKeys = [&keys](std::string name)
	{
		if (name.empty())
		{
			return;
		}

		auto stripped = StripArchiveSuffix(name);

		if (stripped != name)
		{
			keys.push_back(std::move(stripped));
		}

		keys.push_back(std::move(name));
	};

	addKeys(ToLowerCopy(resource.name));

	for (const auto& alias : resource.aliases)
	{
		addKeys(ToLowerCopy(Trim(alias)));
	}

	return keys;
}

std::optional<AdvisoryMatch> MatchAdvisory(const Advisory& advisory, const ResourceInfo& resource)
{
	AdvisoryMatch match;
	match.advisory = &advisory;

	if (!advisory.range)
	{
		match.result = MatchResult::Unknown;
		match.reason = MatchReason::InvalidAdvisoryRange;
		return match;
	}

	if (advisory.range->MatchesAllVersions())
	{
		match.result = MatchResult::Affected;
		match.reason = MatchReason::AllVersions;
		return match;
	}

	match.result = advisory.range->Match(resource.version);

	if (match.result == MatchResult::NotAffected)
	{
		return std::nullopt;
	}

	if (match.result == MatchResult::Affected)
	{
		match.reason = MatchReason::VersionAffected;
	}
	else if (!resource.version)
	{
		match.reason = MatchReason::VersionMissing;
	}
	else
	{
		match.reason = MatchReason::VersionIncomparable;
	}

	return match;
}

void SortMatches(std::vector<AdvisoryMatch>& matches)
{
	std::stable_sort(matches.begin(), matches.end(), [](const AdvisoryMatch& a, const AdvisoryMatch& b)
	{
		if (a.result != b.result)
		{
			return a.result == MatchResult::Affected;
		}

		return SeverityRank(a.advisory->severity) > SeverityRank(b.advisory->severity);
	});
}

std::string GetStringField(const nlohmann::json& entry, const char* key)
{
	auto it = entry.find(key);

	if (it == entry.end() || it->is_null())
	{
		return {};
	}

	if (it->is_string())
	{
		return it->get<std::string>();
	}

	if (it->is_number())
	{
		return it->dump();
	}

	return {};
}
}

const char* MatchResultToString(MatchResult result)
{
	switch (result)
	{
		case MatchResult::NotAffected:
			return "not affected";
		case MatchResult::Affected:
			return "affected";
		default:
			return "unknown";
	}
}

std::optional<Version> Version::Parse(std::string_view input)
{
	auto pv = ParsePartial(input);

	if (!pv || pv->wildcard || pv->components.empty())
	{
		return std::nullopt;
	}

	return pv->ToVersion();
}

int Version::Compare(const Version& other) const
{
	size_t n = std::max(components.size(), other.components.size());

	for (size_t i = 0; i < n; i++)
	{
		uint64_t a = (i < components.size()) ? components[i] : 0;
		uint64_t b = (i < other.components.size()) ? other.components[i] : 0;

		if (a != b)
		{
			return (a < b) ? -1 : 1;
		}
	}

	// release > pre-release
	if (prerelease.empty() != other.prerelease.empty())
	{
		return prerelease.empty() ? 1 : -1;
	}

	size_t m = std::min(prerelease.size(), other.prerelease.size());

	for (size_t i = 0; i < m; i++)
	{
		int c = CompareIdentifiers(prerelease[i], other.prerelease[i]);

		if (c != 0)
		{
			return c;
		}
	}

	if (prerelease.size() != other.prerelease.size())
	{
		return (prerelease.size() < other.prerelease.size()) ? -1 : 1;
	}

	return 0;
}

std::string Version::ToString() const
{
	std::string out = fmt::format("{}", fmt::join(components, "."));

	if (!prerelease.empty())
	{
		out += fmt::format("-{}", fmt::join(prerelease, "."));
	}

	return out;
}

std::optional<VersionRange> VersionRange::Parse(std::string_view input, std::string* error)
{
	if (input.size() > kMaxAffectedVersionsLength)
	{
		if (error)
		{
			*error = "expression is too long";
		}

		return std::nullopt;
	}

	for (size_t i = 0; i < input.size(); i++)
	{
		if (input[i] == '|')
		{
			if (i + 1 < input.size() && input[i + 1] == '|' && (i + 2 >= input.size() || input[i + 2] != '|'))
			{
				i++;
				continue;
			}

			if (error)
			{
				*error = "unexpected '|' (use '||' to separate versions)";
			}

			return std::nullopt;
		}
	}

	VersionRange range;
	range.m_source = std::string(Trim(input));

	if (range.m_source.empty())
	{
		if (error)
		{
			*error = "no affected versions specified (use '*' for all versions)";
		}

		return std::nullopt;
	}

	std::vector<std::string> parts;
	boost::algorithm::iter_split(parts, input, boost::algorithm::first_finder("||"));

	size_t comparatorCount = 0;

	for (const auto& part : parts)
	{
		ComparatorSet set;

		if (Trim(part).empty())
		{
			if (error)
			{
				*error = "empty alternative in '||' expression";
			}

			return std::nullopt;
		}

		if (!ParseComparatorSet(part, &set, error))
		{
			return std::nullopt;
		}

		comparatorCount += set.size();

		if (comparatorCount > kMaxComparators)
		{
			if (error)
			{
				*error = "too many comparators";
			}

			return std::nullopt;
		}

		range.m_sets.push_back(std::move(set));
	}

	return range;
}

bool VersionRange::MatchesAllVersions() const
{
	return std::any_of(m_sets.begin(), m_sets.end(), [](const ComparatorSet& set)
	{
		return std::all_of(set.begin(), set.end(), [](const Comparator& c)
		{
			return c.op == Comparator::Op::Any;
		});
	});
}

MatchResult VersionRange::Match(const std::optional<std::string>& version) const
{
	if (MatchesAllVersions())
	{
		return MatchResult::Affected;
	}

	if (!version || Trim(*version).empty())
	{
		return MatchResult::Unknown;
	}

	std::string raw(Trim(*version));
	auto parsed = ParseResourceVersionLoose(raw);

	auto matchComparator = [&](const Comparator& c)
	{
		auto result = MatchComparator(c, raw, parsed.version);

		if (!parsed.ambiguous || c.op == Op::Any || c.op == Op::Literal)
		{
			return result;
		}

		Version release = *parsed.version;
		release.prerelease.clear();

		Version patched = release;
		patched.components.resize(std::max(patched.components.size(), c.version.components.size()), 0);
		patched.components.push_back(1);

		if (MatchComparator(c, raw, release) != result || MatchComparator(c, raw, patched) != result)
		{
			return MatchResult::Unknown;
		}

		return result;
	};

	MatchResult result = MatchResult::NotAffected;

	for (const auto& set : m_sets)
	{
		MatchResult setResult = MatchResult::Affected;

		for (const auto& c : set)
		{
			setResult = And(setResult, matchComparator(c));

			if (setResult == MatchResult::NotAffected)
			{
				break;
			}
		}

		result = Or(result, setResult);

		if (result == MatchResult::Affected)
		{
			break;
		}
	}

	return result;
}

Severity ParseSeverity(std::string_view severity)
{
	auto s = ToLowerCopy(Trim(severity));

	if (s == "low")
	{
		return Severity::Low;
	}
	else if (s == "medium" || s == "moderate")
	{
		return Severity::Medium;
	}
	else if (s == "high")
	{
		return Severity::High;
	}
	else if (s == "critical")
	{
		return Severity::Critical;
	}

	return Severity::Unknown;
}

const char* SeverityToString(Severity severity)
{
	switch (severity)
	{
		case Severity::Low:
			return "low";
		case Severity::Medium:
			return "medium";
		case Severity::High:
			return "high";
		case Severity::Critical:
			return "critical";
		default:
			return "unknown";
	}
}

std::string Advisory::GetKey() const
{
	if (!id.empty())
	{
		return fmt::sprintf("id:%s:%s:%s", id, updatedAt, blockAt);
	}

	return fmt::sprintf("%s|%s|%s|%s|%s|%s", ToLowerCopy(resourceName), affectedVersions, SeverityToString(severity), createdAt, updatedAt, blockAt);
}

namespace
{
namespace bg = boost::gregorian;
namespace bpt = boost::posix_time;

const bpt::ptime kUnixEpoch{ bg::date{ 1970, 1, 1 } };

int ToInt(const std::csub_match& group)
{
	int value = 0;
	std::from_chars(group.first, group.second, value);

	return value;
}
}

std::optional<int64_t> ParseTimestamp(std::string_view input)
{
	static const std::regex kTimestamp{
		"([0-9]{4})-([0-9]{2})-([0-9]{2})"
		"(?:[Tt ]([0-9]{2}):([0-9]{2})(?::([0-9]{2})(?:[.,][0-9]+)?)?"
		"(?:[Zz]|([+-])([0-9]{2})(?::?([0-9]{2}))?)?)?"
	};

	auto s = Trim(input);
	std::cmatch m;

	if (s.size() > 64 || !std::regex_match(s.data(), s.data() + s.size(), m, kTimestamp))
	{
		return std::nullopt;
	}

	int year = ToInt(m[1]), month = ToInt(m[2]), day = ToInt(m[3]);
	int hour = ToInt(m[4]), minute = ToInt(m[5]), second = ToInt(m[6]);
	int offHour = ToInt(m[8]), offMinute = ToInt(m[9]);

	if (year < 1970 || month < 1 || month > 12 || day < 1 || day > bg::gregorian_calendar::end_of_month_day(year, month))
	{
		return std::nullopt;
	}

	if (hour > 23 || minute > 59 || second > 60 || offHour > 23 || offMinute > 59)
	{
		return std::nullopt;
	}

	try
	{
		auto offset = bpt::hours(offHour) + bpt::minutes(offMinute);
		auto local = bpt::ptime{ bg::date(year, month, day), bpt::hours(hour) + bpt::minutes(minute) + bpt::seconds(std::min(second, 59)) };
		auto utc = (m[7] == "-") ? local + offset : local - offset;

		return (utc - kUnixEpoch).total_seconds();
	}
	catch (const std::exception&)
	{
		return std::nullopt;
	}
}

std::string FormatTimestamp(int64_t timestamp)
{
	static const int64_t kMinTimestamp = (bpt::ptime{ bg::date{ 1400, 1, 1 } } - kUnixEpoch).total_seconds();
	static const int64_t kMaxTimestamp = (bpt::ptime{ bg::date{ 9999, 12, 31 }, bpt::hours(24) } - kUnixEpoch).total_seconds() - 1;

	if (timestamp < kMinTimestamp || timestamp > kMaxTimestamp)
	{
		return fmt::sprintf("unix time %d", timestamp);
	}

	try
	{
		auto time = kUnixEpoch + bpt::seconds(timestamp);
		auto date = time.date().year_month_day();
		auto timeOfDay = time.time_of_day();

		return fmt::sprintf("%04d-%02d-%02d %02d:%02d UTC", date.year, date.month.as_number(), date.day, timeOfDay.hours(), timeOfDay.minutes());
	}
	catch (const std::exception&)
	{
		return fmt::sprintf("unix time %d", timestamp);
	}
}

std::optional<int64_t> GetBlockDelay(Severity severity)
{
	switch (severity)
	{
		case Severity::Critical:
			return kCriticalBlockDelay;
		case Severity::High:
			return kHighBlockDelay;
		default:
			return std::nullopt;
	}
}

std::optional<int64_t> GetBlockTime(const Advisory& advisory)
{
	auto delay = GetBlockDelay(advisory.severity);

	if (!delay)
	{
		return std::nullopt;
	}

	if (advisory.explicitBlockTime)
	{
		return advisory.explicitBlockTime;
	}

	if (!advisory.createdTime)
	{
		return std::nullopt;
	}

	if (*advisory.createdTime > std::numeric_limits<int64_t>::max() - *delay)
	{
		return std::numeric_limits<int64_t>::max();
	}

	return *advisory.createdTime + *delay;
}

BlockStatus GetBlockStatus(const std::vector<AdvisoryMatch>& matches, int64_t now)
{
	BlockStatus status;

	for (const auto& match : matches)
	{
		if (match.result != MatchResult::Affected || !match.advisory)
		{
			continue;
		}

		auto blockTime = GetBlockTime(*match.advisory);

		if (!blockTime)
		{
			continue;
		}

		auto state = (now >= *blockTime) ? BlockState::Blocked : BlockState::Pending;

		bool better = false;

		if (state != status.state)
		{
			better = (state > status.state);
		}
		else
		{
			better = (*blockTime < status.blockTime);
		}

		if (better)
		{
			status.state = state;
			status.advisory = match.advisory;
			status.blockTime = *blockTime;
		}
	}

	return status;
}

int64_t DaysUntil(int64_t blockTime, int64_t now)
{
	if (blockTime <= now)
	{
		return 0;
	}

	auto diff = static_cast<uint64_t>(blockTime) - static_cast<uint64_t>(now);
	return static_cast<int64_t>(diff / kSecondsPerDay + (diff % kSecondsPerDay != 0));
}

std::string SanitizeText(std::string_view input, size_t maxLength)
{
	std::string out;
	out.reserve(std::min(input.size(), maxLength));

	bool lastSpace = true;

	for (size_t i = 0; i < input.size(); i++)
	{
		unsigned char c = static_cast<unsigned char>(input[i]);

		// control characters
		if (c < 0x20 || c == 0x7F)
		{
			if (!lastSpace)
			{
				out += ' ';
				lastSpace = true;
			}

			continue;
		}

		bool colorCode = IsDigit(c) && !out.empty() && out.back() == '^';
		bool c1Control = c >= 0x80 && c <= 0x9F && !out.empty() && static_cast<unsigned char>(out.back()) == 0xC2;

		if (colorCode || c1Control)
		{
			out.pop_back();
			lastSpace = out.empty() || out.back() == ' ';
			continue;
		}

		if (c == ' ')
		{
			if (lastSpace)
			{
				continue;
			}

			lastSpace = true;
		}
		else
		{
			lastSpace = false;
		}

		out += static_cast<char>(c);
	}

	out.erase(TrimRight(out).size());

	if (out.size() > maxLength)
	{
		size_t cut = maxLength;

		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80)
		{
			cut--;
		}

		out.resize(TrimRight(std::string_view{ out }.substr(0, cut)).size());
		out += "...";
	}

	return out;
}

std::optional<std::string> NormalizeResourceVersion(std::string_view version)
{
	auto trimmed = Trim(version);

	if (trimmed.empty())
	{
		return std::nullopt;
	}

	return SanitizeText(trimmed, 128);
}

std::optional<ParseResult> ParseAdvisories(std::string_view json, std::string* error)
{
	nlohmann::json doc;

	try
	{
		doc = nlohmann::json::parse(json.begin(), json.end());
	}
	catch (const std::exception& e)
	{
		if (error)
		{
			*error = fmt::sprintf("invalid JSON: %s", e.what());
		}

		return std::nullopt;
	}

	const nlohmann::json* list = nullptr;

	if (doc.is_object())
	{
		auto it = doc.find("advisories");

		if (it == doc.end())
		{
			if (error)
			{
				*error = "response is missing the 'advisories' field";
			}

			return std::nullopt;
		}

		if (it->is_null())
		{
			// no advisories
			return ParseResult{};
		}

		if (!it->is_array())
		{
			if (error)
			{
				*error = "'advisories' is not an array";
			}

			return std::nullopt;
		}

		list = &*it;
	}
	else if (doc.is_array())
	{
		list = &doc;
	}
	else
	{
		if (error)
		{
			*error = "response is not a JSON object";
		}

		return std::nullopt;
	}

	ParseResult result;
	size_t index = 0;

	for (const auto& entry : *list)
	{
		auto entryIndex = index++;

		if (result.advisories.size() >= kMaxAdvisories)
		{
			result.warnings.push_back(fmt::sprintf("too many advisories, ignoring everything after the first %d", kMaxAdvisories));
			break;
		}

		if (!entry.is_object())
		{
			result.warnings.push_back(fmt::sprintf("advisory #%d is not an object", entryIndex));
			continue;
		}

		Advisory advisory;

		auto resourceName = std::string(Trim(GetStringField(entry, "resource_name")));

		if (resourceName.empty())
		{
			result.warnings.push_back(fmt::sprintf("advisory #%d has no resource_name", entryIndex));
			continue;
		}

		if (resourceName.size() > kMaxResourceNameLength || SanitizeText(resourceName, kMaxResourceNameLength) != resourceName || resourceName.find(' ') != std::string::npos)
		{
			result.warnings.push_back(fmt::sprintf("advisory #%d has an invalid resource_name", entryIndex));
			continue;
		}

		advisory.resourceName = resourceName;
		advisory.id = SanitizeText(GetStringField(entry, "id"), 64);
		advisory.summary = SanitizeText(GetStringField(entry, "summary"), kMaxSummaryLength);
		advisory.severity = ParseSeverity(GetStringField(entry, "severity"));
		advisory.createdAt = SanitizeText(GetStringField(entry, "created_at"), 64);
		advisory.updatedAt = SanitizeText(GetStringField(entry, "updated_at"), 64);
		advisory.blockAt = SanitizeText(GetStringField(entry, "block_at"), 64);

		advisory.createdTime = ParseTimestamp(advisory.createdAt);

		if (!advisory.createdAt.empty() && !advisory.createdTime)
		{
			result.warnings.push_back(fmt::sprintf("advisory for %s has an invalid created_at '%s'", advisory.resourceName, advisory.createdAt));
		}

		if (!advisory.blockAt.empty())
		{
			advisory.explicitBlockTime = ParseTimestamp(advisory.blockAt);

			if (!advisory.explicitBlockTime)
			{
				result.warnings.push_back(fmt::sprintf("advisory for %s has an invalid block_at '%s'", advisory.resourceName, advisory.blockAt));
			}
		}

		std::string affected;
		bool affectedValid = true;
		bool affectedMissing = true;

		if (auto it = entry.find("affected_versions"); it != entry.end() && !it->is_null())
		{
			affectedMissing = false;

			if (it->is_string())
			{
				affected = it->get<std::string>();
			}
			else if (it->is_number())
			{
				affected = it->dump();
			}
			else if (it->is_array())
			{
				std::vector<std::string> pieces;

				for (const auto& piece : *it)
				{
					if (!piece.is_string())
					{
						affectedValid = false;
						break;
					}

					if (auto trimmed = Trim(piece.get_ref<const std::string&>()); !trimmed.empty())
					{
						pieces.emplace_back(trimmed);
					}
				}

				affected = fmt::format("{}", fmt::join(pieces, " || "));
			}
			else
			{
				affectedValid = false;
			}
		}

		advisory.affectedVersions = SanitizeText(affected, kMaxAffectedVersionsLength);

		if (affectedMissing)
		{
			advisory.rangeError = "affected_versions is missing (use '*' for all versions)";
		}
		else if (!affectedValid)
		{
			advisory.rangeError = "affected_versions has an invalid type";
		}
		else
		{
			std::string rangeError;
			advisory.range = VersionRange::Parse(affected, &rangeError);

			if (!advisory.range)
			{
				advisory.rangeError = SanitizeText(rangeError, kMaxAffectedVersionsLength);
			}
		}

		if (!advisory.range)
		{
			result.warnings.push_back(fmt::sprintf("advisory for %s has invalid affected_versions '%s': %s", advisory.resourceName, advisory.affectedVersions, advisory.rangeError));
		}

		auto link = std::string(Trim(GetStringField(entry, "link")));

		if (!link.empty())
		{
			bool valid = (boost::algorithm::istarts_with(link, "https://") || boost::algorithm::istarts_with(link, "http://"))
				&& link.size() <= kMaxLinkLength
				&& std::all_of(link.begin(), link.end(), [](char c)
				{
					return c > 0x20 && c < 0x7F && c != '^';
				});

			if (valid)
			{
				advisory.link = link;
			}
			else
			{
				result.warnings.push_back(fmt::sprintf("advisory for %s has an invalid link", advisory.resourceName));
			}
		}

		result.advisories.push_back(std::move(advisory));
	}

	return result;
}

bool ResourceNameMatches(std::string_view advisoryResourceName, const ResourceInfo& resource)
{
	auto target = NormalizeAdvisoryName(advisoryResourceName);

	if (target.empty())
	{
		return false;
	}

	auto keys = GetResourceNameKeys(resource);
	return std::find(keys.begin(), keys.end(), target) != keys.end();
}

std::vector<AdvisoryMatch> FindMatches(const std::vector<Advisory>& advisories, const ResourceInfo& resource)
{
	std::vector<AdvisoryMatch> matches;

	for (const auto& advisory : advisories)
	{
		if (!ResourceNameMatches(advisory.resourceName, resource))
		{
			continue;
		}

		if (auto match = MatchAdvisory(advisory, resource))
		{
			matches.push_back(*match);
		}
	}

	SortMatches(matches);
	return matches;
}

AdvisoryIndex::AdvisoryIndex(std::vector<Advisory> advisories)
	: m_advisories(std::move(advisories))
{
	m_byName.reserve(m_advisories.size());

	for (size_t i = 0; i < m_advisories.size(); i++)
	{
		if (auto name = NormalizeAdvisoryName(m_advisories[i].resourceName); !name.empty())
		{
			m_byName.emplace_back(std::move(name), i);
		}
	}

	std::sort(m_byName.begin(), m_byName.end());
}

std::vector<AdvisoryMatch> AdvisoryIndex::FindMatches(const ResourceInfo& resource) const
{
	std::vector<size_t> candidates;

	for (const auto& key : GetResourceNameKeys(resource))
	{
		auto it = std::lower_bound(m_byName.begin(), m_byName.end(), key, [](const auto& entry, const std::string& k)
		{
			return entry.first < k;
		});

		for (; it != m_byName.end() && it->first == key; ++it)
		{
			candidates.push_back(it->second);
		}
	}

	std::sort(candidates.begin(), candidates.end());
	candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

	std::vector<AdvisoryMatch> matches;

	for (auto index : candidates)
	{
		if (auto match = MatchAdvisory(m_advisories[index], resource))
		{
			matches.push_back(*match);
		}
	}

	SortMatches(matches);
	return matches;
}
}
