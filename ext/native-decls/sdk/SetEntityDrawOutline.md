---
ns: CFX
apiset: client
game: gta5
---

## SET_ENTITY_DRAW_OUTLINE

```c
void SET_ENTITY_DRAW_OUTLINE(Entity entity, BOOL enabled);
```

Draws an outline around a given entity. The outline is removed when the resource that enabled it stops.

Which parts of the entity are outlined depends on the render technique group, see [`SET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE`](#_0x68DFF2DD).

## Parameters

* **entity**: A valid entity handle.
* **enabled**: Whether or not to draw an outline.
