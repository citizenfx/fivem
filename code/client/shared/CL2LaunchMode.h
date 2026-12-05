#pragma once

#include <atomic>

template<typename TCompute>
inline bool CachedLaunchFlag(std::atomic<int>& cache, TCompute compute)
{
	int value = cache.load(std::memory_order_relaxed);

	if (value == 0)
	{
		value = compute() ? 2 : 1;
		cache.store(value, std::memory_order_relaxed);
	}

	return value == 2;
}

inline bool IsCL2()
{
	static std::atomic<int> cache{ 0 };
	return CachedLaunchFlag(cache, []()
	{
#ifndef IS_FXSERVER
		if (wcsstr(GetCommandLineW(), L"cl2") != nullptr)
		{
			return true;
		}
#endif

		return false;
	});
}

namespace launch
{
inline bool IsSDKGuest()
{
	static std::atomic<int> cache{ 0 };
	return CachedLaunchFlag(cache, []()
	{
#ifndef IS_FXSERVER
		if (GetEnvironmentVariableW(L"CitizenFX_SDK_Guest", nullptr, 0) > 0)
		{
			return true;
		}
#endif

		return false;
	});
}

inline bool IsFXNode()
{
	static std::atomic<int> cache{ 0 };
	return CachedLaunchFlag(cache, []()
	{
#ifndef IS_FXSERVER
		if (wcsstr(GetCommandLineW(), L"--start-node") != nullptr)
		{
			return true;
		}
#endif

		return false;
	});
}

inline bool IsSDK()
{
	static std::atomic<int> cache{ 0 };
	return CachedLaunchFlag(cache, []()
	{
#ifndef IS_FXSERVER
		if (wcsstr(GetCommandLineW(), L"fxdk") != nullptr && !IsSDKGuest())
		{
			return true;
		}
#endif

		return false;
	});
}

#ifdef _WIN32
template<typename TMake>
inline const std::string& ProcessConstant(INIT_ONCE& once, std::string*& value, TMake make)
{
	struct Args
	{
		std::string** value;
		TMake* make;
	} args{ &value, &make };

	InitOnceExecuteOnce(&once, [](PINIT_ONCE, PVOID parameter, PVOID*) -> BOOL
	{
		auto* ctx = static_cast<Args*>(parameter);
		*ctx->value = new std::string((*ctx->make)());
		return TRUE;
	}, &args, nullptr);

	return *value;
}

inline const std::string& GetLaunchModeKey()
{
	static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
	static std::string* launchKey = nullptr;

	return ProcessConstant(once, launchKey, []() -> std::string
	{
		if (IsSDK() || IsSDKGuest())
		{
			return "fxdk";
		}
		else if (IsCL2())
		{
			return "cl2";
		}

		return "";
	});
}
#else
inline const std::string& GetLaunchModeKey()
{
	static thread_local std::string launchKey = ([]()
	{
		if (IsSDK() || IsSDKGuest())
		{
			return "fxdk";
		}
		else if (IsCL2())
		{
			return "cl2";
		}

		return "";
	})();

	return launchKey;
}
#endif

inline std::string GetPrefixedLaunchModeKey(std::string_view prefix)
{
	const auto& lm = GetLaunchModeKey();

	if (lm.empty())
	{
		return "";
	}

	return std::string{ prefix } + lm;
}

inline const std::string& GetProductKey()
{
#ifdef _WIN32
	static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
	static std::string* productKey = nullptr;

	return ProcessConstant(once, productKey, []() -> std::string
	{
#ifdef IS_FXSERVER
		return "SV";
#elif defined(GTA_FIVE) || defined(IS_RDR3)
		return "CFXGame";
#else
		return "CFX";
#endif
	});
#else
	static thread_local std::string launchKey = ([]()
	{
#ifdef IS_FXSERVER
		return "SV";
#elif defined(GTA_FIVE) || defined(IS_RDR3)
		return "CFXGame";
#else
		return "CFX";
#endif
	})();

	return launchKey;
#endif
}
}
