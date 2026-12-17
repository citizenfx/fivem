---
ns: CFX
apiset: client
game: gta5
---

## GET_SURFACE_MATERIAL_FLOAT

```c
float GET_SURFACE_MATERIAL_FLOAT(int materialIndex, char* fieldName);
```

Returns the current value of a surface material field, including any active override.

## Parameters

* **materialIndex**: The material index returned by `GET_VEHICLE_WHEEL_SURFACE_MATERIAL`.
* **fieldName**: The field name from `materials.dat`. See `SET_SURFACE_MATERIAL_FLOAT` for supported fields.

## Return value

The field value, or `0.0` if unavailable.

## Examples

```lua
local material = GetVehicleWheelSurfaceMaterial(vehicle, 0)
local grip = GetSurfaceMaterialFloat(material, 'TYRE_GRIP')
```
