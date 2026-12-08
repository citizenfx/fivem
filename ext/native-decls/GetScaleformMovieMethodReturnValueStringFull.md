---
ns: CFX
apiset: client
game: gta5
---
## GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING_FULL

```c
char* GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING_FULL(int method_return);
```

Returns the string a scaleform movie method returned, in full. [`GET_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_STRING`](#_0xE1E258829A885245) cuts it to 63 characters.

Call it once [`IS_SCALEFORM_MOVIE_METHOD_RETURN_VALUE_READY`](#_0x768FF8961BA904D6) returns true. Reading a return value frees it, so read each one with only one of the two natives.

## Parameters

* **method_return**: The return value ID from [`END_SCALEFORM_MOVIE_METHOD_RETURN_VALUE`](#_0xC50AA39A577AF886).

## Return value

The returned string, or an empty string if the return value is not a string or not ready.
