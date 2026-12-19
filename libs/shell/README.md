# Shell · game host services

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Display modes and frame pacing | [1](#1-host) `display_controller` · `fps_meter` |
| Device recovery and pending saves | [1](#1-host) `audio_host` · `save_queue<Request,N>` |

## 1. Host

- Link `shell` · `import shell;` · shared from Mojo
- Display · [Nangong](../nangong/README.md#1-window--displays) · [Aria](../aria/README.md) · title owns preferences and menu policy
- Audio · [Rio](../rio/README.md) · background recovery · title owns mixing policy
- Saves · coalesce pending requests · [Hoshino](../hoshino/README.md#4-durable-records--options) worker
