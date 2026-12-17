#include <StdInc.h>
#include <GamePrimitives.h>

#include <fiAssetManager.h>
#include <CfxRGBA.h>

#include <array>
#include <deque>

#include <Hooking.h>
#include <Hooking.FlexStruct.h>

#include <CoreConsole.h>
#include <imgui.h>

#include <ScriptEngine.h>
#include <Resource.h>
#include <fxScripting.h>

#include "EntityExtensions.h"

static std::vector<fwEntity*> outlineEntities;

inline static decltype(outlineEntities)::iterator FindOutlineEntityByEntity(const fwEntity* entity)
{
	return std::find(outlineEntities.begin(), outlineEntities.end(), entity);
}

struct CEntityDrawHandler
{
	virtual ~CEntityDrawHandler() = 0;
	virtual void m_8() = 0;
	virtual void Draw(fwEntity* entity, void* a3) = 0;
};

static CEntityDrawHandler* GetDrawHandler(fwEntity* entity)
{
	// fwEntity::m_pDrawHandler
	return reinterpret_cast<hook::FlexStruct*>(entity)->Get<CEntityDrawHandler*>(0x48);
}

static rage::grcRenderTarget *maskRenderTarget, *groupRenderTarget, *tempRenderTarget;

// for entity prototypes
static int* currentShader;
static int* g_currentDrawBucket;

static const CRGBA DEFAULT_OUTLINE_COLOR{ 255, 0, 255, 255 };
static CRGBA outlineColor = DEFAULT_OUTLINE_COLOR;

// "unlit" only exists in vehicle paint and glass shaders
constexpr const char* DEFAULT_SHADER_TECHNIQUE_GROUP = "lightweight0";
constexpr const char* PED_SHADER_TECHNIQUE_GROUP = "waterreflectionalphaclip";
static std::string g_shaderTechniqueGroupId;

static fx::Resource* g_outlineColorOwner;
static fx::Resource* g_outlineShaderOwner;
static fx::Resource* g_outlineTechniqueOwner;

static fx::Resource* GetCurrentResource()
{
	fx::OMPtr<IScriptRuntime> runtime;

	if (FX_SUCCEEDED(fx::GetCurrentScriptRuntime(&runtime)))
	{
		return reinterpret_cast<fx::Resource*>(runtime->GetParentObject());
	}

	return nullptr;
}


namespace
{
// in uv space
struct OutlineRect
{
	float x0 = 0.0f, y0 = 0.0f, x1 = 1.0f, y1 = 1.0f;

	void Add(const OutlineRect& other)
	{
		x0 = std::min(x0, other.x0);
		y0 = std::min(y0, other.y0);
		x1 = std::max(x1, other.x1);
		y1 = std::max(y1, other.y1);
	}

	OutlineRect Expanded(int texels) const
	{
		const float dx = float(texels) / float(GetViewportW()), dy = float(texels) / float(GetViewportH());
		return { std::max(x0 - dx, 0.0f), std::max(y0 - dy, 0.0f), std::min(x1 + dx, 1.0f), std::min(y1 + dy, 1.0f) };
	}
};

constexpr OutlineRect kEmptyRect{ 1.0f, 1.0f, 0.0f, 0.0f };
}

class OutlineRenderer
{
public:
	bool Initialized()
	{
		return initialized;
	}

	virtual void Setup() = 0;
	virtual void DrawScreenSpace(rage::grcRenderTarget* outlineMask, const CRGBA& color, const OutlineRect& rect) = 0;

	virtual bool SupportsEntityColors()
	{
		return true;
	}

	void Init()
	{
		if (LoadShader(GetShaderName()))
		{
			Setup();
		}
	}

protected:
	virtual const char* GetShaderName() = 0;

	inline void DrawQuad()
	{
		rage::grcBegin(4, 4);

		uint32_t color = 0xffffffff;

		rage::grcVertex(-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, -1.0f, color, 0.0f, 1.0f);
		rage::grcVertex(1.0f, -1.0f, 0.0f, 0.0f, 0.0f, -1.0f, color, 1.0f, 1.0f);
		rage::grcVertex(-1.0f, 1.0f, 0.0f, 0.0f, 0.0f, -1.0f, color, 0.0f, 0.0f);
		rage::grcVertex(1.0f, 1.0f, 0.0f, 0.0f, 0.0f, -1.0f, color, 1.0f, 0.0f);

		rage::grcEnd();
	}

	// a smaller quad would shift the sampling
	inline void DrawQuadUsingTechnique(int technique, const OutlineRect& scissor = {})
	{
		shader->PushTechnique(technique, true, 0);
		shader->PushPass(0);

		auto context = GetD3D11DeviceContext();

		D3D11_RECT previous[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
		UINT numPrevious = UINT(std::size(previous));
		context->RSGetScissorRects(&numPrevious, previous);

		D3D11_RECT rect{ LONG(scissor.x0 * GetViewportW()), LONG(scissor.y0 * GetViewportH()), LONG(std::ceil(scissor.x1 * GetViewportW())), LONG(std::ceil(scissor.y1 * GetViewportH())) };

		if (numPrevious > 0)
		{
			rect.left = std::max(rect.left, previous[0].left);
			rect.top = std::max(rect.top, previous[0].top);
			rect.right = std::min(rect.right, previous[0].right);
			rect.bottom = std::min(rect.bottom, previous[0].bottom);
		}

		context->RSSetScissorRects(1, &rect);

		DrawQuad();

		context->RSSetScissorRects(numPrevious, previous);

		shader->PopPass();
		shader->PopTechnique();
	}

	inline void SetScreenSize(int parameter)
	{
		float screenSizeF[2] = { 1.0f / (float)GetViewportW(), 1.0f / (float)GetViewportH() };
		shader->SetParameter(parameter, screenSizeF, 8, 1);
	}

	inline void StoreState()
	{
		storedStencilState = GetDepthStencilState();
		SetDepthStencilState(GetStockStateIdentifier(DepthStencilStateNoDepth));

		storedBlendState = GetBlendState();
		SetBlendState(GetStockStateIdentifier(BlendStateDefault));
	}

	inline void RestoreState()
	{
		SetDepthStencilState(storedStencilState);
		SetBlendState(storedBlendState);
	}

	inline void PushRenderTarget(rage::grcRenderTarget* renderTarget)
	{
		rage::grcTextureFactory::getInstance()->PushRenderTarget(nullptr, renderTarget, nullptr, 0, true, 0);
	}

	inline void PopRenderTarget()
	{
		rage::grcTextureFactory::getInstance()->PopRenderTarget(nullptr, nullptr);
	}

	inline void SetColorNoAlpha(int parameter, const CRGBA& color)
	{
		float colorF[4] = {
			color.red / 255.0f,
			color.green / 255.0f,
			color.blue / 255.0f,
			1.0f
		};
		
		SetColor(parameter, colorF);
	}

	inline void SetColor(int parameter, const CRGBA& color)
	{
		float colorF[4] = {
			color.red / 255.0f,
			color.green / 255.0f,
			color.blue / 255.0f,
			color.alpha / 255.0f,
		};
		
		SetColor(parameter, colorF);
	}

	inline void SetColor(int parameter, const float* colorF)
	{
		shader->SetParameter(parameter, colorF, 4 * sizeof(float), 1);
	}

	bool LoadShader(const char* name)
	{
		rage::fiAssetManager::GetInstance()->PushFolder("citizen:/shaderz/");
		shader = rage::grmShaderFactory::GetInstance()->Create();

		if (!shader->LoadTechnique(name, nullptr, false))
		{
			shader = nullptr;
		}

		rage::fiAssetManager::GetInstance()->PopFolder();

		initialized = shader != nullptr;

		return initialized;
	}

protected:
	bool initialized = false;
	rage::grmShaderFx* shader;

private:
	int storedStencilState, storedBlendState;
};

class GaussOutlineRenderer : public OutlineRenderer
{
protected:
	virtual const char* GetShaderName() override
	{
		return "outlinez";
	}

public:
	virtual void Setup() override
	{
		screenSize = shader->GetParameter("ScreenSize");
		intensity = shader->GetParameter("Intensity");
		width = shader->GetParameter("Width");
		color = shader->GetParameter("Color");
		gaussSamples = shader->GetParameter("GaussSamples");

		mainTex = shader->GetParameter("MainTexSampler");
		maskTex = shader->GetParameter("MaskTexSampler");

		h = shader->GetTechnique("h");
		v = shader->GetTechnique("v");

		// the weights the shader got when they were uploaded as a single element
		for (int i = 0; i <= m_width; i++)
		{
			m_gaussSamples[i] = Gauss(4.0f * i, 15.0f);
		}
	}

	virtual void DrawScreenSpace(rage::grcRenderTarget* outlineMask, const CRGBA& drawColor, const OutlineRect& rect) override
	{
		SetScreenSize(screenSize);
		SetColorNoAlpha(color, drawColor);

		shader->SetParameter(width, &m_width, sizeof(m_width), 1);
		shader->SetParameter(intensity, &m_intensity, sizeof(m_intensity), 1);
		shader->SetParameter(gaussSamples, m_gaussSamples, sizeof(float), m_width + 1);

		shader->SetSampler(maskTex, maskRenderTarget);
		shader->SetSampler(mainTex, outlineMask);

		StoreState();

		const auto scissor = rect.Expanded(m_width + 1);

		PushRenderTarget(tempRenderTarget);
		ClearRenderTarget(true, 0, false, 0.0f, false, 0);

		DrawQuadUsingTechnique(h, scissor);

		PopRenderTarget();


		shader->SetSampler(mainTex, tempRenderTarget);

		DrawQuadUsingTechnique(v, scissor);


		RestoreState();
	}

	static float Gauss(float x, float stdDev)
	{
		auto stdDev2 = stdDev * stdDev * 2;
		auto a = 1 / sqrtf(3.14159265358979323846 * stdDev2);
		auto gauss = a * powf(2.71828182845904523536, -x * x / stdDev2);

		return gauss;
	}

private:
	float m_intensity = 55.f;
	float m_gaussSamples[8] = { .0f };
	int m_width = 7;

	int screenSize, intensity, width, color, gaussSamples;

	int mainTex, maskTex;

	int h, v;
};

class FirmOutlineRenderer : public OutlineRenderer
{
protected:
	virtual const char* GetShaderName() override
	{
		return "outlinez_firm";
	}

public:
	virtual void Setup() override
	{
		screenSize = shader->GetParameter("ScreenSize");
		width = shader->GetParameter("Width");
		color = shader->GetParameter("Color");

		mainTex = shader->GetParameter("MainTexSampler");
		maskTex = shader->GetParameter("MaskTexSampler");

		h = shader->GetTechnique("h");
		v = shader->GetTechnique("v");
	}

	virtual void DrawScreenSpace(rage::grcRenderTarget* outlineMask, const CRGBA& drawColor, const OutlineRect& rect) override
	{
		SetScreenSize(screenSize);
		SetColor(color, drawColor);

		shader->SetParameter(width, &m_width, sizeof(m_width), 1);

		shader->SetSampler(maskTex, maskRenderTarget);
		shader->SetSampler(mainTex, outlineMask);

		StoreState();

		const auto scissor = rect.Expanded(m_width + 1);

		PushRenderTarget(tempRenderTarget);
		ClearRenderTarget(true, 0, false, 0.0f, false, 0);

		DrawQuadUsingTechnique(h, scissor);

		PopRenderTarget();


		shader->SetSampler(mainTex, tempRenderTarget);

		DrawQuadUsingTechnique(v, scissor);


		RestoreState();
	}

private:
	int m_width = 2;

	int screenSize, width, color;

	int mainTex, maskTex;

	int h, v;
};

class MaskRenderer : public OutlineRenderer
{
protected:
	virtual const char* GetShaderName() override
	{
		return "outlinez_mask";
	}

public:
	virtual void Setup() override
	{
		screenSize = shader->GetParameter("ScreenSize");
		color = shader->GetParameter("Color");

		maskTex = shader->GetParameter("MaskTexSampler");

		v = shader->GetTechnique("v");
	}

	virtual bool SupportsEntityColors() override
	{
		return false;
	}

	virtual void DrawScreenSpace(rage::grcRenderTarget* outlineMask, const CRGBA& drawColor, const OutlineRect&) override
	{
		SetScreenSize(screenSize);
		SetColor(color, drawColor);

		shader->SetSampler(maskTex, outlineMask);

		StoreState();

		DrawQuadUsingTechnique(v);

		RestoreState();
	}

private:
	int screenSize, color;

	int maskTex;

	int v;
};

static int g_renderer = 0;
static std::vector<OutlineRenderer*> g_renderers = {
	new GaussOutlineRenderer(),
	new FirmOutlineRenderer(),
	new MaskRenderer(),
};

inline static OutlineRenderer* GetRenderer()
{
	auto renderer = g_renderers[g_renderer];

	if (renderer->Initialized()) {
		return renderer;
	}

	for (auto rendererVariant : g_renderers) {
		if (rendererVariant->Initialized()) {
			return rendererVariant;
		}
	}

	return nullptr;
}

static hook::cdecl_stub<int(const char*)> _getTechniqueDrawName([]()
{
	return hook::get_pattern("E8 ? ? ? ? 33 DB 48 8D 4C 24 20 44 8D", -0x11);
});

static hook::cdecl_stub<void(bool)> _flushDrawListPrototype([]()
{
	return hook::get_pattern("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 1D ? ? ? ? 48 8B 05 ? ? ? ? 40 8A F9 48 3B D8 0F 86");
});

constexpr uint32_t kBoneBufferFrames = 3;
constexpr uint32_t kMaxOutlineBones = 1024;

namespace
{
struct alignas(16) BoneMatrix
{
	float columns[4][4];
};

// rage::crSkeleton
struct SkeletonLayout
{
	hook::FlexStruct* skeletonData;
	void* parent;
	void* locals;
	BoneMatrix* objects;
	uint32_t numBones;
	uint32_t pad;
};

static_assert(sizeof(SkeletonLayout) == 0x28);

struct OutlineBone
{
	int boneIndex;
	bool includeChildren;

	// alpha 0 uses the entity color
	CRGBA color;
};

struct BoneOutlineFrame
{
	SkeletonLayout skeleton{};
	std::vector<BoneMatrix> objects;
};

using BoneOutlineFrames = std::array<BoneOutlineFrame, kBoneBufferFrames>;

struct BoneOutlineBuffers
{
	// one per color, a deque doesn't move the skeletons already given to the game
	std::deque<BoneOutlineFrames> groups;

	// for the union mask
	BoneOutlineFrames all;
};
}

// rage::crSkeletonData::m_ParentIndices
constexpr int32_t kSkeletonDataParentIndicesOffset = 0x38;

static struct
{
	int32_t getFragInst;
	int32_t fragInstCacheEntry;
	int32_t fragInstType;
	int32_t cacheEntrySkeleton;
	int32_t dynamicComponent;
	int32_t dynamicComponentSkeleton;
} g_skeletonOffsets;

static uint32_t g_outlineFrame;

static std::vector<std::pair<uint32_t, std::unique_ptr<BoneOutlineBuffers>>> g_retiredBoneBuffers;

static void RetireBoneBuffers(std::unique_ptr<BoneOutlineBuffers>&& buffers)
{
	if (buffers)
	{
		g_retiredBoneBuffers.emplace_back(g_outlineFrame, std::move(buffers));
	}
}

static void FreeRetiredBoneBuffers()
{
	g_retiredBoneBuffers.erase(std::remove_if(g_retiredBoneBuffers.begin(), g_retiredBoneBuffers.end(), [](const auto& entry)
	{
		return g_outlineFrame - entry.first > kBoneBufferFrames;
	}),
	g_retiredBoneBuffers.end());
}

static void** GetEntitySkeletonSlot(fwEntity* entity)
{
	auto self = reinterpret_cast<hook::FlexStruct*>(entity);

	if (auto fragInst = self->CallVirtual<hook::FlexStruct*>(g_skeletonOffsets.getFragInst))
	{
		auto cacheEntry = fragInst->Get<hook::FlexStruct*>(g_skeletonOffsets.fragInstCacheEntry);

		if (cacheEntry && fragInst->Get<void*>(g_skeletonOffsets.fragInstType))
		{
			return &cacheEntry->At<void*>(g_skeletonOffsets.cacheEntrySkeleton);
		}

		return nullptr;
	}

	if (auto dynamicComponent = self->Get<hook::FlexStruct*>(g_skeletonOffsets.dynamicComponent))
	{
		return &dynamicComponent->At<void*>(g_skeletonOffsets.dynamicComponentSkeleton);
	}

	return nullptr;
}

static const int16_t* GetValidParentIndices(const SkeletonLayout* skeleton)
{
	auto parents = skeleton->skeletonData ? skeleton->skeletonData->Get<const int16_t*>(kSkeletonDataParentIndicesOffset) : nullptr;

	if (!parents || parents[0] != -1)
	{
		return nullptr;
	}

	for (uint32_t i = 1; i < skeleton->numBones; i++)
	{
		if (parents[i] < 0 || parents[i] >= int(i))
		{
			return nullptr;
		}
	}

	return parents;
}

// gives each bone the index of its color in colors, -1 if it isn't outlined
static void AssignOutlineBones(uint32_t numBones, const int16_t* parents, const std::vector<OutlineBone>& bones, const CRGBA& entityColor, bool boneColors, int16_t* groups, std::vector<uint32_t>& colors)
{
	bool listed[kMaxOutlineBones] = {};
	bool includeChildren[kMaxOutlineBones] = {};

	std::fill_n(groups, numBones, int16_t(-1));
	colors.clear();

	for (const auto& bone : bones)
	{
		if (bone.boneIndex < 0 || uint32_t(bone.boneIndex) >= numBones)
		{
			continue;
		}

		const uint32_t color = (boneColors && bone.color.alpha ? bone.color : entityColor).AsARGB();
		auto it = std::find(colors.begin(), colors.end(), color);

		if (it == colors.end())
		{
			it = colors.insert(colors.end(), color);
		}

		groups[bone.boneIndex] = int16_t(it - colors.begin());
		includeChildren[bone.boneIndex] = bone.includeChildren;
		listed[bone.boneIndex] = true;
	}

	// parents always come before their children, a listed child keeps its own color
	if (parents)
	{
		for (uint32_t i = 1; i < numBones; i++)
		{
			if (!listed[i] && groups[parents[i]] >= 0 && includeChildren[parents[i]])
			{
				groups[i] = groups[parents[i]];
				includeChildren[i] = true;
			}
		}
	}
}

static void BuildBoneChildren(uint32_t numBones, const int16_t* parents, int16_t* firstChild, int16_t* nextSibling)
{
	std::fill_n(firstChild, numBones, int16_t(-1));

	for (uint32_t i = numBones - 1; i > 0; i--)
	{
		nextSibling[i] = firstChild[parents[i]];
		firstChild[parents[i]] = int16_t(i);
	}
}

constexpr int16_t kAllGroups = -2;

static SkeletonLayout* BuildOutlineSkeleton(const SkeletonLayout* skeleton, const int16_t* parents, const int16_t* firstChild, const int16_t* nextSibling, const int16_t* groups, int16_t group, BoneOutlineFrames& frames)
{
	const uint32_t numBones = skeleton->numBones;

	auto kept = [groups, group](uint32_t bone)
	{
		return group == kAllGroups ? groups[bone] >= 0 : groups[bone] == group;
	};

	// the other bones collapse onto the nearest outlined bone, so triangles between them have no area
	int16_t anchor[kMaxOutlineBones];
	int16_t queue[kMaxOutlineBones];
	uint32_t queueStart = 0, queueEnd = 0;

	for (uint32_t i = 0; i < numBones; i++)
	{
		anchor[i] = kept(i) ? int16_t(i) : int16_t(-1);

		if (kept(i))
		{
			queue[queueEnd++] = int16_t(i);
		}
	}

	if (parents)
	{
		auto visit = [&](int bone, int16_t from)
		{
			if (anchor[bone] < 0)
			{
				anchor[bone] = from;
				queue[queueEnd++] = int16_t(bone);
			}
		};

		while (queueStart < queueEnd)
		{
			const int bone = queue[queueStart++];

			if (parents[bone] >= 0)
			{
				visit(parents[bone], anchor[bone]);
			}

			for (int child = firstChild[bone]; child >= 0; child = nextSibling[child])
			{
				visit(child, anchor[bone]);
			}
		}
	}

	auto& frame = frames[g_outlineFrame % kBoneBufferFrames];

	if (frame.objects.size() < numBones)
	{
		frame.objects.resize(numBones);
	}

	for (uint32_t i = 0; i < numBones; i++)
	{
		auto& target = frame.objects[i];

		if (kept(i))
		{
			target = skeleton->objects[i];
		}
		else
		{
			target = {};
			memcpy(target.columns[3], skeleton->objects[anchor[i] >= 0 ? anchor[i] : queue[0]].columns[3], sizeof(target.columns[3]));
		}
	}

	frame.skeleton = *skeleton;
	frame.skeleton.objects = frame.objects.data();

	return &frame.skeleton;
}

// this extension will remove it's entity from the outlineEntities list if entity gets removed
class OutlineSentinelExtension : public rage::fwExtension
{
public:
	OutlineSentinelExtension()
	{
	}
	virtual ~OutlineSentinelExtension()
	{
		if (ref)
		{
			if (auto it = FindOutlineEntityByEntity(ref); it != outlineEntities.end())
			{
				outlineEntities.erase(it);
			}
		}

		RetireBoneBuffers(std::move(boneBuffers));
	}

	virtual int GetExtensionId() const override
	{
		return GetClassId();
	}

	static int GetClassId()
	{
		return (int)EntityExtensionClassId::OutlineSentinel;
	}

	void SetEntityRef(fwEntity* entity)
	{
		ref = entity;
	}

	void RemoveEntityRef()
	{
		ref = nullptr;
		owner = nullptr;
		color = CRGBA(0, 0, 0, 0);

		ClearBones();
	}

	void SetOwner(fx::Resource* resource)
	{
		owner = resource;
	}

	fx::Resource* GetOwner() const
	{
		return owner;
	}

	void SetColor(const CRGBA& newColor)
	{
		color = newColor;
	}

	const CRGBA& GetColor() const
	{
		return color;
	}

	void SetBone(int boneIndex, bool includeChildren, bool enabled, const CRGBA& boneColor)
	{
		bones.erase(std::remove_if(bones.begin(), bones.end(), [boneIndex](const OutlineBone& bone)
		{
			return bone.boneIndex == boneIndex;
		}),
		bones.end());

		if (enabled)
		{
			bones.push_back({ boneIndex, includeChildren, boneColor });
		}
	}

	void ClearBones()
	{
		bones.clear();
		RetireBoneBuffers(std::move(boneBuffers));
	}

	const std::vector<OutlineBone>& GetBones() const
	{
		return bones;
	}

	BoneOutlineBuffers& GetBoneBuffers()
	{
		if (!boneBuffers)
		{
			boneBuffers = std::make_unique<BoneOutlineBuffers>();
		}

		return *boneBuffers;
	}

private:
	fwEntity* ref = nullptr;
	fx::Resource* owner = nullptr;

	// alpha 0 uses the global color
	CRGBA color{ 0, 0, 0, 0 };

	// if set, only these bones are outlined
	std::vector<OutlineBone> bones;
	std::unique_ptr<BoneOutlineBuffers> boneBuffers;
};

static OutlineSentinelExtension* GetOrAddOutlineSentinel(fwEntity* entity)
{
	auto outlineSentinel = entity->GetExtension<OutlineSentinelExtension>();

	if (!outlineSentinel)
	{
		outlineSentinel = new OutlineSentinelExtension();
		entity->AddExtension(outlineSentinel);
	}

	return outlineSentinel;
}

namespace
{
struct OutlineDraw
{
	fwEntity* entity;
	CEntityDrawHandler* drawHandler;
	void** skeletonSlot;
	void* skeleton;
	int technique;
	uint32_t color;
	OutlineRect rect;
};

struct OutlinePass
{
	rage::grcRenderTarget* mask;
	size_t renderer;
	uint32_t color;
	OutlineRect rect;
};
}

// the whole screen if the bounding sphere can't be projected
static OutlineRect GetOutlineScreenRect(fwEntity* entity)
{
	using namespace DirectX;

	auto archetype = reinterpret_cast<hook::FlexStruct*>(entity->GetArchetype());

	if (!archetype || !*g_viewportGame)
	{
		return {};
	}

	// rage::fwArchetype::m_bsCentre, m_bsRadius
	const auto& centre = archetype->At<std::array<float, 3>>(0x20);
	const float radius = archetype->Get<float>(0x2C);

	auto world = XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(&entity->GetTransform()));

	// the w lanes of the entity matrix hold other data
	world.r[0] = XMVectorSetW(world.r[0], 0.0f);
	world.r[1] = XMVectorSetW(world.r[1], 0.0f);
	world.r[2] = XMVectorSetW(world.r[2], 0.0f);
	world.r[3] = XMVectorSetW(world.r[3], 1.0f);
	const auto viewProj = XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>((*g_viewportGame)->viewport.m_worldViewProj));

	OutlineRect rect = kEmptyRect;

	for (int i = 0; i < 8; i++)
	{
		const auto corner = XMVectorSet(centre[0] + (i & 1 ? radius : -radius), centre[1] + (i & 2 ? radius : -radius), centre[2] + (i & 4 ? radius : -radius), 1.0f);
		const auto clip = XMVector4Transform(XMVector4Transform(corner, world), viewProj);
		const float w = XMVectorGetW(clip);

		if (w < 0.01f)
		{
			return {};
		}

		const float u = XMVectorGetX(clip) / w * 0.5f + 0.5f;
		const float v = 0.5f - XMVectorGetY(clip) / w * 0.5f;

		rect.Add({ u, v, u, v });
	}

	return { std::clamp(rect.x0, 0.0f, 1.0f), std::clamp(rect.y0, 0.0f, 1.0f), std::clamp(rect.x1, 0.0f, 1.0f), std::clamp(rect.y1, 0.0f, 1.0f) };
}

static void EnqueueMaskPass(rage::grcRenderTarget* renderTarget, const OutlineDraw* begin, const OutlineDraw* end)
{
	static int last;
	static int lastZ;
	static int lastBlend;
	static int lastBucket;
	uintptr_t a = reinterpret_cast<uintptr_t>(renderTarget), b = 0;

	EnqueueGenericDrawCommand([](uintptr_t renderTarget, uintptr_t)
	{
		rage::grcTextureFactory::getInstance()->PushRenderTarget(nullptr, reinterpret_cast<rage::grcRenderTarget*>(renderTarget), nullptr, 0, true, 0);
		ClearRenderTarget(true, 0, false, 0.0f, false, 0);
	},
	&a, &b);

	// no decals, they lie on other geometry
	for (int bucket : { 0, 1, 3 })
	{
		a = bucket;

		EnqueueGenericDrawCommand([](uintptr_t bucket, uintptr_t)
		{
			lastZ = GetDepthStencilState();
			SetDepthStencilState(GetStockStateIdentifier(DepthStencilStateNoDepth));

			lastBlend = GetBlendState();
			SetBlendState(GetStockStateIdentifier(BlendStateDefault));

			last = *currentShader;

			// like DC_SetBucketAndRenderMode, but keeps the sub bucket mask and render mode
			lastBucket = *g_currentDrawBucket;
			*g_currentDrawBucket = bucket;
		},
		&a, &b);

		int technique = -1;

		for (auto draw = begin; draw != end; ++draw)
		{
			if (draw->technique != technique)
			{
				technique = draw->technique;
				b = technique;

				EnqueueGenericDrawCommand([](uintptr_t, uintptr_t technique)
				{
					*currentShader = int(technique);
				},
				&a, &b);
			}

			uint8_t meh[64] = { 0, 1, 0 };

			if (draw->skeletonSlot)
			{
				void* skeleton = *draw->skeletonSlot;
				*draw->skeletonSlot = draw->skeleton;

				draw->drawHandler->Draw(draw->entity, &meh);

				*draw->skeletonSlot = skeleton;
			}
			else
			{
				draw->drawHandler->Draw(draw->entity, &meh);
			}

			// before the next technique or state change
			_flushDrawListPrototype(false);
		}

		EnqueueGenericDrawCommand([](uintptr_t, uintptr_t)
		{
			*currentShader = last;
			*g_currentDrawBucket = lastBucket;

			SetDepthStencilState(lastZ);
			SetBlendState(lastBlend);
		},
		&a, &b);
	}

	EnqueueGenericDrawCommand([](uintptr_t, uintptr_t)
	{
		rage::grcTextureFactory::getInstance()->PopRenderTarget(nullptr, nullptr);
	},
	&a, &b);
}

// read on the render thread
static std::array<std::deque<OutlinePass>, kBoneBufferFrames> g_outlinePasses;

static void EnqueueOutlinePass(const OutlinePass& pass)
{
	auto& passes = g_outlinePasses[g_outlineFrame % kBoneBufferFrames];
	passes.push_back(pass);

	uintptr_t a = reinterpret_cast<uintptr_t>(&passes.back()), b = 0;

	EnqueueGenericDrawCommand([](uintptr_t passAddress, uintptr_t)
	{
		auto pass = reinterpret_cast<const OutlinePass*>(passAddress);
		g_renderers[pass->renderer]->DrawScreenSpace(pass->mask, CRGBA::FromARGB(pass->color), pass->rect);
	},
	&a, &b);
}

static OutlineRect GetDrawsRect(const OutlineDraw* begin, const OutlineDraw* end)
{
	OutlineRect rect = kEmptyRect;

	for (auto draw = begin; draw != end; ++draw)
	{
		rect.Add(draw->rect);
	}

	return rect;
}

static InitFunction initFunctionBuffers([]()
{
	OnSetUpRenderBuffers.Connect([](int w, int h)
	{
		maskRenderTarget = CreateRenderTarget(0, "outlineMaskRT", 3, w, h, 32, nullptr, true, maskRenderTarget);
		groupRenderTarget = CreateRenderTarget(0, "outlineGroupRT", 3, w, h, 32, nullptr, true, groupRenderTarget);
		tempRenderTarget = CreateRenderTarget(0, "outlineTempRT", 3, w, h, 32, nullptr, true, tempRenderTarget);
	});

	OnDrawSceneEnd.Connect([]()
	{
		g_outlineFrame++;
		FreeRetiredBoneBuffers();
		g_outlinePasses[g_outlineFrame % kBoneBufferFrames].clear();

		if (outlineEntities.empty())
		{
			return;
		}

		static auto init = ([]()
		{
			for (auto renderer : g_renderers)
			{
				renderer->Init();
			}

			return true;
		})();

		auto renderer = GetRenderer();

		if (!renderer)
		{
			return;
		}

		const size_t rendererIndex = std::find(g_renderers.begin(), g_renderers.end(), renderer) - g_renderers.begin();
		const bool entityColors = renderer->SupportsEntityColors();

		static std::vector<OutlineDraw> draws, unionDraws;
		static std::vector<uint32_t> boneColors;
		draws.clear();
		unionDraws.clear();

		const int defaultTechnique = _getTechniqueDrawName(g_shaderTechniqueGroupId.empty() ? DEFAULT_SHADER_TECHNIQUE_GROUP : g_shaderTechniqueGroupId.c_str());
		const int pedTechnique = g_shaderTechniqueGroupId.empty() ? _getTechniqueDrawName(PED_SHADER_TECHNIQUE_GROUP) : defaultTechnique;

		for (auto ent : outlineEntities)
		{
			if (!ent)
			{
				continue;
			}

			auto sentinel = ent->GetExtension<OutlineSentinelExtension>();
			auto drawHandler = GetDrawHandler(ent);

			// support smooth transition of outlined dummy to instantiated
			if (auto ext = ent->GetExtension<InstantiatedObjectRefExtension>())
			{
				if (auto instantiatedEntity = ext->GetObjectRef())
				{
					if (auto newDrawHandler = GetDrawHandler(instantiatedEntity))
					{
						drawHandler = newDrawHandler;
						ent = instantiatedEntity;
					}
				}
			}

			if (!drawHandler)
			{
				continue;
			}

			const int technique = ent->IsOfType<CPed>() ? pedTechnique : defaultTechnique;
			const CRGBA color = entityColors && sentinel && sentinel->GetColor().alpha ? sentinel->GetColor() : outlineColor;

			const auto rect = GetOutlineScreenRect(ent);

			if (!sentinel || sentinel->GetBones().empty())
			{
				draws.push_back({ ent, drawHandler, nullptr, nullptr, technique, color.AsARGB(), rect });
				unionDraws.push_back(draws.back());
				continue;
			}

			auto skeletonSlot = GetEntitySkeletonSlot(ent);
			auto skeleton = skeletonSlot ? static_cast<SkeletonLayout*>(*skeletonSlot) : nullptr;

			if (!skeleton || !skeleton->objects || skeleton->numBones == 0 || skeleton->numBones > kMaxOutlineBones)
			{
				continue;
			}

			const int16_t* parents = GetValidParentIndices(skeleton);
			int16_t boneGroups[kMaxOutlineBones];
			int16_t firstChild[kMaxOutlineBones];
			int16_t nextSibling[kMaxOutlineBones];

			AssignOutlineBones(skeleton->numBones, parents, sentinel->GetBones(), color, entityColors, boneGroups, boneColors);

			if (boneColors.empty())
			{
				continue;
			}

			if (parents)
			{
				BuildBoneChildren(skeleton->numBones, parents, firstChild, nextSibling);
			}

			auto& buffers = sentinel->GetBoneBuffers();

			for (size_t group = 0; group < boneColors.size(); group++)
			{
				if (buffers.groups.size() <= group)
				{
					buffers.groups.emplace_back();
				}

				auto standIn = BuildOutlineSkeleton(skeleton, parents, firstChild, nextSibling, boneGroups, int16_t(group), buffers.groups[group]);
				draws.push_back({ ent, drawHandler, skeletonSlot, standIn, technique, boneColors[group], rect });
			}

			// the union mask draws the entity once, not once per color
			auto unionSkeleton = boneColors.size() == 1 ? draws.back().skeleton : BuildOutlineSkeleton(skeleton, parents, firstChild, nextSibling, boneGroups, kAllGroups, buffers.all);
			unionDraws.push_back({ ent, drawHandler, skeletonSlot, unionSkeleton, technique, 0, rect });
		}

		if (draws.empty())
		{
			return;
		}

		std::sort(draws.begin(), draws.end(), [](const OutlineDraw& left, const OutlineDraw& right)
		{
			return std::tie(left.color, left.technique) < std::tie(right.color, right.technique);
		});

		const auto begin = draws.data();
		const auto end = begin + draws.size();

		if (begin->color == end[-1].color)
		{
			EnqueueMaskPass(maskRenderTarget, begin, end);
			EnqueueOutlinePass({ maskRenderTarget, rendererIndex, begin->color, GetDrawsRect(begin, end) });
			return;
		}

		std::sort(unionDraws.begin(), unionDraws.end(), [](const OutlineDraw& left, const OutlineDraw& right)
		{
			return left.technique < right.technique;
		});

		// the outline is never drawn over an outlined entity, whatever its color
		EnqueueMaskPass(maskRenderTarget, unionDraws.data(), unionDraws.data() + unionDraws.size());

		for (auto group = begin; group != end;)
		{
			auto groupEnd = std::find_if(group, end, [group](const OutlineDraw& draw)
			{
				return draw.color != group->color;
			});

			EnqueueMaskPass(groupRenderTarget, group, groupEnd);
			EnqueueOutlinePass({ groupRenderTarget, rendererIndex, group->color, GetDrawsRect(group, groupEnd) });

			group = groupEnd;
		}
	});
});


static HookFunction hookFunction([]()
{
	// 1604: 0x141D8C6BC
	currentShader = hook::get_address<int*>(hook::get_pattern("85 C9 75 13 8B 05 ? ? ? ? C6", 6));

	// rage::dlDrawListMgr::m_rtBucket, 1604: 0x142DD9C6C
	g_currentDrawBucket = hook::get_address<int*>(hook::get_pattern("4C 8B E9 8B 0D ? ? ? ? 89 44 24 74 B8 01", 5));

	{
		auto code = hook::pattern("48 8B 03 48 8B CB FF 50 ? 48 85 C0 74 ? 48 8B 50 ? 48 85 D2 74 ? 48 83 78 ? 00 74 ? 48 8B 92 ? ? ? ? EB ? 48 8B 53 ? 48 85 D2 74 ? 48 8B 52").count_hint(4).get(0).get<hook::FlexStruct>();

		g_skeletonOffsets = {
			code->Get<int8_t>(8),
			code->Get<int8_t>(17),
			code->Get<int8_t>(26),
			code->Get<int32_t>(33),
			code->Get<int8_t>(42),
			code->Get<int8_t>(51),
		};
	}
});

static CRGBA GetColorArguments(fx::ScriptContext& context, int first)
{
	return CRGBA(
		uint8_t(std::clamp(context.GetArgument<int>(first), 0, 255)),
		uint8_t(std::clamp(context.GetArgument<int>(first + 1), 0, 255)),
		uint8_t(std::clamp(context.GetArgument<int>(first + 2), 0, 255)),
		uint8_t(std::clamp(context.GetArgument<int>(first + 3), 0, 255)));
}

static InitFunction initFunctionScriptBind([]()
{
	fx::ScriptEngine::RegisterNativeHandler("SET_ENTITY_DRAW_OUTLINE_COLOR", [](fx::ScriptContext& context)
	{
		outlineColor = GetColorArguments(context, 0);
		g_outlineColorOwner = GetCurrentResource();
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_ENTITY_DRAW_OUTLINE_ENTITY_COLOR", [](fx::ScriptContext& context)
	{
		fwEntity* entity = rage::fwScriptGuid::GetBaseFromGuid(context.GetArgument<int>(0));

		if (!entity)
		{
			return;
		}

		GetOrAddOutlineSentinel(entity)->SetColor(GetColorArguments(context, 1));
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_ENTITY_DRAW_OUTLINE_SHADER", [](fx::ScriptContext& context)
	{
		int shader = std::clamp(context.GetArgument<int>(0), 0, (int)(g_renderers.size() - 1));

		g_renderer = shader;
		g_outlineShaderOwner = GetCurrentResource();
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_ENTITY_DRAW_OUTLINE", [](fx::ScriptContext& context)
	{
		int entityHandle = context.GetArgument<int>(0);
		bool outline = context.GetArgument<bool>(1);

		fwEntity* entity = rage::fwScriptGuid::GetBaseFromGuid(entityHandle);
		if (!entity)
		{
			return;
		}

		auto it = FindOutlineEntityByEntity(entity);

		if (outline)
		{
			auto outlineSentinel = GetOrAddOutlineSentinel(entity);
			outlineSentinel->SetOwner(GetCurrentResource());

			if (it == outlineEntities.end())
			{
				outlineSentinel->SetEntityRef(entity);

				outlineEntities.push_back(entity);
			}
		}
		else
		{
			if (it != outlineEntities.end())
			{
				if (auto ext = entity->GetExtension<OutlineSentinelExtension>())
				{
					ext->RemoveEntityRef();
				}

				outlineEntities.erase(it);
			}
		}
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_ENTITY_DRAW_OUTLINE_BONE", [](fx::ScriptContext& context)
	{
		fwEntity* entity = rage::fwScriptGuid::GetBaseFromGuid(context.GetArgument<int>(0));
		int boneIndex = context.GetArgument<int>(1);
		bool includeChildren = context.GetArgument<bool>(2);
		bool enabled = context.GetArgument<bool>(3);
		CRGBA color = GetColorArguments(context, 4);

		if (!entity || boneIndex < 0)
		{
			return;
		}

		if (auto outlineSentinel = enabled ? GetOrAddOutlineSentinel(entity) : entity->GetExtension<OutlineSentinelExtension>())
		{
			outlineSentinel->SetBone(boneIndex, includeChildren, enabled, color);
		}
	});

	fx::ScriptEngine::RegisterNativeHandler("CLEAR_ENTITY_DRAW_OUTLINE_BONES", [](fx::ScriptContext& context)
	{
		fwEntity* entity = rage::fwScriptGuid::GetBaseFromGuid(context.GetArgument<int>(0));

		if (!entity)
		{
			return;
		}

		if (auto outlineSentinel = entity->GetExtension<OutlineSentinelExtension>())
		{
			outlineSentinel->ClearBones();
		}
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE", [](fx::ScriptContext& context)
	{
		const char* techniqueGroupId = context.GetArgument<const char*>(0);
		if (!techniqueGroupId || !*techniqueGroupId)
		{
			return;
		}
		g_shaderTechniqueGroupId = techniqueGroupId;
		g_outlineTechniqueOwner = GetCurrentResource();
	});

	fx::ScriptEngine::RegisterNativeHandler("RESET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE", [](fx::ScriptContext& context)
	{
		g_shaderTechniqueGroupId.clear();
		g_outlineTechniqueOwner = nullptr;
	});

	fx::Resource::OnInitializeInstance.Connect([](fx::Resource* resource)
	{
		resource->OnStop.Connect([resource]()
		{
			for (auto it = outlineEntities.begin(); it != outlineEntities.end();)
			{
				auto ext = *it ? (*it)->GetExtension<OutlineSentinelExtension>() : nullptr;

				if (ext && ext->GetOwner() == resource)
				{
					ext->RemoveEntityRef();
					it = outlineEntities.erase(it);
				}
				else
				{
					++it;
				}
			}

			if (g_outlineColorOwner == resource)
			{
				outlineColor = DEFAULT_OUTLINE_COLOR;
				g_outlineColorOwner = nullptr;
			}

			if (g_outlineShaderOwner == resource)
			{
				g_renderer = 0;
				g_outlineShaderOwner = nullptr;
			}

			if (g_outlineTechniqueOwner == resource)
			{
				g_shaderTechniqueGroupId.clear();
				g_outlineTechniqueOwner = nullptr;
			}
		});
	});

	fx::ScriptEngine::RegisterNativeHandler("SET_ENTITY_MATRIX", [](fx::ScriptContext& context)
	{
		fwEntity* entity = rage::fwScriptGuid::GetBaseFromGuid(context.GetArgument<int>(0));
		if (!entity)
		{
			return;
		}

		int i = 1;

		auto addColumn = [&context, &i](Matrix4x4& m, int out)
		{
			for (int idx = 0; idx < 3; idx++)
			{
				((float*)&m)[out + idx] = context.GetArgument<float>(i++);
			}
		};

		Matrix4x4 newMat;
		newMat._44 = 1.0f;
		addColumn(newMat, 4);
		addColumn(newMat, 0);
		addColumn(newMat, 8);
		addColumn(newMat, 12);

		entity->UpdateTransform(newMat, true);

		// If dummy - update its real object, if available
		if (auto ext = entity->GetExtension<InstantiatedObjectRefExtension>())
		{
			if (auto instantiatedEntity = ext->GetObjectRef())
			{
				instantiatedEntity->UpdateTransform(newMat, true, true);
			}
		}
	});
});

#ifdef _DEBUG

#include <imgui.h>

#include <CoreConsole.h>
#include <ConsoleHost.h>
#include <Streaming.h>

static InitFunction initFunction([]()
{
	static bool cl_drawOutlinesDebugEnabled = false;

	static ConVar<bool> drawFps("cl_drawOutlinesDebug", ConVar_Archive, false, &cl_drawOutlinesDebugEnabled);

	ConHost::OnShouldDrawGui.Connect([](bool* should)
	{
		*should = *should || cl_drawOutlinesDebugEnabled;
	});

	ConHost::OnDrawGui.Connect([]()
	{
		if (!cl_drawOutlinesDebugEnabled)
		{
			return;
		}

		ImGui::SetNextWindowBgAlpha(0.0f);
		ImGui::SetNextWindowPos(ImVec2(ImGui::GetMainViewport()->Pos.x + 10, ImGui::GetMainViewport()->Pos.y + 150), 0, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

		if (ImGui::Begin("DrawOutlinesDebug", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::Text("%d outline entities", outlineEntities.size());
						
			for (auto ent : outlineEntities)
			{
				if (ent)
				{
					std::string name = fmt::sprintf("%x", ent->GetArchetype()->hash);

					ImGui::Text("0x%lx (%s):", (uint64_t)ent, name);

					if (auto ext = ent->GetExtension<InstantiatedObjectRefExtension>())
					{
						ImGui::Text("--> InstatiatedObjectRefExtension, ref (0x%lx) is valid: %d", (uint64_t)ext->GetObjectRef(), ext->GetObjectRef() != nullptr);
					}
					if (auto ext = ent->GetExtension<DummyObjectRefExtension>())
					{
						ImGui::Text("--> DummyObjectRefExtension, ref (0x%lx) is valid: %d", (uint64_t)ext->GetObjectRef(), ext->GetObjectRef() != nullptr);
					}
				}
				else
				{
					ImGui::Text("%lx (null): ref is null", (uint64_t)ent);
				}
			}
		}

		ImGui::PopStyleVar();
		ImGui::End();
	});

	static ConsoleCommand castProbe("castSelectionProbe", []()
	{
		if (!*g_viewportGame)
		{
			return;
		}

		const auto& io = ImGui::GetIO();

		float xp = io.MousePos.x - ImGui::GetMainViewport()->Pos.x;
		float yp = io.MousePos.y - ImGui::GetMainViewport()->Pos.y;

		auto entity = DoMouseHitTest(xp, yp, HitFlags{});
		if (entity)
		{
			outlineEntities = { entity };
		}
	});

	static ConsoleCommand castProbe2("castSelectionProbe", [](int entMask)
	{
		if (!*g_viewportGame)
		{
			return;
		}

		const auto& io = ImGui::GetIO();

		float xp = io.MousePos.x - ImGui::GetMainViewport()->Pos.x;
		float yp = io.MousePos.y - ImGui::GetMainViewport()->Pos.y;

		HitFlags flags;
		flags.entityTypeMask = entMask;

		auto entity = DoMouseHitTest(xp, yp, flags);
		if (entity)
		{
			outlineEntities = { entity };
		}
	});
});
#endif
