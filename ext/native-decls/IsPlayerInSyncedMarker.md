---
ns: CFX
apiset: server
---
## IS_PLAYER_IN_SYNCED_MARKER

```c
BOOL IS_PLAYER_IN_SYNCED_MARKER(char* playerSrc, int markerId);
```

Returns whether the player was inside the marker at the last hit check, which runs every 100 ms. Needs OneSync.

## Parameters
* **playerSrc**: The player to check.
* **markerId**: The marker id.

## Return value
`true` if the player is inside the marker.
