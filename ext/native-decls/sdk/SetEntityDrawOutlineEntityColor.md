---
ns: CFX
apiset: client
game: gta5
---

## SET_ENTITY_DRAW_OUTLINE_ENTITY_COLOR

```c
void SET_ENTITY_DRAW_OUTLINE_ENTITY_COLOR(Entity entity, int red, int green, int blue, int alpha);
```

Sets the outline color of a single entity, instead of the color set with [`SET_ENTITY_DRAW_OUTLINE_COLOR`](#_0xB41A56C2). Disabling the outline of the entity also resets its color.

Each different color visible at the same time draws the outlined entities once more, so keep the number of colors low.

Shader `2` of [`SET_ENTITY_DRAW_OUTLINE_SHADER`](#_0x5261A01A) always uses the global color.

## Parameters

* **entity**: A valid entity handle.
* **red**: Red component of color.
* **green**: Green component of color.
* **blue**: Blue component of color.
* **alpha**: Alpha component of color, ignored for shader `0`. `0` goes back to the global color.

## Examples

```lua
local vehicle = GetVehiclePedIsIn(PlayerPedId(), false)

SetEntityDrawOutline(vehicle, true)
SetEntityDrawOutlineEntityColor(vehicle, 255, 0, 0, 255)
```
