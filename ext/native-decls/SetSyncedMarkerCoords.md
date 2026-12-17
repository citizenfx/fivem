---
ns: CFX
apiset: server
---
## SET_SYNCED_MARKER_COORDS

```c
void SET_SYNCED_MARKER_COORDS(int markerId, float x, float y, float z);
```

Moves a synced marker and sends the new position to all clients. Enter and exit events for the new position are triggered on the next hit check.

## Parameters
* **markerId**: The marker id.
* **x**: The new X coordinate of the marker's base.
* **y**: The new Y coordinate of the marker's base.
* **z**: The new Z coordinate of the marker's base.
