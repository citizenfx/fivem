---
ns: CFX
apiset: client
game: gta5
---

## SET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE

```c
void SET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE(char* techniqueGroup);
```

Sets the render technique for drawing an entity's outline. This function allows you to specify a technique group name to control how the entity's outline is rendered in the game.

The group is used for every outlined entity. A shader that doesn't have the group draws nothing, so the outline only covers the parts of the entity whose shaders have it:

* `lightweight0`: vehicles (body and wheels), objects and ped skin, but not ped clothing.
* `waterreflectionalphaclip`: peds, including clothing, and the wheels of vehicles but not their body.
* `unlit`: vehicle paint and glass only, so no wheels, interior or peds.

When no group is set, `waterreflectionalphaclip` is used for peds and `lightweight0` for every other entity. The group is reset when the resource that set it stops.

List of known technique group's:

```
alt0
alt1
alt2
alt3
alt4
alt5
alt6
alt7
alt8
blit
cube
default
geometry
imposter
imposterdeferred
lightweight0
lightweight0CutOut
lightweight0CutOutTint
lightweight0WaterRefractionAlpha
lightweight4
lightweight4CutOut
lightweight4CutOutTint
lightweight4WaterRefractionAlpha
lightweight8
lightweight8CutOut
lightweight8CutOutTint
lightweight8WaterRefractionAlpha
lightweightHighQuality0
lightweightHighQuality0CutOut
lightweightHighQuality0WaterRefractionAlpha
lightweightHighQuality4
lightweightHighQuality4CutOut
lightweightHighQuality4WaterRefractionAlpha
lightweightHighQuality8
lightweightHighQuality8CutOut
lightweightHighQuality8WaterRefractionAlpha
lightweightNoCapsule4
lightweightNoCapsule8
multilight
tessellate
ui
unlit
waterreflection
waterreflectionalphaclip
waterreflectionalphacliptint
wdcascade
```

## Parameters

* **techniqueGroup**: Technique group name.
