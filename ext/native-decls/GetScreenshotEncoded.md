---
ns: CFX
apiset: client
game: gta5
---
## GET_SCREENSHOT_ENCODED

```c
char* GET_SCREENSHOT_ENCODED(int handle);
```

Returns a finished screenshot as base64, in the format it was taken with. This releases the handle.

## Parameters
* **handle**: A handle from [TAKE_SCREENSHOT_ASYNC](#_0x5790C694) or [TAKE_SCREENSHOT_HUD_ASYNC](#_0x2CB97A8F).

## Return value
The base64-encoded image, or an empty string if the capture failed or isn't finished.
