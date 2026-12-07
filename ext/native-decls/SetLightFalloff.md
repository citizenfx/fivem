---
ns: CFX
apiset: client
game: gta5
---

## SET_LIGHT_FALLOFF

```c
void SET_LIGHT_FALLOFF(float falloff);
```

Adjust the falloff parameter for an existing light, affecting how light intensity decreases over distance.

## Parameters

* **falloff**: A floating-point value determining the rate at which light intensity diminishes with distance (must be above 0; values of 0 or less will be clamped internally)
