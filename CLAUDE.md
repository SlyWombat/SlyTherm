# SlyTherm: rules for Claude Code sessions

These are the rules that always hold in this repository. Longer notes and
background live in each session's memory, not here.

## Direction

- CT-485 thermostat mode is frozen. Keep it building and tested, and change it
  only to fix a fault. New work is dashboard mode (`docs/18-dashboard-mode.md`).
- GitHub issues are the record. Search open and closed issues before starting,
  and put decisions on the issue.

## Git and releases

- Commit and push straight to `main`. No feature branch and no pull request
  unless the owner asks for one.
- Release only when the owner says "release". Until then: no tag, no `VERSION`
  bump, no change to `firmware/catalog.json`, no GitHub release, no fleet OTA.
- This repository is public. Commit no real names, email addresses, personal
  paths, private host names, Wi-Fi or MQTT secrets.

## Building and checking

- Before saying a build passes, check that the env's `build_src_filter`
  compiles the file you changed. Controller code needs `-e thermostat` or
  `-e thermostat_s3_tx`; the hub is `-e dashboard_s3`.
- Run `pio test -e native` for any change under `lib/`.
- Report what you checked and what you did not. A screenshot check is not a
  check at the wall.

## Hardware

- Prefer a signed OTA update to USB. Ask the owner which serial port the board
  is on before every USB flash command.
- Never look for, read or copy the OTA signing key. Sign with the house signing
  tool only.
- Run and watch hardware commands yourself. Do not hand the owner commands and
  rely on what they report back.

## Home Assistant

- Home Assistant belongs to its own project. Never edit a live Home Assistant
  config, call a service that changes its state, or restart it.
- What SlyTherm ships for Home Assistant goes in `ha/` (blueprints, reference
  packages) with apply steps. Work for Home Assistant is an issue on that
  project.

## Control policy

- Take control policy from the research literature, not intuition. Treat the
  owner's control ideas as hypotheses to validate.
