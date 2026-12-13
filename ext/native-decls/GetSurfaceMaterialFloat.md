---
ns: CFX
apiset: client
game: gta5
---

## GET_SURFACE_MATERIAL_FLOAT

```c
float GET_SURFACE_MATERIAL_FLOAT(int materialIndex, char* fieldName);
```

Reads a live floating-point property of a GTA V surface material on this client.

## Parameters

* **materialIndex**: Zero-based materials.dat row index, as returned by `GET_VEHICLE_WHEEL_SURFACE_MATERIAL`.
* **fieldName**: Case-insensitive name of the field. Supported names are `RAGE_FRICTION`, `RAGE_ELASTICITY`, `DENSITY`, `TYRE_GRIP`, `WET_GRIP`, `TYRE_DRAG`, `TOP_SPEED_MULT`, `SOFTNESS` and `NOISINESS`.

## Return value

The current value, or 0.0 if the material, field or game layout is unavailable.
