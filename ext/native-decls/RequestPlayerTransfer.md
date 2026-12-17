---
ns: CFX
apiset: server
---

## REQUEST_PLAYER_TRANSFER

```c
BOOL REQUEST_PLAYER_TRANSFER(char* playerSrc, char* target, char* message);
```

Asks a player to move to another server. The player sees a confirmation dialog naming this server, the target and the optional message, and only connects to the target if they accept.

When the player answers, the `playerTransferResponse` event is triggered on the server with `source` set to the player and the arguments `accepted` (boolean) and `target` (string). A player who accepts disconnects from this server and connects to the target, so `playerDropped` follows.

Only the latest request per player is kept: a new request replaces one that has not been answered yet. The target must be a server address (`ip:port`, a hostname or a `cfx.re/join/` link); requests with any other characters are ignored by the client.

## Parameters

* **playerSrc**: The player to transfer.
* **target**: The server to send the player to, for example `127.0.0.1:30121` or `cfx.re/join/abc123`.
* **message**: An optional message shown in the dialog, or `nil`.

## Return value

`true` if the request was sent, `false` if the player is not fully connected or the target or message is too long.

## Examples

```lua
RegisterCommand('sendtoevent', function(source)
    RequestPlayerTransfer(source, 'cfx.re/join/abc123', 'The race is starting on the event server.')
end, true)

AddEventHandler('playerTransferResponse', function(accepted, target)
    print(('%s %s the transfer to %s'):format(GetPlayerName(source), accepted and 'accepted' or 'declined', target))
end)
```
