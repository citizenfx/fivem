// language: C++, file: ghost-scripting-primjs/src/PrimJSScriptRuntime.cpp, target: Windows 11, FXServer
#include "StdInc.h"
#include "fxScripting.h"
#include "fxScriptBuffer.h"
#include <ScriptInvoker.h>
#include <Resource.h>
#include <CoreConsole.h>
#include <om/OMComponent.h>

#include <msgpack.hpp>
#include <boost/algorithm/string.hpp>

#include <chrono>
#include <unordered_map>
#include <vector>
#include <string>

#ifdef __cplusplus
extern "C" {
#endif
#include "quickjs/include/cutils.h"
#include "quickjs/include/quickjs-libc.h"
#ifdef __cplusplus
}
#endif
#include "quickjs/include/quickjs.h"

namespace fx
{
using ::result_t;
namespace
{
inline void FreeIfRC(LEPUSContext* ctx, LEPUSValue v)
{
	if (!LEPUS_IsGCMode(ctx))
	{
		LEPUS_FreeValue(ctx, v);
	}
}

std::string ReadException(LEPUSContext* ctx)
{
	LEPUSValue exc = LEPUS_GetException(ctx);
	const char* msg = LEPUS_ToCString(ctx, exc);
	std::string out = msg ? msg : "unknown PrimJS error";
	if (msg)
	{
		LEPUS_FreeCString(ctx, msg);
	}
	LEPUSValue stack = LEPUS_GetPropertyStr(ctx, exc, "stack");
	if (!LEPUS_IsUndefined(stack))
	{
		const char* s = LEPUS_ToCString(ctx, stack);
		if (s && *s)
		{
			out += "\n";
			out += s;
		}
		if (s)
		{
			LEPUS_FreeCString(ctx, s);
		}
	}
	FreeIfRC(ctx, stack);
	FreeIfRC(ctx, exc);
	return out;
}

uint64_t NowMs()
{
	return static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch())
			.count());
}
} // namespace

class PrimJSScriptRuntime : public fx::OMClass<
	PrimJSScriptRuntime,
	IScriptRuntime,
	IScriptFileHandlingRuntime,
	IScriptTickRuntime,
	IScriptEventRuntime,
	IScriptRefRuntime>
{
private:
	IScriptHost* m_scriptHost = nullptr;
	IScriptHostWithResourceData* m_resourceHost = nullptr;
	void* m_parentObject = nullptr;
	int m_instanceId = 0;

	LEPUSRuntime* m_rt = nullptr;
	LEPUSContext* m_ctx = nullptr;

	struct TimerEntry
	{
		uint64_t id;
		uint64_t fireAtMs;
		uint64_t intervalMs;
		bool repeat;
		LEPUSValue fn;
	};

	struct RefEntry
	{
		int32_t count;
		LEPUSValue fn;
	};

	std::unordered_map<std::string, std::vector<LEPUSValue>> m_eventListeners;
	std::vector<TimerEntry> m_timers;
	uint64_t m_nextTimerId = 1;
	std::unordered_map<int32_t, RefEntry> m_refs;
	int32_t m_nextRefId = 1;
	std::vector<std::string> m_stringKeepAlive;

	std::string GetResourceNameStr()
	{
		if (!m_resourceHost)
		{
			return "benz";
		}
		char* name = nullptr;
		if (FX_SUCCEEDED(m_resourceHost->GetResourceName(&name)) && name)
		{
			return name;
		}
		return "benz";
	}

	static PrimJSScriptRuntime* FromContext(LEPUSContext* ctx)
	{
		return static_cast<PrimJSScriptRuntime*>(LEPUS_GetContextOpaque(ctx));
	}

	static void PackValue(LEPUSContext* ctx, LEPUSValueConst val, msgpack::packer<msgpack::sbuffer>& pk, int depth = 0)
	{
		if (depth > 16)
		{
			pk.pack_nil();
			return;
		}
		if (LEPUS_IsNull(val) || LEPUS_IsUndefined(val))
		{
			pk.pack_nil();
		}
		else if (LEPUS_IsBool(val))
		{
			pk.pack(LEPUS_ToBool(ctx, val) != 0);
		}
		else if (LEPUS_IsInteger(val))
		{
			int64_t iv = 0;
			LEPUS_ToInt64(ctx, &iv, val);
			pk.pack(iv);
		}
		else if (LEPUS_IsNumber(val))
		{
			double dv = 0.0;
			LEPUS_ToFloat64(ctx, &dv, val);
			pk.pack(dv);
		}
		else if (LEPUS_IsString(val))
		{
			size_t len = 0;
			const char* s = LEPUS_ToCStringLen(ctx, &len, val);
			pk.pack_str(static_cast<uint32_t>(len));
			pk.pack_str_body(s ? s : "", static_cast<uint32_t>(len));
			if (s)
			{
				LEPUS_FreeCString(ctx, s);
			}
		}
		else if (LEPUS_IsArray(ctx, val))
		{
			LEPUSValue lenVal = LEPUS_GetPropertyStr(ctx, val, "length");
			uint32_t arrLen = 0;
			LEPUS_ToUint32(ctx, &arrLen, lenVal);
			FreeIfRC(ctx, lenVal);

			pk.pack_array(arrLen);
			for (uint32_t i = 0; i < arrLen; ++i)
			{
				LEPUSValue elem = LEPUS_GetPropertyUint32(ctx, val, i);
				PackValue(ctx, elem, pk, depth + 1);
				FreeIfRC(ctx, elem);
			}
		}
		else if (LEPUS_IsFunction(ctx, val))
		{
			auto* self = FromContext(ctx);
			if (self)
			{
				int32_t refId = self->AllocRef(val);
				std::string refStr = fmt::sprintf("%s:%d:%d", self->GetResourceNameStr(), self->m_instanceId, refId);
				pk.pack_ext(refStr.size(), 10);
				pk.pack_ext_body(refStr.data(), static_cast<uint32_t>(refStr.size()));
			}
			else
			{
				pk.pack_nil();
			}
		}
		else if (LEPUS_IsObject(val))
		{
			LEPUSPropertyEnum* props = nullptr;
			uint32_t propCount = 0;
			if (LEPUS_GetOwnPropertyNames(ctx, &props, &propCount, val, LEPUS_GPN_STRING_MASK | LEPUS_GPN_ENUM_ONLY) == 0)
			{
				pk.pack_map(propCount);
				for (uint32_t i = 0; i < propCount; ++i)
				{
					const char* key = LEPUS_AtomToCString(ctx, props[i].atom);
					std::string keyStr = key ? key : "";
					if (key)
					{
						LEPUS_FreeCString(ctx, key);
					}
					pk.pack(keyStr);

					LEPUSValue pv = LEPUS_GetProperty(ctx, val, props[i].atom);
					PackValue(ctx, pv, pk, depth + 1);
					FreeIfRC(ctx, pv);
					if (!LEPUS_IsGCMode(ctx))
					{
						LEPUS_FreeAtom(ctx, props[i].atom);
					}
				}
				if (props)
				{
					lepus_free(ctx, props);
				}
			}
			else
			{
				pk.pack_map(0);
			}
		}
		else
		{
			pk.pack_nil();
		}
	}

	static LEPUSValue UnpackObject(LEPUSContext* ctx, const msgpack::object& obj)
	{
		switch (obj.type)
		{
		case msgpack::type::NIL:
			return LEPUS_NULL;
		case msgpack::type::BOOLEAN:
			return LEPUS_NewBool(ctx, obj.as<bool>());
		case msgpack::type::POSITIVE_INTEGER:
			return LEPUS_NewInt64(ctx, static_cast<int64_t>(obj.as<uint64_t>()));
		case msgpack::type::NEGATIVE_INTEGER:
			return LEPUS_NewInt64(ctx, obj.as<int64_t>());
		case msgpack::type::FLOAT32:
		case msgpack::type::FLOAT64:
			return LEPUS_NewFloat64(ctx, obj.as<double>());
		case msgpack::type::STR:
			return LEPUS_NewStringLen(ctx, obj.via.str.ptr, obj.via.str.size);
		case msgpack::type::ARRAY:
		{
			LEPUSValue arr = LEPUS_NewArray(ctx);
			for (uint32_t i = 0; i < obj.via.array.size; ++i)
			{
				LEPUSValue item = UnpackObject(ctx, obj.via.array.ptr[i]);
				LEPUS_SetPropertyUint32(ctx, arr, i, item);
			}
			return arr;
		}
		case msgpack::type::MAP:
		{
			LEPUSValue mapObj = LEPUS_NewObject(ctx);
			for (uint32_t i = 0; i < obj.via.map.size; ++i)
			{
				auto& kv = obj.via.map.ptr[i];
				std::string k;
				if (kv.key.type == msgpack::type::STR)
				{
					k.assign(kv.key.via.str.ptr, kv.key.via.str.size);
				}
				else
				{
					k = std::to_string(i);
				}
				LEPUSValue v = UnpackObject(ctx, kv.val);
				LEPUS_SetPropertyStr(ctx, mapObj, k.c_str(), v);
			}
			return mapObj;
		}
		default:
			return LEPUS_UNDEFINED;
		}
	}

	int32_t AllocRef(LEPUSValueConst fn)
	{
		int32_t id = m_nextRefId++;
		m_refs[id] = RefEntry{ 1, LEPUS_DupValue(m_ctx, fn) };
		return id;
	}

	static LEPUSValue JS_Log(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		std::string channel = self ? ("script:" + self->GetResourceNameStr()) : "script:primjs";
		std::string line;
		for (int i = 0; i < argc; ++i)
		{
			if (i > 0)
			{
				line += " ";
			}
			const char* s = LEPUS_ToCString(ctx, argv[i]);
			line += s ? s : "undefined";
			if (s)
			{
				LEPUS_FreeCString(ctx, s);
			}
		}
		console::Printf(channel, "%s\n", line);
		return LEPUS_UNDEFINED;
	}

	static LEPUSValue JS_On(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		if (!self || argc < 2 || !LEPUS_IsString(argv[0]) || !LEPUS_IsFunction(ctx, argv[1]))
		{
			return LEPUS_UNDEFINED;
		}
		const char* ev = LEPUS_ToCString(ctx, argv[0]);
		if (ev)
		{
			self->m_eventListeners[ev].push_back(LEPUS_DupValue(ctx, argv[1]));
			LEPUS_FreeCString(ctx, ev);
		}
		return LEPUS_UNDEFINED;
	}

	static LEPUSValue JS_Emit(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		if (!self || !self->m_scriptHost || argc < 1 || !LEPUS_IsString(argv[0]))
		{
			return LEPUS_UNDEFINED;
		}
		const char* ev = LEPUS_ToCString(ctx, argv[0]);
		if (!ev)
		{
			return LEPUS_UNDEFINED;
		}

		msgpack::sbuffer sb;
		msgpack::packer<msgpack::sbuffer> pk(sb);
		pk.pack_array(static_cast<uint32_t>(argc - 1));
		for (int i = 1; i < argc; ++i)
		{
			PackValue(ctx, argv[i], pk);
		}

		fxNativeContext nctx{};
		nctx.nativeIdentifier = 0x91310870; // TRIGGER_EVENT_INTERNAL
		*reinterpret_cast<const char**>(&nctx.arguments[0]) = ev;
		*reinterpret_cast<const char**>(&nctx.arguments[1]) = sb.data();
		nctx.arguments[2] = static_cast<uintptr_t>(sb.size());
		nctx.numArguments = 3;
		self->m_scriptHost->InvokeNative(nctx);
		LEPUS_FreeCString(ctx, ev);
		return LEPUS_UNDEFINED;
	}

	// GhostMP: Ghost.triggerClientEvent(name, target, ...args) -> TRIGGER_CLIENT_EVENT_INTERNAL (0x2F7A49E6)
	// target: netId as string/number, or "-1" for broadcast to all clients.
	static LEPUSValue JS_TriggerClientEvent(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		if (!self || !self->m_scriptHost || argc < 2 || !LEPUS_IsString(argv[0]))
		{
			return LEPUS_UNDEFINED;
		}
		const char* ev = LEPUS_ToCString(ctx, argv[0]);
		if (!ev)
		{
			return LEPUS_UNDEFINED;
		}

		std::string target;
		if (LEPUS_IsString(argv[1]))
		{
			const char* t = LEPUS_ToCString(ctx, argv[1]);
			target = t ? t : "-1";
			if (t) LEPUS_FreeCString(ctx, t);
		}
		else
		{
			int64_t tv = -1;
			LEPUS_ToInt64(ctx, &tv, argv[1]);
			target = std::to_string(tv);
		}

		msgpack::sbuffer sb;
		msgpack::packer<msgpack::sbuffer> pk(sb);
		pk.pack_array(static_cast<uint32_t>(argc - 2));
		for (int i = 2; i < argc; ++i)
		{
			PackValue(ctx, argv[i], pk);
		}

		fxNativeContext nctx{};
		nctx.nativeIdentifier = 0x2F7A49E6; // TRIGGER_CLIENT_EVENT_INTERNAL
		*reinterpret_cast<const char**>(&nctx.arguments[0]) = ev;
		*reinterpret_cast<const char**>(&nctx.arguments[1]) = target.c_str();
		*reinterpret_cast<const char**>(&nctx.arguments[2]) = sb.data();
		nctx.arguments[3] = static_cast<uintptr_t>(sb.size());
		nctx.numArguments = 4;
		self->m_scriptHost->InvokeNative(nctx);
		LEPUS_FreeCString(ctx, ev);
		return LEPUS_UNDEFINED;
	}

	// GhostMP: Ghost.triggerServerEvent(name, ...args) -> TRIGGER_SERVER_EVENT_INTERNAL (0x7FDD1128), client-side only.
	static LEPUSValue JS_TriggerServerEvent(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		if (!self || !self->m_scriptHost || argc < 1 || !LEPUS_IsString(argv[0]))
		{
			return LEPUS_UNDEFINED;
		}
		const char* ev = LEPUS_ToCString(ctx, argv[0]);
		if (!ev)
		{
			return LEPUS_UNDEFINED;
		}

		msgpack::sbuffer sb;
		msgpack::packer<msgpack::sbuffer> pk(sb);
		pk.pack_array(static_cast<uint32_t>(argc - 1));
		for (int i = 1; i < argc; ++i)
		{
			PackValue(ctx, argv[i], pk);
		}

		fxNativeContext nctx{};
		nctx.nativeIdentifier = 0x7FDD1128; // TRIGGER_SERVER_EVENT_INTERNAL
		*reinterpret_cast<const char**>(&nctx.arguments[0]) = ev;
		*reinterpret_cast<const char**>(&nctx.arguments[1]) = sb.data();
		nctx.arguments[2] = static_cast<uintptr_t>(sb.size());
		nctx.numArguments = 3;
		self->m_scriptHost->InvokeNative(nctx);
		LEPUS_FreeCString(ctx, ev);
		return LEPUS_UNDEFINED;
	}

	static LEPUSValue JS_InvokeNative(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		if (!self || !self->m_scriptHost || argc < 1)
		{
			return LEPUS_UNDEFINED;
		}

		uint64_t hash = 0;
		if (LEPUS_IsString(argv[0]))
		{
			const char* hs = LEPUS_ToCString(ctx, argv[0]);
			if (hs)
			{
				hash = std::strtoull(hs, nullptr, 0);
				LEPUS_FreeCString(ctx, hs);
			}
		}
		else
		{
			int64_t hv = 0;
			LEPUS_ToInt64(ctx, &hv, argv[0]);
			hash = static_cast<uint64_t>(hv);
		}

		fxNativeContext nctx{};
		nctx.nativeIdentifier = hash;
		nctx.numArguments = 0;
		nctx.numResults = 0;
		self->m_stringKeepAlive.clear();

		for (int i = 1; i < argc && nctx.numArguments < 32; ++i)
		{
			LEPUSValueConst arg = argv[i];
			if (LEPUS_IsString(arg))
			{
				const char* s = LEPUS_ToCString(ctx, arg);
				self->m_stringKeepAlive.emplace_back(s ? s : "");
				if (s)
				{
					LEPUS_FreeCString(ctx, s);
				}
				*reinterpret_cast<const char**>(&nctx.arguments[nctx.numArguments++]) = self->m_stringKeepAlive.back().c_str();
			}
			else if (LEPUS_IsBool(arg))
			{
				nctx.arguments[nctx.numArguments++] = LEPUS_ToBool(ctx, arg) ? 1 : 0;
			}
			else if (LEPUS_IsInteger(arg))
			{
				int64_t iv = 0;
				LEPUS_ToInt64(ctx, &iv, arg);
				nctx.arguments[nctx.numArguments++] = static_cast<uintptr_t>(iv);
			}
			else if (LEPUS_IsNumber(arg))
			{
				double dv = 0.0;
				LEPUS_ToFloat64(ctx, &dv, arg);
				float fv = static_cast<float>(dv);
				uint32_t raw = 0;
				std::memcpy(&raw, &fv, sizeof(raw));
				nctx.arguments[nctx.numArguments++] = raw;
			}
			else
			{
				nctx.arguments[nctx.numArguments++] = 0;
			}
		}

		if (FX_FAILED(self->m_scriptHost->InvokeNative(nctx)))
		{
			return LEPUS_UNDEFINED;
		}

		return LEPUS_NewInt64(ctx, static_cast<int64_t>(nctx.arguments[0]));
	}

	// GhostMP: Ghost.invokeNativeString(hash, ...args) — same marshaling as JS_InvokeNative,
	// but reads the result slot as a char* instead of coercing to int64. Use this for any native
	// whose declared return type is a string (GET_PLAYER_NAME, GET_CONVAR, GET_RESOURCE_PATH, ...);
	// JS_InvokeNative's int64 coercion would otherwise reinterpret the pointer as a (garbage) number.
	static LEPUSValue JS_InvokeNativeString(LEPUSContext* ctx, LEPUSValueConst thisVal, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		if (!self || !self->m_scriptHost || argc < 1)
		{
			return LEPUS_NULL;
		}

		uint64_t hash = 0;
		if (LEPUS_IsString(argv[0]))
		{
			const char* hs = LEPUS_ToCString(ctx, argv[0]);
			if (hs)
			{
				hash = std::strtoull(hs, nullptr, 0);
				LEPUS_FreeCString(ctx, hs);
			}
		}
		else
		{
			int64_t hv = 0;
			LEPUS_ToInt64(ctx, &hv, argv[0]);
			hash = static_cast<uint64_t>(hv);
		}

		fxNativeContext nctx{};
		nctx.nativeIdentifier = hash;
		nctx.numArguments = 0;
		nctx.numResults = 0;
		self->m_stringKeepAlive.clear();

		for (int i = 1; i < argc && nctx.numArguments < 32; ++i)
		{
			LEPUSValueConst arg = argv[i];
			if (LEPUS_IsString(arg))
			{
				const char* s = LEPUS_ToCString(ctx, arg);
				self->m_stringKeepAlive.emplace_back(s ? s : "");
				if (s)
				{
					LEPUS_FreeCString(ctx, s);
				}
				*reinterpret_cast<const char**>(&nctx.arguments[nctx.numArguments++]) = self->m_stringKeepAlive.back().c_str();
			}
			else if (LEPUS_IsBool(arg))
			{
				nctx.arguments[nctx.numArguments++] = LEPUS_ToBool(ctx, arg) ? 1 : 0;
			}
			else if (LEPUS_IsInteger(arg))
			{
				int64_t iv = 0;
				LEPUS_ToInt64(ctx, &iv, arg);
				nctx.arguments[nctx.numArguments++] = static_cast<uintptr_t>(iv);
			}
			else if (LEPUS_IsNumber(arg))
			{
				double dv = 0.0;
				LEPUS_ToFloat64(ctx, &dv, arg);
				float fv = static_cast<float>(dv);
				uint32_t raw = 0;
				std::memcpy(&raw, &fv, sizeof(raw));
				nctx.arguments[nctx.numArguments++] = raw;
			}
			else
			{
				nctx.arguments[nctx.numArguments++] = 0;
			}
		}

		if (FX_FAILED(self->m_scriptHost->InvokeNative(nctx)))
		{
			return LEPUS_NULL;
		}

		const char* resultStr = *reinterpret_cast<const char**>(&nctx.arguments[0]);
		if (!resultStr)
		{
			return LEPUS_NULL;
		}
		return LEPUS_NewString(ctx, resultStr);
	}

	static LEPUSValue JS_SetTimeoutImpl(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv, bool repeat)
	{
		auto* self = FromContext(ctx);
		if (!self || argc < 1 || !LEPUS_IsFunction(ctx, argv[0]))
		{
			return LEPUS_NewInt64(ctx, 0);
		}
		int64_t delay = 0;
		if (argc >= 2)
		{
			LEPUS_ToInt64(ctx, &delay, argv[1]);
		}
		if (delay < 0)
		{
			delay = 0;
		}
		uint64_t id = self->m_nextTimerId++;
		self->m_timers.push_back(TimerEntry{
			id,
			NowMs() + static_cast<uint64_t>(delay),
			static_cast<uint64_t>(delay),
			repeat,
			LEPUS_DupValue(ctx, argv[0]) });
		return LEPUS_NewInt64(ctx, static_cast<int64_t>(id));
	}

	static LEPUSValue JS_SetTimeout(LEPUSContext* ctx, LEPUSValueConst thisVal, int argc, LEPUSValueConst* argv)
	{
		return JS_SetTimeoutImpl(ctx, thisVal, argc, argv, false);
	}

	static LEPUSValue JS_SetInterval(LEPUSContext* ctx, LEPUSValueConst thisVal, int argc, LEPUSValueConst* argv)
	{
		return JS_SetTimeoutImpl(ctx, thisVal, argc, argv, true);
	}

	static LEPUSValue JS_ClearTimer(LEPUSContext* ctx, LEPUSValueConst, int argc, LEPUSValueConst* argv)
	{
		auto* self = FromContext(ctx);
		if (!self || argc < 1)
		{
			return LEPUS_UNDEFINED;
		}
		int64_t id = 0;
		LEPUS_ToInt64(ctx, &id, argv[0]);
		for (auto it = self->m_timers.begin(); it != self->m_timers.end(); ++it)
		{
			if (it->id == static_cast<uint64_t>(id))
			{
				FreeIfRC(ctx, it->fn);
				self->m_timers.erase(it);
				break;
			}
		}
		return LEPUS_UNDEFINED;
	}

public:
	PrimJSScriptRuntime()
	{
		m_instanceId = rand() ^ 0x42454E5A;
	}

	NS_DECL_ISCRIPTRUNTIME
	NS_DECL_ISCRIPTFILEHANDLINGRUNTIME
	NS_DECL_ISCRIPTTICKRUNTIME
	NS_DECL_ISCRIPTEVENTRUNTIME
	NS_DECL_ISCRIPTREFRUNTIME
};

result_t PrimJSScriptRuntime::Create(IScriptHost* scriptHost)
{
	m_scriptHost = scriptHost;
	if (scriptHost)
	{
		fx::OMPtr<IScriptHost> ptr(scriptHost);
		fx::OMPtr<IScriptHostWithResourceData> resPtr;
		ptr.As(&resPtr);
		m_resourceHost = resPtr.GetRef();
	}

	m_rt = LEPUS_NewRuntime();
	if (!m_rt)
	{
		return 0x80004005;
	}
	m_ctx = LEPUS_NewContext(m_rt);
	if (!m_ctx)
	{
		LEPUS_FreeRuntime(m_rt);
		m_rt = nullptr;
		return 0x80004005;
	}
	LEPUS_SetContextOpaque(m_ctx, this);

	LEPUSValue global = LEPUS_GetGlobalObject(m_ctx);

	LEPUSValue consoleObj = LEPUS_NewObject(m_ctx);
	LEPUS_SetPropertyStr(m_ctx, consoleObj, "log", LEPUS_NewCFunction(m_ctx, JS_Log, "log", 1));
	LEPUS_SetPropertyStr(m_ctx, consoleObj, "warn", LEPUS_NewCFunction(m_ctx, JS_Log, "warn", 1));
	LEPUS_SetPropertyStr(m_ctx, consoleObj, "error", LEPUS_NewCFunction(m_ctx, JS_Log, "error", 1));
	LEPUS_SetPropertyStr(m_ctx, global, "console", consoleObj);
	LEPUS_SetPropertyStr(m_ctx, global, "print", LEPUS_NewCFunction(m_ctx, JS_Log, "print", 1));

	LEPUSValue ghostObj = LEPUS_NewObject(m_ctx);
	LEPUS_SetPropertyStr(m_ctx, ghostObj, "invokeNative", LEPUS_NewCFunction(m_ctx, JS_InvokeNative, "invokeNative", 1));
	LEPUS_SetPropertyStr(m_ctx, ghostObj, "invokeNativeString", LEPUS_NewCFunction(m_ctx, JS_InvokeNativeString, "invokeNativeString", 1));
	LEPUS_SetPropertyStr(m_ctx, ghostObj, "on", LEPUS_NewCFunction(m_ctx, JS_On, "on", 2));
	LEPUS_SetPropertyStr(m_ctx, ghostObj, "emit", LEPUS_NewCFunction(m_ctx, JS_Emit, "emit", 1));
	LEPUS_SetPropertyStr(m_ctx, ghostObj, "triggerClientEvent", LEPUS_NewCFunction(m_ctx, JS_TriggerClientEvent, "triggerClientEvent", 2));
	LEPUS_SetPropertyStr(m_ctx, ghostObj, "triggerServerEvent", LEPUS_NewCFunction(m_ctx, JS_TriggerServerEvent, "triggerServerEvent", 1));
	LEPUS_SetPropertyStr(m_ctx, global, "Ghost", ghostObj);

	LEPUS_SetPropertyStr(m_ctx, global, "on", LEPUS_NewCFunction(m_ctx, JS_On, "on", 2));
	LEPUS_SetPropertyStr(m_ctx, global, "emit", LEPUS_NewCFunction(m_ctx, JS_Emit, "emit", 1));
	LEPUS_SetPropertyStr(m_ctx, global, "setTimeout", LEPUS_NewCFunction(m_ctx, JS_SetTimeout, "setTimeout", 2));
	LEPUS_SetPropertyStr(m_ctx, global, "setInterval", LEPUS_NewCFunction(m_ctx, JS_SetInterval, "setInterval", 2));
	LEPUS_SetPropertyStr(m_ctx, global, "clearTimeout", LEPUS_NewCFunction(m_ctx, JS_ClearTimer, "clearTimeout", 1));
	LEPUS_SetPropertyStr(m_ctx, global, "clearInterval", LEPUS_NewCFunction(m_ctx, JS_ClearTimer, "clearInterval", 1));

	FreeIfRC(m_ctx, global);
	return FX_S_OK;
}

result_t PrimJSScriptRuntime::Destroy()
{
	if (m_ctx)
	{
		for (auto& kv : m_eventListeners)
		{
			for (auto& fn : kv.second)
			{
				FreeIfRC(m_ctx, fn);
			}
		}
		m_eventListeners.clear();

		for (auto& t : m_timers)
		{
			FreeIfRC(m_ctx, t.fn);
		}
		m_timers.clear();

		for (auto& r : m_refs)
		{
			FreeIfRC(m_ctx, r.second.fn);
		}
		m_refs.clear();

		LEPUS_FreeContext(m_ctx);
		m_ctx = nullptr;
	}
	if (m_rt)
	{
		LEPUS_FreeRuntime(m_rt);
		m_rt = nullptr;
	}
	m_scriptHost = nullptr;
	return FX_S_OK;
}

void* PrimJSScriptRuntime::GetParentObject()
{
	return m_parentObject;
}

void PrimJSScriptRuntime::SetParentObject(void* obj)
{
	m_parentObject = obj;
}

int32_t PrimJSScriptRuntime::GetInstanceId()
{
	return m_instanceId;
}

int32_t PrimJSScriptRuntime::HandlesFile(char* fileName, IScriptHostWithResourceData*)
{
	if (!fileName)
	{
		return 0;
	}
	std::string f = boost::algorithm::to_lower_copy(std::string(fileName));
	return (boost::algorithm::ends_with(f, ".js") || boost::algorithm::ends_with(f, ".mjs")) ? 1 : 0;
}

result_t PrimJSScriptRuntime::LoadFile(char* scriptName)
{
	if (!m_scriptHost || !m_ctx || !scriptName)
	{
		return FX_E_INVALIDARG;
	}

	OMPtr<fxIStream> stream;
	if (FX_FAILED(m_scriptHost->OpenHostFile(scriptName, stream.GetAddressOf())) || !stream.GetRef())
	{
		return 0x80004005;
	}

	uint64_t length = 0;
	stream->GetLength(&length);
	std::string code(static_cast<size_t>(length), '\0');
	uint32_t readBytes = 0;
	if (length > 0)
	{
		stream->Read(code.data(), static_cast<uint32_t>(length), &readBytes);
		code.resize(readBytes);
	}

	LEPUSValue res = LEPUS_Eval(m_ctx, code.c_str(), code.size(), scriptName, LEPUS_EVAL_TYPE_GLOBAL);
	if (LEPUS_IsException(res))
	{
		console::PrintError("script:" + GetResourceNameStr(), "PrimJS error in %s: %s\n", scriptName, ReadException(m_ctx));
		FreeIfRC(m_ctx, res);
		return 0x80004005;
	}
	FreeIfRC(m_ctx, res);
	return FX_S_OK;
}

result_t PrimJSScriptRuntime::Tick()
{
	if (!m_ctx)
	{
		return FX_S_OK;
	}

	uint64_t now = NowMs();
	std::vector<TimerEntry> due;
	for (auto it = m_timers.begin(); it != m_timers.end();)
	{
		if (it->fireAtMs <= now)
		{
			due.push_back(*it);
			if (it->repeat)
			{
				it->fireAtMs = now + (it->intervalMs > 0 ? it->intervalMs : 1);
				++it;
			}
			else
			{
				it = m_timers.erase(it);
			}
		}
		else
		{
			++it;
		}
	}

	for (auto& t : due)
	{
		LEPUSValue r = LEPUS_Call(m_ctx, t.fn, LEPUS_UNDEFINED, 0, nullptr);
		if (LEPUS_IsException(r))
		{
			console::PrintError("script:" + GetResourceNameStr(), "PrimJS timer error: %s\n", ReadException(m_ctx));
		}
		FreeIfRC(m_ctx, r);
		if (!t.repeat)
		{
			FreeIfRC(m_ctx, t.fn);
		}
	}

	LEPUSContext* pendingCtx = nullptr;
	while (LEPUS_ExecutePendingJob(m_rt, &pendingCtx) > 0)
	{
	}
	return FX_S_OK;
}

result_t PrimJSScriptRuntime::TriggerEvent(char* eventName, char* argsSerialized, uint32_t serializedSize, char* eventSource)
{
	if (!m_ctx || !eventName)
	{
		return FX_S_OK;
	}

	auto it = m_eventListeners.find(eventName);
	if (it == m_eventListeners.end() || it->second.empty())
	{
		return FX_S_OK;
	}

	std::vector<LEPUSValue> jsArgs;
	if (argsSerialized && serializedSize > 0)
	{
		try
		{
			msgpack::unpacked up = msgpack::unpack(argsSerialized, serializedSize);
			const auto& obj = up.get();
			if (obj.type == msgpack::type::ARRAY)
			{
				for (uint32_t i = 0; i < obj.via.array.size; ++i)
				{
					jsArgs.push_back(UnpackObject(m_ctx, obj.via.array.ptr[i]));
				}
			}
		}
		catch (...)
		{
		}
	}

	// GhostMP: expose `source` as a global for the lifetime of this dispatch,
	// matching the Lua/C# convention. CFX formats it as "internal-net:<netId>" for
	// client-originated events ("" for server-local). Parse to a bare integer when
	// possible so user code can do `mp.players.at(source)` without string parsing.
	LEPUSValue globalObj = LEPUS_GetGlobalObject(m_ctx);
	LEPUSValue prevSource = LEPUS_GetPropertyStr(m_ctx, globalObj, "source");
	LEPUSValue newSource = LEPUS_UNDEFINED;
	if (eventSource && *eventSource)
	{
		const char kPrefix[] = "internal-net:";
		const size_t kPrefixLen = sizeof(kPrefix) - 1;
		if (std::strncmp(eventSource, kPrefix, kPrefixLen) == 0)
		{
			newSource = LEPUS_NewInt64(m_ctx, std::strtoll(eventSource + kPrefixLen, nullptr, 10));
		}
		else
		{
			newSource = LEPUS_NewString(m_ctx, eventSource);
		}
	}
	LEPUS_SetPropertyStr(m_ctx, globalObj, "source", LEPUS_DupValue(m_ctx, newSource));

	auto listeners = it->second;
	for (auto& fn : listeners)
	{
		LEPUSValue r = LEPUS_Call(m_ctx, fn, LEPUS_UNDEFINED, static_cast<int>(jsArgs.size()), jsArgs.data());
		if (LEPUS_IsException(r))
		{
			console::PrintError("script:" + GetResourceNameStr(), "PrimJS event '%s' error: %s\n", eventName, ReadException(m_ctx));
		}
		FreeIfRC(m_ctx, r);
	}

	// Restore whatever `source` was before (usually undefined) so outer code can't
	// read a stale netId after the dispatch returns.
	LEPUS_SetPropertyStr(m_ctx, globalObj, "source", prevSource);
	FreeIfRC(m_ctx, newSource);
	FreeIfRC(m_ctx, globalObj);

	for (auto& a : jsArgs)
	{
		FreeIfRC(m_ctx, a);
	}
	return FX_S_OK;
}

result_t PrimJSScriptRuntime::CallRef(int32_t refIdx, char* argsSerialized, uint32_t argsSize, IScriptBuffer** retval)
{
	if (!m_ctx || !retval)
	{
		return FX_E_INVALIDARG;
	}
	auto it = m_refs.find(refIdx);
	if (it == m_refs.end())
	{
		return FX_E_INVALIDARG;
	}

	std::vector<LEPUSValue> jsArgs;
	if (argsSerialized && argsSize > 0)
	{
		try
		{
			msgpack::unpacked up = msgpack::unpack(argsSerialized, argsSize);
			const auto& obj = up.get();
			if (obj.type == msgpack::type::ARRAY)
			{
				for (uint32_t i = 0; i < obj.via.array.size; ++i)
				{
					jsArgs.push_back(UnpackObject(m_ctx, obj.via.array.ptr[i]));
				}
			}
		}
		catch (...)
		{
		}
	}

	LEPUSValue res = LEPUS_Call(m_ctx, it->second.fn, LEPUS_UNDEFINED, static_cast<int>(jsArgs.size()), jsArgs.data());
	for (auto& a : jsArgs)
	{
		FreeIfRC(m_ctx, a);
	}

	if (LEPUS_IsException(res))
	{
		console::PrintError("script:" + GetResourceNameStr(), "PrimJS CallRef error: %s\n", ReadException(m_ctx));
		FreeIfRC(m_ctx, res);
		return 0x80004005;
	}

	msgpack::sbuffer sb;
	msgpack::packer<msgpack::sbuffer> pk(sb);
	pk.pack_array(1);
	PackValue(m_ctx, res, pk);
	FreeIfRC(m_ctx, res);

	auto buf = fx::MemoryScriptBuffer::Make(sb.data(), sb.size());
	return buf.CopyTo(retval);
}

result_t PrimJSScriptRuntime::DuplicateRef(int32_t refIdx, int32_t* outRefIdx)
{
	auto it = m_refs.find(refIdx);
	if (it == m_refs.end())
	{
		return FX_E_INVALIDARG;
	}
	++it->second.count;
	if (outRefIdx)
	{
		*outRefIdx = refIdx;
	}
	return FX_S_OK;
}

result_t PrimJSScriptRuntime::RemoveRef(int32_t refIdx)
{
	auto it = m_refs.find(refIdx);
	if (it == m_refs.end())
	{
		return FX_S_OK;
	}
	if (--it->second.count <= 0)
	{
		if (m_ctx)
		{
			FreeIfRC(m_ctx, it->second.fn);
		}
		m_refs.erase(it);
	}
	return FX_S_OK;
}

// {42454E5A-5052-494D-4A53-000000000001}
FX_DEFINE_GUID(CLSID_PrimJSScriptRuntime, 0x42454E5A, 0x5052, 0x494D, 0x4A, 0x53, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01);

FX_NEW_FACTORY(PrimJSScriptRuntime);
FX_IMPLEMENTS(CLSID_PrimJSScriptRuntime, IScriptRuntime);
FX_IMPLEMENTS(CLSID_PrimJSScriptRuntime, IScriptFileHandlingRuntime);
} // namespace fx
