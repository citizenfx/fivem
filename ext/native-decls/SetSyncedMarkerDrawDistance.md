---
ns: CFX
apiset: server
---
## SET_SYNCED_MARKER_DRAW_DISTANCE

```c
void SET_SYNCED_MARKER_DRAW_DISTANCE(int markerId, float distance);
```

Sets how close a player must be for their client to draw the marker. The default is 100. Hit events do not depend on it.

## Parameters
* **markerId**: The marker id.
* **distance**: The draw distance, greater than 0 and at most 1000.
