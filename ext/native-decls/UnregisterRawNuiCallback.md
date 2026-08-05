---
ns: CFX
apiset: client
---

## UNREGISTER_RAW_NUI_CALLBACK

```c
void UNREGISTER_RAW_NUI_CALLBACK(char* callbackType);
```

Will unregister and cleanup a registered NUI callback handler.

Use along side the REGISTER_RAW_NUI_CALLBACK native.

## Parameters

* **callbackType**: The callback type to target
