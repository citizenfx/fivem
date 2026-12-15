---
ns: CFX
apiset: server
---
## SET_SYNCED_MARKER_COLOR

```c
void SET_SYNCED_MARKER_COLOR(int markerId, int red, int green, int blue, int alpha);
```

Changes the colour of a synced marker on all clients.

## Parameters
* **markerId**: The marker id.
* **red**: Red component, 0 to 255.
* **green**: Green component, 0 to 255.
* **blue**: Blue component, 0 to 255.
* **alpha**: Opacity, 0 to 255.
