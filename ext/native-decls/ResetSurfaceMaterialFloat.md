---
ns: CFX
apiset: client
game: gta5
---

## RESET_SURFACE_MATERIAL_FLOAT

```c
BOOL RESET_SURFACE_MATERIAL_FLOAT(int materialIndex, char* fieldName);
```

Removes only the calling resource’s override of this field. The most recent remaining override takes effect, or the original value if no others remain.

## Parameters

* **materialIndex**: Zero-based materials.dat row index, as returned by `GET_VEHICLE_WHEEL_SURFACE_MATERIAL`.
* **fieldName**: Case-insensitive name of the field. Supported names are `RAGE_FRICTION`, `RAGE_ELASTICITY`, `DENSITY`, `TYRE_GRIP`, `WET_GRIP`, `TYRE_DRAG`, `TOP_SPEED_MULT`, `SOFTNESS` and `NOISINESS`.

## Return value

True if the resource had an override and the field was updated.
