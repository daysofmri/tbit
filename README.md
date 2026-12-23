# tbit

a tiny habit tracker for your terminal. one dot a day.

<img src="demo.gif" width="720" alt="marking a day's habits in tbit, then looking back over the whole year" />

### usage

```bash
tbit
```

press `a` to add a habit, then `space` each day you do it. that's the whole idea.

| key | what it does |
| --- | --- |
| `space` | mark the day done, or take it back |
| `↑` `↓` | pick a habit |
| `←` `→` | pick a day, to fill in ones you missed. `t` jumps back to today |
| `1` to `6` | 7 days, 30, 90, a year, everything, or any number you like |
| `a` `r` `d` | add, rename, delete |
| `K` `J` | move a habit up or down |
| `u` | undo |
| `x` | wipe everything. asks first, and keeps a backup |
| `?` | all of this, inside tbit |

the mouse works too. click a dot to mark it, or a tab to change the view.

### reading it

- **strk** is how many days in a row. not having done today yet doesn't break it.
- **best** is your longest run.
- **rate** is how often you did it, counted from the day you started.

in the longer views one block covers a few days, and the more you did, the more solid it gets.

### your data

it's all in `~/.tbit/habits`, plain text, one habit to a line:

```
drink water	20261221 20261222 20261223
```

no account, no notifications, and it never goes online. to move to another machine, copy that file.

### installation

you need a c compiler:

```sh
git clone https://github.com/daysofmri/tbit && cd tbit && make install
```

that puts `tbit` in `~/.local/bin`. for somewhere else, use `make install PREFIX=/usr/local`. `make uninstall` takes it out again and leaves your habits alone.

it's one c file with no dependencies. made and tested on macos. it should build on linux too, but i haven't tried it there.

## license

[mit](LICENSE)
