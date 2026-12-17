---
ns: CFX
apiset: client
game: gta5
---
## IS_SCREENSHOT_READY

```c
BOOL IS_SCREENSHOT_READY(int handle);
```

Returns whether a screenshot is finished and can be read with [GET_SCREENSHOT_ENCODED](#_0x7B17DAC9).

This is also true for a failed capture, which reads as an empty string.

## Parameters
* **handle**: A handle from [TAKE_SCREENSHOT_ASYNC](#_0x5790C694) or [TAKE_SCREENSHOT_HUD_ASYNC](#_0x2CB97A8F).

## Return value
True once the screenshot is finished.
