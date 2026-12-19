# Fonts

The launcher's fonts, built into `ben10_launcher` (launcher/cmake/embed_files.cmake),
so that the window looks the same on every PC. Both are free fonts under the
SIL Open Font License 1.1; their licence is next to them (`OFL.txt`) and they
are credited in [CREDITS.md](../../CREDITS.md).

| File | Font | Source | Changes |
|---|---|---|---|
| `inter/Inter-Regular.ttf`, `inter/Inter-SemiBold.ttf` | Inter 4.1, The Inter Project Authors | [rsms/inter](https://github.com/rsms/inter) release 4.1, `extras/ttf/` | subset to Latin letters (U+0020-024F) and punctuation with fontTools `pyftsubset`, to keep the launcher small |
| `space-grotesk/SpaceGrotesk-Bold.ttf` | Space Grotesk 2.0 Bold, The Space Grotesk Project Authors | [floriankarsten/space-grotesk](https://github.com/floriankarsten/space-grotesk), as packaged by Fontsource (`@fontsource/space-grotesk` 5.3.1, Latin subset) | converted from WOFF to TTF with fontTools; used for titles only |

Letters these fonts lack (a folder name in another script) come from the
system's Segoe UI on Windows.
