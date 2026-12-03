# TAS frontend protocol v1

The game runs as its own process. A frontend provides a trusted TCP listener and launches
the interactive runtime with the listener details. A VM launcher can forward the same byte
stream from the guest to the frontend. Checkpoints contain copied values. Preview frames
contain pixels. GPU handles and guest memory stay in the runtime.

## Connect

Set these variables on the game process.

| Variable | Value |
| --- | --- |
| MHGU_TAS_INTERACTIVE | 1 |
| MHGU_TAS_FRONTEND_PORT | TCP listener port |
| MHGU_TAS_FRONTEND_TOKEN | Fresh 32-byte ASCII session token |
| MHGU_TAS_FRONTEND_HOST | Listener IPv4 address, 127.0.0.1 by default |

The SwiftUI launcher binds a random loopback port and generates a fresh token. The runtime
connects to it and sends the 11 ASCII bytes of **MHGUTAS1-UI**, followed by the 32 token
bytes. The frontend validates both before sending commands. A VM transport should preserve
the stream and use a local or otherwise trusted tunnel.

Each message has a one-byte kind, a four-byte unsigned big-endian payload size, and that
many payload bytes. The frontend sends one request at a time and reads its complete reply
before sending another. EOF requests orderly shutdown at a checkpoint. A session owns its
runtime process and holds one connection for its lifetime.

## Requests

| Kind | Command | Payload |
| --- | --- | --- |
| 1 | Read status and inspector | Empty |
| 2 | Fetch latest preview | Last received frame number, u64 big-endian. Send 0 initially. |
| 3 | Pause | Empty |
| 4 | Resume | Empty |
| 5 | Step | Count of frame-limiter intervals, u32 big-endian, greater than zero |
| 6 | Set live input | u16 button bits and four i16 sticks, all big-endian |
| 7 | Export input movie | Empty |
| 8 | Stop | Empty |

Input uses Switch Npad bits 0–15 and the stick order left X, left Y, right X, right Y.
Stick values span -32767 to 32767 with Y up. The latest packet becomes eligible at a
checkpoint. A step command latches that packet for the entire counted step. For explicit
input and stepping, send the input packet and wait for its acknowledgement before sending
the step. Scripted sessions take gameplay input from their movie.

Pause and resume acknowledgements confirm the command was accepted. Poll status to see
when execution reaches the requested state. Export is available while a live session is
paused after at least one interval. It contains all controller packets applied since boot,
so replay uses the same initial game save and TAS settings. The reply is capped at 64 MiB.

## Replies

| Kind | Meaning |
| --- | --- |
| 128 | Success, empty payload. Also used for a preview request with no newer frame. |
| 129 | Command rejected, UTF-8 explanation. |
| 130 | JSON session status and checkpoint inspection values. |
| 131 | Preview frame. |
| 132 | Binary MHGUTAS1 input movie. |

Status includes the controller mode, current checkpoint, optional checkpoint limit (0 for
unlimited), pending command flag, live-input flag, export availability, selected buttons
and sticks, and the last inspection snapshot. The snapshot has its own checkpoint index
and virtual tick so the frontend can label the values precisely. Unavailable fields
serialize as null. The inspector uses the read-only checkpoint values also used in
diagnostic traces.

A preview starts with the presented frame number (u64), width (u32), and height (u32), in
big-endian order, then a one-byte channel order (0 for RGBA, 1 for BGRA). The remaining
payload is a packed four-byte-per-pixel image in top-to-bottom row order, up to 960 pixels
wide. Continuous play samples previews at a target of 30 fps. Counted steps publish completed
presentation frames.
The frontend displays the latest frame it received, including during a pause.
