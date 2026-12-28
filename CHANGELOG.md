# Changelog

All notable changes to this project are documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project
adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.0.0] - 2026-12-27

### Added
- First public release.
- Zero-copy Media Foundation pipeline from capture device to the GPU Enhanced Video Renderer
  (DXVA / Direct3D) and the Streaming Audio Renderer, synchronized by the audio clock.
- Video capture device selection with optional audio input pairing.
- Encoder, resolution, frame rate, and aspect-ratio selection (Source, Stretch, 4:3, 16:9, 16:10, 21:9).
- Audio output device selection, volume, and mute.
- Adjustable video delay (0–1000 ms) to line up the picture with late audio, applied live.
- Low-latency mode.
- Access to the capture driver's hardware property pages.
- Borderless fullscreen with auto-hiding menu strip and cursor, always-on-top, and 50/100/200 % window sizes.
- Automatic reconnect on device hot-plug and across sleep/resume.
- Persistent settings in `%APPDATA%\SpeedyVid\settings.json` and a diagnostic log.
- Per-monitor DPI awareness (v2) and MMCSS "Playback" scheduling.

[1.0.0]: https://github.com/clharrysmith611/SpeedyVid/releases/tag/v1.0.0
