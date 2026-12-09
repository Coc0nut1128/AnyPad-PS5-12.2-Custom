# Compatibility / Compatibilidad

Every controller below has its own entry in the code, listed one by one.
Cada mando de abajo tiene su propia entrada en el código, uno por uno.

| Symbol | Meaning / Significado |
|---|---|
| ✅ | **Verified** on a real PS5 by a person / **Verificado** en una PS5 real por una persona |
| 🧪 | **Supported, not yet tested**: you can use this controller on the PS5; the support is written and passes the simulator tests, but nobody has tried it on a console yet / **Soportado, aún sin probar**: puedes usar este mando en la PS5; el soporte está escrito y pasa las pruebas con simulador, pero nadie lo ha probado todavía en una consola |

**Today: 1 verified controller, 48 more supported ids, plus the generic profile for any other Bluetooth HID gamepad.**
**Hoy: 1 mando verificado, 48 ids más soportados, más el perfil genérico para cualquier otro mando HID Bluetooth.**

Verified on a PS5 fat, firmware 10.01, with the latest ShadowMountPlus and kstuff-lite.
Verificado en una PS5 fat, firmware 10.01, con el último ShadowMountPlus y kstuff-lite.

## Sony DualShock 4 family / Familia DualShock 4

| USB id | Controller / Mando | Status |
|---|---|---|
| `054c:09cc` | Sony DualShock 4 v2 (CUH-ZCT2) | ✅ Verified / Verificado |
| `054c:05c4` | Sony DualShock 4 v1 (CUH-ZCT1) | 🧪 |
| `0f0d:00f6` | Hori Onyx | 🧪 |
| `1532:1009` | Razer Raiju Ultimate | 🧪 |
| `1532:100a` | Razer Raiju Tournament Edition | 🧪 |
| `2e95:7725` | SCUF Vantage 2 | 🧪 |

## Sony DualSense family / Familia DualSense

| USB id | Controller / Mando | Status |
|---|---|---|
| `054c:0ce6` | Sony DualSense | 🧪 |
| `054c:0df2` | Sony DualSense Edge | 🧪 |

## Xbox

| USB id | Controller / Mando | Status |
|---|---|---|
| `045e:02e0` | Xbox One S (Bluetooth Classic firmware) | 🧪 |
| `045e:02fd` | Xbox One S (Bluetooth Classic firmware, 2nd id) | 🧪 |
| `045e:0b00` | Xbox Elite Series 2 (Bluetooth Classic firmware) | 🧪 |
| `045e:0b05` | Xbox Elite Series 2 (Bluetooth Classic firmware, 2nd id) | 🧪 |
| `045e:0b0a` | Xbox Adaptive Controller (Bluetooth Classic firmware) | 🧪 |
| `045e:0b13` | Xbox Series X|S (Bluetooth LE) | ✅ rumble, 2 min on first pairing |
| `045e:0b20` | Xbox One S, current firmware (Bluetooth LE) | 🧪 |
| `045e:0b21` | Xbox Adaptive Controller (Bluetooth LE) | 🧪 |
| `045e:0b22` | Xbox Elite Series 2 (Bluetooth LE) | 🧪 |

Bluetooth LE models pair with Secure Connections (Just Works also works, and
`/data/anypad/le_legacy` forces it). Verified on `045e:0b13` on firmware 13.60:
pairing, input, rumble and the vibration mapping all work.

**First pairing with an LE *Xbox* controller takes about two minutes to become usable.**
This is specific to these controllers; Classic pads such as the Switch Pro connect as
soon as they are found.
The console reports it as paired and connected almost at once, but the controller keeps
its guide button flashing and sends no input for roughly 110-120 seconds. It is the
controller's own exit from pairing mode: nothing a host does changes it, and every host
side cause was checked and ruled out (see `HANDOVER.md`). Wait for the guide button to
go solid; the console's user-selection screen appears then, and the controller works
immediately. After that, pressing the guide button reconnects it instantly. It is a
one-time cost per pairing, and nothing else is blocked while it happens.

On a plain **reconnection** (guide button, no pairing) **one button press is needed**: the
user-selection screen appears when the controller sends its first input, and an Xbox
controller stays silent until it is touched. The virtual pad is not created earlier on
purpose - one that exists while its controller cannot answer the account dialog freezes
the console.

Los modelos Bluetooth LE se emparejan con Secure Connections (Just Works también
funciona, y `/data/anypad/le_legacy` lo fuerza). Verificado en `045e:0b13` con firmware
13.60: emparejado, entrada, vibración y el mapeo de vibración funcionan.

**El primer emparejado de un mando Xbox LE tarda unos dos minutos en quedar utilizable.**
Es propio de estos mandos; los mandos Classic, como el Switch Pro, conectan en cuanto se
encuentran.
La consola lo da por conectado enseguida, pero el mando sigue con el botón guía
parpadeando y no envía nada durante unos 110-120 segundos. Es la salida del modo de
emparejado del propio mando: ninguna causa del lado del host lo cambia, y se descartaron
todas (ver `HANDOVER.md`). Espera a que el botón guía quede fijo; entonces aparece el
selector de usuario y el mando funciona al instante. Después, pulsar el botón guía
reconecta al momento. Es un coste único por emparejado y no bloquea nada más.

Al **reconectar** (botón guía, sin volver a emparejar) hay que **pulsar un botón una vez**:
el selector de usuario aparece cuando el mando envía su primera entrada, y un mando Xbox
no envía nada hasta que se toca. El mando virtual no se crea antes a propósito: uno que
existe mientras su mando no puede responder al diálogo de cuenta **congela la consola**.

## Nintendo Switch

| USB id | Controller / Mando | Status |
|---|---|---|
| `057e:2009` | Nintendo Switch Pro Controller (and pads that emulate it) | ✅ / ⚠️ see below |
| `057e:2017` | Nintendo Switch Online SNES controller | 🧪 |
| `057e:2019` | Nintendo Switch Online N64 controller | 🧪 |
| `057e:201a` | Nintendo Switch Online Mega Drive / Genesis controller | 🧪 |

A Switch Pro and a clone of it were both tested on a console running 13.60.

**What works.** Pairing, the full 49-byte report, the player light, buttons, both sticks,
and both sticks.

**What it does not have: rumble.** It was implemented (output report 0x10 with the encoded
amplitude and frequency bytes, checked against the reference table) and then removed on
purpose: this pad stops reporting when it is written to, and a game asking for rumble every
frame writes to it ten times a second. Working sticks are worth more than a rumble that
makes them stutter. The Xbox pad keeps its rumble; nothing else changed for it. Everything the protocol needs is sent correctly, including the CRC-32 that
every Switch subcommand carries - without it the pad half-accepts a subcommand and then
reports in bursts, which is what a very long hunt through this turned out to be.

**What is not good enough: the report rate of a clone.** The real thing sends about sixty
frames a second; the clone tested sends about twenty, in bursts, with gaps of 200 to 750
milliseconds, on a link measured at -8 dBm with nothing else on the radio. The same clone is
smooth on a PC, where the host writes to it only when the rumble changes; here nothing is
written to it either, and it still reports slowly. That is the pad's own behaviour and not
something the console side can fix, so a Switch Pro clone is fine for menus and slow games
and noticeable in anything that needs quick reactions. A real Nintendo Switch Pro Controller
has not been tested yet; the protocol support is identical, so it is expected to be fine.

**Don't write to these pads continuously.** Thirty packets a second stopped the clone
reporting altogether, a hundred times that switched it off, and the console's own seven ACL
buffers are the reason: subcommands without a valid CRC are never acknowledged, so the
buffers never drain.

Rumble is not done yet for these. / La vibración aún no está hecha para estos.

## Third-party pads with a built-in mapping / Mandos de terceros con mapa integrado

The layout is read from each pad's own HID descriptor, and corrected where needed.
La disposición se lee del descriptor HID de cada mando y se corrige donde hace falta.

| USB id | Controller / Mando | Status |
|---|---|---|
| `ffff:046e` | GameSir G3s | 🧪 |
| `05ac:022d` | GameSir G3s (alternate mode) | 🧪 |
| `ffff:046f` | GameSir G4s | 🧪 |
| `3537:1022` | GameSir G7 Pro | 🧪 |
| `ffff:0450` | GameSir T1s | 🧪 |
| `05ac:056b` | GameSir T2a | 🧪 |
| `20bc:5501` | Betop 2585N2 | 🧪 |
| `2e2c:0002` | Bionik Vulkan | 🧪 |
| `0079:181c` | LanShen X1Pro | 🧪 |
| `2717:3144` | Xiaomi Mi Controller | 🧪 |
| `1949:0402` | Amazon Fire / iPega controller | 🧪 |
| `2dc8:2100` | 8BitDo SN30 Pro for Xbox Cloud Gaming | 🧪 |
| `2dc8:2101` | 8BitDo SN30 Pro for Xbox Cloud Gaming (2nd id) | 🧪 |
| `2dc8:3012` | 8BitDo Ultimate 2.4G | 🧪 |
| `1949:0403` | iPega 9-series | 🧪 |
| `05ac:022c` | iPega 9-series (alternate id) | 🧪 |
| `1038:1412` | SteelSeries | 🧪 |
| `0111:1420` | SteelSeries (2nd id) | 🧪 |
| `0111:1431` | SteelSeries (3rd id) | 🧪 |
| `0111:1419` | SteelSeries (4th id) | 🧪 |
| `0955:7214` | NVIDIA Shield controller (2017) | 🧪 |
| `1532:0900` | Razer Serval | 🧪 |
| `20d6:89e5` | PowerA MOGA Hero | 🧪 |
| `20d6:0dad` | PowerA MOGA Pro | 🧪 |
| `20d6:6271` | PowerA MOGA Pro 2 | 🧪 |
| `3250:1002` | Atari VCS Modern controller | 🧪 |
| `2e24:200a` | Hyperkin Scout | 🧪 |
| `04e8:046e` | Mocute 050 | 🧪 |

## Any other Bluetooth HID gamepad / Cualquier otro mando HID Bluetooth

The generic profile reads the pad's HID descriptor and applies a default mapping (Android/Xbox or DirectInput order). Adjust it with a `.map` file (see `maps/EXAMPLE.map`).
El perfil genérico lee el descriptor HID y aplica un mapeo por defecto (orden Android/Xbox o DirectInput). Se ajusta con un fichero `.map` (ver `maps/EXAMPLE.map`).

## Not supported yet / Aún no soportado

DualShock 3, Wii Remote / Wii U Pro, Joy-Con used alone.
DualShock 3, Wii Remote / Wii U Pro, Joy-Con por separado.

## Help us verify / Ayúdanos a verificar

Tried one? Open an issue with the model, the console firmware, what worked and `/data/anypad/anypad.log`.
¿Has probado alguno? Abre un issue con el modelo, el firmware de la consola, qué funcionó y `/data/anypad/anypad.log`.
