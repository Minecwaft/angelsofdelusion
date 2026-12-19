# miyu · 2D overlay toolkit over Aria and Nangong

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Frosted panel, blur behind panels | [1](#1-partitions) `:glass` `backdrop` · `blur_regions` |
| Widgets, text, shader mode | [1](#1-partitions) `:draw` `canvas` · `typeface` · `overlay_mode` |
| Mouse hits, sliders, scrollbars | [2](#2-title-contract) `pointer_map` |
| Display mode menu, keep/revert | [Nangong](../nangong/README.md#1-window--displays) `display_catalog` · `display_confirm` |

## 1. Partitions

| Partition | Contents |
|---|---|
| `:glass` | overlay `vertex`/`command` · `backdrop` targets · `panel` · `blur_regions` (dual-Kawase limited to the screen behind each panel) |
| `:draw` | `draw_list` (`rounded`, `quad`, `record`, `atlas`) · `overlay_mode` · `typeface` strikes + `measure` · `canvas` (`button`, `toggle`, `slider`, `label`, `dropdown`, `tab`) · `smooth_approach` |
| `:pointer` | `pointer_map<Command,Width,Height,Capacity>` · logical-canvas hit regions · click on release · held repeat · slider/scrollbar drags · `dropdown<Kind>` |
| `:overlay` | `overlay_renderer` · glass and resolve pipelines · endpoint label atlas |

- `draw_list` staging is heap-reserved once and never grows · `quad`/`rounded` contracts check remaining vertex/index room · `draw_list::atlas` is startup-only and allocates
- Shared from its first consumer (Mojo)

## 2. Title Contract

| Title supplies | Rule |
|---|---|
| Widget batches | `push_constants<Mode>` layout · `overlay_renderer::widgets` pipeline · `overlay_constants` for recording · `miyu.modes` supplies reflected GLSL constants |
| Command enum with `slider`, `scrollbar` | `using interface = miyu::pointer_map<command,640,448,48>;` · `paint.bind(mouse,20,40,200,32,command::slider,row)` maps canvas → logical units |
| Display record with `mode` (0 borderless, 1 windowed), `width`, `height` | read by `nangong::display_catalog<Options>`; save layout stays in the title |

Build · test: `cmake --build --preset miyu-tests` · `ctest --preset miyu`
