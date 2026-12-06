# Obel Mono, vendored

- Font: Obel Mono 1.004, by Typographic Systems (Cody Collier). Monospace for code and terminals, Latin and Cyrillic,
  box drawing, no ligatures. Used under its own name, unmodified.
- Licence: SIL Open Font License 1.1, no Reserved Font Name. The notice is `LICENSE-ObelMono.txt` (copied unchanged from
  `OFL.txt`) and stays with every copy of the fonts. Copyright 2026 The Obel Mono Project Authors (https://typographic.systems).
- Page: https://typographic.systems/obel-mono
- Downloaded 2026-12-06 (the owner approved it), into an empty scratch folder, nothing run from it:
  - https://typographic.systems/download/ObelMono-1.004-ttf.zip  (3.1 MB)
    sha256 `52F390BB181DB0A847D18EFE9FA9E79814A017379DD5B251AD456F549525021D`
  - https://typographic.systems/download/OFL.txt
    sha256 `6FD1D5747B4D6988D19B4B2B0456FB16D567A0B4E9C4EC8008FBE489478B343E`

## Files kept (the static faces; the other 14 weights and the two variable fonts are not used)

CUI's rasterizer (stb_truetype) does not apply variation axes, so the variable fonts would draw one weight only.

| File | sha256 |
|---|---|
| `ObelMono-Regular.ttf` | `0267e7c96126559dd6adaa161bd9c272b9b6075e3cccdf337d109f10bcdcdb2e` |
| `ObelMono-Bold.ttf` | `6a1598321994b869301dd1372decc83b6b1632af35c2de22d3fcec9d6f49fb2a` |
| `ObelMono-Italic.ttf` | `d544ca88ab19b6d6d5fe5d36df4cc52f746cc0b4c61a8478ddbd2577bedf073a` |
| `ObelMono-BoldItalic.ttf` | `d666ad212156a154e43c11260f2849ddb98c4c7ad04db6c7a88be349a36e439c` |

`tools/build_fonts.py` packs the four faces as raw DEFLATE into `src/cui_font_obel.c` (about 610 KB packed). The object
is linked only by an app that calls `cui_font_load_obel_mono` or `cui_font_use_obel_mono`; the font is unpacked the first
time it is asked for.
