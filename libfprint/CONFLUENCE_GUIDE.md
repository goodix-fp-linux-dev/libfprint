# Confluence Guide: ELAN SPI Fingerprint Sensor Setup (ELAN7001 / 04F3:3128) on Ubuntu Linux

## Document Information
* **Target Hardware**: ASUS VivoBook (X415EA series and compatible laptops)
* **Sensor Model**: ELAN SPI Fingerprint Sensor (`ELAN7001`, USB/HID PID `04F3:3128`, internal sensor `eFSA80SC` 80×80 px)
* **Operating System**: Ubuntu 22.04 / 24.04 LTS
* **Driver Architecture**: Kernel SPI Driver (`elan_spi_fingerprint`) + `libfprint` with OpenCV SIFT Matcher (`SIGFM`)

---

## 1. Problem Overview & Architectural Context

### The Challenge
1. **Small Sensor Dimensions (80×80 Pixels)**:
   The physical sensor is an 80×80 capacitive matrix. In Linux, it is operated in swipe-stitch mode to assemble multiple frames into a composite finger image.
2. **NBIS / Bozorth3 Incompatibility**:
   Default upstream `libfprint` uses the NIST NBIS `mindtct` + `bozorth3` minutiae matcher. On an 80×80 sensor, only 1 to 3 minutiae points are extracted. Because Bozorth3 requires minutiae pairs and triplets to compute geometric relationships, matching is mathematically impossible, consistently yielding a score of 0 (`verify-no-match`).
3. **The Solution: OpenCV SIFT (`FPI_DEVICE_ALGO_SIGFM`)**:
   By using the community SIGFM implementation (SIFT feature extraction via OpenCV), dense local ridge gradients are matched instead of minutiae. Genuine matches yield scores between **100 and 400+** (threshold set to **30**), providing fast, reliable verification.

---

## 2. Prerequisites & System Dependencies

Install required build tools, kernel headers, and OpenCV development packages:

```bash
sudo apt update
sudo apt install -y \
    build-essential \
    git \
    meson \
    ninja-build \
    pkg-config \
    libglib2.0-dev \
    libgusb-dev \
    libpixman-1-dev \
    libnss3-dev \
    libgudev-1.0-dev \
    libopencv-dev \
    doctest-dev \
    libsystemd-dev \
    libpam-fprintd \
    fprintd \
    gobject-introspection \
    libgirepository1.0-dev
```

---

## 3. Kernel Driver Setup (`elan_spi_fingerprint`)

If `/dev/spidev0.0` or the ELAN SPI device is not automatically present, ensure the kernel driver is compiled and loaded:

```bash
# Clone and compile kernel driver
git clone https://github.com/iammanu/elan-spi-fingerprint.git
cd elan-spi-fingerprint
make
sudo make install
sudo modprobe elan_spi_fingerprint
```

Verify that the device node exists:
```bash
ls -l /dev/spidev0.0
```

---

## 4. Building Custom `libfprint` with OpenCV SIFT

### Step 4.1: Clone the SIGFM Branch
```bash
git clone https://gitlab.freedesktop.org/goodix-fp-linux-dev/libfprint.git libfprint
cd libfprint
git checkout sigfm
```

### Step 4.2: Apply ELAN7001 SIFT Tuning Patch
The patch enables:
- Device PID `04F3:3128` with 180° rotation
- OpenCV SIFT algorithm (`FPI_DEVICE_ALGO_SIGFM`) with threshold `30`
- 7-tap Gaussian smoothing to suppress capacitive SPI speckle
- Debounce tolerance during continuous swipes (prevents premature frame list discard)
- Keypoint threshold lowering to prevent partial swipe rejection

You can apply the saved patch:
```bash
git apply elan7001_sigfm.patch
```

*(Alternatively, verify that the patch changes are present in `libfprint/drivers/elanspi.c`, `libfprint/drivers/elanspi.h`, and `libfprint/fp-image.c`).*

### Step 4.3: Configure, Compile, and Install
```bash
# Setup meson build directory with SIGFM enabled
meson setup build -Ddrivers=elanspi -Dsigfm=enabled -Dudev_rules=enabled

# Compile
ninja -C build

# Install libraries and update dynamic linker
sudo ninja -C build install
sudo ldconfig

# Restart fprintd daemon
sudo systemctl restart fprintd
```

---

## 5. Enrollment & Verification

### Step 5.1: Clear Old Prints
```bash
fprintd-delete "$USER"
```

### Step 5.2: Enroll Fingerprints
```bash
fprintd-enroll "$USER" -f right-index-finger
```
> **Swiping Technique**:
> Swipe smoothly and steadily across the sensor from the first finger knuckle joint downward to the finger tip. Repeat for each prompt until `enroll-completed` appears.

### Step 5.3: Verify Single Finger
> **Note**: `fprintd-verify` only verifies against the first enrolled finger unless `-f <finger>` is explicitly specified:
```bash
fprintd-verify "$USER" -f right-index-finger
```

---

## 6. Enabling Fingerprint for `sudo` and System Login

### Step 6.1: Enable PAM Module
Ensure PAM is configured to use fingerprint authentication:
```bash
sudo pam-auth-update
```
* Use the arrow keys and space bar to ensure **Fingerprint authentication** is checked `[*]`.
* Select **OK** and press Enter.

### Step 6.2: Increase Fingerprint Retries (Default is 1 try)
By default, Ubuntu limits fingerprint prompts to 1 attempt before falling back to password. To allow 3 swipe attempts:
```bash
sudo sed -i 's/max-tries=1/max-tries=3/g' /usr/share/pam-configs/fprintd /etc/pam.d/common-auth
```

### Step 6.3: Test `sudo` Authentication
```bash
sudo -v
```
Swipe your finger across the sensor. If a swipe doesn't register, you get 2 more attempts before it requests a password.

---

## 7. Diagnostics & Troubleshooting

### View Real-Time Matching Logs & Scores
Run this in a separate terminal while authenticating:
```bash
journalctl -u fprintd -f --no-pager | grep -E 'DEBUG_ELANSPI|DEBUG_SIGFM'
```

* **Expected Verification Log**:
  ```text
  DEBUG_ELANSPI: stitched image 120x65 submitted to SIGFM
  DEBUG_SIGFM: template 4/7 - score=399 (threshold=30)
  ```
  * `score >= 30`: Genuine match (typically scores range from 140 to 400+).
  * `score < 30`: Non-match / Impostor (typically scores 0 to 9).

### Common Issues
| Issue | Cause | Resolution |
|---|---|---|
| `Verify result: verify-no-match` | Using upstream `libfprint` with Bozorth3 | Ensure the OpenCV SIGFM branch is installed (`journalctl` should show `DEBUG_SIGFM`). |
| Swipes cut off at ~45-55px height | Premature empty frame debounce | Ensure `fp_empty_counter <= 2` in `elanspi.c` so brief sensor signal dips don't wipe frame lists. |
| `fprintd-verify` tests wrong finger | `fprintd-verify` defaults to finger 0 | Run `fprintd-verify -f <finger-name> "$USER"` or test with `sudo -v`. |
