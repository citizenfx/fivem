---
ns: CFX
apiset: client
game: gta5
---

## SET_SURFACE_MATERIAL_FLOAT

```c
BOOL SET_SURFACE_MATERIAL_FLOAT(int materialIndex, char* fieldName, float value);
```

Overrides a floating-point property for all uses of this surface material on this client. The latest write wins. Stopping the owning resource or calling `RESET_SURFACE_MATERIAL_FLOAT` restores the previous active override or the original value. The change lasts only in memory.

## Parameters

* **materialIndex**: Zero-based materials.dat row index, as returned by `GET_VEHICLE_WHEEL_SURFACE_MATERIAL`.
* **fieldName**: Case-insensitive name of the field. Supported names are `RAGE_FRICTION`, `RAGE_ELASTICITY`, `DENSITY`, `TYRE_GRIP`, `WET_GRIP`, `TYRE_DRAG`, `TOP_SPEED_MULT`, `SOFTNESS` and `NOISINESS`.
* **value**: Finite number. Only `WET_GRIP` accepts negative values.

## Return value

True if the override was applied.

## Examples

```lua
-- DIRT_TRACK on GTA V build 3889. Use the same speed multiplier as tarmac.
local dirt = 35
SetSurfaceMaterialFloat(dirt, "TOP_SPEED_MULT", 1.0)
-- Optionally remove the additional rolling resistance on this surface.
SetSurfaceMaterialFloat(dirt, "TYRE_DRAG", 0.0)
```
