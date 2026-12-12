---
ns: CFX
apiset: client
game: gta5
---

## SET_ENTITY_DRAW_OUTLINE_COLOR

```c
void SET_ENTITY_DRAW_OUTLINE_COLOR(int red, int green, int blue, int alpha);
```

Sets color for entity outline. `255, 0, 255, 255` by default.

Entities and bones with their own color, set with [`SET_ENTITY_DRAW_OUTLINE_ENTITY_COLOR`](#_0xF75AEB56) or [`SET_ENTITY_DRAW_OUTLINE_BONE`](#_0x8A5103C6), don't use it.

## Parameters

* **red**: Red component of color.
* **green**: Green component of color.
* **blue**: Blue component of color.
* **alpha**: Alpha component of color, ignored for shader `0`.
