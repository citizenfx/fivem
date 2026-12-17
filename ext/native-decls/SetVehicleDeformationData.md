---
ns: CFX
apiset: client
game: gta5
---

## SET_VEHICLE_DEFORMATION_DATA

```c
BOOL SET_VEHICLE_DEFORMATION_DATA(Vehicle vehicle, char* data, int length);
```

Replaces the bodywork deformation of a vehicle with data from [GET_VEHICLE_DEFORMATION_DATA](#_0x51BEC221).

When used by the owner of a networked vehicle, other players get an approximation of the damage, as with any collision. Use the native on every client to show them the exact same deformation. The data only looks right on a vehicle of the same model.

## Parameters

* **vehicle**: The vehicle handle.
* **data**: The deformation data.
* **length**: The length of the data in bytes.

## Return value

Returns `true` if the deformation was applied, `false` if the data is not valid or if too many vehicles nearby are already deformed (the game supports 40 at once).

## Examples

```lua
local data = GetVehicleDeformationData(sourceVehicle)

if #data > 0 then
  SetVehicleDeformationData(targetVehicle, data, #data)
end
```
