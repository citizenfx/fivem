---
ns: CFX
apiset: client
game: gta5
---
## IS_VEHICLE_COMPONENT_VISIBLE

```c
BOOL IS_VEHICLE_COMPONENT_VISIBLE(Vehicle vehicle, char* componentName);
```

Returns whether a vehicle component was hidden using [SET_VEHICLE_COMPONENT_VISIBLE](#_0x6B33E4CB).

This reflects the component's own state only: a component whose parent is hidden still returns `true`.

## Parameters
* **vehicle**: The vehicle handle.
* **componentName**: The name of the component (bone), case-insensitive.

## Return value
`false` if the component is hidden or does not exist on the vehicle, otherwise `true`.
