# Bench acceptance

The equipment a feature has to work on is one Companion, one Repeater and a phone. Every acceptance step is first run by the
scripts in [`tools/bench/`](../tools/bench/README.md) on test boards in the same roles: a script on the bench host takes the
phone's place on the Companion, over Bluetooth. What the phone app shows on screen stays a short look by a person.

## `repeater`: log in, read status, run a command

Before the run, the Companion holds the Repeater as a contact, both use a private radio setting (the check refuses a public
preset), and the Repeater's password is not the stock default, which opens nothing over the air.

```sh
read -rs MECON_REPEATER_PASSWORD && export MECON_REPEATER_PASSWORD
python3 tools/bench/companion_checks.py --name <companion> repeater --repeater <name or public-key prefix>
python3 tools/bench/companion_checks.py --port <companion USB port> repeater --repeater <name or public-key prefix>
```

It logs in, requests the status and sends `ver` to the Repeater as a direct message. Each step prints a `PASS` or `FAIL` line
with what was decoded, the first line is the verdict, and the exit status is 0 only when every step passed. The password is
never printed. `--password` passes it as an argument instead, where other users of the host can see it in the process list.

- A wrong password draws no answer at all, so it reads as a login timeout, the same as a Repeater out of range.
- Over USB the waits are longer (180 s for the login and the status, 240 s for `ver`). Opening the port resets an ESP32
  Companion, and a board that has just booted counts the hour before as fully used, so its first packets wait about a minute
  for airtime. A pass over USB took about three minutes on the bench. `--timeout-s` and `--cli-timeout-s` set the waits.
- `ver` needs an administrator's login; a guest or read-only login runs no command.
- A command line is a write on the Companion, so a Companion that refuses unsigned changes answers `not-permitted`.
- The check reads the Companion's queued messages off the device: run it on a bench Companion, not on one in daily use.
