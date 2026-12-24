# patches/granite/

Our fixes to [Granite](https://github.com/Themaister/Granite) (MIT), the
Vulkan layer under paraLLEl-GS and the native renderer. CMake downloads it at
a pinned commit into the build folder; the `CMakeLists.txt` applies these
patches there, in order, at configure time (again when the set changes). Each
file starts with a header: what broke, why, the fix and how it was found.

| Patch | What | Found in |
|---|---|---|
| `0001-dynamic-blend-constants.patch` | the blend constants (the GS's FIX) are dynamic state: a fade no longer compiles a pipeline per step | findings/75 |
| `0002-hash-map-mixed-slots.patch` | the hash map's slot comes from a mixed hash: similar keys no longer make a table double to hundreds of MB | findings/75 |
