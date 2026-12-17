---
ns: CFX
apiset: client
game: gta5
---

## SET_SURFACE_MATERIAL_FLOAT

```c
BOOL SET_SURFACE_MATERIAL_FLOAT(int materialIndex, char* fieldName, float value);
```

Overrides a surface material field for the entire client. The most recent override applies until its resource stops. The previous override or the original value then takes effect.

## Parameters

* **materialIndex**: The material index returned by `GET_VEHICLE_WHEEL_SURFACE_MATERIAL`.
* **fieldName**: One of `RAGE_FRICTION`, `RAGE_ELASTICITY`, `DENSITY`, `TYRE_GRIP`, `WET_GRIP`, `TYRE_DRAG`, `TOP_SPEED_MULT`, `SOFTNESS` or `NOISINESS` (case-insensitive).
* **value**: The new value. Only `WET_GRIP` accepts negative values.

## Return value

True if the override was applied.

## Examples

```lua
-- Use the same speed multiplier on dirt tracks as on tarmac.
SetSurfaceMaterialFloat(35, 'TOP_SPEED_MULT', 1.0)
```
