# app_signal

Portable GSP controller for the sign display (device and `host/` simulator share it).

- Polls a borrowed `app_signal_fetch_fn` every 100 ms from a GSP timer (render task).
- Offline / no data: dark-grey background with "Connecting…".
- Online: redraws when `seq` or `caption` changes (or on first data after being offline):
  phrase word-wrapped into two centred 36 px lines, `SIGN · NN%` below, then the
  hearing person's caption in two centred 32 px lines (hidden when empty).
- Background by level: high `#1E8E3E`, medium `#FFC400` (dark text), low `#D32F2F`,
  idle/unknown `#2B2B2B`.

Dependencies: `esp-gsp` only. The fetch callback must not block and must outlive the
controller. `app_signal_destroy()` requires GSP dispatch to be quiesced first.

```c
app_signal_handle_t c;
ESP_ERROR_CHECK(app_signal_create(ui, my_fetch, my_ctx, &c));
```

`host/platform_pc.c` replays a scripted feed (connecting, all levels, a long phrase,
an outage, recovery) for `python mosaico.py project sim`.
