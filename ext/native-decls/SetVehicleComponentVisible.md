---
ns: CFX
apiset: client
game: gta5
---
## SET_VEHICLE_COMPONENT_VISIBLE

```c
BOOL SET_VEHICLE_COMPONENT_VISIBLE(Vehicle vehicle, char* componentName, BOOL toggle);
```

Shows or hides a vehicle component (a bone of the vehicle's skeleton, such as `door_dside_f`, `bonnet` or `wheel_lf`).

Hiding a component also hides every component attached to it, for example hiding `door_dside_f` hides its window and handle too.
This only affects rendering: collisions, physics and bone positions are unchanged. The state is local to this client and is not synchronized.

Use [GET_VEHICLE_COMPONENTS](#_0x425C2FFD) to list the component names of a vehicle.

## Examples

```lua
local vehicle = GetVehiclePedIsIn(PlayerPedId(), false)

SetVehicleComponentVisible(vehicle, 'bonnet', false)

for _, name in ipairs(GetVehicleComponents(vehicle)) do
    if name:find('^door_') then
        SetVehicleComponentVisible(vehicle, name, false)
    end
end
```

## Parameters
* **vehicle**: The vehicle handle.
* **componentName**: The name of the component (bone), case-insensitive.
* **toggle**: `true` to show the component, `false` to hide it.

## Return value
`true` if the component exists on the vehicle, otherwise `false`.
