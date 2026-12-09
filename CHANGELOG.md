# Changelog

## 2.3.2

- **Fixed: rumble was dropped when the handle-to-pad mapping was polluted.** With one
  controller in play the mapping is not needed at all, but the fallback that used the only
  virtual pad required an *empty* mapping table, and a game whose GOT slot for `scePadOpen`
  no longer pointed at `scePadOpen` filled that table with handles read from unrelated
  arguments - the log shows `scePadOpen(user 0xffffffff, type 0, index 0)` and
  `scePadOpen(user 0xc72aad8, type -13808, index 144)`, which are not calls any game makes.
  Every real rumble request then had no mapping and was thrown away: `handle 0x3420900 raw
  00003333` was read and never forwarded. With one pad live it is now used whatever the
  table says; two pads still need a real mapping, so a wrong pad is never rumbled.

## 2.3.1

- **Fixed: the vibration stub could be dropped because its page was already writable
  and executable.** The log shows three stubs go in (`scePadOpen`, `scePadRead`,
  `scePadReadState`, each `page RWX ok`) and the fourth fail: `stub at 0x1104b0d0 ... page
  RWX FAILED`, then `GOT: 3 slot(s) point at scePadSetVibration`. Setting the protection of
  a page that already is RWX can be refused, and four stubs share one page, so the stub that
  carries vibration was the one thrown away - and nothing rumbled, on any pad. A refusal is
  now checked against what the page already allows instead of ending the install.

## 2.3.0

**The stable configuration. Use this one.**

- **Switch controllers are input only.** Its rumble is gone: no output builder at all, so
  nothing is ever written to a Switch pad after the one wake-up sequence that teaches it to
  send its full report. It was added in 2.2.5 and spent four versions fighting that pad's own
  input - measured twice, this pad stops reporting when written to, and a game asking for
  rumble every frame (`303 call(s) in 5005 ms`) was writing to it ten times a second and
  making it fall silent every five seconds. Sticks matter more than rumble.
- **The Xbox path is untouched**: its own output builder, its wake-up knocks, its rumble.
- Everything else that this week's testing established stays: the Switch subcommand CRC, the
  inquiry watchdog, the pairing retries, scanning only when asked, the two virtual devices
  with their two tags, and the eight second grace for a pad that drops.

**What each controller gets now**

| | Input | Rumble | Notes |
|---|---|---|---|
| Xbox (LE) | ✅ | ✅ | the good one |
| Switch Pro / clone (Classic) | ✅ | ✗ | about 20 fps, fine for menus and slow games |
| DualShock 4 / DualSense and the rest | ✅ | ✅ | unchanged |

## 2.2.9

- **Switch rumble is written only when it changes, at most three times a second.** The rumble
  added in 2.2.5 was fighting the pad's own input: a game asks for rumble every frame
  (`303 call(s) in 5005 ms`), the throttle let ten writes a second through, and the log of
  that same session shows the pad falling silent every five seconds - `it went quiet` five
  times, each one needing a wake-up. This pad stops reporting when written to often, which
  was measured before any of this was added. Sticks matter more than rumble, so the write is
  now tied to a change in strength as well as to the 300 ms interval.

## 2.2.8

- **Fixed: the Switch pad was being knocked at every two seconds, and it stops reporting when
  written to repeatedly.** 2.2.5 gave that profile an output builder for rumble, which also
  switched on the "no input yet, output report again" loop that exists for the Xbox pad - a
  pad that ignores the first output report and waits for another. A console log of it shows
  the Switch pad stuck in its simple report while the outgoing channel died
  (`usb: ACL out 0x1 never finished; switching to 0x2`, `ACL out status 5`) and never
  reaching its full report, so the second controller could not be used to pick an account.
  The loop now skips pads that have a wake-up sequence of their own.

## 2.2.7

- **A pad that drops for a moment no longer takes its virtual pad with it.** The log of a two
  pad game shows the Xbox pad terminating its own link (`disconnected (reason 0x13)`) and
  coming back four seconds later, and the virtual pad being deleted the instant it went -
  `slot 0: virtual DualSense removed`. The console then loses that player's controller
  mid-game and a rumble meant for it lands on whoever is left, which is what made the
  vibration feel random. The device is now kept for eight seconds, still publishing its last
  state, and removed only if the pad does not come back (`link lost; its virtual pad is kept
  for 8000 ms in case it comes back`).
- The rumble values themselves were verified correct in the same log: `raw 0000ffff`, then
  `f4f4`, `e6e6`, `d8d8` - a fade, read from the game's own struct and forwarded.

## 2.2.6

- **Fixed: vibration could stop working for every controller at once.** It was not the Switch
  rumble work: the log shows `no room in the cave page for scePadRead`, `... for
  scePadReadState` and `... for scePadSetVibration`, and then `GOT: 0 slot(s) point at
  scePadSetVibration` - the hook was never installed, so no game's rumble request reached
  AnyPad and every pad stayed still. The borrowed page lent 0x400 bytes for stubs and a game
  whose zero run was short could fill it; the stubs now use 0x700, and when a page really is
  full another page is borrowed instead of leaving a call unhooked. This is why vibration
  worked in earlier sessions and not in this one: it depends on the game's memory layout.

## 2.2.5

- **Switch controllers rumble now.** The profile had no output builder at all
  (`switch_parse, NULL, switch_init`), so rumble was simply never sent - the log even said
  `neutral output report not sent`. Rumble is output report **0x10**, which carries the eight
  encoded bytes and nothing else. The encoding is not a plain amplitude: each side packs a
  frequency and an amplitude into four bytes, and it was taken from the reference
  implementation (`hid-nintendo.c`, `joycon_encode_rumble` plus its amplitude table) rather
  than guessed. Its table turns out to be `high = 2*i` and `low = 0x0040 + i/2` with the top
  bit set on odd entries, which reproduces the documented neutral `00 01 40 40` exactly, and
  the encoder here was checked against the reference rows for i = 0..8 and 100.
- **Rumble is written at most ten times a second.** A game asks for rumble every frame, and
  this pad stops reporting altogether when written to thirty or sixty times a second.

## 2.2.4

- **The second virtual device uses a different tag, and both are tried first now.** Two pads
  on a console gave `slot 0: device 0x16030d` and `slot 1: device 0x17030c`: the tag is not
  fixed at `0x030d`, which is why every version before 2.2.3 could only ever find the first
  device. Both tags are swept before anything else, which is 128 calls instead of the couple
  of thousand the whole band costs.

## 2.2.3

- **The whole 0x0300-0x031f tag band is swept once when a device does not answer.** Every
  virtual device seen so far has been `0x?030d`, but that is always the first one of a
  session; a second device may use a neighbouring tag and nothing else in the range is ever
  answered, so a slot that the usual sweep misses now tries every tag in the band, once -
  a couple of thousand calls, then back to the cheap sweep. The log says whether anything
  answered: `the device is not answering yet; ... The whole 0x0300-0x031f band was swept and
  nothing answered`.

## 2.2.2

- **Virtual devices are created one at a time, which is what the console expects.** A log of
  two connected pads shows both `AddDevice` calls going out together, both assignment screens
  appearing, and the second device never answering a single id - so the pad holding it moved
  nothing at the screen. The console assigns one virtual device at a time: until the first is
  assigned, the second accepts no frames. The next slot now waits
  (`slot 1: waiting for slot 0 to be assigned first; the console takes them one at a time`)
  instead of creating a device nobody can use, and once a device answers the log says what to
  do (`assign this controller in the console now, then the next one can be set up`).

## 2.2.1

- **Fixed: the second controller never got a virtual pad, and it was only a matter of
  waiting.** A test on a console settled it: both devices are created, the console shows the
  first controller's assignment screen, and the second device - already created, reported as
  `AddDevice 0x803b0006`, which means "waiting for assignment" - does not answer until the
  first one has been assigned. The probe gave up after four rounds, twelve seconds, long
  before that happened: `no device appeared after 5 probes; 1 id(s) answer: 0xd030d`, and a
  second assignment screen appeared anyway. It now probes every five seconds for two
  minutes, so as soon as the first controller is assigned the second is found. Assign the
  controllers one at a time and this works; it was never a limit on how many virtual devices
  a console can have.
- The last of the per-slot report counters (`slot 0: 21 input reports in 189574 ms`) is
  gone too.

## 2.2.0

The version to use: everything learned from two days of testing a Switch Pro clone, with
the instruments that were used to find it taken back out. `HANDOVER.md` now opens the
second virtual device question with a five-minute check that says whether it is a console
limit, an unassigned first pad, or an id that the probe does not cover - before anyone
touches the code.

- **Fixed: every Switch subcommand now carries its CRC-32.** They had none, so the pad
  half-accepted them: the report mode did change, and the frames then arrived in bursts.
  This alone took a Switch pad from about twelve frames a second to about twenty.
- **Fixed: after the first Classic inquiry nothing was ever looked for again.** The chip
  does not always say when an inquiry ended, and the next one waited for that. An inquiry
  that runs fifteen seconds without completing is now cancelled and restarted.
- **Fixed: authentication and encryption are asked for again** every three seconds while the
  setup is in progress. A pad that missed one of those commands left the link up and
  useless until the timeout, which is what "it paired and never connected" looked like.
- **Fixed: no Classic controller could be found at all** when the log filled with `0x0c`:
  the LE scan and the inquiry were fighting for the radio. The inquiry is kept running and
  a refusal backs off two seconds instead of retrying every four milliseconds.
- **Fixed: heavy input lag while playing.** Searching no longer continues once a controller
  is connected; the LE scan's window was five times too wide; the device probe gives up
  after four rounds instead of asking sixty-four ids every three seconds for ever. A "Pair
  a controller" button adds the second controller when you want one.
- **Nothing is written to a pad that is reporting.** Writing to the Switch pad thirty times
  a second stopped it reporting, two hundred and fifty a second switched it off, and a
  rate setting that allowed either is gone. A pad that falls silent is woken once every
  five seconds; its signal strength is logged once when it connects.
- **Removed:** the per-pad five-second statistics, the main-loop profiler, the
  `keepalive_ms` and `switch_simple` settings, and the counters behind them. A release
  should not carry the instruments, and a knob that can brick a controller should not
  exist.

## 2.1.40

- **The continuous rumble stream is gone again, and this time it is measured twice.** Thirty
  packets a second stopped the pad reporting altogether: nine frames in the first window
  with forty-six answers, then none at all while a hundred and forty-six packets went out
  in each five seconds. Windows, where the same pad is smooth, writes to it only when the
  rumble changes - which is what this does now: nothing is written to a pad that is
  reporting, and one that falls silent is woken once every five seconds. 2.1.37's
  behaviour is restored.

## 2.1.39

- **The continuous rumble stream is back, at a fixed thirty times a second and with valid
  packets behind it.** The experiment that switched a pad off in 2.1.27 was run with
  subcommands that had no CRC, so the pad never acknowledged them and the controller's
  seven buffers never drained - the flood was of malformed packets, not of packets. A
  Switch pad does expect its console to write to it continuously, so a nine-byte rumble
  report now goes out every 33 ms once the pad has reached its full report, and the log
  counts what was written and what had to be dropped (`21 rumble packet(s) written,
  0 dropped`). The rate is a constant, not a setting: the setting is what caused the
  earlier damage.

## 2.1.38

- **Two clocks are compared, which separates a slow pad from frames that arrive late.**
  The pad counts its own five-millisecond ticks and the window is five seconds, so the log
  now says how much pad time the frames in a window actually covered: `pad sent 980 ms of
  it`. The same number as the window means the pad really sends that little; a much smaller
  number means it sent more than we received, and the frames were held up somewhere between
  the pad and us.
- Simple reports were tested again with valid packets: every frame arrives on time
  (`97 of 98`), but the pad only reports when a button changes, so the stick freezes and it
  is unusable for play. Full reports remain the right mode.

## 2.1.37

- **The write-rate setting is gone, and so is the periodic write.** With `keepalive_ms`
  holding `0`, meant to mean "never", the reader cached it as `-1` - which is truthy, so
  `0` came back as `-1` and the comparison was always true: a packet went out every time
  round the loop, the controller's buffers filled (`l2cap: no controller buffer free, frame
  dropped`, hundreds of lines), and the pad switched itself off at the account screen. That
  is the second time this knob has cost a controller, so the knob and the periodic write
  behind it are removed. Nothing is written to a pad that is reporting; one that falls
  silent is woken by the five-second check, at most once every five seconds.

## 2.1.36

- **Authentication and encryption are asked for again instead of once.** A log shows a pad
  that paired, stored its key, and then sat there: no `link encrypted`, no events at all,
  and thirty seconds later `setup did not finish`. Both steps were sent exactly once, so a
  single missed command or lost answer made the connection useless. Each is now repeated
  every three seconds (up to the setup timeout) and the log says so
  (`asking it to encrypt again (2)`), which turns a dead connection into a recoverable one.
  This is common on cheap pads, and it is why the same controller sometimes connects and
  sometimes does not.

## 2.1.35

- **Every Switch subcommand now carries the CRC it has always been missing.** A Switch
  output report ends with a CRC-32 of itself (same polynomial as Sony's, seeded
  0xFFFFFFFF, not inverted, and over the report alone rather than Sony's 0xA2 header).
  `switch_subcmd()` built eleven bytes and returned: the pad was being sent malformed
  packets, which it half-accepted - the mode change did take effect, and the reports then
  arrived in bursts, which is what the last twenty console logs show. The other two
  profiles had their CRC from the start (`crc32_seal_output`), so only the Switch path was
  affected. `crc32_seal_switch()` is the Nintendo variant.

## 2.1.34

- **The link's signal strength is read and logged.** 2.1.33 showed no other link using
  the radio at all (`console links 0 pkt (0, 0)` in every window), so the stutter is not
  somebody else taking turns on the chip; what is left is the link to this pad itself, and
  the pad does go silent for up to three seconds. `HCI_Read_RSSI` is asked for every two
  seconds and the answer goes into the five-second line
  (`longest silence 1384 ms, signal -62 dBm`), which says whether the frames are late
  because the radio path is weak or for another reason.

## 2.1.33

- **The traffic of the console's own links is counted**, which is the one way to tell whether
  a connected DualSense is taking turns on the same radio: the chip hands every ACL packet
  to whoever asks, including those of links opened by the system's driver. The five-second
  line now ends with `console links 412 pkt (0x040, 0x0)` - packets and handles that are not
  ours. A number near zero means nothing else is using the radio and the stutter must come
  from somewhere else.

## 2.1.32

- **Fixed: after the first Classic inquiry nothing was ever looked for again.** The chip
  does not always report that an inquiry has ended, and the code waited for that report
  before starting the next one: a console log of a whole minute shows a single
  `inquiry: started`, one result (a television), and then silence - which is why a pad in
  pairing mode could not be found at all. An inquiry that has run for fifteen seconds
  without completing is now cancelled and started again.

## 2.1.31

- **A switch to leave a pad in the report it starts with: `/data/anypad/switch_simple`.**
  The Xbox (LE) path is measured healthy and the Switch Pro is the one that stutters, and
  that pad is smooth on a PC, where nothing ever asks it to change reports. Here it is
  pushed into the full 49-byte report with IMU data, which is the one thing a PC never
  does, so this file now keeps it in its own simple report instead. Without the file
  nothing changes.
- The five-second line says which kind of report arrived, so the two runs can be compared:
  `… 87 input frame(s) (87 full, 0 simple, 5 ack) …` against `… (0 full, 87 simple, 0 ack) …`.

## 2.1.30

- **Writing to the pad once a second is the default again**, because the measurements say
  each write costs frames: none at all gave 68 to 94 frames per five seconds, one a second
  gave **74 to 162**, ten a second gave 51 to 81, and sixty a second ended with the pad
  switching itself off. The setting can still be made slower, never faster than 200 ms.

## 2.1.29

- **2.1.27's 60 Hz writes switch the pad off, and the setting can no longer be made that
  fast.** The log of a session with it shows the pad answering **forty-three times in five
  seconds**, then going silent, then `never switched to its full report` - and the
  controller turned itself off at the account screen. `keepalive_ms` may now only make the
  writes slower than the 100 ms default, never faster, so the harmful setting cannot be
  reached again (0 still means never).

## 2.1.28

- **How often to write to a pad is now a setting**, `/data/anypad/keepalive_ms` (0: never,
  at most 1000), and the default is 100 ms rather than the 16 ms that was guessed at. A
  real console writes continuously and 1 s measured better than nothing, but 60 Hz was
  never tested and writing that fast to a shared radio is not something to ship blind.
- A pad whose stored key it no longer accepts is forgotten, and the log says what to do
  (`put the pad in pairing mode to pair again`); the connection that failed that way never
  reached the point where anything is written to the pad, so the two are unrelated.

## 2.1.27

- **The pad is written to at 60 Hz, the way the console it was made for does.** Removing
  every outgoing packet settled what the pauses are not: with `0 ack` in every window the
  pad still stopped for 580 to 750 ms at a time, so it is not our packet that interrupts
  it - if anything the opposite. Counting the frames against how often the host writes
  says the same: 17 to 48 per five seconds with four subcommands every two seconds, 74 to
  162 with one per second, and **68 to 94 with nothing at all**. A real Switch writes
  rumble data to its pad continuously, and this pad behaves as if it were waiting for
  that, so a nine-byte rumble report goes out every 16 ms.

## 2.1.26

- **Nothing is written to a controller that is behaving.** 2.1.25's count settled the
  question: sixty to eighty per cent of the frames that do arrive come on schedule, which
  is what bursts look like - the pad streams properly, then pauses - and not what uniform
  loss looks like. Each pause lines up with a packet we send, since the pad answers every
  one and stops reporting while it does. With the link kept active (2.1.19) it no longer
  drops back on its own, so the periodic reminder is gone: a pad that falls silent is
  still woken by the five-second check, and nothing else is sent.

## 2.1.25

- **Reverted the event reads to 16**, which is what 2.1.23 had working: with 6 the HCI
  event stream starved, no command was answered, and nothing connected at all (`main loop
  was held up for 2036 ms` and then silence).
- **"We receive a third of its frames" was a guess, and it is now testable.** The pad's
  counter ticks about every 5 ms; if it really reports every 15 ms, a frame that follows
  the previous one by up to four ticks arrived on schedule, and one that follows a much
  longer gap is one whose predecessors were lost. The line now counts them:
  `85 input frame(s), 12 on time`. Twelve out of eighty-five agrees with losing two thirds
  of the frames; nearly all of them agreeing means the pad is simply reporting at twenty
  frames a second and nothing is being lost.

## 2.1.24

- **The pad sends every frame; we receive a third of them.** Its report carries a counter
  that ticks every 5 ms, and in its full report the pad sends every 15 ms, so about three
  ticks per frame means everything arrived. Measured: **9 to 13 ticks per frame**, three
  windows running - the pad is talking at its full rate and the frames are lost between
  the chip and us. The line now says so directly: `87 input frame(s) (5 ack), 12 tick(s)
  per frame`.
- The pending USB reads are the share of the chip's packets this process wins from the
  console's own driver, so they are pushed to the limit this build allows: **6 event reads
  to 54 ACL reads** (it was 16 to 44).

## 2.1.23

- **The pad's own frame counter is logged, which separates "the pad is slow" from "we
  lose its frames".** The Switch Pro numbers its reports; the five-second line now carries
  how far that number advanced against how many frames were counted here:
  `pad …: 113 input frame(s) (5 ack), pad counted 113, longest silence 508 ms`. If the two
  agree the pad is sending that little, and the reminder that pauses it is the thing to
  tune; if the counter runs ahead, frames are being lost between the chip and us and the
  USB reads are the place to look.
- The ACL read rebalance of 2.1.22 did apply (`16 event reads, 44 ACL reads`) and took the
  rate from about 20 to about 23 frames a second, so the shares were not the main limit.

## 2.1.22

- **Two thirds of a controller's frames were going to the console's own Bluetooth
  driver.** The chip is shared with it, and each side gets the packets its pending USB
  reads happen to catch: the ring was split 40 event reads to 20 ACL reads, so ACL data -
  every frame a controller sends - had a third of the shares. Measured: a Switch Pro in
  its full report, which sends about sixty frames a second, delivered twenty. Events are
  rare, so the ring is now 16 events to 44 ACL reads.
- The keepalive packet is answered after all (`5 ack` per window), so every reminder
  costs the pad a pause of about 350 ms even without a subcommand; that is the next
  thing to tune once the frames themselves arrive.

## 2.1.21

- **The reminder no longer asks the pad for an answer.** Sending one subcommand every two
  seconds instead of four tripled the frame rate (17-48 frames per five seconds became
  74-162) and cut the longest silence from 1000-1900 ms to 235-817 ms - which confirms
  that a pad pauses its report stream while it replies. The Switch Pro's output report
  0x01 carries rumble data and a subcommand; with no subcommand it is a packet the pad
  merely receives, so it is now sent every second and the pad keeps streaming without
  anything to answer. Profiles without such a packet keep the subcommand reminder, now
  every four seconds instead of two.

## 2.1.20

- **The periodic reminder is one subcommand instead of four.** 2.1.19's link policy did not
  change the bursts (`longest silence 1918, 1323, 1920, 1013, 1739 ms`), but the pad does
  now stay in its full report - `went quiet` no longer appears at all. The reminder that
  keeps it there was sending the whole four-step sequence every two seconds, and the pad
  answers each step; its report stream pauses while it does. Only the report-mode
  subcommand is sent now.

## 2.1.19

- **Fixed: input arrived in bursts about a second apart, which at the console is input
  landing late and all at once.** Measured: `32 input frames, longest silence 925 ms`,
  then `21 frames, 1220 ms`, `30 frames, 1589 ms`, `65 frames, 1335 ms`. A Classic link
  that drops into **sniff** does exactly that - the pad sleeps between sniff slots and
  hands over a batch when it wakes. Nothing ever set the link policy, so the chip's own
  default applied. Every Classic connection now asks for an active link (no sniff, no
  hold, no role switch) with `HCI_Write_Link_Policy_Settings` and says so in the log
  (`link policy set to active`).

## 2.1.18

- **The input rate is now counted on its own, with the longest silence in each window.**
  2.1.17 stopped the pad going quiet every five seconds, but two thirds of the frames it
  sends are `0x21` answers to our own subcommands, which hid the real figure. Each five
  seconds the line now reports the pad's state frames only, the answers separately, and
  the longest gap between two state frames - a pad that delivers five seconds of movement
  in one burst is a different fault from one that reports slowly but steadily:
  `pad …: 41 input frame(s) (16 ack), longest silence 38 ms, in 5000 ms`.

## 2.1.17

- **The pad's full report is kept alive instead of being revived.** A log showed the
  pattern exactly: forty-odd frames in one five-second window, nothing in the next, our
  wake-up restoring the full report, and the pad dropping back about five seconds later -
  over and over. These controllers want to hear from the host, so the wake-up sequence is
  now repeated every two seconds while the link is up, not only once the pad has already
  gone quiet. It costs four small subcommands every two seconds.

## 2.1.16

- **A controller that goes quiet is asked for its full report again.** The loop was
  measured healthy (`1260 rounds in 5000 ms, worst gap 7 ms`, and feeding the virtual pad
  took 4 ms of the 5000), yet the pad delivered nothing in whole five-second windows
  while it had been reporting in its full format. These controllers drop back to their
  change-only simple report, and re-sending the subcommand brings the full one back; a
  window with fewer than five frames now triggers exactly that, and says so
  (`it went quiet; asking for its full report again`).
- The five-second line no longer shows a stale report id when no frame arrived; it says
  `nothing at all in 5000 ms` instead, which is what it means.

## 2.1.15

- **Where the loop's time goes, every five seconds.** A controller's frames are read in
  `host_poll()` and nowhere else, so a loop that cannot come round often enough is losing
  input - and 2.1.14 showed a Switch Pro at 0 to 17 frames per second while it reported in
  its full format. The log now carries `loop: 1200 round(s) in 5000 ms (worst gap 12 ms) -
  host 900, pads 3100, web 5, vib 40 ms`, which says whether feeding the virtual pad is
  eating the loop, or the frames are simply not being delivered.

## 2.1.14

- **The frames are not being rejected, they are not arriving**, and the two remaining
  causes are now measured. 2.1.13 showed a Switch Pro whose frames were all understood
  (`48 arrived, 48 understood`) and then **five seconds with not one frame**. Every five
  seconds the line now also carries the id and length of the last frame, so a pad that has
  gone back to its change-only simple mode is visible, and the main loop logs any stall
  over 100 ms (`main loop was held up for N ms`) - it is the only place a controller's
  frames are read, so a stall there shows up as missing input.

## 2.1.13

- **Measure whether the controller is silent or its frames are being thrown away.**
  2.1.12 showed a Switch Pro reporting in its full format while the console received
  about **one frame per second** instead of the 60 to 125 it should. That leaves two very
  different causes - the pad is not sending, or we are rejecting what it sends - and no
  way to tell them apart. Every five seconds the log now carries both numbers:
  `pad …: 118 frame(s) arrived, 118 understood, in 5000 ms`. A high first number with a
  low second one is our parser; two low numbers are the link or the pad itself.

## 2.1.12

- **The report rate of each controller is now measured**, because the input path can only
  be as good as the frames coming in: `slot 0: 121 input reports in 5000 ms` every five
  seconds, and `pad …: now reporting in its full format` when a pad leaves its simple
  report mode. A Classic pad still in simple mode reports only on changes, which looks
  like lag at an account screen and is not something the console side can fix.
- **The "no input yet" knocks no longer burn out in milliseconds on a pad without an
  output report** (the Switch Pro's profile has none): `send_output` returned before
  touching the timestamp they wait on, so fifteen of them went out inside 65 ms.

## 2.1.11

- **Fixed: a controller on its own was still unusable, because the LE scan never
  stopped.** The scan also runs to look for *paired* pads that are not connected, so with
  the Xbox pad paired and switched off, the LE scan ran for as long as the NS Pro was in
  use. It was asking for **half the radio** (`0x60`/`0x30`), which starved the Classic
  pad's link. The window is now five times smaller (160 ms interval, 48 ms window, ~19%),
  which still finds a pad within a fraction of a second.
- **The device probe stops after four rounds.** Each round asks up to 64 ids whether they
  accept a frame, on the same thread that feeds the pads; a pad whose id could not be
  found was being asked again every three seconds for ever, and that stutter was visible.
  After four rounds the slot is given up (`no device appeared after N probes`) and the
  next connection of that pad tries again.
- The "not a gamepad, ignored" line is written once every five seconds instead of for
  every phone and television in range on every inquiry.

## 2.1.10

- **The web page has a pairing button.** `/api/pair` existed but nothing on the page
  called it, so with the automatic scan now stopping at the first controller there was no
  way to add a second one from the menu. "Pair a controller (60 s)" sits in the pairing
  section and shows the countdown while it runs (`Searching for controllers, 41 s left`).
  It opens a user-requested window, which keeps scanning with controllers connected;
  `/data/anypad/pair` does the same from a file.

## 2.1.9

- **Fixed: heavy input lag once a controller was connected.** The pairing window scans
  for five minutes, and that scanning went on with controllers already in use. A Classic
  inquiry sweeps every channel of the radio, so a Classic pad's link is starved while it
  runs - a log of two connected pads shows an inquiry every ten seconds for the whole
  session, and an NS Pro was barely usable while the Xbox pad on the same radio was
  sluggish too. Searching now stops as soon as the first controller is up; the window is
  only kept open while controllers are connected when **the user asked to pair**, which is
  what adding a second pad needs.
- `/data/anypad/pair` (and the menu's pairing button) uses that user-requested window;
  the automatic one at start-up closes at the first controller.

## 2.1.8

- **Fixed: no Bluetooth device could be found at all, not even a television that had
  always shown up.** 2.1.6 and 2.1.7 tried to "share" the radio by turning the LE scan on
  and off around each Classic inquiry. That toggling is what made the chip refuse the
  inquiry, and a log of 2.1.7 shows five `inquiry: started` and **no** `inquiry: finished`
  and no result at all - the inquiry was accepted and did nothing. A log from 2.1.4 shows
  the LE scan and the inquiry running together perfectly well, so the phases are gone:
  the inquiry is simply kept running through the pairing window, with a two second backoff
  and one log line if the chip ever refuses it.

## 2.1.7

- **Fixed: the Classic inquiry never ran to completion, so nothing was ever found.**
  2.1.6 made the LE scan and the inquiry take turns, but it cancelled the inquiry halfway
  through; the cancellation is itself refused while the radio is busy, which left the chip
  and the driver disagreeing and no inquiry result was delivered. A console log held 27
  `inquiry: started` and **not one** `inquiry: finished`. An inquiry now runs to its own
  completion (10.24 s) and hands the radio back on the Inquiry Complete event, with a 15 s
  safety timeout; nothing cancels it mid-flight. That is what a Classic controller needs in
  order to be discovered at all.

## 2.1.6

- **Fixed: no Classic controller could be found, and the log filled with `0x0c`.** A
  Bluetooth LE scan and a Classic inquiry cannot run at once on this chip: it answers the
  inquiry with `0x0c` (Command Disallowed). Because that cleared the "inquiry running"
  flag, the next poll - four milliseconds later - sent it again, for as long as the
  pairing window was open. One console log held twenty thousand of those lines, and the
  inquiry never ran, so a Switch Pro could not be discovered or paired at all. The LE scan
  and the inquiry now take turns, six seconds each, while the pairing window is open, and
  a refused inquiry waits two seconds and says so once instead of spinning.

## 2.1.5

- **A pad whose stored key no longer matches is now forgotten instead of being turned
  away for ever.** A Classic pad that reached us (`reconnecting`) but never opened a
  channel was dropped after 20 seconds, and because the key stayed on file every later
  attempt failed the same way: the pad looked impossible to connect or pair. The key is
  now removed at that point, so putting the pad in pairing mode pairs it afresh. The log
  says so: `it did not accept the key on file; forgetting it`.

## 2.1.4

- **Virtual devices left behind by earlier runs are removed at start-up.** The console
  only has a handful of virtual device slots, and leftovers hold them: after enough
  reloads a new pad could not be created at all, which looks exactly like "the controller
  connected but nothing happens". Every id this console hands out reads as `0x?030d`, so
  start-up sweeps that space, reports what answers (`vpad: %#x still answers`) and
  removes it (`keep_stale` in `/data/anypad` leaves them alone). A probe that finds
  nothing now lists the ids that *do* answer, so a second pad that cannot be created is
  visible instead of silent.
- **Stubs are packed into zero runs instead of fixed 96-byte slots.** A spare page whose
  zeroes end a hundred bytes in used to take one stub and refuse the rest, which left a
  game with `no room in the cave page for scePadSetVibration` - no vibration in that game
  and nothing else wrong.

## 2.1.3

- **The virtual pad is now created without the kernel log.** A virtual pad's device id
  is only announced in the kernel log, and that log has exactly one reader: another
  payload holding it used to mean no virtual pad at all - the controller connected, the
  page listed it, and the console never showed the account dialog. When no log source can
  be opened, the device is created anyway and its id is found by probing: every id this
  console has handed out reads as `0x?030d`, so the id that starts accepting an input
  frame after the device is created is ours. Ids that answered before creation are
  remembered and skipped, so a device left behind by an earlier run is never mistaken for
  the new one.
- The device is created once. A failed probe retries the probe alone, every 3 seconds,
  instead of leaving a second virtual device behind each time.
- `/data/anypad/no_probe` turns the probing off and restores the old
  "wait for the log" behaviour.
- `0x803b0006` from `scePadVirtualDeviceAddDevice` is documented as what it is - "the
  assignment screen is pending", not a failure. Every console log so far carried it
  while the device worked.

## 2.1.1

- **A busy kernel log no longer leaves the pad unusable without a word.** A virtual
  pad's device id is only announced in the console's kernel log, and that log is
  single-reader: another payload, or a log viewer, can be holding it. When that happened,
  identification failed once and for good - the controller connected, the web page listed
  it, and the console never showed the account dialog because no virtual pad was ever
  created. The slot is now retried every 3 seconds instead of failing, both sources are
  named in the log with their own `errno` (`port 3232 errno …`, `/dev/klog errno …`), and
  the console says so once, with a line repeated every 30 seconds while it waits. Loading
  AnyPad first at start-up is no longer a requirement.

## 2.1.0

**Vibration now reaches the pad the game meant to rumble.** Until 2.0.0 a game's motor
commands were sent to whichever virtual pad happened to be there; with one AnyPad pad
and one DualSense, a game driving the DualSense made the AnyPad pad shake too.

A game knows a pad only as a libScePad handle, and on 13.60 that handle is not the
MBus device id, not the account, and the timestamp the system returns is written by the
system itself - all three were tried and are dead ends. What does come back unchanged
is the *data*: the stubs on `scePadRead`/`scePadReadState` copy the whole 120-byte
`ScePadData` the game read into a mailbox, `ps5_vpad.c` keeps the frames it inserted,
and a frame that matches ties the handle to a virtual pad. Three levels are tried and
the log says which one answered: the whole frame (identical except the timestamp), the
data bytes only, and the orientation marker `(0,0,0,1)` that no real controller reports.
Verified on a console at the strongest level: one AnyPad pad and one DualSense, each
rumbling on its own.

- **The virtual pad is kept fed** (every 50 ms, re-sending the state the pad last sent).
  The system answers a read of a virtual pad with no fresh data with a resting frame of
  its own, which carries our marker but not our data; re-feeding keeps the stronger
  levels working, which is what a second virtual pad will need.
- **The virtual pad is created on the pad's first input report, never earlier.** A
  virtual device that exists while its controller cannot be used opens the account
  dialog and **freezes the console** - nothing can be operated until it is assigned,
  and the controller it is asking about is the one that cannot answer. Measured: 107
  seconds of a dead console.
- **LE pads in pairing mode are paired again** instead of being connected with the key
  on file: a controller in pairing mode advertises as discoverable (the LE flags byte),
  and connecting it silently leaves it unusable. The Classic path always did this.
- **One borrowed page per process** for every stub, instead of one per hook. 2.0.1
  asked for one each, ran out of all-zero pages in the game's data segment and hooked
  everything except `scePadSetVibration`, which left the pad with no vibration at all.
- A handle already known to be a virtual pad is no longer condemned by a frame that
  lacks our marker (a game reading into a struct that still holds another pad's data
  is enough to produce one); handles are mapped per process, and a mapping is dropped
  whenever its virtual pad is re-created.
- `scePadRead(handle, NULL)` is left alone instead of being dereferenced.

**Known issue, not fixed:** a Bluetooth LE *Xbox* controller that has just been
*paired* stays unusable for about two minutes - guide button flashing, no input at all -
and then starts working by itself. Reconnects are instant, and other pads are not
affected (a Switch Pro connects as soon as it is found).

Also known: after an Xbox controller is switched back on (guide button, not paired
again), the console's user-selection screen appears only once the controller sends its
first input report, so **a button press is needed once**. The virtual pad is not created
before that report because a device that exists while its controller cannot answer the
account dialog freezes the console; see `HANDOVER.md` for the fix worth trying. Everything on the host side was
tried and ruled out (dropped notifications, radio contention from the Classic inquiry,
connection parameters, HID Control Point, output reports, reconnecting after pairing,
Secure Connections vs Just Works), and so was the pad's documented firmware problem: it
is the pad's own pairing-mode exit, about 110-120 seconds, and nothing a host does
changes it. It is a one-time cost per pairing, and it no longer freezes the console.

Note: 2.0.1 to 2.0.17 were internal builds made while chasing the above. Their
individual notes are condensed here; the investigation is written up in `HANDOVER.md`.

## 2.0.0

- **Vibration (classic rumble)**: the payload finds `scePadSetVibration` in the game
  process by its symbol NID in the module's relocation table, replaces that GOT slot
  with a small stub that records the two motor values and then tail-calls the original
  function. AnyPad polls the mailbox and sends the values to the Bluetooth pad. It sends
  `0,0` when the samples stop or the game exits, so the motors do not stay on.
- **Working after an account switch**: when a new game process appears, the virtual pad
  is re-created so the game enumerates it after start-up instead of missing it.
- **Config**: `/data/anypad/vibration` - `off` disables the feature, `dryrun` only
  identifies and logs (no hooks). `/data/anypad/vib_debug` - verbose diagnostics.
- **Known limits**: only games that use `scePadSetVibration` (classic motors) are
  covered; audio-haptics titles (e.g. Astro Bot) and PS4 compatibility titles are not.
  `game handle -> virtual pad` mapping is not implemented yet, so a game that drives
  the DualSense through the classic motor API may also make the virtual pad vibrate.
- **Fixed**: a game process that reused a pid, kernel `struct proc` address or module
  list head was treated as already seen, so no hooks were installed for it.

## 0.5.5-beta

- Primera beta. Base: 0.4.7-alpha, que encuentra el DS4 en la consola; la 0.5.4 (= 0.4.7 + botón «Pulsar PS») se confirmó que funciona y pasa a beta.
- El botón **«Pulsar PS»** (azul) se mueve a «Mandos emparejados», a la izquierda de «Olvidar», y aparece en los mandos conectados. Solo hace falta con mandos que no tienen botón PS (los que no son de PlayStation).
- Textos de la web y del README: al pulsarlo la consola muestra un mensaje del sistema que se refiere al DualSense (recuperar la prioridad); con un mando que no es de PlayStation la prioridad vuelve al DualSense, y para devolver el control al mando emparejado hay que volver al menú y pulsar «Pulsar PS» otra vez.
- Cambio quirúrgico: solo `web/index.html` (y la versión); la búsqueda y el Bluetooth no se tocan.

## 0.5.4-alpha

- Parte de la 0.4.7 (la que encuentra el DS4 en la consola del usuario) y añade SOLO el botón «Pulsar PS» por mando y los hasta 4 mandos. Se descartan los cambios de la búsqueda de mandos de 0.5.1/0.5.2 (vigilante de 14 s, cancelar al arrancar/parar, esperar ante 0x0c), porque con la 0.5.2 el DS4 dejó de encontrarse y con la 0.4.7 sí.
- Esos cambios pueden volver a probarse de uno en uno, solo si el usuario lo pide.

## 0.5.3-alpha

- Se ELIMINA el botón «Reiniciar Bluetooth» y el `HCI_Reset` (0.5.2): al probarlo en la consola el usuario se quedó sin DualSense; reiniciar el controlador del chip es peligroso. No se vuelve a añadir.
- Contiene lo de 0.5.0 (botón «Pulsar PS» por mando, hasta 4 mandos) y 0.5.1 (la búsqueda no se atasca, limpieza de búsqueda y enlaces huérfanos al arrancar).

## 0.5.1-alpha

- La búsqueda de mandos ya no se queda atascada: si el aviso de "fin de búsqueda" del chip se pierde, a los 14 s se cancela y se busca otra vez (antes quedaba parada hasta 45 s, y el mando "no aparecía").
- Al arrancar se cancela cualquier búsqueda que una ejecución anterior cortada dejara en el chip; si el chip contesta "comando no permitido" (0x0c) se espera a que acabe en vez de repetir la orden decenas de veces; al parar AnyPad no se deja ninguna búsqueda en marcha.
- Un aviso de fin de búsqueda dañado (longitud errónea) ya no se toma por bueno.
- Test nuevo `test_inquiry_watchdog` (probado con mutación).

## 0.5.0-alpha

- Base: 0.4.7-alpha (se descarta el cambio de Select como PS de la 0.4.8).
- Botón **«Pulsar PS»** en la tarjeta de cada mando del menú web: equivale a mantener pulsado PS en ese mando (envía PS al mando virtual durante 700 ms). Sirve para activar uno u otro mando como principal. Nuevo `POST /api/ps?slot=N`.
- Hasta 4 mandos a la vez (límite de `HOST_MAX_PADS`), documentado; la web explica cómo nombrar los usuarios de la consola según el mando.
- README: recomendación de nombrar el usuario como el mando, varios mandos, "igual en cualquier consola", cuenta de X @elmonomalvad0.

## 0.4.7-alpha

- Texto corregido sobre el usuario creado: se juega con el usuario principal y se pulsa PS un momento para usar el mando del usuario creado (notificación de arranque, web, README, notas de la release).
- README: se indica que se puede añadir al autoload; los mandos de otras consolas se presentan como "soportados para usar en la PS5, aún sin probar".

## 0.4.6-alpha

- Aviso de arranque y página web: hay que crear un usuario nuevo en la consola y asignarle el mando cuando lo detecte; con el usuario del DualSense los juegos no ven el mando. README actualizado.
- Nombre: desde esta versión los ELF se llaman `-alpha` en vez de `-experimental`.
- El log registra al arrancar el firmware de la consola (`console: firmware 10.01`) y los procesos que no son del sistema (otros payloads en marcha), para comparar consolas y firmwares.
- La web: el botón «Salir» solo cierra la página (AnyPad sigue funcionando); apagar AnyPad queda como botón «avanzado» aparte.
- Nuevo `COMPATIBILITY.md` (castellano e inglés): solo el DualShock 4 está verificado en consola.

## 0.4.5-experimental

- Base: 0.4.1 (se retiran de HEAD los cambios de 0.4.2/0.4.3; siguen en el historial) + `bind_user` de 0.4.4.
- Nuevo: si al paginar un mando el chip contesta "la conexión ya existe" (0x0b), se cierran los enlaces huérfanos de una ejecución anterior y se vuelve a buscar. Causa de que "se corrompa" tras relanzar el ELF sin parar antes.

## 0.4.4-experimental

- Construida sobre la **0.4.1** (la que encuentra el DS4), no sobre 0.4.2/0.4.3, más un único cambio: `/data/anypad/bind_user` (opcional) decide a qué usuario se da el mando virtual: `other` (un usuario con sesión que no sea el principal) o un id en hexadecimal. Sin el fichero todo es igual que la 0.4.1. Para probar si un juego lanzado por ese otro usuario recibe el mando.
- El log `users:` por fin se imprime cuando cambia algo (antes un detector erróneo no lo mostraba).

## 0.4.3-experimental

- Diagnóstico: cada 10 s, si llegó algo, el log muestra `usb: stats: N pieces, M events, D dropped, ACL K; types xx:n ...` (tipos de evento HCI). Sirve para ver si el chip responde durante la búsqueda cuando "no encuentra el mando" (0x02 = resultado de inquiry, 0x22 con RSSI, 0x2f extendido, 0x03 conexión completa, 0x0f estado de comando).

## 0.4.2-experimental

- Reintentos de paginación al mando (hasta 3) si falla la conexión durante el emparejamiento.
- El DS4 recibe antes su luz azul: el reintento de la secuencia de arranque pasa de 800 a 250 ms (hasta 12 rondas).
- Se quita de la web el aviso "Menú en la consola" (era una obviedad).
- Reensamblado de eventos: una pieza corta cierra el evento (evita que una pieza perdida estropee el siguiente).

## 0.4.1-experimental

- Prueba 6 (0.4.0): el DS4 se encuentra, conecta, se empareja y cifra el enlace, pero la escritura ACL por el endpoint 0x01 nunca termina ('ACL out still busy'), por lo que L2CAP no recibe respuesta. Si no termina en 0,5 s, se para y se usa el segundo bulk OUT de la función (0x02), y se registra 'usb: first ACL packet written on endpoint ...'.
- Se quita el atajo de mando (no se podía leer el DualSense desde un payload): el menú se abre desde Contenido multimedia o por la web.

## 0.4.0-experimental

- Acceso en "Contenido multimedia" (ANYP00001, "AnyPad", icono del mando naranja) que abre
  `http://127.0.0.1:8095/` en el navegador, con el mismo mecanismo que Payload Manager
  (`/user/app/ANYP00001/sce_sys/{param.json,icon0.png}` + `sceAppInstUtilAppInstallTitleDir`).
  Se instala al arrancar; `/data/anypad/no_icon` lo evita y `/data/anypad/remove_icon` lo desinstala.
  Icono: `assets/icon0.png` (512x512 PNG con transparencia, negro bajo los píxeles transparentes),
  comprobado con `tools/check-icon.py`.
- Combinación de la consola por defecto: **L2 + R2 + OPTIONS** (1,5 s).
- Búsqueda de mandos con trazas ('inquiry: started / controller answered status / class ... ignored / finished')
  porque en la prueba 0.3.4 "Emparejar" no dejaba rastro alguno.

## 0.3.4-experimental (3 October 2026)

Made after the fourth run on a console (0.3.3), which dumped the Bluetooth chip's
USB configuration for the first time and explained the "silent" chip.

- **Fixed: the Bluetooth chip was answering and the answer was thrown away.** It
  answered `Read Buffer Size` with a valid *Command Complete* event
  (`0e 0b 01 05 10 00 fd 03 f0 08 00 08 00`) on endpoint `0x81`, which the code,
  following an assumed layout, treated as the ACL pipe. On this console
  (PS5 fat, firmware 10.01) the layout is the standard one: **events `0x81`
  (interrupt), ACL in `0x82`, ACL out `0x01`.** The endpoints are now read from the
  chip's own configuration descriptor (`usb_desc.c`, tested against the real
  dump in `tests/fixtures/`), and commands go to the interface of the chosen
  function. Events, which arrive in 16-byte pieces, are reassembled
  (`evstream.c`).
- **Fixed: the menu answered `{"error":"busy"}` after pressing the Bluetooth
  button.** Each Bluetooth try blocked the program for ~5 s without serving the
  web, the browser piled up connections and the 4 slots filled. The host now calls
  an idle hook whenever it waits, which serves the web; 8 slots.
- **Fixed: the console hotkey could not open the pad** (`scePadOpen` answered
  `0x809b0081`, `USER_NOT_LOGIN`). The user was taken from the foreground; now it
  is picked from the signed-in users (the initial one if signed in, then the
  foreground one, then the first), looked for again every 5 s if there was none
  or the system says it is not signed in. Virtual pads use the same choice.
- Logging: the pad-open and hotkey lines are written when the answer changes, not
  every 5 s.

## 0.3.3-experimental (3 October 2026)

Made after the third run on a console (0.3.2): the menu worked, the console
hotkey did not, and the Bluetooth chip still did not answer. See PRUEBAS.md.

- **Fixed: the console hotkey could not read the user's pad.** `scePadGetHandle`
  answered `0x80920008` (NO_HANDLE): a payload has no handle for the user's pad
  until it opens it. The pad is now opened the normal way (`scePadOpen`, as any
  application does; at most one try every 5 s, logged) and closed on exit.
- **Fixed: a stale instance lock survived a reboot.** The lock held only a
  process id, which means nothing after a reboot, so a leftover lock could look
  like a running copy. It now also holds the console's boot time, and a lock from
  another boot, or whose process is gone, is taken over (`lock.c`, `test_lock`).
- **More Bluetooth diagnosis.** The `diag:` lines now also dump the device's
  whole configuration descriptor (every interface and endpoint), the kernel driver
  holding each interface, the device's name and state, and the first read that
  finished (which endpoint, how many bytes, which bytes). Read-only; nothing is
  sent to or taken from the chip for this.
- The 0.3.2 result that shaped this: the credentials are **not** what stops the
  chip from answering (same silence with the original ones), and only one read
  finished in five seconds, with no event in it.

## 0.3.2-experimental (3 October 2026)

Made after the second run on a console (see PRUEBAS.md): the virtual-pad
start-up now passed, but the Bluetooth chip did not answer, and the menu never
appeared because it was started after the Bluetooth.

- **The menu starts first.** The web page is up before anything that can fail, so
  it is there to explain a failure. If the virtual pads or the Bluetooth are not
  available, AnyPad PS5 **stays running** in a reduced mode (menu, log, stop
  and a *Reintentar Bluetooth* button) instead of exiting.
- **The menu opens on the console with a button combination:** hold
  **L1 + R1 + touchpad for 1.5 s** on the DualSense and the console's browser
  opens `http://127.0.0.1:8095/` (`sceSystemServiceLaunchWebBrowser`, as Payload
  Manager does). Configurable in `/data/anypad/config.ini` (`menu_combo`,
  `menu_hold_ms`). The menu says whether the user's pad can be read and why not.
- **The start-up notification says where the menu is and how to open it:** the
  console's address (`http://<ip>:8095/`) and the combination, in Spanish.
- **Bluetooth diagnosis.** When the chip does not answer, the transport logs
  what it knows (`diag:` lines): the USB device, how many reads finished and with
  which status, how many events and ACL packets were seen, the first events in
  hexadecimal, and the last command sent.
- **Credentials experiment.** The first two Bluetooth tries are made with the
  raised credentials; if the chip is silent, they are put back and three more
  tries are made. The log says which worked. Virtual pads raise them again when
  needed. (Whether the raised credentials stop the chip from answering is not
  known.)
- After 5 failed tries (bounded) it stops trying by itself; the menu's *Reintentar
  Bluetooth* button tries again. Losing the Bluetooth later no longer stops the
  program: it reports it and offers the same button.
- The pairing key combination (L1+R1+Square) is gone; pair from the menu or with
  the `/data/anypad/pair` file.
- `host_poll(NULL)` does nothing; the store/web code tolerates a missing host.
- Tests: `test_config` (config, hotkey, local address), degraded-mode and
  hotkey fields in `test_web`, credentials restore in `test_vpad`, the dead
  controller in `test_host`.

## 0.3.1-experimental (3 October 2026)

First build after the first run on a console.

- **Fixed: it stopped at start-up.** `scePadSetProcessPrivilege` was called
  before `scePadInit` and its failure was fatal. On the console it answers
  `0x80920005` (`SCE_PAD_ERROR_NOT_INITIALIZED`) when called first. Now
  `scePadInit` goes first and a privilege answer other than 0 is only a
  warning. Details in
  [PRUEBAS.md](PRUEBAS.md#registro-de-pruebas-en-consola).
- Renamed from "padhost" to **AnyPad PS5**. The data folder is now
  `/data/anypad` (log `anypad.log`, flags `pair` and `stop`). The old
  `/data/padhost` is not used any more and can be deleted by hand.
- The store file's magic is now `ANYPAD02`.
- Web page on port 8095 (no PIN, by choice), with checks that need none.
- ELFs are named with their version.
- New test `test_vpad`, which runs the console's start-up code against
  stand-ins for its libraries; it fails on the 0.3.0 order.

## 0.3.0-experimental (3 October 2026)

First build tried on a console (PS5 fat, firmware 10.01, launched from a USB
drive with Payload Manager). SHA-256 `ffd592fb7b9d01a984f6b9ed615f1bb058fa82223f76f3334badc408a785e237`
for the build made on 2 October; the one run was a later 0.3 build from the same
source. It stopped at start-up (see 0.3.1) without touching Bluetooth.

Before this: 0.1 and 0.2 were never built as ELFs.
