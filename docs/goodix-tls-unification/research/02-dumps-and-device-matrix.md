# 02 — Goodix community dumps, captures & device matrix

**Scope:** `goodix-fp-linux-dev/{goodix-fp-dump, goodix-wireshark, goodix-firmware, goodix-ghidra}` plus other public Goodix RE assets found via GitHub/web search, and relevant artifacts already on this machine.
**Date:** 2026-12-31. **Method:** GitHub git-trees API (recursive), shallow read-only clones under `/tmp/opencode/findings/clones/`, direct inspection, and execution of the Python code with hardware modules stubbed (vector generator: `/tmp/opencode/findings/gen_vectors.py`, output: `vectors-output.txt`). The protected clones (`/tmp/opencode/vyrm1n-55a2`, `/tmp/opencode/community-pr`, `/home/sugeethjsa/libfprint-v1.94.100`) were only read.

> **Headline:** the four target repos contain **zero `.pcap/.pcapng/.cap`, zero raw image files and zero JSON/TLV traces**. The only recorded traffic-like data are two UTF-16 Windows text traces (`log/WBDI.log`, `log/ENGINE.log`). The real USB captures and raw frames live in **other GitHub repos / issue attachments** — the best being the **buxel `goodixtls511` pcapng+umockdev bundle** (TLS-PSK, PID 5110, 1196 packets), **tlambertz's eight 55a2 pcapngs**, the **daemonhorn 533c pcapng**, and the **issue #82 55a2 raw frame hex**. See §2.2–2.4.

---

## 1. Device matrix (Python reference drivers in `goodix-fp-dump`)

All devices are USB VID **0x27C6**. "TLS" below means the *image* channel is wrapped in TLS-PSK; the command channel is the plaintext `0xA0` message-pack framing. Every script writes PGM files into the current working directory; none writes a capture.

| Entry script(s) → PID | Driver / transport | TLS / PSK | Sensor geometry, packed frame & read size | Frame assembly / image path | Config & calibration source | PSK / firmware details | Output files |
|---|---|---|---|---|---|---|---|
| `run_5110.py` → **0x5110** | `driver_51x0.py`; USB bulk (`USBProtocol`) | **TLS-PSK** via external `openssl s_server -nocert -psk 00…00:4433`; image replies flag `0xB0` | **80×88 = 7040 px → 10560 B** 12-bit packed; openssl stdout read **10573 B**, strip `[8:-5]` (TLS record overhead 13 B) | Single `mcu_get_image(b"\x01\x00")` per frame; `tool.decode_image` 6 B→4 px; one clear + one finger | Inline `DEVICE_CONFIG` **256 B**; OTP read (64 B) parsed for CRCs/tcode/DAC/FDT-offset; DAC regs `0x0220/0x0236/0x0238/0x023a`; fixed FDT mode blobs | PSK=32×00; white-box 96 B; `PMK_HASH=ba1a8603…d72d43`; PSK flags read `0xbb020003`; FW `GF_ST411SEC_APP_12117`; CRC-32/MPEG only | `clear.pgm`, `fingerprint.pgm` |
| `run_5120_spi.py` → **0x5120** | `driver_51x0_spi.py`; **SPI** (`SPIProtocol`, spidev0.0 + GPIO IRQ 279) | Same openssl TLS-PSK path | Same 80×88 / 10573 B | Same as 5110 | Same inline config/OTP logic (chip init NOP/enable commented out) | Same constants/FW; SPI framing `cc f2 <seq16>` (see §3) | `clear.pgm`, `fingerprint.pgm` |
| `run_5117.py` → **0x5117** | `driver_51x7.py`; USB bulk | openssl TLS-PSK; flag `0xB0` | **80×88**, read **10573 B** `[8:-5]` | 3 captures: `clear-0`, `fingerprint`, `clear-1`; fixed sensor reg writes (`0x0220=78 0b`, `0x0236=b9 00`, …) | Inline `DEVICE_CONFIG` 256 B (last bytes differ from 51x0); OTP only length-checked (≥32 B), not parsed | Same PSK/PMK `ba1a86…`; FW `GF_ST411SEC_APP_12109` | `clear-0.pgm`, `fingerprint.pgm`, `clear-1.pgm` |
| `run_521d.py` → **0x521D** | `driver_52xd.py`; USB bulk | openssl TLS-PSK; image flag **`0xB2`** (`…_SECURITY_DATA`), code strips **9 B** before TLS (`[9:]`) | **80×64 = 5120 px → 7680 B**; read **7684 B** `[:-4]` | 4 background frames `clear-0..3` (FDT reg `0x022c` toggled `0a 03/0a 02`) + 1 `fingerprint` | `DEVICE_CONFIG` 256 B + `DEVICE_POV_CONFIG` **40 B**; no OTP parse | PSK read flags **`0xbb020001`** (offset 0, len 32); write uses len 114/off 0 + prefix `56a5bb956b7c8d9e0000`; `PMK_HASH=66687aad…` = **SHA-256(32×00)**; FW HMAC KDF (§3.10); FW `GFUSB_GM168SEC_APP_10019` | `clear-0..3.pgm`, `fingerprint.pgm` |
| `run_532d.py` → **0x532D**; `run_538d.py` → **0x538D** | `driver_53xd.py`; USB bulk | openssl TLS-PSK; flag `0xB2`, strip 9 B | **80×64**, read **7684 B** `[:-4]` | Same 4×clear + finger flow as 52xd | 256 B config (52xd variant, different tail/checksum); no POV blob | Same `0xbb020001`, PMK `66687aad…`, HMAC KDF; FW `GF5298_GM168SEC_APP_13016` | `clear-0..3.pgm`, `fingerprint.pgm` |
| `run_5385.py` → **0x5385**; `run_5395.py` → **0x5395**; dumpers `dump_5335/5385/5395.py` → **0x5335/5385/5395** | `driver_53x5.py` + **`wrapless.py`**; USB bulk | **In-repo custom "GTLS"** (no openssl): PSK zero, TLS-PRF session keys, AES-128-CBC + HMAC-SHA256 + GEA stream cipher (`GTLSContext`, `wrapless.py:596`) | **108×88 = 9504 px → 14256 B** packed; decrypted directly by `Device.get_image` → `tool.decode_image` | Calibration frame saved as `clear.pgm`; one `raw_finger.pgm`; FDT base generation/validation; no stripe stitching | `DEFAULT_CONFIG` **256 B**, runtime TLV section edits (`replace_value_in_section`) + `fix_config_checksum`; OTP hash-table verification; tcode/dac/delta derivation from OTP | PSK hash read via production cmd `0xB003`; white-box write `0xB002`; sealed PSK `0xB001`; expected hash = SHA-256(zero PSK) `66687aad…`; FW `GF5288_HTSEC_APP_10011/10020`; dumper reads flash via cmd `0xF1` | `clear.pgm`, `raw_finger.pgm`; dumper writes **`iap_firmware.bin`, `app_firmware.bin`** |
| `run_5503.py` → **0x5503** | `driver_5503.py`; USB bulk | openssl TLS-PSK; flag `0xB2`, strip 9 B | **80×64**, read **7684 B** `[:-4]` | 2 clear frames + `fingerprint-0`; POV image check; FDT down/up blobs with 16-bit LE coordinates | 256 B config (first byte `0x58`); `set_drv_state` twice; `mcu_get_pov_image`/`pov_image_check` | PSK flags **`0xbb020007`**; `PMK_HASH=81b8ff49…e50361` (**not** plain SHA-256 of zero); HMAC KDF; FW `GF3208_RTSEC_APP_10062` | `clear-0/1.pgm`, `fingerprint-0.pgm` |
| `run_55a4.py` → **0x55A4**; `run_55b4.py` → **0x55B4** | `driver_55x4.py`; USB bulk | openssl TLS-PSK; flag `0xB2`, strip 9 B | **88×108 = 9504 px → 14256 B**; read **14260 B** `[:-4]` | 2 clear + 1 finger; FDT mode/down blobs (14-byte) | 256 B config (first byte `0x60`); OTP read (one 32 B sample in comment) | `0xbb020007`; PMK `81b8ff49…`; HMAC KDF; FW `GF3268_RTSEC_APP_10041`; erase delay 50 | `clear-0/1.pgm`, `fingerprint.pgm` |
| *(not in repo)* **0x55A2** | Issue #82 + `tlambertz` + `buxel goodixtls511`; community C drivers | TLS-PSK zero | Issue #82: **14256 B/frame**, strip layout 70×204 B lines, two 52-px segments ≈ 51×138; `tlambertz/capture.py`: **56×176**; C driver `goodix55a2-image.c` uses its own width/height constants | Two-segment strip assembly + transpose in C (`goodix55a2_unpack_frame`) | Windows `wbdi.dll` config at offset `0x1b0c90` (55x4-style), checksum via 0xA5A5 algorithm | FW `GF3208_RTSEC_APP_10063` factory / `10062` flashed; chip id `08a40022`; tlambertz FW `GF3206_RTSEC_APP_10056` | Raw hex frame in issue #82; PGM/PNG on this machine |

**Cross-cutting notes**

- The brief's `driver_5395.py` does **not** exist: `run_5395.py` (and `run_5385.py`) call `driver_53x5.main(PID)`. Likewise `dump_5335/5385/5395.py` are 3-line shims to `dumper_53x5.main`. All eight real `driver_*.py` files are covered by the rows above.
- **All PSKs are the all-zero 32-byte PSK** after provisioning; the same 96-byte `PSK_WHITE_BOX` blob is embedded in every driver. The operational PSK is what openssl/GTLS uses; the white-box blob is what is written to the device's PSK slot.
- **PMK hash families:** `52xd/53xd/53x5` expect `SHA256(00×32)=66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925`; `5503/55x4` expect `81b8ff490612022a121a9449ee3aad2792f32b9f3141182cd01019945ee50361`; `51x0/51x7` expect `ba1a86037c1d3c71c3af344955bd69a9a9861d9e911fa24985b677e8dbd72d43`.
- **Firmware HMAC KDF** (`52xd/53xd/5503/55x4`, e.g. `driver_55x4.py:83-89`): `raw = (u16be(32)+PSK)*2`; `pmk=SHA256(raw)`; `pmk_hmac=HMAC_SHA256(pmk, bytes(1..64))`; `fw_hmac=HMAC_SHA256(pmk_hmac, firmware)`. Computed for zero PSK: `pmk=a3a39d63…4824aa`, `pmk_hmac=0ac39058…266983a`. `51x0/51x7` use CRC-32/MPEG only.
- **No stripe/frame reassembly exists in the Python drivers** — every capture is treated as one complete packed frame; only the external 55a2 C code and issue #82 describe strip segmentation.
- `run_*.py` are 3-line shims calling `<driver>.main(0xPID)`; `dump_5335/5385/5395.py` are 3-line shims to `dumper_53x5.main`.

---

## 2. Exact inventory of dumps / captures / logs

### 2.1 The four target repositories (at `HEAD`, 2026-05-30 last push for dump/firmware)

#### `goodix-fp-dump` (master, MIT, 5,132 KB) — full recursive tree inspected

**No `.pcap/.pcapng/.cap`, no `.bin/.raw/.pgm/.bmp/.png`, no JSON/TLV trace files are tracked.** The only recorded data:

| Path | Size | Format / content |
|---|---:|---|
| `log/WBDI.log` | 284,826 B (1,123 lines) | **UTF-16LE Windows WBDI driver trace** (GFDrv, build Dec 10 2020, session 05-08 09:44–09:48). Identifies `USB\VID_27C6&PID_5110&REV_0200`, driver 1.1.124.12, FW `GF_ST411SEC_APP_12117`. Contains decoded command traces (`UsbSendDataToDevice … cmd0-cmd1-Len-ackt`), the PSK provisioning flow (332 B sealed → 32 B PSK → 96 B white-box → 32 B hash), FDT/POV events. Converted copy: `/tmp/opencode/findings/WBDI.utf8.txt`. |
| `log/ENGINE.log` | 63,790 B (245 lines) | **UTF-16LE GFEngine trace** from the same 5110 session; `_GetSensorInfo` reports **`imagecol 80, imagerow 64, chipid 0x2504, sensorType 12`**, algorithm `Milan_v_3.02.00.15`, solution string `1.1.124.12_GF_ST411SEC_APP_12117_GF3658_ST`; `EngineAdapterAcceptSampleData` template/algorithm messages. Note the engine's 80×64 differs from the Python 5110 path's 80×88 frame. Converted: `ENGINE.utf8.txt`. |
| `log/goodix_enable_logs.reg` | 692 B | Registry file enabling verbose Goodix WBDI/Engine logs (`LogLevel=9`, `LogTarget=1`). |
| `log/README.md` | 223 B | Explains logs come from `C:\ProgramData\Goodix` after applying the `.reg`. |
| `wireshark/goodix_message.lua` | 19,887 B | Lua dissector for the `0xA0` pack + command protocol; calls Wireshark TLS dissector for `0xB0`/`0xB2` (strips 9 B for B2); includes pack reassembly state machine. |
| `wireshark/wrapless_goodix_message.lua` | 23,238 B | Lua dissector for the wrapless/GTLS (53x5) protocol with PSK/GTLS/image/FDT field trees. |
| `wireshark/README.md` | 264 B | Install instructions only. |
| `firmware` (submodule) | gitlink `160000` @ `7b9a828d1d14dee587d9c900505233188c23a92d` | Points at `goodix-firmware` master. |

Note: the two `.log` files are text traces, **not** USB captures — useful as command-sequence/known-answer references, not byte-level URB vectors.

#### `goodix-wireshark` (master, MIT, 15 KB)

**No captures.** `README.md` (215 B): *"Further work is planned to provide captures for every device."* Contents: `dissectors/general.lua` (19,887 B, same as dump repo), `dissectors/53x5.lua` (23,238 B), and `51x0.lua / 51x7.lua / 52xd.lua / 53xd.lua / 55x4.lua` which are **symlinks (mode 120000, 11-char target `general.lua`)**, plus `dissectors/README.md` (362 B).

#### `goodix-firmware` (master, MIT-licensed repo, but blobs are Goodix property — see §4)

Real blobs (regular files):

| Path | Bytes | Device / notes |
|---|---:|---|
| `51x0/GF_ST411SEC_APP_12117.bin` | 102,268 | 5110/5120 app; contains the 51x0 `DEVICE_CONFIG` signature at file offset **0x18DC0**; CRC-32/MPEG `0x8e15bb50` |
| `51x7/GF_ST411SEC_APP_12109.bin` | 75,032 | 5117 app |
| `52xd/GFUSB_GM168SEC_APP_10019.bin` | 25,200 | 521D app |
| `53x5/GF5288_HTSEC_APP_10011.bin` | 52,848 | 5335/5385 app |
| `53x5/GF5288_HTSEC_APP_10020.bin` | 53,412 | 5395 app; CRC `0x2c9de55b` |
| `53x5/MILAN_HT_IAP_10009.bin` | 12,288 | 53x5 IAP bootloader |
| `53xd/GF5298_GM168SEC_APP_13016.bin` | 24,268 | 532D/538D app |
| `5503/GF3208_RTSEC_APP_10062.bin` | 57,328 | 5503 app |
| `55x4/GF3268_RTSEC_APP_10041.bin` | 57,328 | 55A4/55B4 app; CRC `0x1666cbd7` |
| `53x5/CHECKSUMS` | 275 | SHA-256 of the three top-level 53x5 blobs |

**Symlink layout (important for tooling):** `53x5/5335/`, `53x5/5385/`, `53x5/5395/` contain symlinks whose GitHub "size" (29/25 B) is the *target path length*, not firmware size:
`5335/GF5288_HTSEC_APP_10011.bin → ../GF5288_HTSEC_APP_10011.bin`, `5385/…10011… → ../…10011…`, `5395/GF5288_HTSEC_APP_10020.bin → ../…10020…`, each `MILAN_HT_IAP_10009.bin → ../MILAN_HT_IAP_10009.bin`, and `latest/app.bin`/`latest/iap.bin` likewise. Clone with symlink support (normal `git clone` works).

#### `goodix-ghidra` (master, MIT, 18.6 MB)

**No captures.** 14 Ghidra project archives (`*.gzf`) stored as **Git LFS pointers** (~131 B text; e.g. `55x4/usbinterface.dll.gzf` pointer → LFS object 3,289,151 B). Paths: `51x0/gfspi.dll.gzf`; `52x1/{EngineAdapter,milanFusb}.dll.gzf`; `53x5/` 8 archives (GoodixEngineAdapter, Milan_Glass, WBDI_Data_Enclave, usbinterface, WUDFx02000, Fp_data_processor, two firmware `.bin.gzf`); `53xc/libfprint-tod-goodix-53xc-0.0.6.so.gzf`; `55x4/{GoodixEngineAdapter,usbinterface}.dll.gzf`. Need `git lfs pull` to use.

### 2.2 Attachments & gists from the org's issues/PRs

Downloaded copies of the two most useful attachments are in `/tmp/opencode/findings/attachments/`.

| Source | Asset | Size / format | What it contains |
|---|---|---|---|
| goodix-fp-dump **#82** (27c6:55a2 working capture) | [`55a2-empty-frame-configA.txt`](https://github.com/user-attachments/files/33291691/55a2-empty-frame-configA.txt) | 28,512 B text = **14,256 raw bytes** hex (saved locally) | One **empty-sensor decrypted 55a2 frame** ("config A"), plus the issue body documents the 70×204-B line / two-52-px-segment strip layout, chip id `08a40022`, FW 10063→10062 flash, config extracted from `wbdi.dll@0x1b0c90`. No finger → safe test vector. |
| goodix-fp-dump **#63** (27c6:5125) | [`fingerprint.zip`](https://github.com/user-attachments/files/27089978/fingerprint.zip) → `fingerprint.pcap` | zip 281,546 B; **pcap 314,686 B, 19,992 packets**, **USBPcap** link type (Windows) | Full USB fingerprint capture from a 5125 (Honor MagicBook). `tcpdump` reads USB CONTROL/BULK records. Likely contains real biometric data — treat as private. |
| libfprint **#48** (27c6:581a) | [`capture-full.log`](https://github.com/user-attachments/files/34966663/capture-full.log), [`fprintd.log`](https://github.com/user-attachments/files/34966664/fprintd.log), [`usb.txt`](https://github.com/user-attachments/files/34966667/usb.txt), [`os.txt`](https://github.com/user-attachments/files/34966666/os.txt), later [`fprintd2.log`](https://github.com/user-attachments/files/35231742/fprintd2.log), [`gm168-fprintd-journal.txt`](https://github.com/user-attachments/files/35938551/gm168-fprintd-journal.txt) | text logs | fprintd/USB logs for the 581a GM168 family; command-sequence evidence, not packet captures. |
| Gist [TheWeirdDev/b702d5c9…](https://gist.github.com/TheWeirdDev/b702d5c90c87c88d1ab54d1de80d7d56) | `goodix_55b4_nofw_0psk.py` | 11,994 B Python | 55b4 no-firmware / zero-PSK probe script (image-chunk `IndexError` discussion, issue #53). |
| Gist [twitu/baf65d45…](https://gist.github.com/twitu/baf65d454cf5ddadbdfeef480c6e618c) | 6 files (`01-device-descriptors.txt` … `05-probe-log…`, README) | ~13 KB total | 5503 descriptors, probe harness and before/after logs used to rule out goodixmoc (issue #79). |
| Gist [H3xano/e9488cff…](https://gist.github.com/H3xano/e9488cffc52348dda4265a3b2d053813) | `emulate_wb.py`, `provision_psk.py`, README | ~11 KB | 5125 white-box PSK emulation/provisioning. |
| Gist [jenujari/5798494f…](https://gist.github.com/jenujari/5798494ff5ae7bc7be22a1f7ffcbfd78) | `flash.py` (18 KB), `whitebox.py`, `probe.py`, `goodix_proto.py`, `extract_firmware.py`, `writeup.md` | ~40 KB | 5125 flashing/white-box/protocol write-up with a compact `goodix_proto.py`. |

### 2.3 Other public repos with real captures / structured vectors (web + GitHub search)

| Source (URL) | Capture / vector files | Size & shape | Device / value |
|---|---|---|---|
| **buxel/libfprint** branch `goodixtls-upstream-mr` (org PR [libfprint#50](https://github.com/goodix-fp-linux-dev/libfprint/pull/50)); local copy `/tmp/opencode/fixscan/buxel-libfprint/tests/goodixtls511/` (also `iHat3Microsoft/libfprint` same branch) | `tests/goodixtls511/custom.pcapng`; `device`; `custom.py`; `README.md` | **649,328 B / 1,196 packets**; umockdev `device` **29,040 B / 105 records**; README 3,093 B | **27c6:5110 GF511 TLS-PSK driver test** — the single best TLS vector. Recorded with `FP_DEVICE_EMULATION=1` (PSK-only cipher, fixed server random) so handshake bytes are deterministic; full open/enroll(20 touches)/verify/close. Raw URLs: `https://raw.githubusercontent.com/buxel/libfprint/goodixtls-upstream-mr/tests/goodixtls511/{custom.pcapng,device,custom.py,README.md}`. **Contains real touches** (zero PSK ⇒ decryptable). |
| **tlambertz/goodix-fingerprint-reversing** (MIT; [blog](https://blog.th0m.as/misc/fingerprint-reversing/)); cloned to `clones/goodix-fingerprint-reversing/` | `pcaps/fingerprint-wbdi-dump.pcapng` (783,788 B, 1,807 pkts); `usbsniff-setup-1.pcapng` (324,608); `usbsniff-connect_and_single_helloscan.pcapng` (86,272); `usbsniff-write-0-psk.pcapng` (76,832, 422 pkts); `usbsniff-connect-old-win-again.pcapng` (74,172); `usbsniff-new-windows-first-connect.pcapng` (65,356); `usbsniff-single-scan.pcapng` (26,704); `usbsniff-hello-unlock.pcapng` (25,356) | 8 pcapngs (~1.46 MB), USBPcap/USBSniff + `logs/` (12 x64dbg/WBDI/TLS logs, 109 KB–2.0 MB), `capture.py`, `wireshark-dissector/goodix_message.lua` (18,128 B), 3 binary patches | **27c6:55A2**, FW `GF3206_RTSEC_APP_10056`, zero PSK, `capture.py` geometry **56×176**. `8_set_psk.log`/`4-7_tls_init*.log` document PSK/PMK (`CalculatePmk`, `PresetPsk*`). The `write-0-psk` capture is ideal for PSK-provisioning tests. |
| **daemonhorn/goodix-533c-re** (no LICENSE detected); cloned | `tests/goodix533c/capture.pcapng` (**26,920 B, 108 pkts**) + `device` (9,217 B) + `README.md`; `tools/parse_capture.py` (pure-Python usbmon parser), `tools/decode_capture.py`, `capture_golden_session.py`, `capture_fixture_session.py`, `capture_full_milanfn.py`, `findings/{image-capture-success.md,vm-capture-analysis.md}` | usbmon mmapped DLT 220, 64-B URB headers | **27c6:533C** (53x5 family). One clean session `nop→reset→chipid→OTP→TLS-PSK→config→FDT→one reference frame`; **deliberately finger-absent**; zero PSK so payloads decrypt; README gives exact `umockdev-run -d device -p …=capture.pcapng` replay. |
| **TheWeirdDev/libfprint-goodix55b4-milan** (LGPL-2.1); cloned; local `/tmp/opencode/weirddev-milan/` | `tests/fixtures/27c6-55a4.umockdev` (**9,585 B**) | umockdev sysfs+URB recording for **27c6:55A4**; plus `tools/capture_dataset_55b4.py` (dataset format `<finger>-NN.raw`, **108×88 little-endian u16**, env `GOODIX55B4_DATASET`; dataset itself not committed) and 14 C test files incl. `test-goodix55b4-dataset.c` (37 KB), `test-goodixtls.c` (23 KB, in-process PSK-AES128-CBC-SHA256 handshake harness), `goodix55b4-milan-fixtures.h` |
| **CWBudde/goodix-5120-linux** (LGPL-2.1) | `internal/testfixtures/testdata/protocol.ini` (**8,121 B, 53 sections**; local copy `attachments/cwbudd-protocol.ini`), `fixtures.go`, `internal/capture/{pcapng,usbpcap}.go` (a pcapng *writer*, not captures), `internal/image/frame.go` | INI test oracle: init sequence, FDT event/pair vectors, `[image]` synthetic decode vector, length-rejection list | Independent, explicitly **synthetic/observed-only** oracle; README states no real key/PSK/OTP/firmware/biometric data. Great for cross-checking framing/decode. |
| **Hydrogell/goodix-27c6-55a4-fingerprint-linux** (LGPL-2.1) | `scripts/research/usbmon_capture.sh`, `dump_snapshot.py`, `led-vm-capture.sh` | Capture **scripts only** (no committed captures) for 55a4 |
| **GuNanOvO/goodix-55x4-linux** (8.8 MB, libfprint fork) | Full libfprint tree; check `libfprint/tests/` for goodix55x4 additions; standard corpus only in first pass | 55A4/55B4 auto-PSK driver |
| **Duro02/goodix-5503-linux** | `docs/image-capture-analysis.md` (7,673 B), `packaging/.../dump.conf` | 5503 capture analysis notes |
| **AndyHazz/goodix53x5-libfprint** | `images/goodix53x5-preprocessing-pipeline.png` (566 KB) | Pipeline diagram, not data |
| **knauth/goodix-521d-explanation**, **IDerr/Goodix92** (5395 RE), **sorguido/goodix-27c6-5125** (41 MB), **Rockytkg/goodix-linux-27c6-5125**, **Sbenazar/goodix-5f10-libfprint** (13 MB), **mfat/goodix-55a2-linux**, **berkekbgz/libfprint-goodix-spi** (GDIX51C0 SPI), **Sigfrodr/libfprint-goodixtls** (GXFP5187 SPI) | Various docs/code; no additional committed pcaps found in tree scans | Secondary protocol references |

### 2.4 Relevant assets already on this machine (read-only; outside the four repos)

- `/tmp/opencode/fixscan/buxel-libfprint/tests/goodixtls511/` and `/tmp/opencode/fixscan/ihat3-libfprint/tests/goodixtls511/` — same TLS bundle as §2.3.
- `/tmp/opencode/community-pr/tests/goodixmoc/custom.pcapng` (**73,120 B**) + `device` (8,238 B, `PRODUCT=27c6/6496`) + `custom.py` — real **goodixmoc** (MoC, PID 0x6496) USB exchange; same vendor framing family but MoC protocol, not TLS.
- `/tmp/opencode/weirddev-milan/tests/fixtures/27c6-55a4.umockdev` (9,585 B) and the 55b4 C test suite (inline vectors; dataset loader expects external `.raw` frames).
- `/tmp/opencode/community-pr/tests/test-goodix55a2.c` (561 lines) — already contains cross-language golden vectors: command builder `a0 06 00 a6 a8 03 00 00 00 ff` (padded to 64), reply parser with `GF3206_RTSEC_APP_10056`, TLS ACK frames (`b0 03…`), and `goodix55a2_unpack_frame` transpose test.
- Parent-session generated data in `/tmp/opencode/`: `swipe_00.pgm`/`swipe_latest.pgm`/`swipe_fixed.pgm` (~210 KB ASCII PGM) and `cur_swipe_*.png`, `user_swipe_*.png`; AES-GCM PSK-tool vectors `key.bin` (32 B), `iv.bin` (16 B = first 16 B of the white-box blob), `tag.bin` (32 B), `enc.bin`/`enc.out`, `pt.bin` (48 B), `psk-same.hex`/`psk-diff.hex`. These are derived artifacts, not community captures.

---

## 3. Pure functions worth golden-testing (prioritized)

Concrete expected values below were produced by executing the real code (`gen_vectors.py` → `vectors-output.txt`).

### P0 — framing & checksums (stable, IO-free, shared by every device)

| Function | Location | Why / suggested vectors |
|---|---|---|
| `encode_command` / `decode_command` | `goodix.py:45-53` | Nibble codec. Vectors: `(0,0)→0x00`, `(0xA,4)→0xA8`, `(0xE,2)→0xE4`, `(2,0)→0x20`, `(0xD,0)→0xD0`; `decode_command(0xA8)=(10,4)`. Odd command byte raises. |
| `encode_message_pack` / `decode_message_pack` / `check_message_pack` | `goodix.py:56-85` | Outer `flags u8, len u16LE, hdr-checksum u8, payload`. **Cross-language KAT:** `encode_message_pack(encode_message_protocol(b"\x00\x00",0xA8)) == a0 06 00 a6 a8 03 00 00 00 ff` — byte-identical to the expectation already in `community-pr/tests/test-goodix55a2.c:92`. Decode returns `(payload, flags, length)`; flip byte 3 → `ValueError`. |
| `encode_message_protocol` / `decode_message_protocol` / `check_message_protocol` | `goodix.py:88-122` | Inner `cmd u8, len u16LE (=payload+1), payload, checksum`; checksum `0xAA - sum(cmd..payload) & 0xFF`; `0x88` = checksum-disabled. KAT: cmd `0xA8`, payload `00 00` → `a8 03 00 00 00 ff`. Round-trip all command constants in `goodix.py:11-42`. |
| `decode_ack` / `check_ack` | `goodix.py:125-137` | **Quirk:** returns `(acked_cmd, bool(data[1]&0x02))` — the bool is the *"MCU has no config"* bit, **not** success (bit 0). `decode_ack(00 01)=(0,False)`, `decode_ack(20 03)=(0x20,True)`, `decode_ack(a8 00)` raises. Encode these semantics in a characterization test. |
| USB/SPI transport chunking | `protocol.py:108-123` (USB 64-B chunks + pad), `protocol.py:159-185` (SPI `cc f2 <seq16>` header, `bb f1 00 00` poll) | Pure-ish byte shaping; test padding/chunk boundaries (lengths 1, 63, 64, 65, 1008) and SPI seq increment without hardware by constructing `SPIProtocol.__new__`. |

**Real byte sources for framing tests:** the buxel `goodixtls511/custom.pcapng` and daemonhorn `533c/capture.pcapng` (parse with `tools/parse_capture.py` or tshark), tlambertz `usbsniff-write-0-psk.pcapng`, and the command traces in `WBDI.utf8.txt`.

### P0 — 12-bit packed image decode

- **`tool.decode_image` (`tool.py:36-46`)** — 6 bytes → 4×12-bit pixels. KATs:
  - `12 34 56 78 9a bc → [0x234, 0x781, 0xC56, 0x9AB]` — independently documented in CWBudde `protocol.ini [image]` and verified against the Python code.
  - `61 23 89 45 ab c7 → [0x123,0x456,0x789,0xABC]` (inverse of the C `pack_group` in `test-goodix55a2.c`).
  - `ff ff ff ff ff ff → [0xFFF×4]`; zeros → 0.
- **Geometry/size table (all verified arithmetically):** 80×88→10560 (TLS read 10573 strip 13); 80×64→7680 (read 7684 strip 4); 88×108 / 108×88→14256 (read 14260 strip 4). Reject lengths `0, 7679, 7681, 7692, 7694, 7744` per CWBudde.
- **PGM round-trip `write_pgm`/`read_pgm` (`tool.py:49-78`)** — note the **argument swap quirk**: signature is `(image, width, height)` but the header writes `P2\n{height} {width}` and breaks rows every `height` samples. 51x0 calls `(80,88)` producing an 88-wide×80-tall file; 53x5 calls `(88,108)` to get a correct 108×88 header. Add a test that locks current behavior and a corrected wrapper. `/tmp/opencode/swipe_00.pgm` is a real P2 sample for `read_pgm`.

### P1 — OTP / calibration codecs

- **51x0 OTP CRCs** (`driver_51x0.py:204-225`): the two 64-byte OTP dumps in the comment block are real vectors. Verified: plain **CRC-8 poly 0x07 init 0x00 no reflection**, then complement, over the exact slices yields all five expected bytes — CP `0x85`, MT `0x71`, FT `0x0C`, DAC-FT `0xFD`, DAC-MT `0xFD`. Use the extracted OTP0 hex in `gen_vectors.py`/`vectors-output.txt` §6 as the fixture.
- **`driver_53x5.compute_otp_hash` / `verify_otp_hash` (`driver_53x5.py:74-90`)** with the 256-byte `OTP_HASH_TABLE` (L55-71): KATs `compute_otp_hash(00×32)=0xFF`, `compute_otp_hash(00..FF)=0xEB`; `verify_otp_hash` removes `otp[25]` and compares.
- **Config TLV:** `fix_config_checksum` (`driver_53x5.py:204-215`) over the 256-byte `DEFAULT_CONFIG` → final LE checksum bytes **`53 0F`** (sum starts 0xA5A5; result `0x10000 - sum`); call is idempotent. `get_sections`/`parse_section` (`print_config_53x5.py:4-26`) split the section table at `config[1:0x11]` — section byte sizes `[108,40,40,28,16,0,0,0]`, section 2 has 10 entries. `replace_value_in_section` (`driver_53x5.py:223-235`) edits tag/value pairs. The same 0xA5A5 checksum is used by the external 55a2 config extraction (issue #82).
- **FDT generators:** `generate_fdt_base` (`:356-362`) on 24 zero bytes → 48 zero bytes; on 12×`10 00` → 24×`08 08`. `generate_fdt_up_base` (`:438-459`) zero vector; `is_fdt_base_valid` (`:323-333`) and `validate_base_img` (`:336-353`) are pure comparators. *Caveat:* `generate_fdt_base` can overflow `to_bytes(2)` for large u16 FDT values — characterize with small/real values only.

### P1 — wrapless/GTLS (53x5/55b4 family)

- **`decode_u32` (`wrapless.py:777-779`)** is a deliberately weird mixed-endian: `decode_u32(78 56 34 12) = 0x34127856` (i.e. `b0*0x100 + b1 + b2*0x1000000 + b3*0x10000`). Lock it.
- **`_derive_session_key` (`:763-774`)** — TLS-PRF with label `"master secret"`, HMAC-SHA256. KAT (computed): PSK=`00×32`, random=`00..3F`, length 0x44 → `c3d44e2c9ae333955f6f04c1c4e975d78de11fcb6a8882f26edaf84590024a85f953af3c98df4c135e927fb2354f6f9cd612bdfd3a04602c105dfc8fc134da666575d02e`.
- **`_gea_decrypt` (`:782-809`)** — GEA-like 16-bit stream: key bytes `04 03 02 01`, input `00 00` → `91 c0`; `ff ff` → `6e 3f`.
- **`GTLSContext.decrypt_sensor_data` (`:698-760`)** — block de-interleave constants worth table-testing: first block **0x3A7**, then 13 blocks of **0x3F0**; odd 0x3F0 blocks are AES-128-CBC decrypted with `(symmetric_key, symmetric_iv)`, even blocks pass through; final 0x400 bytes feed the HMAC counter construction; strips 5-byte prefix and 4-byte CRC-32/MPEG-2. Best tested against the daemonhorn 533c pcap (zero PSK) or a synthetic GTLS session from `test-goodixtls.c`.
- **Message reassembly** `_recv_message_from_device` (`:106-146`) and chunking `_send_message_to_device` (`:162-193`) contain the continuation-byte rule (`chunk[0]&0xFE == command_byte`, continuation has LSB set) and checksum rule; currently coupled to IO — extract the pure reassembly loop and feed it chunk sequences captured from the pcaps.

### P2 — flash/option parsers, image processing, KDF, firmware

- `dumper_53x5.extract_firmware_info` (`dumper_53x5.py:29-47`), `parse_mask` (`:69-74`), `parse_0x20_flash_buffer` (`:86-101`, tag complement checks + CRC over `data[4:0x30]`) — pure; synthesize a last-flash-page fixture (no real flash dump is tracked).
- `preprocessor.py`: `crop:6`, `threshold_filter:14`, `get_histogram:28`, `get_cumul_histogram:36`, `get_level:44`, `mean_filter:51`, `subtract_image:76`, `hist_equalization:87` — all pure list ops; use the local PGMs as input.
- Firmware update KDF + CRC (§1): use the tracked firmware blobs as inputs; expected CRCs in §2.1 and `pmk/pmk_hmac` in §1.
- `goodix.decode_mcu_state` (`goodix.py:140-143`) is **broken as written** (`struct.unpack("<H", data[10:11])` needs 2 bytes) — either fix with a test or exclude.

### Suggested fixture layout for the unified driver tests

1. `frames/` — small **synthetic** packed groups + the issue #82 empty 55a2 frame (safe) + one decrypted 533c reference frame derived from the finger-absent pcap.
2. `messages/` — hex message packs extracted from `WBDI.log`/pcaps (command+ACK pairs), plus the CWBudde `protocol.ini`.
3. `crypto/` — the PRF/GEA/KDF KATs above and the parent's AES-GCM `key/iv/tag/pt/enc` set.
4. `config/` — the nine 256 B `*_CONFIG` constants (already in-repo) + expected checksums/section tables.
5. Keep whole pcaps/real fingerprints out of the driver repo; fetch them at test time or store only derived byte fixtures.

---

## 4. Licensing, provenance & privacy

- **Code:** all four `goodix-fp-linux-dev` repos are **MIT** (dump/wireshark/firmware/ghidra LICENSE files; dump copyright "Goodix Fingerprint Linux Development", 2022). The external C drivers/forks (buxel, TheWeirdDev, CWBudde, Hydrogell) are **LGPL-2.1** (libfprint lineage); tlambertz is **MIT**; daemonhorn has **no LICENSE file** (all-rights-reserved default — use as reference, do not copy code); issue attachments/gists carry **no explicit license** — treat as author-shared debugging material.
- **Firmware/proprietary data:** `goodix-firmware/README.md` states the blobs *"are Goodix property"*, must remain hosted only in that repo and must not be copied into other repos. The MIT LICENSE covers the repository contents but does not clearly relicense the vendor blobs. Do **not** commit whole firmware images, Ghidra `.gzf` decompilations, or raw fingerprint frames into the new driver; prefer short extracted byte vectors (config tables, OTP samples, checksums) and synthetic data.
- **Biometric privacy:** because every reference device uses the all-zero PSK, TLS captures are effectively decryptable. The daemonhorn 533c fixture is deliberately finger-absent; the buxel 5110 and tlambertz 55a2 captures and issue #63's pcap contain real touches/fingers. Use them locally for vector extraction, but commit only non-biometric or synthetic derivatives.
- **Provenance of generated artifacts:** `/tmp/opencode/findings/clones/` contains fresh shallow clones (read-only use); `attachments/` contains the two downloaded issue assets and the CWBudde INI; `gen_vectors.py` imports the cloned Python with stubbed `usb/periphery/spidev/crccheck/crcmod` modules and writes nothing into the clones. No repository was modified, pushed, or commented on.

---

## 5. Bottom line — best sources to seed tests

1. **`buxel/libfprint@goodixtls-upstream-mr:tests/goodixtls511/`** — real TLS-PSK 5110 session (pcapng + umockdev + deterministic-emulation README); closest end-to-end analog to the planned unified TLS driver.
2. **`goodix-fp-dump` Python itself** — the framing/checksum/decode/OTP/config functions are immediately unit-testable; KATs in §3 and `vectors-output.txt` require no hardware.
3. **Issue #82 `55a2-empty-frame-configA.txt`** — safe, real 14,256-byte 55a2 strip frame for the 55xx geometry/assembly decoder.
4. **`daemonhorn/goodix-533c-re`** — clean finger-free zero-PSK 53x5 capture with a pure-Python pcap parser and replay instructions.
5. **`tlambertz/goodix-fingerprint-reversing`** — eight 55a2 pcaps (incl. PSK write) plus TLS/PSK debug logs and a second Lua dissector.
6. **CWBudde `protocol.ini`** — 53-section independent oracle for framing/FDT/decode with explicit synthetic/observed provenance.
7. **Tracked firmware blobs + inline config/OTP constants** — deterministic inputs for checksum/KDF/config tests without any capture.

---

## Appendix A — Complete `goodix-fp-dump` HEAD tree (recursive, exact sizes)

Source: `GET repos/goodix-fp-linux-dev/goodix-fp-dump/git/trees/HEAD?recursive=1` (`truncated=false`). All paths were also checked out under `clones/goodix-fp-dump/`.

| Path | Size (bytes) |
|---|---:|
| `.github/` (dir) | — |
| `.github/FUNDING.yml` | 79 |
| `.gitignore` | 1,849 |
| `.gitmodules` | 106 |
| `LICENSE` | 1,093 |
| `README.md` | 1,023 |
| `add_fp_5110.sh` | 159 |
| `driver_51x0.py` | 13,210 |
| `driver_51x0_spi.py` | 13,183 |
| `driver_51x7.py` | 9,068 |
| `driver_52xd.py` | 12,454 |
| `driver_53x5.py` | 16,454 |
| `driver_53xd.py` | 10,912 |
| `driver_5503.py` | 10,292 |
| `driver_55x4.py` | 8,603 |
| `dump_5335.py` | 45 |
| `dump_5385.py` | 45 |
| `dump_5395.py` | 45 |
| `dumper_53x5.py` | 4,587 |
| `firmware/` (submodule → `7b9a828d1d14`) | — |
| `flash_5395.py` | 129 |
| `flasher_53x5.py` | 836 |
| `goodix.py` | 30,763 |
| `log/` (dir) | — |
| `log/ENGINE.log` | 63,790 |
| `log/README.md` | 223 |
| `log/WBDI.log` | 284,826 |
| `log/goodix_enable_logs.reg` | 692 |
| `preprocessor.py` | 4,997 |
| `print_config_53x5.py` | 1,125 |
| `protocol.py` | 6,083 |
| `requirements.txt` | 59 |
| `run_5110.py` | 45 |
| `run_5117.py` | 45 |
| `run_5120_spi.py` | 53 |
| `run_521d.py` | 45 |
| `run_532d.py` | 45 |
| `run_5385.py` | 45 |
| `run_538d.py` | 45 |
| `run_5395.py` | 45 |
| `run_5503.py` | 45 |
| `run_55a4.py` | 45 |
| `run_55b4.py` | 45 |
| `tool.py` | 2,479 |
| `wireshark/` (dir) | — |
| `wireshark/README.md` | 264 |
| `wireshark/goodix_message.lua` | 19,887 |
| `wireshark/wrapless_goodix_message.lua` | 23,238 |
| `wrapless.py` | 27,728 |