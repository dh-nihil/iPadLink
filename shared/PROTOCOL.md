# iPadLink Wire Protocol Specification (v1)

iPadLink uses a single binary, **little-endian**, framed TCP protocol carried over Apple's `usbmuxd` USB-C tunnel (`127.0.0.1:27015` on Windows).

## Ports & Mutual Exclusion
- **Port `28490`** (`usbmuxd` byte-swapped `PortNumber`: `19055`): **Mod 1 — Windows → iPad** (Main iPadOS app `iPadLink`). Carries host HEVC/H.264 video frames, settings sync, and returns Apple Pencil (`PT_PEN`), touch, and gesture actions.
- **Port `28491`** (`usbmuxd` byte-swapped `PortNumber`: `19311`): **Mod 2 — iPad → Windows** (ReplayKit Broadcast Upload Extension `iPadLinkBroadcast`). Carries iPad screen HEVC video frames and 48 kHz stereo 16-bit LE PCM app audio.
- Only one mode is active at a time on the Windows host. Switching to Mod 2 cleanly removes the Parsec VDD virtual monitor and opens the D3D11 viewer window; switching to Mod 1 closes the viewer and restores the virtual monitor.

> **Important `usbmuxd` note:** Apple's `Connect` XML plist requires `PortNumber` in **network byte order** (`htons(port)`), while the 16-byte `usbmuxd` message header itself is little-endian `{uint32 length, uint32 version=1, uint32 messageType=8, uint32 tag}`.

## Packet Framing

Every message starts with a fixed **16-byte little-endian** header:

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 4 | `magic` | Always `0x49504C4B` (`"IPLK"` LE) |
| 4 | 2 | `type` | `PacketType` enum value |
| 6 | 2 | `flags` | Bitmask of `PacketFlags` |
| 8 | 4 | `payloadSize` | Payload length in bytes (max `16 MiB`) |
| 12 | 4 | `seq` | Monotonic sender sequence number |

Parsers validate `magic == 0x49504C4B` and `payloadSize <= 16 * 1024 * 1024` before allocating or reading payload bytes.

### `PacketType`
| Value | Name | Direction | Description |
|-------|------|-----------|-------------|
| `0x0001` | `Hello` | Both | Endpoint capabilities, native display dimensions, role |
| `0x0002` | `VideoConfig` | Video Sender → Receiver | Codec parameters (SPS/PPS[/VPS] in Annex-B) |
| `0x0003` | `VideoFrame` | Video Sender → Receiver | Encoded frame in Annex-B format |
| `0x0004` | `AudioFrame` | iPad Broadcast → Win | Uncompressed stereo 16-bit LE PCM audio |
| `0x0010` | `InputPen` | iPad → Win | Apple Pencil hover/contact/pressure/tilt/roll |
| `0x0011` | `InputTouch` | iPad → Win | Finger tap, drag, 2-finger scroll, pinch zoom |
| `0x0012` | `InputPencilAction` | iPad → Win | Double-tap or Apple Pencil Pro squeeze |
| `0x0020` | `SettingsSync` | Both | Quality preset, codec, input mode, locks |
| `0x0030` | `RequestIdr` | Video Receiver → Sender | Immediate IDR keyframe request |
| `0x0040` | `Ping` | Both | Latency probe (monotonic timestamp in µs) |
| `0x0041` | `Pong` | Both | Echoed timestamp from `Ping` |

### `PacketFlags`
| Bit | Name | Meaning |
|-----|------|---------|
| `0x0001` | `FlagKeyframe` | Video frame is an IDR / sync frame |
| `0x0002` | `FlagConfigIncluded` | Video frame payload starts with inline parameter sets |
| `0x0004` | `FlagCodecHevc` | Payload uses HEVC (H.265) |
| `0x0008` | `FlagCodecH264` | Payload uses H.264 (AVC) |
| `0x0010` | `FlagPortrait` | Video source orientation is currently portrait |

## Payload Schemas (All Little-Endian)

### `HelloPayload` (`0x0001`) — 48 bytes
| Offset | Size | Field |
|--------|------|-------|
| 0 | 2 | `version` (`1`) |
| 2 | 1 | `role` (`1`=WindowsHost, `2`=iPadDisplay, `3`=iPadBroadcast) |
| 3 | 1 | `preferredCodec` (`1`=HEVC, `2`=H264) |
| 4 | 4 | `nativeWidth` (physical pixels) |
| 8 | 4 | `nativeHeight` (physical pixels) |
| 12 | 2 | `refreshHz` (`60`) |
| 14 | 1 | `supportsHevc` (0/1) |
| 15 | 1 | `supportsPencilPro` (0/1) |
| 16 | 32 | `deviceName` (UTF-8, NUL-padded) |

### `VideoConfigPayload` (`0x0002`) — 16 bytes + `extraData`
| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | `codec` (`1`=HEVC, `2`=H264) |
| 1 | 1 | `reserved0` |
| 2 | 2 | `fps` |
| 4 | 4 | `width` |
| 8 | 4 | `height` |
| 12 | 4 | `extraDataSize` |
| 16 | `extraDataSize` | Annex-B parameter sets (`VPS+SPS+PPS` for HEVC, `SPS+PPS` for H.264) |

### `VideoFrameHeader` (`0x0003`) — 20 bytes + Annex-B NALUs
| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | `ptsUs` (presentation timestamp, microseconds) |
| 8 | 4 | `width` |
| 12 | 4 | `height` |
| 16 | 1 | `codec` (`1`=HEVC, `2`=H264) |
| 17 | 1 | `orientation` (`0`=Landscape, `1`=Portrait) |
| 18 | 2 | `reserved` |
| 20 | N | Annex-B start-code (`00 00 00 01`) delimited bitstream |

### `AudioFrameHeader` (`0x0004`) — 16 bytes + PCM bytes
| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | `ptsUs` |
| 8 | 4 | `sampleRate` (default `48000`) |
| 12 | 2 | `channels` (default `2`) |
| 14 | 2 | `bitsPerSample` (default `16`, signed LE interleaved) |
| 16 | N | PCM sample bytes |

### `InputPenPayload` (`0x0010`) — 20 bytes
| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `normX` (`float32`, `[0, 1]`) |
| 4 | 4 | `normY` (`float32`, `[0, 1]`) |
| 8 | 2 | `pressure` (`uint16`, `0..1024`) |
| 10 | 2 | `tiltX` (`int16`, `-90..90` deg) |
| 12 | 2 | `tiltY` (`int16`, `-90..90` deg) |
| 14 | 2 | `rotation` (`uint16`, `0..359` deg barrel roll) |
| 16 | 1 | `phase` (`0`=Hover, `1`=Down, `2`=Move, `3`=Up, `4`=Leave, `5`=Cancel) |
| 17 | 1 | `flags` (`0x01`=Eraser, `0x02`=BarrelBtn, `0x04`=Inverted, `0x08`=InRange) |
| 18 | 2 | `reserved` |

### `InputTouchPayload` (`0x0011`) — 20 bytes
| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `normX` (`float32`, `[0, 1]`) |
| 4 | 4 | `normY` (`float32`, `[0, 1]`) |
| 8 | 4 | `deltaX` (`float32`, scroll/pan delta) |
| 12 | 4 | `deltaY` (`float32`, scroll/pinch delta) |
| 16 | 1 | `gesture` (`0`=TapDown, `1`=TapMove, `2`=TapUp, `3`=RightClick, `4`=Scroll, `5`=PinchZoom) |
| 17 | 1 | `pointerCount` |
| 18 | 2 | `reserved` |

### `InputPencilActionPayload` (`0x0012`) — 4 bytes
| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | `action` (`1`=DoubleTap, `2`=Squeeze) |
| 1 | 1 | `state` (`0`=Began/Trigger, `1`=Ended) |
| 2 | 2 | `reserved` |

### `SettingsSyncPayload` (`0x0020`) — 12 bytes
| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | `qualityPreset` (`0`=Retina, `1`=Balanced, `2`=Fast) |
| 1 | 1 | `codec` (`1`=HEVC, `2`=H264) |
| 2 | 1 | `inputMode` (`0`=WindowsInk, `1`=Mouse) |
| 3 | 1 | `squeezeAction` (`0`=RightClick, `1`=UndoCtrlZ, `2`=ToggleEraser) |
| 4 | 1 | `orientationLock` (`0`=Landscape, `1`=Auto, `2`=Portrait) |
| 5 | 1 | `pencilOnlyLock` (0/1) |
| 6 | 1 | `showHud` (0/1) |
| 7 | 1 | `reserved` |
| 8 | 4 | `bitrateKbps` |

### `PingPongPayload` (`0x0040`, `0x0041`) — 8 bytes
| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | `timestampUs` (`uint64`) |

## Latency & Backpressure Discipline
- **Mod 1 (Win → iPad)**: Bounded 1-frame sender queue. Static frames are not re-encoded continuously. On reconnect or decoder error, receiver sends `RequestIdr` and encoder forces an IDR frame with inline VPS/SPS/PPS headers.
- **Mod 2 (iPad → Win)**: Broadcast extension enforces strict jetsam safety (<50 MB RAM) by dropping incoming `CVPixelBuffer`s whenever an encode/send is already in flight.
