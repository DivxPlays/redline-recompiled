# Trigger Rumble (Xbox Impulse Triggers) — Fix

## Problem

Nach dem 0.4-Update funktioniert der Trigger Rumble (Impuls-Trigger der Xbox-Controller) nicht mehr.
`SDL_RumbleGamepadTriggers()` gibt unter Windows mit dem XInput-Backend zurück:

```
That operation is not supported
```

XInput auf Windows kennt keine Trigger-Rumble-Funktion — weder für Xbox One noch für Xbox Series X|S. SDL3 nutzt unter Windows standardmäßig XInput als Gamepad-Backend.

## Ursache

Zwischen der inoffiziellen 0.3.1 (Commit-Stash vom 15.12.2026) und dem offiziellen 0.4-Release ging die SDL-Hint-Konfiguration verloren, die Windows.Gaming.Input (WGI) als Backend aktiviert.

Der ursprüngliche Stash enthielt in `runtime/hle_xinput.c`, Funktion `sdl_thread()`:

```c
SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "1");        /* WGI: Windows.Gaming.Input */
SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");       /* XInput deaktivieren */
```

Beide Hints müssen **zusammen** gesetzt werden:
- `SDL_HINT_JOYSTICK_WGI="1"` aktiviert die Windows.Gaming.Input-API, die Impuls-Trigger-Rumble auf Xbox-Controllern unterstützt.
- `SDL_HINT_XINPUT_ENABLED="0"` deaktiviert das XInput-Backend (das keine Trigger Rumble kann).

Wird nur `SDL_HINT_XINPUT_ENABLED="0"` gesetzt (ohne WGI), hat SDL überhaupt kein Gamepad-Backend mehr und der Controller wird nicht erkannt.

## Änderung

**Datei:** `runtime/hle_xinput.c`, Funktion `sdl_thread()`, vor `SDL_Init(SDL_INIT_GAMEPAD)`

```c
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); /* the window belongs to another thread */
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "1"); /* WGI exposes Xbox One impulse trigger rumble on Windows */
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0"); /* disable XInput: no trigger rumble support */
    wheel_start();
```

## Hinweis

Die `SDL3.dll` ist zwischen 0.3 und 0.4 bitwise identisch — der Unterschied liegt ausschließlich in den SDL-Hints vor der Initialisierung, nicht in der SDL-Bibliothek selbst.

## Test

Physisch getestet mit Xbox Series X Controller — Trigger Rumble funktioniert wieder wie unter 0.3.1.
