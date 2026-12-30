# Manuals

Local copies of reference manuals so we never re-fetch. **Grep the key facts
below before opening a PDF** — they're the numbers we keep needing for
protocol (`docs/02`) and control (`docs/13`) work.

## Vendor — Dettson (the OEM equipment SlyTherm replaces)

### `dettson-chinook-modulating-furnace-install.pdf`
Chinook modulating gas furnace (this install = **C105-M-V**), install manual.
- **Cooling airflow DIP (S3-2/S3-1)** — Table 60 CFM (1st/2nd stage) for C105-M-V:
  OFF/OFF **1590/1750**, ON/OFF 1240/1695, OFF/ON 1055/1465, ON/ON 870/1245.
  One step down ≈ −22 to −34 % airflow. S3-3/4 = ±10 % trim (Table 12).
- **S5 (Table 14):** S5-1 = on-demand dehumidification via **HUM STAT** terminal
  (humidistat required); S5-2 = 1st-stage cooling airflow (70-80 % vs **50 %**
  of 2nd stage). Installer noise-derate lives here (#152).
- **S4 (Table 13):** heat-rise 55/60-65 °F; 1-stage vs 2-stage t-stat; continuous-fan
  normal vs higher CFM.
- **HUM STAT terminal:** furnace-side humidification AND/OR dehumidification input.
- **Fan-off delay is internal** (System menu: AC/HP ON delay 5-120 s, OFF delay
  5-240 s) — do NOT duplicate on the bus (#142 finding).
- Heating CFM Table 59; the IFC maps airflow to fire rate internally.

### `dettson-communicating-thermostat-R02P032-install.pdf`
Dettson communicating thermostat (R02P032 family; the OEM stat on the wall).
- **Temp setpoint range:** 41–95 °F.
- **De-Hum setpoint:** **40–95 %, default 60 %** (cooling season; DEHUM_DEMAND `0x62`).
- **Humidification setpoint:** **20–50 %** (heating season only; HUM_DEMAND `0x63`).
- **Humidity deadband:** 2–20 %, **default 5 %** (hysteresis on hum/dehum engage).
- **Humidity adjustment:** −9 to +9 %, default 0 % (offset/calibration).
- Mode via SYSTEM key; setpoint via up/down. Bus behavior decoded in `docs/02`
  (setpoints/modes are NOT transmitted — only the demands they produce).

## Vendor — Sinopé (the thermostat that runs the equipment since 2026-12-15)

### `sinope-th6500wf-install-config-guide.pdf`
TH6500WF Wi-Fi thermostat and TB6500 connection module, installation and
configuration guide (doc 660-6727-0006, 90 pages). Source:
<https://support.sinopetech.com/wp-content/uploads/2026/08/660-6727-0006-01072026-Installation-Configuration-Guide-TH6500WF-ENG.pdf>
- **TB6500 terminals (p. 6):** `R` = 24 Vac from the heat pump, `Rh` = 24 Vac from
  the furnace, `W1` = first-stage heat or first-stage auxiliary, `O/B`, `Y1`, `Y2`,
  `DE / L` = dual-energy input or heat pump "L" wire, and a second `C` beside it.
  Each output has an LED on the module.
- **Input connection DE (p. 24):** Dual energy / "L" Heat pump / None.
- **Dual energy (p. 32, Wiring 26 p. 81):** a dry contact between `DE` and `C`.
  "When the dual energy input is activated, the thermostat will use only the
  heating connected to the auxiliary heating stage." An open contact has no
  setting of its own: the thermostat then runs its normal heat pump logic.
- **Installation type (p. 26):** Add-on = auxiliary on means heat pump off.
- **Heat pump logic (p. 31-32):** auxiliary starts after "Heat pump try time"
  (30 min to 8 h); below "Balance point" (-30 to 0 °C, default -15 °C) heating
  goes to auxiliary and the heat pump stops.
- **Wiring 16 (p. 71), heat pump with a furnace, two transformers:** a heat pump
  defrost output needs a relay so the signal comes from the furnace transformer.
- **Equipment testing (p. 28):** thermostat Settings, Equipment configuration.
  Switches chosen outputs on one at a time. Use this to prove each wire.
- **Module inputs (p. 53):** `DE` and `HRV` are for dry contacts and tolerate up
  to 10 kΩ. Outputs 0.5 A each, 2 A in total.

## Vendor — Gree (FLEXX heat pump, outdoor unit and coil)

### `gree-flexx-quick-start-guide.pdf`
FLEXX quick start guide (16 pages). Source:
<https://www.greecomfort.com/assets/our-products/flexx/documents/flexx-quick-start-guide-a.pdf>
- **Thermostat wiring for dual fuel (p. 15):** one transformer. Thermostat `Y` and
  `B` are spliced straight through to the outdoor unit. `R` and `C` run from the
  furnace strip to the outdoor unit. Outdoor `W1/D` goes to furnace `W`.
- `B` is energised in heating. `W1/D` is the outdoor unit's defrost output.
- Outdoor DIP switches (p. 3): 1 = capacity, 2 = defrost mode, 3 and 4 = operating mode.

### `gree-flexx-service-manual.pdf` (kept locally, not in git: 48.5 MiB)
FLEXX service manual. Source:
<https://www.greecomfort.com/assets/our-products/flexx/documents/flexx-service-manual-a.pdf>
Its full text is in `text/gree-flexx-service-manual.md`. It covers the A-revision
models; check the diagram on the unit itself.
- **Error codes (3.3):** shown on the outdoor main board's LED display. E1 high
  pressure, E3 low pressure, E4 discharge temperature, F2/F3/F4/F6 sensors,
  H4 overload, H5 IPM, H6 DC fan, Lc start-up failure, P6 board-to-driver
  communication, PL/PH bus voltage, C4 jumper cap.
- **Lock-outs (2.2.3):** a second E1, or repeated E3 or E4, does not clear by
  itself. The unit must be switched off and on again.
- **Forced operation (2.3.7):** hold `SW1` about 5 s, step to `09`, then `SW2` or
  `SW3` selects forced cooling or heating, `SW1` saves. Runs the unit with no
  thermostat signal.

## Reading these

`text/` holds each vendor PDF as Markdown with `<!-- page N -->` markers, made
with `megapdf-cli extract <file.pdf> --format md --out <file.md>`. Grep the text
first. Diagrams are images, so open the PDF page for those.

## Ours (SlyTherm product docs, built by CI — see manual/)
- `INSTALLATION_MANUAL.pdf`, `USER_MANUAL.pdf`
