---
ns: CFX
apiset: client
game: gta5
---
## SET_RADIO_STATIONS_SYNC_STATE

```c
BOOL SET_RADIO_STATIONS_SYNC_STATE(char* state);
```

Applies a state that [GET_RADIO_STATIONS_SYNC_STATE](#_0x120D6DE6) returned on another client, so this client's radio stations play the same track at the same position.

The position is read when `GET_RADIO_STATIONS_SYNC_STATE` is called. Any time the state spends on its way here, such as a round trip through the server, leaves this client behind by that much.

## Parameters
* **state**: A string returned by `GET_RADIO_STATIONS_SYNC_STATE`.

## Return value
`false` if `state` is empty or malformed, otherwise `true`.

## Examples
```lua
-- on a client that is already playing: send its state to the server
TriggerServerEvent('radio:sendState', GetRadioStationsSyncState())

-- on the joining client: apply the state the server passed on
RegisterNetEvent('radio:applyState', function(state)
	SetRadioStationsSyncState(state)
end)
```
