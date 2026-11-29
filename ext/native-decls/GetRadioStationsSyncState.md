---
ns: CFX
apiset: client
game: gta5
---
## GET_RADIO_STATIONS_SYNC_STATE

```c
char* GET_RADIO_STATIONS_SYNC_STATE();
```

Returns the state of every radio station as a base64 string. Each station's state holds its current track, how far into that track it is, its recent track history and its random seed, packed the way the game packs them for a player joining a GTA Online session.

Pass the string to [SET_RADIO_STATIONS_SYNC_STATE](#_0xC940A150) on another client to make that client's stations play the same track at the same position.

## Return value
A base64 string with the state of every radio station.
