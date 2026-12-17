---
ns: CFX
apiset: server
---
## CREATE_SYNCED_MARKER

```c
int CREATE_SYNCED_MARKER(int markerType, float x, float y, float z, float radius, float height, int red, int green, int blue, int alpha);
```

Creates a marker that every client draws without any client script, and that reports when players walk into it.

The marker is sent to all connected clients and to every client that joins later. Clients draw it with `DRAW_MARKER` while they are within its draw distance (100 units by default, see `SET_SYNCED_MARKER_DRAW_DISTANCE`).

The hit volume is a vertical cylinder with the given radius that starts at `z` and is `height` units tall. Ped coordinates are at the hip, so for a marker placed on the ground use a height of about 2.0.

When a player enters or leaves the volume, the server triggers `onSyncedMarkerEnter(markerId)` or `onSyncedMarkerExit(markerId)` with `source` set to the player. Server hit detection runs every 100 ms and needs OneSync. Each client also triggers `onClientSyncedMarkerEnter(markerId)` and `onClientSyncedMarkerExit(markerId)` locally for its own ped, every frame.

Markers belong to the resource that created them and are deleted when it stops. Deleting a marker does not trigger exit events. Markers are visible in every routing bucket.

## Parameters
* **markerType**: The marker type, 0 to 43, as used by `DRAW_MARKER`.
* **x**: The X coordinate of the marker's base.
* **y**: The Y coordinate of the marker's base.
* **z**: The Z coordinate of the marker's base.
* **radius**: The radius of the marker and its hit volume, greater than 0 and at most 1000.
* **height**: The height of the marker and its hit volume, greater than 0 and at most 1000.
* **red**: Red component, 0 to 255.
* **green**: Green component, 0 to 255.
* **blue**: Blue component, 0 to 255.
* **alpha**: Opacity, 0 to 255.

## Return value
The id of the new marker.

## Examples
```lua
local shop = CreateSyncedMarker(1, -1037.0, -2737.0, 19.2, 1.5, 2.0, 50, 150, 255, 120)

AddEventHandler('onSyncedMarkerEnter', function(markerId)
    if markerId == shop then
        print(('%s entered the shop marker'):format(GetPlayerName(source)))
    end
end)
```
