# DPS-4005PFC RS-232 protocol

1200 baud, 8N1. DTR must be high (it supplies the optocoupler).

## Supply to PC

Sent continuously, about 7.4 frames per second, 16 bytes each:

| Bytes | Content                     | Coding         |
|-------|-----------------------------|----------------|
| 0–1   | `EB 90`                     |                |
| 2–3   | measured voltage            | binary, 10 mV  |
| 4–5   | measured current            | binary, 1 mA   |
| 6–7   | measured power              | BCD, 100 mW    |
| 8–9   | voltage limit               | binary, 10 mV  |
| 10–11 | current limit               | binary, 1 mA   |
| 12–13 | power limit                 | BCD, 100 mW    |
| 14    | status flags                |                |
| 15    | always `00` (not in manual) |                |

| Flag bit | Meaning (1)                    |
|----------|--------------------------------|
| 1        | remote (REM pressed)           |
| 2        | output on                      |
| 3        | overtemperature                |
| 4        | **not** setting the power      |
| 5        | **not** setting the current    |
| 6        | **not** setting the voltage    |
| 7        | fine step size                 |

## PC to supply

Only accepted in remote mode.

| Bytes          | Meaning                 |
|----------------|-------------------------|
| `EB 90 AA key` | press a key             |
| `EB 90 55 n`   | encoder n steps up      |
| `EB 90 CC n`   | encoder n steps down    |

n is 1 – 15. Keys: U `00`, u `01`, N `02`, I `04`, ENT `05`, F `06`, P `08`,
CE `09`, I/O `0C`.

## Observed behaviour (not in the manual)

Measured on one unit with a 47 Ω load.

- Commands sent back to back get lost; 150 ms apart worked. A command shows up
  in the status frames within about 0.5 s.
- U, I, P enter a setting mode. The encoder changes that limit, and the status
  frame follows at once. There is no timeout.
- ENT keeps the new limit. `u` restores the old one. CE restores the old value
  but **stays** in the setting mode.
- **Leaving U mode, by ENT or `u`, sets the output voltage to the voltage
  limit.** Leaving I or P mode does not touch the voltage.
- Lowering the voltage limit below the output voltage lowers the output too.
- **Outside a setting mode the encoder changes the output voltage**: 1 V per
  step, 10 mV in fine mode, no higher than the voltage limit. This setting is
  not part of the status frame; only the measured voltage is.
- Voltage limit steps are 1 V in both step sizes.
- Current limit steps are 100 mA, or 10 mA in fine mode.
- Power limit steps are 1 W. The power limit is not independent: it is voltage
  limit × current limit, and changing it changes the current limit.
- The reported power limit is sometimes 1 W higher than that product (for
  example 23.5 W for 5 V × 4.5 A).
- Frames can be half updated (new power limit, old voltage limit).
- The measured voltage is also reported while the output is off, and settles
  within about 2 s.
- I/O works inside a setting mode. A trimmed voltage survives off and on.

## Open: outliers in the measured voltage

Seen once, in SmuView, while changing from 5 V to 7.25 V: one reading of 2.64 V
on the way up and one of 10.10 V near 8 V. The current readings did not follow.
It did not recur in 40 further voltage changes (12 recorded with `probe.py`,
12 through the driver, 16 in SmuView with 1503 logged frames).

A possible explanation is that the supply changes its 16 bit value while
sending it, combining the high byte of one reading with the low byte of another:
both values fit that pattern around a change of the high byte. This is not
proven, and a real spike at the output has not been ruled out; an oscilloscope
would tell. The driver passes readings on unfiltered. `-l 5` logs every frame.
