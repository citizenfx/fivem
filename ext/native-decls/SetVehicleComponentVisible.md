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
This only affects rendering: collisions and physics are unchanged. While a component is hidden, bone position natives such as `GET_WORLD_POSITION_OF_ENTITY_BONE` may return the vehicle's position for it.

The state is local to this client and is lost when the vehicle stops existing locally, for example when it streams out.
To show the same components to every player, store the hidden component names in an entity state bag and apply them from a state bag change handler.
The handler also runs when the vehicle streams in for a player, so players who arrive later see the same state (see the second example).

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

Syncing the state to every player. On the server:

```lua
Entity(vehicle).state:set('hiddenComponents', { 'bonnet', 'wheel_lf' }, true)
```

On every client:

```lua
AddStateBagChangeHandler('hiddenComponents', nil, function(bagName, _, value)
    local vehicle = GetEntityFromStateBagName(bagName)

    if vehicle == 0 then
        return
    end

    ResetVehicleComponentsVisibility(vehicle)

    for _, name in ipairs(value or {}) do
        SetVehicleComponentVisible(vehicle, name, false)
    end
end)
```

## Parameters
* **vehicle**: The vehicle handle.
* **componentName**: The name of the component (bone), case-insensitive.
* **toggle**: `true` to show the component, `false` to hide it.

## Return value
`true` if the component exists on the vehicle, otherwise `false`.
