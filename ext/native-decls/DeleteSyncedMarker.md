---
ns: CFX
apiset: server
---
## DELETE_SYNCED_MARKER

```c
void DELETE_SYNCED_MARKER(int markerId);
```

Deletes a marker created with `CREATE_SYNCED_MARKER` and removes it from all clients. Players inside it do not get an exit event. Unknown ids are ignored.

## Parameters
* **markerId**: The marker id.
