# glassine-powerd: sleep policy and front light

One service for GlassineOS devices that sleep (the Tolino Vision 3 HD and PCs so far): suspend on the power key, the cover
and idle, hibernation, and the front light. What a device has is found in sysfs; what
can't be found there is in a small hardware file that the device's package ships. The
generic source names no device.

Interfaces other repositories use (unchanged since the service was part of the Note Air's
device package): `SIGUSR1` = sleep, `SIGUSR2` = hibernate, both to the process
`pidof glassine-powerd` finds (GlassineOS/shell `glassine-power-root`);
`/etc/glassine/power.conf`; `/run/glassine-light`; `/run/glassine-no-sleep`; the OpenRC
service `glassine-powerd`, its log `/var/log/glassine-powerd.log`.

## Scenarios

1. **Power key.** Given an awake device, when the power key is pressed, then the light
   goes off, Wi-Fi and Bluetooth go off, the sleep picture is shown and the device
   suspends. The power key wakes it: light and radios as before.
2. **Cover.** Closing the cover sleeps; opening it wakes.
3. **Idle.** After `idle_sleep_min` without input the device sleeps, unless a charger is
   online, sound plays or `/run/glassine-no-sleep` exists.
4. **Spurious wakeup.** Something else wakes the SoC (a packet, a fuel gauge): the
   device goes back to sleep, the screen and light unchanged.
5. **Reader with one backlight.** The one backlight is off during the sleep and back at
   its saved brightness after it, or at what it was at before when none is saved. There is
   no warmth, no schedule, and nothing Bluetooth.
6. **Refused suspend.** The kernel refuses: the service tries again with a growing pause.
7. **Picture without a panel daemon.** Where the kernel draws the panel, a hook program
   draws the sleep picture and restores the page.
8. **A device nothing is known about.** The service runs, and suspends nothing it could
   not wake.
9. **On the charger.** On a device whose kernel suspends while charging, the power key and
   the cover sleep it plugged in too, and plugging or unplugging leaves it asleep.

10. **A PC.** A laptop or tablet sleeps and wakes as above. A desktop PC (no battery)
   doesn't sleep by itself, and its power button stays with whoever had it (acpid).

## Rules

Sleep and wake:

- **R1** A sleep ends only by the person: the power key, the cover opening, a charger
  coming online unless `sleep_on_charger=1` (or a successful resume from hibernation).
- **R2** A charger online: no idle sleep, and no suspend is tried. With
  `sleep_on_charger=1` the power key, the cover and `SIGUSR1` suspend all the same, and a
  charger's `online` neither ends the sleep nor matters to it; R6 and R7 hold.
- **R14** A sleep that starts itself (`hibernate_after_min`) starts only on battery: with a
  charger online at the deadline, it is put off by the same time again.
- **R15** One press does one thing. Only a press (value 1) counts, never its auto-repeat or
  release; what the inputs queued before the first suspend is read away, so the press that
  started the sleep is not its wake reason; after a wake the queue is read away again and
  presses are ignored for 1.5 s. With named interrupts (R4) the counts are taken after the
  sleep's preparation: a key still held then and released during the sleep can end it.
- **R3** Once a shutdown has started (`/run/glassine-shutdown-screen.lock` or
  `/run/glassine/shutdown`), no suspend and no hibernate.
- **R4** Where the hardware file names interrupts (`wake_irq`), a wakeup is the person's
  when one of their counts in `/proc/interrupts` changed. Without the key, or when none of
  the names is there, it is the person's when the input devices delivered a `KEY_POWER`
  press or `SW_LID` = 0 (waited for up to 300 ms after the resume). A charger is seen by
  its `online` file either way.
- **R16** ACPI's power button sends `KEY_WAKEUP` after every resume, whatever woke the
  machine. It ends a sleep, unless the service's own alarm was due or the suspend was
  refused. Awake it means nothing.
- **R17** With `sleep_needs_battery=1` and no battery in the machine, the power key, the
  cover and idle don't sleep it; `SIGUSR1` and `SIGUSR2` do.
- **R5** With neither named interrupts nor an input device for the power key or cover,
  there is no suspend: nothing could end it.

`/sys/power/pm_wakeup_irq` is not used: it names one interrupt only, is empty for some
wakeups, and still needs the names; the input event says the same without them.

Never a hot loop:

- **R6** A refused suspend is retried after 1, 2, ... 10 s. After four in a row the
  `wakeup_count` handshake is left out, so one stuck wakeup source can't keep the device
  awake.
- **R7** A suspend that returns within 2 s, ten times in a row, is from then on followed by
  a growing pause (1, 2, ... 10 s).

Hardware:

- **R8** Found in sysfs, the hardware file only overriding: the battery (a `power_supply`
  of type `Battery`, scope not `Device`, the first by name), chargers (any other such
  supply, not of a peripheral), one backlight (`max_brightness` > 0; `firmware` before
  `platform` before `raw`, then by name: as GlassineOS/shell chooses), Bluetooth (rfkill
  type `bluetooth`), the power key and cover (input capabilities `KEY_POWER`, `SW_LID`).
- **R9** Everything else is off unless its key is in the hardware file. A missing or empty
  hardware file is valid.
- **R10** Managed light (the schedule by the sun) and warmth exist only with two banks.
- **R11** With one backlight and no saved `light_br`, the value read before the sleep is
  written back after it. A saved `light_br` (0..28) is applied along the square curve, or
  linearly where the backlight's `scale` is `non-linear` (as the shell does).

The sleep hook:

- **R12** `sleep_hook` is run as `HOOK sleep` before a suspend, `HOOK hibernate` before a
  hibernation asked for at once, and `HOOK wake` after either. A hibernation that starts
  by itself during a long sleep calls nothing more.
- **R13** It gets `sleep_hook_timeout` seconds (default 5, 1..30). Then it and its process
  group are killed, and the service goes on. A hook that fails or is missing is logged and
  changes nothing.

What the hook must do:

- `sleep`, `hibernate`: put the sleep picture on the panel and return only once the panel
  has finished showing it (the system freezes right after). The rendered pill, when
  GlassineOS's `glassine-sleep-pill` is installed, is at `/run/glassine-sleep-pill.pam`.
- `wake`: bring the page back.
- It may be called for `wake` after a `sleep` call that failed or was killed, and must
  cope. It runs as root, starts nothing that outlives it, and never suspends, powers off
  or changes radios or the light.

## The hardware file

`/usr/share/glassine/powerd-hardware.conf`, `key=value`, `#` starts a comment line.
`$GLASSINE_POWERD_HW` replaces the path.

| Key | Meaning | Without it |
|---|---|---|
| `power_input` | name of the input device whose `KEY_POWER` counts | every device that has `KEY_POWER` |
| `cover_input` | name of the input device whose `SW_LID` counts | every device that has `SW_LID` |
| `wake_irq` | comma-separated `/proc/interrupts` names that end a sleep | input events (R4) |
| `charger` | comma-separated power supplies whose `online` means plugged in | R8 |
| `battery` | the battery's power supply | R8 |
| `light_warm`, `light_cool` | the two backlights of a warm and cool front light (both) | one backlight, R8 |
| `light_current_warm`, `light_current_cool` | files (globs) for the banks' current | not set |
| `light_current` | the value written there before the light is set | not set |
| `sensor_pause` | IIO devices whose name starts with this have their buffer off during a sleep | none |
| `sleep_stats_dir`, `sleep_stats`, `sleep_stats_hz` | low-power statistics files (comma-separated names) and their tick rate, for the log | none |
| `usb_rebind_driver`, `usb_rebind_device` | USB glue that is detached and bound again around a sleep (both) | USB is left alone |
| `sleep_on_charger` | `1`: suspend with a charger online too (R2) | `0`: not with a charger |
| `sleep_needs_battery` | `1`: a machine without a battery sleeps only when asked (R17) | `0` |
| `rtc_alarm` | the `wakealarm` file | `/sys/class/rtc/rtc0/wakealarm` |
| `sleep_hook`, `sleep_hook_timeout` | the sleep picture program (R12, R13) | no hook, 5 s |

## The Note Air

It still has its own service in `device/device-onyx-noteair`, and this package is built for
armv7 and x86_64 only. It moves here in a later update, once it has been tried on the device.

## Tests

`check` in the APKBUILD runs the daemon on stand-in trees only: `$GLASSINE_ROOT` replaces
`/` for every system path. `powerd-test.sh` holds the cases. Run it and `abuild` in a
container; never run a build of the daemon on a machine you don't want suspended.
