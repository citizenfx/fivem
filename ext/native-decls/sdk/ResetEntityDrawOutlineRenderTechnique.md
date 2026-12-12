---
ns: CFX
apiset: client
game: gta5
---

## RESET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE

```c
void RESET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE();
```

This function undoes changes made by [`SET_ENTITY_DRAW_OUTLINE_RENDER_TECHNIQUE`](#_0x68DFF2DD), restoring the original outline rendering behavior. By default, the render technique group is `waterreflectionalphaclip` for peds and `lightweight0` for every other entity.
