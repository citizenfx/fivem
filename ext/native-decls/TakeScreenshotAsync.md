---
ns: CFX
apiset: client
game: gta5
---
## TAKE_SCREENSHOT_ASYNC

```c
int TAKE_SCREENSHOT_ASYNC(int format, int quality);
```

Takes a screenshot of the game without the HUD or NUI. Poll the handle with [IS_SCREENSHOT_READY](#_0xB06AC310), then read it with [GET_SCREENSHOT_ENCODED](#_0x7B17DAC9).

The handle is only valid in the calling resource. A screenshot that isn't read within 30 seconds is discarded.

See [TAKE_SCREENSHOT_HUD_ASYNC](#_0x2CB97A8F) to include the HUD.

## Parameters
* **format**: `0` for WebP (default), `1` for JPEG, `2` for PNG.
* **quality**: From 20 to 100. Ignored for PNG.

## Return value
A screenshot handle, or `-1` if too many screenshots are pending.

## Examples

```lua
CreateThread(function()
    local handle <const> = TakeScreenshotAsync(0, 85)

    if handle == -1 then return end

    while not IsScreenshotReady(handle) do
        Wait(0)
    end

    local data <const> = GetScreenshotEncoded(handle)

    if data == '' then return end

    print('Screenshot captured: ' .. #data .. ' bytes')
end)
```

```js
setImmediate(() => {
    const handle = TakeScreenshotAsync(2, 0);

    if (handle === -1) return;

    const tick = setTick(() => {
        if (!IsScreenshotReady(handle)) return;

        clearTick(tick);

        const data = GetScreenshotEncoded(handle);

        if (data === '') return;

        console.log(`Screenshot captured: ${data.length} bytes`);
    });
});
```
