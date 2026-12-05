# AnyPad PS5 (Firmware 12.20 Custom Fork)

This is a custom fork of **AnyPad PS5** (originally by [sinfiltros](https://github.com/sinfiltros/AnyPad-PS5)), specifically adapted for **PS5 Firmware 12.20**.(Testing under 13.6, it's still working) 

Firmware 12.20 introduces strict security checks that block static `libScePad.sprx` dependencies and virtual gamepad creation. This fork implements dynamic library loading and a completely new workflow.

**Daily use requires NO PC and NO web UI.** Everything runs natively on the console.

---

## 🎮 How to Use (New Workflow)

### 1. First-Time Setup
- **Keep your DualSense connected**: Do **NOT** turn off your original DualSense. Keep it connected and logged into your **main account**. It will remain as Player 1 (P1).
- **User account**: You don't need to create one in advance. When the console prompts you to assign the new controller, you can create a new user on the spot, or simply select **"Quick Play / Guest"**.

### 2. Pairing a Third-Party Controller
- Load `AnyPad-PS5-12.2.elf` via your payload manager (e.g., etaHEN).
- **Auto-Scan**: The payload automatically starts a **5-minute background pairing window** (with an early-stop limit of 3 connected devices).
- Put your third-party controller (e.g., Xbox) into pairing mode (hold the top pair button until it flashes quickly).
- **First-time pairing only**: After connecting and the PS5 user-selection screen appears, wait for the Xbox guide button to **stop flashing** before trying to operate the menu. (This is a handshake limitation of the Xbox LE protocol).

### 3. Daily Use (After a Successful Pair)
- **No pairing mode needed**: Simply press the Xbox guide button to power it on. It will **connect instantly** and the controller will be ready to use.
- Your DualSense remains on P1 (main account), and the Xbox controller becomes P2 (guest or secondary account).

---

## 🛠️ Technical Fixes in This Fork

1. **Dynamic SPRX Loading (`dlopen`)**: Firmware 12.20 kills any ELF that statically links `libScePad.sprx`. We bypass this by dynamically loading system libraries at runtime via `dlopen` and assigning function pointers.
2. **Whitelist Forced Connection**: Fixes the `0x0c` (Connection Rejected) error. The payload now adds the target MAC address to the HCI white list before initiating the connection.
3. **Silent Auto-Scan**: Replaced the web-button pairing with a background inquiry. It stops early if 3 devices are connected.
4. **Native User Selection**: Removed the hardcoded `bind_user` logic. The system's native modal popup is used to assign the virtual device to a user.
5. **DualSense Protection**: Added a precise `PID` filter (`0x0CE6`, `0x0DF2`) to prevent the payload from hijacking the original DualSense during the scan. DS4 controllers (`0x05C4`, `0x09CC`) are still allowed.
6. **Log & Stability**: Changed log mode to overwrite (`"w"`) to prevent fill-up. Added a `db_forget` + 1s cooldown mechanism to prevent `0x0c` infinite loops.

---

## ⚠️ Known Issues

- **Vibration (partial)**: classic rumble works for games that call `scePadSetVibration`. The payload finds that function by symbol NID in the game's relocation table, swaps its GOT slot for a small stub, and forwards the two motor values to the Bluetooth pad. Games that drive the DualSense through audio haptics (e.g. Astro Bot) send zero here, and PS4 titles running through the compatibility layer use a different call path; neither is covered. The game-handle-to-virtual-pad mapping is not implemented yet, so a game that rumbles the DualSense through the classic API may also rumble the virtual pad. `/data/anypad/vibration` (`off` / `dryrun`) controls the feature, `/data/anypad/vib_debug` turns on verbose logs.

- **First Xbox Pairing Delay**: On the very first pairing, the Xbox controller requires a few seconds for the LE handshake to complete.

---

## 📜 License & Credits
Based on the original project by **sinfiltros**.
Licensed under **GPL-3.0**.