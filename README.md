# AnyPad PS5 (Firmware 12.20 Custom Fork)

This is a custom fork of **AnyPad PS5** (originally by [sinfiltros](https://github.com/sinfiltros/AnyPad-PS5)), specifically adapted for **PS5 Firmware 12.20** (tested on 12.20 and 13.60).

Firmware 12.20 introduces strict security checks that block static `libScePad.sprx` dependencies and virtual gamepad creation. This fork implements dynamic library loading and a completely new workflow.

**Daily use requires NO PC and NO web UI.** Everything runs natively on the console.

---

## 🎮 How to Use (New Workflow)

### 1. First-Time Setup
- **Keep your DualSense connected**: Do **NOT** turn off your original DualSense. Keep it connected and logged into your **main account**. It will remain as Player 1 (P1).
- **User account**: You don't need to create one in advance. When the console prompts you to assign the new controller, you can create a new user on the spot, or simply select **"Quick Play / Guest"**.

### 2. Pairing a Third-Party Controller
- Load `AnyPad-PS5-2.1.0.elf` via your payload manager (e.g., etaHEN).
- **Auto-Scan**: the payload opens a **5-minute background pairing window** at start-up,
  and searching **stops as soon as the first controller is connected**; an inquiry sweeps
  the whole radio and would make a connected controller lag. To add another controller,
  press **"Pair a controller (60 s)"** on the web page (or create `/data/anypad/pair`) and
  pair within that minute.
- Put your third-party controller into pairing mode (e.g. hold the Xbox pair button until it flashes quickly).
- **Bluetooth LE Xbox controllers, first pairing only**: after the console reports the controller as connected, its guide button can keep flashing and the controller sends nothing for **about two minutes**. This is that controller's own pairing-mode exit timing, not something the payload can shorten; nothing else is blocked while it happens. **Wait until the guide button goes solid** - the console's user-selection screen appears then, and the controller is immediately usable. It happens once per pairing; afterwards, pressing the guide button reconnects instantly. It is specific to this controller family: pinning this down took weeks of logs, and no other pad has shown it.

### 3. Daily Use (After a Successful Pair)
- **No pairing mode needed**: simply press the guide button to power the controller on. It connects instantly.
- **Press any button once after it reconnects**: the console's user-selection screen appears
  when the controller sends its first input, and an Xbox controller sends nothing until it
  is touched. One button press is all it takes; see the note under Known Issues for why it
  is not created at connect time.
- Your DualSense stays on P1 (main account) and the AnyPad controller becomes P2 (guest or secondary account).
- Up to **four** controllers can be used at once (`HOST_MAX_PADS` in `src/host.h`).

---

## 🛠️ Technical Fixes in This Fork

1. **Dynamic SPRX Loading (`dlopen`)**: Firmware 12.20 kills any ELF that statically links `libScePad.sprx`. We bypass this by dynamically loading system libraries at runtime via `dlopen` and assigning function pointers.
2. **Whitelist forced connection**: fixes the `0x0c` (Connection Rejected) error. The payload adds the target MAC address to the HCI white list before initiating the connection.
3. **Silent auto-scan**: the web-button pairing is replaced by a background inquiry, which stops early when the console already has four controllers.
4. **Native user selection**: no hardcoded account binding; the system's own modal assigns the virtual device to a user (`/data/anypad/bind_user` can still force one).
5. **DualSense protection**: a precise PID filter (`0x0CE6`, `0x0DF2`) keeps the payload from hijacking the original DualSense during the scan. DS4 controllers (`0x05C4`, `0x09CC`) are still allowed.
6. **Log & stability**: the log is overwritten on each start so it cannot fill the disk; a `db_forget` + cooldown avoids `0x0c` retry loops; a controller in pairing mode is paired again instead of being connected with a stale key.

## 🎮 What each controller gets

| Controller | Input | Rumble | Notes |
|---|---|---|---|
| **Xbox** (Bluetooth LE) | ✅ | ✅ | the one to use if you have it |
| **DualShock 4 / DualSense** and the rest | ✅ | ✅ | unchanged from upstream |
| **Switch Pro and its clones** (Classic) | ✅ | ✗ | **on purpose** - see below |

Two AnyPad controllers can be used together: the second virtual device uses a different
device tag (`0x030c` instead of `0x?030d`), which is why earlier builds could only ever
find one. The console assigns one virtual device at a time, so assign the first controller
before adding the second.

**Switch Pro controllers get no rumble.** It was implemented and withdrawn: that pad stops
reporting when it is written to, and a game asking for rumble every frame writes to it
constantly, which makes the sticks stutter. Working sticks are worth more than rumble. The
research notes for anyone who wants to try again are at the end of `HANDOVER.md`.

## 📳 Vibration

Classic rumble works for games that call `scePadSetVibration`. The payload finds that
function by symbol NID in the game's relocation table, swaps its GOT slot for a small
stub, and forwards the two motor values to the Bluetooth controller. The handle a game
vibrates is matched to *its* virtual pad by comparing the pad data the game read back
with the frames the virtual pad inserted, so a game that rumbles the DualSense through
the classic API leaves the AnyPad controller alone, and two controllers rumble
independently.

- `/data/anypad/vibration` - `off` disables the feature, `dryrun` only identifies and logs.
- `/data/anypad/vib_debug` - verbose logs (NID, GOT slots, per-hook detail).
- `/data/anypad/vpad_when` - when the virtual pad is created: `input` (default, on the
  controller's first input report), `connect` (as soon as the link is up - **not
  recommended**: it freezes the console while the controller cannot answer the account
  dialog), or absent for `auto` (= `input`).

---

## ⚠️ Known Issues

- **One button press after an Xbox controller reconnects**: when the controller is switched
  back on with the guide button (not paired again), the console's user-selection screen
  appears only once the controller sends its first input report, and an Xbox controller
  stays silent until it is touched. The virtual pad is deliberately not created earlier:
  a virtual device that exists while its controller cannot answer the account dialog
  **freezes the console** (measured: 107 seconds with nothing operable). The two cases can
  be told apart - a controller in pairing mode is the one that has to wait - so creating
  the pad immediately on a plain reconnection is a candidate for a later version, but it
  trades directly against that freeze and is not in 2.1.0.
- **First pairing delay, Bluetooth LE Xbox controllers only**: see step 2 above. About
  two minutes, once per pairing, and it does not block anything else. Classic pads
  (the Switch Pro among them) connect as soon as they are found. Every cause on the
  host side has been ruled out; the investigation is in `HANDOVER.md`.
- **Audio haptics** (e.g. Astro Bot) are not covered: those games drive the DualSense
  through the audio path and send nothing to `scePadSetVibration`.
- **PS4 titles** running through the compatibility layer use a different call path.
- **Two or more virtual pads work, with one caveat**: the second virtual device uses the tag
  `0x030c` and both were verified on a console. The console assigns one virtual device at a
  time, so the first controller has to be assigned before the second one gets its account
  screen. A controller that briefly drops (an Xbox pad terminates its own link now and then,
  `reason 0x13`) takes its virtual pad with it in this version, so the game loses that player
  until it reconnects; keeping the device alive for a few seconds is the fix and is described
  in `HANDOVER.md` but is not in this release.

---

## 📜 License & Credits
Based on the original project by **sinfiltros**.
Licensed under **GPL-3.0**.
