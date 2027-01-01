# Bluetooth application updates in the simulator

Part of [simulator control](simulator-control.md). [#33](https://github.com/trappar/xy-forever/issues/33)
is under review. No device command or physical driver exists. The updater refuses a Blackfin build.
The controls below run only on the simulator's control port. Each `ble` action is a simulated power cycle.

## Run the checks

- `mise run test tests/test_ble_update.py` exercises the protocol with a synthetic application and,
  where stock fixtures are present, the two processors, files, restart and boot refusal.
- `uv run python scripts/dev/ble_sweep.py` runs the full cut matrix on a temporary board.
  Add `--official` to use the local 1.2.5 `firmware/ble/bin/ble.bin`. Both require the simulator fixtures.
  The native harness alone also runs without private files (`xyf_hosttest.program('ble_cuts')`, argument
  `--all`). A sweep throws away its virtual chip and journal between cases. It keeps both across a cut.

## Controls

Start from a disposable board at the menu, with no open write window. Use `Simulator.control`.
The operation is synchronous at the next simulated boot. Advance the clock before reading the result.

| Line | What it does |
|---|---|
| `ble probe` | Enter the loader session, ask the version, exit and verify the original application. No prepare, flash operation or journal. |
| `ble update` | Use the fixed, synthetic 244,816-byte image. |
| `ble official` | Use the exact official 1.0.2+0 application placed beside the simulated boot partition as `<bootpart>.ble-input`. |
| `ble status` | Last result, prepares, chunks, exits and the simulated pending word. Counts are for the last boot. |
| `set ble_cut N` | Once, cut after data chunk N reached the chip and before its reply (1..988), or use a negative stage below. |
| `set ble_fault N` | Persistent fault, cleared by setting 0. See `Fault` in `host/sim/ble_model.hpp`. |
| `power plain` | Restart and let the saved journal decide, before normal startup. |

Results in order from 0 are idle, mode check passed, verified, storage error, invalid record or image,
attempts exhausted, power insufficient, peer not recognized, transfer failed, application unconfirmed,
existing update or marker conflict, and power cycle needed. A new command reports -1 until processed.
Faults 7, 8 and 9 lose the prepare, chunk 494 and finish replies. Fault 6 injects a late loader greeting during the
transfer, fault 19 one just as the session opens.
The virtual power check requires a battery reading at least 30%, nonnegative charge current, power input
limit at least 500 mA and no power export. These thresholds are simulation choices.

Negative cuts in order from -1 through -24 select the following boundaries (the table in
`host/sim/ble_board.cpp`).

| N | Event, in order |
|---|---|
| -1 to -3 | First journal replacement halfway written, synced, renamed |
| -4 to -6 | RAM marker set, application record erased, header accepted |
| -7 to -9 | Page 30 erased, half programmed, finish received |
| -10 to -12 | First 4, 8, 16 bytes of the validity record written |
| -13 to -15 | Installed record renamed, exit within the session, application jump |
| -16 to -18 | Receipt halfway written, renamed, RAM marker cleared |
| -19 to -21 | Installed record halfway written, synced, receipt synced |
| -22 to -24 | Session opened, prepare received, application greeting |

## Which restarts reset the chip

On the OP-XY only the power switch restarts the Nordic. In the simulator `power`, `cut`, `ble_cut`, every `ble`
action and a new process do. `reset a|b`, `os reboot` and XY Forever's own restarts (`device.reboot`, after an
install) keep its RAM: an open session stays open and sends no greetings. A reply on its way is lost.

## What survives

`native/ble_update.cpp` implements the session, checks and recovery policy. `native/ble_wire.cpp`
frames the messages. The simulation supplies the serial peer, power and storage. Only the application
type 0xb0 is emitted. The two loader slots and the keyboard are outside this transport.

The job beside the simulated boot partition (`.ble-job`) is one atomic file. A 64-byte versioned record
and the complete target image travel together. The record stores XBLE, format 1, phase, attempts spent,
application type, product, byte length, four version words, image profile and reserved zeros. The last
32 bytes are SHA-256 over the first 32 bytes followed by the pinned image digest. Every load reconstructs
the record and checks the payload against a compiled pin. A checksum detects corruption. It does not
authorize a write. The sidecars are trusted simulator inputs outside the MTP tree.

A replacement writes a temporary file, syncs it, renames it, syncs the parent and reads the result back.
An unpublished temporary file is ignored. Writes to simulated Nordic flash (`.ble-chip`) are separate.
A simulated cut preserves programmed flash but drops the page buffer, request state and RAM marker.
A completed receipt has no image tail.

1. Require the application's exact SHA-256, adequate power and a matching 1.0.1+0 peer, which in its loader must
   also greet: then no session is open. Without that, ask for a power cycle and spend nothing. Persist **writing**
   with attempt 1 before entry. Set the simulated RAM word at 0x11b0128c to 0xab0d.
2. Require the loader greeting and matching metadata, open the session and ask for the metadata again, which reads
   past a late greeting. Send prepare, header, 988 chunks and finish, checking the reply slot and status at each
   exchange. A greeting from prepare on aborts. Never answer a greeting with an unsolicited exit.
3. After finish acknowledgement and loader metadata agree, persist **installed**. Exit the session,
   check the loader again before the jump, wait for the application greeting, and query its running version.
4. Only a matching running application permits **complete** and clearing the RAM word. A restart in
   **writing** begins the transfer again from byte zero. A restart in **installed** verifies and starts
   the application without erasing it again. An already running target can confirm completion.
5. One attempt per start, persisted after the checks of step 1 and before the first command that changes the chip.
   Only attempts that may erase count: an **installed** application is started once at every start.
   After two recovery attempts, ask the chip before giving up. Running 1.0.2+0 completes the job. A loader that
   holds exactly 1.0.2+0 (prepare erases that record first, only finish writes it) becomes **installed**.
   Anything else keeps the menu and the evidence, and is sent no change.
   A lost acknowledgement never causes a speculative exit or an in-session resend.

## While an update is unfinished

Any result but idle, mode check passed and verified keeps the menu open. No key or USB request starts an OS, restarts
into it or uninstalls. The last gates are the boot loop (`file_boot_b_menu.ipp`) and the boot partition's only writer
(`write_staged`). Installing an XY Forever build over USB and restarting into the menu work. The job stays, and the
new build resumes it (after a power cycle if a session is open).

## Limits for review

The stock bootloader runs first. A file cannot prevent stock COM or missing-OS handling from issuing
an exit before XY Forever starts. The RAM flag is volatile. No SPI metadata or real flash is touched.
The board model can inspect simulated flash independently. Actual hardware cannot rely on that check.
Host file barriers do not establish YAFFS durability or a protected device staging location. The virtual
peer models application startup, reset and power. It cannot qualify electrical power loss, UART timing,
real firmware execution, or recovery from System OFF. The [companion hazards](../hardware/tfw.md#companion-recovery-hazards-offline-findings-programming-is-not-built-yet)
and separate approvals for a mode change and a first application write still apply.
