# TAS frontend protocol v1

The game runs as its own process. A frontend provides a trusted TCP listener and launches
the interactive runtime with the listener details. Checkpoints contain copied values.
Preview frames contain pixels. GPU handles and guest memory stay in the runtime.

## Connect

Set these variables on the game process.

| Variable | Value |
| --- | --- |
| MHGU_TAS_INTERACTIVE | 1 |
| MHGU_TAS_FRONTEND_PORT | TCP listener port |
| MHGU_TAS_FRONTEND_TOKEN | Fresh 32-byte ASCII session token |
| MHGU_TAS_FRONTEND_HOST | Listener IPv4 address, 127.0.0.1 by default |

Set `MHGU_TAS_FRONTEND_CONNECT_TIMEOUT` to change how long TAS Studio waits
for the game to connect. The default is 15 seconds.

The SwiftUI launcher binds a random loopback port and generates a fresh token. The runtime
connects to it and sends the 11 ASCII bytes of **MHGUTAS1-UI**, followed by the 32 token
bytes. The frontend validates both before sending commands.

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
| 9 | Save state | UTF-8 absolute path, up to 4096 bytes. The path names the checkpoint file. |
| 13 | Record from the current native replay checkpoint | Empty |
| 16 | Queue or clear inline keyboard input | Prompt ID as u32 big-endian, one action byte (0 clear, 1 change, 2 confirm, 3 cancel), then up to 1,999 UTF-8 bytes without a terminator. Clear and cancel have no text. |

Input uses Switch Npad bits 0–15 and the stick order left X, left Y, right X, right Y.
Stick values span -32767 to 32767 with Y up. The latest packet becomes eligible at a
checkpoint. A step command latches that packet for the entire counted step. For explicit
input and stepping, send the input packet and wait for its acknowledgement before sending
the step. Scripted sessions take gameplay input from their movie.

The inspection field `keyboard` appears while the game's inline keyboard is open.
It gives the prompt `id`, current `text`, and `max_chars` (0 means the prompt specifies
no limit). A live session accepts command 16 for that prompt. Change and confirm carry
the entire replacement string. During a pause, the most recent action becomes eligible
on the next Step or Resume. Clear deselects the queued action at the same boundary.
The top-level status field `queuedKeyboard` gives the selected `prompt` and `action`
when one is queued. The game consumes the action at its next poll of that prompt.
A counted step applies the action at most once. Native savestates require the inline
keyboard to be closed.

Pause and resume acknowledgements confirm the command was accepted. Poll status to see
when execution reaches the requested state. Export is available while a live session is
paused after at least one interval. It contains all controller packets applied since boot,
so replay uses the same initial game save and TAS settings. The reply is capped at 64 MiB.

A native replay that reports `supportsReplayRecording: true` accepts command 13
while paused with no pending command. It copies the input intervals already
played into the recording and replies with the updated status at the same
checkpoint. The session remains paused with live controls and an unlimited
checkpoint count. Subsequent exports include the copied prefix and the live
inputs applied after the switch.

Set `MHGU_TAS_NATIVE_STATE=1` to launch a
continuation-enabled native runtime with savestates. The runtime reports
`supportsSavestates: true` and handles command 9 on its paused controller.
The checkpoint file contains the applied input history, staged input, inspector
counters and last preview. The frontend keeps a copy of the working game save
with the checkpoint. To load the state, launch a fresh process with
`MHGU_TAS_LOAD_STATE` pointing to the file and a private copy of its game save
in `MHGU_SAVE_DIR`. The runtime connects and pauses at the restored checkpoint
with live controls. After restore, Resume opens a fresh SDL stream at the next
audio deadline. Counted Step is silent. Set `MHGU_NO_AUDIO=1` to mute playback.

## Replies

| Kind | Meaning |
| --- | --- |
| 128 | Success, empty payload. Also used for a preview request with no newer frame. |
| 129 | Command rejected, UTF-8 explanation. |
| 130 | JSON session status and checkpoint inspection values. |
| 131 | Preview frame. |
| 132 | Binary `MHGUTAS1` or `MHGUINP2` input stream. |

TAS Studio packages the input stream with the initial time and save on export.
`MHGUTAS2` files start with the eight-byte magic and two little-endian u32 section
lengths. The starting data section comes first, followed by the complete input
stream. The starting data starts with `MHGUINI1`, a little-endian
u64 epoch, and little-endian u32 sizes of `system` and `system_backup`. A u32 flag
and four bytes follow. With flag 0 those bytes are zero and the zlib-compressed
payload contains the two files in order. With flag 1 the files match outside
offsets `0x14` through `0x17`, the four bytes give the backup's entry key and the
compressed payload stores one copy of `system`. Zero sizes represent absent
files. An entirely empty save has no compressed payload.

An input stream starts with its eight-byte magic and two little-endian u32s. The
first u32 is the controller interval count. The second is zero for `MHGUTAS1` and
gives the appended keyboard section length in bytes for `MHGUINP2`. Each 24-byte
controller packet contains u64 buttons and four i32 stick values in little-endian order.
Each appended keyboard event has four little-endian u32s. These give the zero-based
interval, the one-based inline keyboard poll within that interval, the command 16
action code, and the UTF-8 byte count. The text bytes follow. Playback delivers each
event at its recorded poll. Recording from a replay or restoring a native savestate
keeps the keyboard events from the already applied intervals.

Status includes the controller mode, current checkpoint, optional checkpoint limit (0 for
unlimited), pending command flag, live-input flag, export availability, selected buttons
and sticks, and the last inspection snapshot. The snapshot has its own checkpoint index
and virtual tick. It may include `applied_input` (zero-based interval, buttons, and
four stick values), `keyboard`, and `rng_draws` (the observed game and global RNG calls
since boot). The top-level buttons and sticks give the staged input.

With a [V2 inspector profile](TAS-INSPECTOR-PROFILE.md), the first status with
a checkpoint includes `inspectorTree`. Cache it for the connection. It contains the
zero-based `root` type index and a `types` array. Each type describes a `scalar`,
a transparent pointer `target` index, a list `element` index, or an ordered `fields`
array. Field definitions contain an `id` and a `type` index. Types and fields may
have presentation metadata in `view`. A tracked actor list also names its `track` role.

The checkpoint's `profile_tree` gives the root value. Structures are objects keyed
by field ID. Lists are arrays and retain null slots. Scalars are numbers or booleans.
The runtime omits fields whose visibility conditions fail and uses null for unavailable
values. A tracked actor object also contains `_lifetime`, a counter for its array slot.
Use it to compare snapshots of the same actor. Guest inspection metadata and values
are independent of the replay trace.

With a V1 profile or older runtime, status may instead include `inspectorGroups` and
actor `profile_rows`. An actor's `profile_rows` maps group IDs to row IDs, and each
visible row ID to a one- or two-element array of values with the maximum second.
Legacy quest, RNG state, and actor properties appear directly in the checkpoint.

A preview starts with the presented frame number (u64), width (u32), and height (u32), in
big-endian order, then a one-byte channel order (0 for RGBA, 1 for BGRA). The remaining
payload is a packed four-byte-per-pixel image in top-to-bottom row order, up to 960 pixels
wide. During continuous play, the runtime targets 30 preview frames per second. Counted steps
publish completed presentation frames. TAS Studio requests the latest preview at 60 Hz and
polls the inspector every other tick. It displays the latest frame it received, including
during a pause.
