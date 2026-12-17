---
ns: CFX
apiset: client
game: gta5
---

## GET_VEHICLE_DEFORMATION_DATA

```c
object GET_VEHICLE_DEFORMATION_DATA(Vehicle vehicle);
```

Returns the bodywork deformation of a vehicle, as binary data that can be given to [SET_VEHICLE_DEFORMATION_DATA](#_0xB56EA4D4).

The data is the game's 128x128 deformation map with 3 signed bytes (x, y, z displacement) per texel and the damage level of each side, compressed with zlib. It usually takes a few kilobytes, which makes it suitable for a state bag.

## Parameters

* **vehicle**: The vehicle handle.

## Return value

The compressed deformation as binary data, which is empty if the bodywork is not deformed.
