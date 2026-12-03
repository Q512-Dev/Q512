# Fonts embedded in q512-gui

The wallet window embeds two font families, compressed into
`src/wallet_gui/fonts/*.inc` with Dear ImGui's `binary_to_compressed_c`.

| Font | Files | License |
|---|---|---|
| Inter (Regular, SemiBold) by Rasmus Andersson | `inter_regular.inc`, `inter_semibold.inc` | SIL Open Font License 1.1, see `Inter-LICENSE.txt` |
| Cousine (Regular) by Steve Matteson, as shipped in Dear ImGui 1.91.5 `misc/fonts` | `cousine_regular.inc` | SIL Open Font License 1.1 (digitized data copyright 2010 Google Corporation), see https://openfontlicense.org |

Both fonts are used unmodified apart from the compression step.
