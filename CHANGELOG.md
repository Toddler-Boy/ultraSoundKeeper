# Changelog

## 1.3.0 (2026-12-21)

- ultraSoundKeeper keeps itself up to date: once a day it checks GitHub for a new release, installs it and restarts. "Check for updates" in the right-click menu does it right away

## 1.2.0 (2026-12-13)

- With spatial sound on (Dolby Atmos or DTS:X for home theater), all sound used to drop out for a second whenever a mouse, keyboard or gamepad connected or disconnected. This no longer happens while ultraSoundKeeper runs
- New option "Keep spatial sound active": the receiver stays in Atmos or DTS:X all the time, not only while a game plays, so it no longer switches formats and levels between apps

## 1.1.0 (2026-10-25)

- The right-click menu follows the dark taskbar theme

## 1.0.0 (2026-10-24)

First release. Started from Sound Keeper 1.3.6, rewritten from the ground up.

- Tray icon with a right-click menu: stream mode, frequency, volume, outputs, sleep conditions, pause, start with Windows
- Settings are stored in the registry and take effect at once; the exe name means nothing
- Silence is the default stream, Fluctuate is one click away
- Event-driven WASAPI with the engine's smallest buffer instead of a timer and a one second buffer
- Volume ramps over 10 ms between values, frequency changes keep the phase, the noise source runs continuously
- Windows 11, 64-bit only, no C runtime, about 19 KB
