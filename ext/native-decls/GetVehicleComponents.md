---
ns: CFX
apiset: client
game: gta5
---
## GET_VEHICLE_COMPONENTS

```c
object GET_VEHICLE_COMPONENTS(Vehicle vehicle);
```

Returns the names of all components (skeleton bones) of a vehicle, in skeleton order.

The names can be passed to [SET_VEHICLE_COMPONENT_VISIBLE](#_0x6B33E4CB). The list is empty if the vehicle's model is not loaded yet.

## Parameters
* **vehicle**: The vehicle handle.

## Return value
A list of component names.
