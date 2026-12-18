#include "StdInc.h"
#include <Hooking.h>
#include <Hooking.Stubs.h>
#include <jitasm.h>
#include <mutex>

struct PatternPair;

enum class eSceneGraphPool : size_t
{
	FW_ENTITY_CONTAINER = 0,
	FW_FIXED_ENTITY_CONTAINER = 1,
	FW_SO_A_ENTITY_CONTAINER = 2,
	FW_EXTERIOR_SCENE_GRAPH_NODE = 3,
	FW_STREAMED_SCENE_GRAPH_NODE = 4,
	FW_INTERIOR_SCENE_GRAPH_NODE = 5,
	FW_ROOM_SCENE_GRAPH_NODE = 6,
	FW_PORTAL_SCENE_GRAPH_NODE = 7,
	COUNT
};

struct SceneGraphPoolData
{
	int classSize;
	int poolSize;
};

constexpr size_t POOL_COUNT = static_cast<size_t>(eSceneGraphPool::COUNT);
// FW_ENTITY_CONTAINER, FW_ROOM_SCENE_GRAPH_NODE and FW_PORTAL_SCENE_GRAPH_NODE are adjusted
// for dense MLO layouts. FW_ROOM_SCENE_GRAPH_NODE is set to 768 (vanilla: 256): the +512 delta
// is a power of two, so any alignment/bucketing arithmetic on shifted portal indices (e.g.
// mod-8 lane distribution) is preserved.
constexpr SceneGraphPoolData pools[POOL_COUNT] = {
	{48, 2048}, // FW_ENTITY_CONTAINER (vanilla: 800)
	{48, 2},    // FW_FIXED_ENTITY_CONTAINER(Max pool size is 64)
	{40, 1000}, // FW_SO_A_ENTITY_CONTAINER(This pool size will apply to FW_STREAMED_SCENE_GRAPH_NODE)
	{80, 1},    // FW_EXTERIOR_SCENE_GRAPH_NODE(This pool size can't be changed, due to asm inc instruction)
	{64, 1000}, // FW_STREAMED_SCENE_GRAPH_NODE (This pool size is going to be overwritten by FW_SO_A_ENTITY_CONTAINER)
	{32, 150},  // FW_INTERIOR_SCENE_GRAPH_NODE
	{48, 768},  // FW_ROOM_SCENE_GRAPH_NODE
	{128, 1600} // FW_PORTAL_SCENE_GRAPH_NODE
};

constexpr int FW_ENTITY_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_ENTITY_CONTAINER)].poolSize;
constexpr int FW_FIXED_ENTITY_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_FIXED_ENTITY_CONTAINER)].poolSize;
constexpr int FW_SO_A_ENTITY_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_SO_A_ENTITY_CONTAINER)].poolSize;
constexpr int FW_EXTERIOR_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_EXTERIOR_SCENE_GRAPH_NODE)].poolSize;
constexpr int FW_STREAMED_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_STREAMED_SCENE_GRAPH_NODE)].poolSize;
constexpr int FW_INTERIOR_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_INTERIOR_SCENE_GRAPH_NODE)].poolSize;
constexpr int FW_ROOM_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_ROOM_SCENE_GRAPH_NODE)].poolSize;
constexpr int FW_PORTAL_POOL_SIZE = pools[static_cast<size_t>(eSceneGraphPool::FW_PORTAL_SCENE_GRAPH_NODE)].poolSize;

constexpr int FIRST_STREAMED_SCENE_NODE_INDEX = FW_EXTERIOR_POOL_SIZE;
constexpr int FIRST_INTERIOR_SCENE_NODE_INDEX = FIRST_STREAMED_SCENE_NODE_INDEX + FW_STREAMED_POOL_SIZE;
constexpr int FIRST_ROOM_SCENE_NODE_INDEX = FIRST_INTERIOR_SCENE_NODE_INDEX + FW_INTERIOR_POOL_SIZE;
constexpr int FIRST_PORTAL_SCENE_NODE_INDEX = FIRST_ROOM_SCENE_NODE_INDEX + FW_ROOM_POOL_SIZE;
constexpr int MAX_SCENE_NODE_COUNT = FIRST_PORTAL_SCENE_NODE_INDEX + FW_PORTAL_POOL_SIZE; // 3519
constexpr int STORED_SCREEN_QUAD_COUNT = MAX_SCENE_NODE_COUNT - FIRST_ROOM_SCENE_NODE_INDEX + 1; // 3519 - 1151 + 1 = 2369

int CalculateTotalSize(bool storage) {
	int total = 0;
	for (size_t i = 0; i < POOL_COUNT; ++i) {
		const auto& pool = pools[i];
		total += storage ? (pool.poolSize * pool.classSize) : pool.poolSize;
	}
	return total;
}

struct PatternPair
{
	std::string_view pattern;
	int offset;
};

namespace rage
{
	struct alignas(16) Vec4V
	{
		float x, y, z, w;
	};

	struct alignas(8) fwSceneGraphNode
	{
		fwSceneGraphNode* m_next;
		fwSceneGraphNode* m_firstChild;
		uint8_t m_type;
		uint8_t m_flags;
		uint16_t m_index;
	};

	struct alignas(16) fwScanResultsSkyPortals
	{
		fwSceneGraphNode* m_skyPortals[64];
		int m_skyPortalCount;
		uint8_t m_skyPortalFlags[50];
	};
}

static_assert(offsetof(rage::fwSceneGraphNode, m_index) == 0x12);
static_assert(offsetof(rage::fwScanResultsSkyPortals, m_skyPortalCount) == 0x200);
static_assert(offsetof(rage::fwScanResultsSkyPortals, m_skyPortalFlags) == 0x204);

static alignas(128) rage::Vec4V screenQuadStorage[4][STORED_SCREEN_QUAD_COUNT];

constexpr int SKY_PORTAL_FLAG_BYTES = (FW_PORTAL_POOL_SIZE + 7) / 8;
static uint8_t skyPortalFlags[SKY_PORTAL_FLAG_BYTES];

static void AddSkyPortal(rage::fwScanResultsSkyPortals* self, rage::fwSceneGraphNode* skyPortalNode)
{
	const int count = self->m_skyPortalCount;
	if (count == 0)
	{
		memset(skyPortalFlags, 0, sizeof(skyPortalFlags));
	}

	if (count < 0 || count >= 64)
	{
		return;
	}

	const uint32_t nodeIndex = static_cast<uint32_t>(skyPortalNode->m_index) - FIRST_PORTAL_SCENE_NODE_INDEX;
	if (nodeIndex >= static_cast<uint32_t>(FW_PORTAL_POOL_SIZE))
	{
		return;
	}

	const uint8_t bitMask = static_cast<uint8_t>(1u << (nodeIndex & 7));
	uint8_t& flagByte = skyPortalFlags[nodeIndex >> 3];
	if ((flagByte & bitMask) == 0)
	{
		flagByte |= bitMask;
		self->m_skyPortals[count] = skyPortalNode;
		self->m_skyPortalCount = count + 1;
	}
}

static HookFunction hookFunction([]()
{
	auto initPoolsLocation = hook::get_pattern("48 89 5C 24 ? 48 89 6C 24 ? 48 89 74 24 ? 57 41 54 41 55 41 56 41 57 48 83 EC ? BA ? ? ? ? B9");
	auto assignStorageLocation = hook::get_pattern("48 8B C1 48 89 0D ? ? ? ? 48 81 C1");
	auto assignScratchBufferLocation = hook::get_pattern("48 89 5C 24 ? 48 89 74 24 ? 48 89 7C 24 ? 48 89 91");
	auto clearVisDataLocation = hook::get_pattern("40 53 48 83 EC ? 48 8B D9 48 8B 89 ? ? ? ? 33 D2 41 B8");
	auto clearTraversalDataLocation = hook::get_pattern("48 89 5C 24 ? 48 89 74 24 ? 57 48 83 EC ? 0F B7 81 ? ? ? ? 48 8B F9 48 8B 89");
	auto portalDedupBaseLocation = hook::get_pattern("0F B7 42 12 B9 ? ? ? ? 66 2B C1 0F B7 C8 81 E1");
	auto nodeIndexConversionLocation = hook::get_pattern("4C 2B 05 ? ? ? ? 49 C1 F8 07 49 81 C0");
	auto addSkyPortalLocation = hook::get_pattern("83 B9 ? ? ? ? ? 4C 8B CA 4C 8B C1");

	const int poolStorageSize = CalculateTotalSize(true);
	const int poolFlagSize = CalculateTotalSize(false);

	// Change the size of poolStorage and poolFlags size
	hook::put<uint32_t>((char*)initPoolsLocation + 44, poolStorageSize);
	hook::put<uint32_t>((char*)initPoolsLocation + 34, poolStorageSize + poolFlagSize);

	hook::put((char*)initPoolsLocation + 725, FW_PORTAL_POOL_SIZE);

	// Adjust the entity pool count (vanilla: 800). The entity pool has to be raised as
	// dense room/portal layouts also increase the number of scene graph entities.
	hook::put((char*)initPoolsLocation + 176, FW_ENTITY_POOL_SIZE);

	// Adjust the cumulative pool index offsets for entity/fixed entity containers
	// (vanilla: 800 and 802).
	hook::put<uint32_t>((char*)initPoolsLocation + 88, FW_ENTITY_POOL_SIZE);
	hook::put<uint32_t>((char*)initPoolsLocation + 98, FW_ENTITY_POOL_SIZE + FW_FIXED_ENTITY_POOL_SIZE);

	// Adjust the room pool count (vanilla: mov edx, 256 at +645, imm32 at +646)
	hook::put((char*)initPoolsLocation + 646, FW_ROOM_POOL_SIZE);

	// Adjust the portal flags base skip: computed as interiorBase + (interiorCount + roomCount) (vanilla disp32: 406 at +123)
	hook::put<uint32_t>((char*)initPoolsLocation + 123, FW_INTERIOR_POOL_SIZE + FW_ROOM_POOL_SIZE);

	// Adjust offsets in AssignStorage function
	hook::put<uint32_t>((char*)assignStorageLocation + 113, FW_PORTAL_POOL_SIZE * pools[static_cast<size_t>(eSceneGraphPool::FW_PORTAL_SCENE_GRAPH_NODE)].classSize); // 204800

	// Adjust the entity pool byte size at the start of the data layout chain (vanilla: 38400 at +13)
	hook::put<uint32_t>((char*)assignStorageLocation + 13, FW_ENTITY_POOL_SIZE * pools[static_cast<size_t>(eSceneGraphPool::FW_ENTITY_CONTAINER)].classSize);

	// Adjust the room pool byte size in the data layout chain, shifting the portal data base accordingly (vanilla: 12288 at +98)
	hook::put<uint32_t>((char*)assignStorageLocation + 98, FW_ROOM_POOL_SIZE * pools[static_cast<size_t>(eSceneGraphPool::FW_ROOM_SCENE_GRAPH_NODE)].classSize);

	// Adjust the portal node base baked into the portal deduplication bitmask indexing (vanilla: 1407 at +5).
	// Node indices are absolute across the unified array, so shifting the portal segment requires this fixup.
	hook::put<uint32_t>((char*)portalDedupBaseLocation + 5, FIRST_PORTAL_SCENE_NODE_INDEX);

	// Adjust the portal base in the node pointer->absolute index conversion (vanilla: add r8, 1407).
	// Portal indices are absolute; without this fixup every portal resolves an index 512 too low,
	// overlapping the room segment and corrupting traversal bitsets.
	hook::put<uint32_t>((char*)nodeIndexConversionLocation + 14, FIRST_PORTAL_SCENE_NODE_INDEX);

	// Replace AddSkyPortal: the original implementation uses the fixed 50-byte bitset embedded
	// in fwScanResultsSkyPortals, which only covered the original 400 portal pool and is
	// already undersized for the current 800 portal pool.
	hook::trampoline(addSkyPortalLocation, AddSkyPortal);

	// Adjust offsets in AssignScratchBuffer function
	std::initializer_list<int> assignScratchBufferSizes = {
		160, 177, 194, 211, 228
	};
	for(auto& offset : assignScratchBufferSizes)
	{
		// Combine two 16 bit values into a single 32 bit DWORD:
		// - Upper 16 bits (bitSize)
		// - Size: bitset length in dwords = ceil(MAX/32) (vanilla bakes 57 for 1807 nodes; NOT a constant)
		// Result: (bitSize << 16) | size
		hook::put<uint32_t>((char*)assignScratchBufferLocation + offset, (MAX_SCENE_NODE_COUNT << 16) | ((MAX_SCENE_NODE_COUNT + 31) / 32));
	}
	hook::put<uint32_t>((char*)assignScratchBufferLocation + 28, MAX_SCENE_NODE_COUNT * 4);
	hook::put<uint32_t>((char*)assignScratchBufferLocation + 54, STORED_SCREEN_QUAD_COUNT * 16);
	// Node bitmask byte size, aligned to 4 (verified against both vanilla 228 and the previous hardcoded 276)
	hook::put<uint32_t>((char*)assignScratchBufferLocation + 79, (((MAX_SCENE_NODE_COUNT + 7) / 8) + 3) & ~3);
	
	hook::put<uint32_t>((char*)clearVisDataLocation + 20, MAX_SCENE_NODE_COUNT * 4);
	// Adjust screen quad count
	hook::put<uint32_t>((char*)clearTraversalDataLocation + 236, STORED_SCREEN_QUAD_COUNT * 16);
	hook::put<uint32_t>((char*)clearTraversalDataLocation + 269, STORED_SCREEN_QUAD_COUNT * 16);

	// ScreenQuadStorages
	{
		// GetGbufScreenQuadPair
		{
			auto location = hook::get_pattern("48 0F BF C2 48 8D 15", 0x4);
			static struct : jitasm::Frontend
			{
				uintptr_t continueLocation;

				virtual void InternalMain() override
				{
					movsx(rax, dx);
					mov(rdx, (uintptr_t)screenQuadStorage);
					
					mov(r8, continueLocation);
					jmp(r8);
				}
			} stub;
			stub.continueLocation = (uintptr_t)location + 7;
			hook::nop(location, 7);
			hook::jump(location, stub.GetCode());
		}
		
		// GetGBuffExteriorScreenQuad
		{
			auto location = hook::get_pattern("48 8D 15 ? ? ? ? 48 03 C0 0F 28 0C C2");
			static struct : jitasm::Frontend
			{
				uintptr_t continueLocation;

				virtual void InternalMain() override
				{
					mov(rdx, (uintptr_t)screenQuadStorage);
					
					mov(r8, continueLocation);
					jmp(r8);
				}
			} stub;
			stub.continueLocation = (uintptr_t)location + 7;
			hook::nop(location, 7);
			hook::jump_reg<2>(location, stub.GetCode());
		}

		// fwScanEntities::RunFromDependency
		{
			auto location = hook::get_pattern("4C 8D 05 ? ? ? ? 48 C1 E0 ? 41 C1 E9");
			static struct : jitasm::Frontend
			{
				uintptr_t continueLocation;

				virtual void InternalMain() override
				{
					mov(r8, (uintptr_t)screenQuadStorage);
					
					mov(rcx, continueLocation);
					jmp(rcx);
				}
			} stub;
			stub.continueLocation = (uintptr_t)location + 7;
			hook::nop(location, 7);
			hook::jump_rcx(location, stub.GetCode());
		}

		// fwScanNodes::Run
		{
			auto location = hook::get_pattern("48 8D 05 ? ? ? ? 4A 8B 94 CB");
			static struct : jitasm::Frontend
			{
				uintptr_t continueLocation;

				virtual void InternalMain() override
				{
					mov(rax, (uintptr_t)screenQuadStorage);
					
					mov(rdx, continueLocation);
					jmp(rdx);
				}
			} stub;
			stub.continueLocation = (uintptr_t)location + 7;
			hook::nop(location, 7);
			hook::jump(location, stub.GetCode());
		}

		// Patch STORED_SCREEN_QUAD_COUNT
		hook::put<uint32_t>(hook::get_pattern("41 B8 ? ? ? ? E8 ? ? ? ? 41 8B C6", 0x2), STORED_SCREEN_QUAD_COUNT); // fwScanNodes::Run
		hook::put<uint32_t>(hook::get_pattern("48 8D 80 ? ? ? ? 0F 29 01", 0x3), STORED_SCREEN_QUAD_COUNT * 16); // fwScanEntities::RunFromDependency
		auto scanNodesRunQuad = hook::get_pattern<char>("48 69 C9 ? ? ? ? 48 03 C8 48 8B C2 48 0B C1 83 E0 ? 75 ? B8 ? ? ? ? 44 8D 40 ? 0F 28 02 0F 29 01");
		hook::put<uint32_t>(scanNodesRunQuad + 0x3, STORED_SCREEN_QUAD_COUNT * 16);
		hook::put<uint32_t>(scanNodesRunQuad + 0x16, STORED_SCREEN_QUAD_COUNT / 8);

		// The quad copy loop copies 8 aligned vectors (128 bytes) per iteration. With
		// STORED_SCREEN_QUAD_COUNT / 8 iterations, keeping a 128 byte stride would require
		// a displacement of -168 in the original lea r8d, [rax + disp8], which can not be
		// represented as a signed byte. As a wider mov does not fit in place either, jump
		// to a small stub in nearby executable memory instead. The stub preserves all
		// registers other than the intended r8 update and resumes after the two replayed copy instructions.
		uint8_t* hookLocation = reinterpret_cast<uint8_t*>(scanNodesRunQuad) + 0x1E;
		uint8_t* returnLocation = reinterpret_cast<uint8_t*>(scanNodesRunQuad) + 0x24;
		constexpr size_t payloadSize = 17;
		uint8_t* payload = reinterpret_cast<uint8_t*>(hook::AllocateStubMemory(payloadSize));
		size_t payloadOffset = 0;
		auto writeDword = [&payload, &payloadOffset](uint32_t value)
		{
			memcpy(payload + payloadOffset, &value, sizeof(value));
			payloadOffset += sizeof(value);
		};

		// mov r8d, 128
		payload[payloadOffset++] = 0x41;
		payload[payloadOffset++] = 0xB8;
		writeDword(static_cast<uint32_t>(8 * sizeof(rage::Vec4V)));

		// movaps xmm0, [rdx]
		payload[payloadOffset++] = 0x0F;
		payload[payloadOffset++] = 0x28;
		payload[payloadOffset++] = 0x02;

		// movaps [rcx], xmm0
		payload[payloadOffset++] = 0x0F;
		payload[payloadOffset++] = 0x29;
		payload[payloadOffset++] = 0x01;

		// jmp returnLocation
		payload[payloadOffset++] = 0xE9;
		writeDword(static_cast<uint32_t>(
			reinterpret_cast<uintptr_t>(returnLocation) - (reinterpret_cast<uintptr_t>(payload) + payloadOffset + sizeof(uint32_t))
		));

		hook::put<uint8_t>(hookLocation, 0xE9);
		hook::put<uint32_t>(hookLocation + 1, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(payload) - reinterpret_cast<uintptr_t>(hookLocation + 5)));
	}

	// Force ids to be up 1807, this can be added to the debug menu as offset id to test
	// hook::put<uint32_t>(hook::get_pattern("49 81 C0 ? ? ? ? EB ? 4C 2B 05 ? ? ? ? 48 B8", 0x3), 1807);
});