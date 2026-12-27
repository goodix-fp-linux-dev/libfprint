# Goodix 27c6:5117 — TLS pre-shared key

The Goodix 51xx sensors talk to the host over a TLS 1.2 channel secured with a
32-byte pre-shared key (PSK). Older units accept the vendor default key that is
hard-coded in `goodix511.h` as `goodix_511_psk_0`. Units that Windows has
provisioned (including the **27c6:5117 / GF3658** this driver adds) no longer
accept that default: the sensor holds its own 32-byte PSK, and the host must
present the matching key or the handshake fails.

That per-sensor key is **not shipped** with this driver. It may be specific to a
single unit or Windows installation, so publishing one recovered from a given
machine would help nobody else and would needlessly expose that machine's key.
You recover your own and supply it at run time.

## Supplying the key at run time

Put the 32 raw bytes of your PSK in a file and point the driver at it:

```bash
export GOODIX_TLS_PSK_FILE=/path/to/goodix511.psk
```

`install_tls_psk()` reads that file when the variable is set and the file is
exactly 32 bytes; otherwise it falls back to the placeholder array in
`goodix511.h` (all zeros), which will **not** authenticate against a
provisioned sensor.

### Under fprintd

fprintd runs as a system service, so set the variable in a systemd drop-in and
keep the key readable only by root:

```ini
# /etc/systemd/system/fprintd.service.d/override.conf
[Service]
Environment=GOODIX_TLS_PSK_FILE=/etc/goodix/goodix511.psk
```

```bash
sudo install -d -m 700 /etc/goodix
sudo install -m 600 goodix511.psk /etc/goodix/goodix511.psk
sudo systemctl daemon-reload
```

## Recovering the key from Windows

The key lives in the Windows Goodix driver's credential cache
(`%ProgramData%\Goodix\...`), sealed with DPAPI under machine-scope with a
secondary entropy value the driver derives internally. Recovering it means:

1. Copy the cache blob and the machine's DPAPI material (the `SYSTEM` and
   `SECURITY` registry hives) from the Windows install — offline is fine.
2. Decrypt the machine DPAPI master key from those hives.
3. Reproduce the Goodix secondary entropy and DPAPI-unprotect the blob to get
   the 32-byte PSK.

This only recovers a key for a sensor **you own**, from **your own** machine's
data. Treat the result as a secret: never commit it, and keep the file
root-only. `*.psk` is in `.gitignore` for that reason.
