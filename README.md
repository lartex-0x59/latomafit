# latomafit

A full-screen Pomodoro planner and timer for your terminal. Tell it how much free time you have, and it works out how many pomodoros fit.

[日本語版 README](README.ja.md)

![Demo (1-minute phases, sped up)](docs/demo.gif)

## Features

- Adjust work time, breaks, long-break interval and the number of pomodoros
- Fit to free time: enter minutes or an end time (HH:MM)
- Automatic or manual phase change
- Big countdown, progress bar and expected end time
- Change settings while the timer is running
- Study summary when you finish or stop
- English and Japanese UI
- Settings saved to `latomafit.json`
- No external libraries (Windows, and POSIX systems such as Linux)

## Build

```sh
gcc -std=c99 -O2 -Wall -Wextra -o latomafit latomafit.c
```

On Windows, use MSYS2 UCRT64.

## Keys

| Screen | Key | Action |
|---|---|---|
| Setup | `Up` / `Down` | Select an item |
| Setup | `Left` / `Right`, `-` / `+` | Change by 1, or by 5 |
| Setup | `e` | Type a value |
| Setup | `t` | Fit to free time |
| Setup | `Enter` | Start (or apply changes) |
| Timer | `Space` | Pause or resume |
| Timer | `n` / `r` | Skip or restart the phase |
| Timer | `Enter` | Next phase (manual mode) |
| Timer | `s` | Change settings (timer stops meanwhile) |
| Both | `g` | Switch language |
| Setup | `w` | Save settings |
| Both | `q` | Quit or go back |

## Settings file

`latomafit.json` is read from and written to the current folder. It is saved when you start a timer, press `w`, or quit.

```json
{
  "work": 25,
  "short_break": 5,
  "long_break": 15,
  "cycles": 4,
  "long_every": 4,
  "manual": false,
  "language": "en"
}
```

## Checking the release exe

Compare the output of `certutil -hashfile latomafit.exe SHA256` with the hash in the release notes.

## License

MIT License (see [LICENSE](LICENSE))
