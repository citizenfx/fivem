---
ns: CFX
apiset: client
game: gta5
---

## SET_ENTITY_DRAW_OUTLINE_BONE

```c
void SET_ENTITY_DRAW_OUTLINE_BONE(Entity entity, int boneIndex, BOOL includeChildren, BOOL enabled, int red, int green, int blue, int alpha);
```

Restricts the outline of an entity to the given bone. Call it once per bone to outline several bones of the same entity; while at least one bone is set, only the geometry skinned to those bones is outlined.

The outline itself is still enabled with [`SET_ENTITY_DRAW_OUTLINE`](#_0x76180407). Disabling the outline also clears its bones.

Geometry that is only partly skinned to an outlined bone (around joints) is drawn shrunk towards the joint.

Each bone can have its own color. A bone with an alpha of `0` uses the color of the entity, see [`SET_ENTITY_DRAW_OUTLINE_ENTITY_COLOR`](#_0xF75AEB56), and the bones it includes as children use its color unless they are set themselves.

## Parameters

* **entity**: A valid entity handle.
* **boneIndex**: The bone index, as returned by [`GET_ENTITY_BONE_INDEX_BY_NAME`](#_0xFB71170B7E76ACBA) or [`GET_PED_BONE_INDEX`](#_0x3F428D08BE5AAE31).
* **includeChildren**: Whether the bones below this bone in the skeleton are outlined too, for example the whole arm from the upper arm bone. A ped's head is mostly skinned to its facial bones, so `SKEL_Head` needs it.
* **enabled**: `true` to add the bone, `false` to remove it.
* **red**: Red component of the bone color.
* **green**: Green component of the bone color.
* **blue**: Blue component of the bone color.
* **alpha**: Alpha component of the bone color, `0` to use the color of the entity.

## Examples

```lua
local ped = PlayerPedId()

-- outline the head (SKEL_Head) and everything attached to it in red
SetEntityDrawOutlineBone(ped, GetPedBoneIndex(ped, 31086), true, true, 255, 0, 0, 255)

-- and the right hand (SKEL_R_Hand) with the color of the entity
SetEntityDrawOutlineBone(ped, GetPedBoneIndex(ped, 57005), true, true, 0, 0, 0, 0)

SetEntityDrawOutline(ped, true)
```
