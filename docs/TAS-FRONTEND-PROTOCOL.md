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

TAS Studio also accepts `MHGU_TAS_FRONTEND_CONNECT_TIMEOUT` in seconds for a
launcher that starts a VM before connecting. Its default is 15 seconds.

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
| 9 | Save state | UTF-8 absolute path, up to 4096 bytes. Directory for VM, checkpoint file for native. |
| 10 | Load VM state | UTF-8 absolute directory path, up to 4096 bytes |
| 13 | Record from the current native replay checkpoint | Empty |
| 15 | Read boot data for a VM movie | Empty |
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

A VM launcher that reports `supportsSavestates: true` accepts commands 9 and 10 while
paused at a checkpoint with no pending command. The launcher resolves the path on the
host and acknowledges only after writing or restoring the slot. A new save requires
an unused directory name. After a successful load, the frontend requests status again
and fetches preview frames starting at frame number 0.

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
| 133 | VM movie boot data. Initial UTC epoch as a u64 and file sizes as two u32s, all big-endian. The original `system` and `system_backup` bytes follow in that order. A zero size means the file was absent. |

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
and virtual tick so the frontend can label the values precisely. Unavailable fields
serialize as null. The inspector uses the read-only checkpoint values also used in
diagnostic traces.

The runtime may include `applied_input` for the last completed interval, with a zero-based
interval number, buttons, and four stick values. The top-level input is the controller's
staged state. `rng_draws` counts calls to the observed integer RNG routine for the game
and global streams since boot. Other game paths can also update the RNG state. Actor entries
may include a lifetime counter and combat data such as HP, command-table and melee timing,
and monster part thresholds. These additions are optional for older runtimes.

A preview starts with the presented frame number (u64), width (u32), and height (u32), in
big-endian order, then a one-byte channel order (0 for RGBA, 1 for BGRA). The remaining
payload is a packed four-byte-per-pixel image in top-to-bottom row order, up to 960 pixels
wide. During continuous play, the runtime targets 30 preview frames per second. Counted steps
publish completed presentation frames. TAS Studio requests the latest preview at 60 Hz and
polls the inspector every other tick. It displays the latest frame it received, including
during a pause.

## Virtio socket transport

`MHGU_TAS_VM_VSOCK=1` enables a Linux guest listener on port 4053 for the host.
The Apple Virtualization launcher handles the usual frontend handshake on
loopback and forwards one framed request per guest connection. The guest closes
the connection after its reply and keeps the listener open across restores.

On a fresh boot, the guest waits for the host before starting the game. The
launcher can first send guest-only request 14 with the initial epoch as a
big-endian u64. After acknowledgement, the launcher starts the guest with a
status request for the bundled or empty save. If
`MHGU_TAS_VZ_SAVE_DIR` is set, the launcher instead sends guest-only request 12.
Its body is the big-endian u32 length of `system`, followed by its bytes and the
bytes of `system_backup` if present. Each file is limited to 16 MiB. The guest
acknowledges after installing the files in a private directory in guest RAM.
The guest captures the initial files before the game can write to them and
returns them on request 15. VM snapshots carry this initial data and the
current working save.

During Resume and counted steps, the VM waits for shader and pipeline builds
needed by each draw or compute dispatch. Counted steps also wait for their
preview copies before publishing the completed frames.

The launcher handles save and load paths on the Mac. Before saving, it sends a
guest-only request of kind 11 with an empty payload. The guest requires a paused
checkpoint and returns a status reply once submitted rendering finishes. If the
wait times out, the request fails. The launcher waits for the connection to
close before pausing the whole VM.
