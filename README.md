# DPS-4005PFC driver for sigrok / SmuView

A libsigrok hardware driver (`dps-4005pfc`) for the Voltcraft DPS-4005PFC power supply,
for use with [SmuView](https://github.com/knarfS/smuview) and `sigrok-cli`.

## Build

libsigrok drivers cannot be loaded as plugins, so libsigrok and SmuView are
built from source into `build/prefix`. Nothing is installed system wide, and a
SmuView AppImage will not see the driver. On Debian 13:

```sh
sudo apt install git build-essential autoconf automake libtool pkg-config cmake \
    libglib2.0-dev libzip-dev libserialport-dev libusb-1.0-0-dev \
    libglibmm-2.4-dev libsigc++-2.0-dev doxygen python3-dev libboost-dev \
    qtbase5-dev libqt5svg5-dev libqwt-qt5-dev
scripts/build.sh
```

## Use

1. Connect the supply by RS-232. DTR has to be wired, it powers the interface.
2. Press **REM** on the supply. Without it, readings work but settings do not.
3. Start SmuView:

```sh
build/prefix/bin/smuview -D -d dps-4005pfc:conn=/dev/ttyUSB0
```

With the system's `sigrok-cli`:

```sh
export LD_LIBRARY_PATH=$PWD/build/prefix/lib
D=dps-4005pfc:conn=/dev/ttyUSB0
sigrok-cli -d $D --show
sigrok-cli -d $D --continuous -O analog
sigrok-cli -d $D --config voltage_target=3.3 --set
```

| Setting          | Range     | Resolution | In SmuView |
|------------------|-----------|------------|------------|
| `voltage_target` | 0 – 40 V  | 10 mV      | yes        |
| `current_limit`  | 0 – 5.1 A | 10 mA      | yes        |
| `enabled`        | on / off  |            | yes        |
| `power_target`   | 0 – 204 W | 1 W        | no         |

## Things to know

The supply has no "set value" command; the driver presses front panel keys and
turns the encoder, watching the result. This has consequences:

- **Settings take a few seconds.**
- **The voltage can overshoot by up to 1 V.** If the new value needs another
  whole-volt limit, the supply first outputs that next whole volt and is then
  trimmed down (3.3 V is reached by way of 4.0 V). This also happens when
  lowering the voltage, and on the first voltage change after connecting.
  Switch the output off first if the load cannot take that.
- **The set voltage is not reported by the supply.** After connecting,
  `voltage_target` shows the whole-volt limit until you set a value.
- **Set values and readings differ slightly** (on the tested unit the display
  reads 20 – 40 mV above the setting).
- **There is no real power limit.** The supply's P limit is always voltage
  times current limit, so `power_target` just sets the current limit, and a
  later voltage change alters the power again.
- **SmuView's sliders act while you drag**, so the output can follow values you
  only pass over. Type the value instead if the load is sensitive.
- **Rare outliers in the voltage readings** can appear during a change, see
  [docs/protocol.md](docs/protocol.md).
- If the acquisition stops during an adjustment, the setting can end up between
  the old and the new value (the lower side is preferred, but see the overshoot
  note for voltage).

## Development

```sh
scripts/build.sh libsigrok
python3 -m unittest discover tests     # against the simulator, about 3 minutes
tools/simulator.py                     # fake supply: conn=tcp-raw/127.0.0.1/4005
tools/probe.py monitor                 # decode a real supply without sigrok
```

The protocol and the observed behaviour are described in
[docs/protocol.md](docs/protocol.md). The driver sources are licensed under the
GPL version 3 or later, like libsigrok.
