# Greeter compositor deployment

Install the project with `task install:system`, or configure CMake with `-DCMAKE_INSTALL_PREFIX=/usr` before running
`sudo cmake --install`. The task also provisions the state directory through
`systemd-tmpfiles --create holonight-greeter.conf`. Do not use `cmake --install --prefix /usr` with a build configured
for another prefix: GNUInstallDirs resolves `/etc` layout during configuration. Then merge the documented example
into greetd configuration. The release launcher is:

```sh
/usr/bin/holonight-greeter-session --config /etc/holonight/greeter.toml
```

The release default is isolated Hyprland. The generated greeter Lua configuration disables Xwayland, so the
login screen runs Wayland-only. This setting applies only to the greeter compositor. Cage is a rescue backend selected in configuration or with `--backend
cage`; it uses the first configured XKB layout and does not expose runtime switching. There is deliberately no
automatic fallback. Recovery is to switch to another VT, restore the prior direct Cage greetd command, and restart
greetd. CMake installation never owns or modifies `/etc/greetd/config.toml`.

## Private home for the Arch greeter account

Save your desktop work. Check the configured greetd VT in
`/etc/greetd/config.toml`, then switch to a different text console and sign in
as your regular admin user. Keep that console open. The steps below assume
greetd uses TTY1 and your recovery console is TTY2 (Ctrl+Alt+F2).

1. Run `getent passwd greeter` and record the current home for rollback.
   The affected Arch account has `/` as its home.
2. Run `sudo systemctl stop greetd.service`. Continue only if it succeeds.
   Run `pgrep -a -u greeter`. If processes are listed, run
   `sudo loginctl terminate-user greeter` and repeat the process check.
   Proceed only when `pgrep` prints nothing and returns status 1. If
   processes persist, start greetd again and investigate before continuing.
3. If `/var/lib/greeter` is absent, create it with
   `sudo install -d -m 0700 -o greeter -g greeter /var/lib/greeter`.
   Verify with `sudo stat -c '%F %a %U:%G %n' /var/lib/greeter`.
   Proceed only if it is a directory with mode 700 and owner and group
   `greeter:greeter`. A symbolic link or unexpected ownership needs
   investigation before reuse.
4. Run `sudo usermod -d /var/lib/greeter greeter`. Use `-d` alone because
   `-m` would request a move from the previous home, `/`. Keep PAM intact.
   Confirm the new home with `getent passwd greeter`, record the current time,
   then run `sudo systemctl start greetd.service`.
5. Return to TTY1 with Ctrl+Alt+F1. Log in, log out, and log in again. After
   each login settles, check for leftover processes with
   `pgrep -a -u greeter`. Use `sudo journalctl -b --since 'YYYY-MM-DD HH:MM:SS'`
   with the recorded time to check for new writes failing under `/.local`.
   Use the same time with `sudo coredumpctl --since 'YYYY-MM-DD HH:MM:SS' list /usr/bin/Xwayland`.
   Investigate any recurring processes or Xwayland crashes separately.

To roll back, return to TTY2, stop greetd and clear greeter processes as
above. Run `sudo usermod -d / greeter` if `/` was the recorded home, then
`sudo systemctl start greetd.service`.

## Rescue compositor

The explicit rescue invocation is:

```sh
/usr/bin/holonight-greeter-session --backend cage --config /etc/holonight/greeter.toml
```

Its built-in Cage output policy is `-m extend`, so every connected output receives a surface.

## Failure diagnosis

Keep the direct Cage command recorded as the rescue rollback. From
an isolated VT, run either `/bin/true` or the greeter as the child (interactive login and VT switching must be
performed manually):

```sh
/usr/libexec/holonight-greeter/holonight-greeter-cage-diagnostic /bin/true
/usr/libexec/holonight-greeter/holonight-greeter-cage-diagnostic holonight-greeter
```

The launcher records Cage's version, `WLR_DRM_DEVICES`, wlroots backend/output discovery, and Cage's exit status. It
leaves Cage stderr directly connected to the journal and emits no ANSI sequences itself. To isolate a hybrid-GPU
failure, set `WLR_DRM_DEVICES` to one resolved DRM device path per run; do not make that constraint permanent until a
single-device trigger is demonstrated.

Collect evidence without authentication payloads:

```sh
journalctl -b -u greetd --no-pager
journalctl -b /usr/bin/holonight-greeter --no-pager
coredumpctl info cage
coredumpctl list cage
```

From the repository, `task troubleshoot` runs the greetd journal, Cage coredump, and greetd service-status checks for
the last ten minutes. Run it after each manual login cycle.

For a repository build without changing the installed greeter or primary greetd configuration, run `task live:test`
from the existing session. It builds under `/tmp/holonight-greeter-live`, stages `greetd-live.toml`, and starts a
separate greetd instance with:

```sh
sudo greetd --config /tmp/holonight-greeter-live/greetd-live.toml \
  --socket-path /run/greetd-holonight-live.sock --vt 2
```

The temporary session uses the installed session launcher and `/etc/holonight/greeter.toml`. It temporarily stops
`getty@tty2`, restores
its prior active state on exit, enables compositor core dumps, and records foreground output in
`/tmp/holonight-greeter-live/greetd-live.log`. It does not stop or reconfigure the primary greetd service and does not
switch focus; switch to VT2 and interact with it manually.

Install matching Cage, wlroots, and Wayland debug symbols before capturing a backtrace. Compare packaged Cage 0.3.1
with `/bin/true` and the greeter, then a debug build of a pinned current wlroots-0.20-compatible upstream revision.
If upstream survives ten teardown cycles, package that exact commit with the Arch recipe and retain the official
package for rollback. If it still fails, identify the listener at `cage+0x92bd`, validate a minimal output-destroy
lifecycle patch under ASan/UBSan in a nested compositor, and package that patch against 0.3.1. Record the tested
package version and commit in the SDD; no revision has been accepted yet.

Write down rollback before replacing Cage. For an official package still present in pacman's cache, use:

```sh
sudo pacman -U /var/cache/pacman/pkg/cage-0.3.1-*.pkg.tar.zst
```

Success requires ten isolated-VT cycles without a Cage core or greetd restart, followed by one normal reboot. Record
the date, `cat /proc/sys/kernel/random/boot_id`, `cage -v`, package revision, and results from `journalctl -b`,
`journalctl -b -u greetd`, and `coredumpctl list cage` in the follow-up SDD.
