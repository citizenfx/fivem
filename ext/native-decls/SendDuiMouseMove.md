---
ns: CFX
apiset: client
---

## SEND_DUI_MOUSE_MOVE

```c
void SEND_DUI_MOUSE_MOVE(long duiObject, int x, int y);
```

Injects a 'mouse move' event for a DUI object. Coordinates are in browser space.

## Parameters

* **duiObject**: The DUI browser handle.
* **x**: The mouse X position.
* **y**: The mouse Y position.
