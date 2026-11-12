# Changelog

## Unreleased

### Bug Fixes

- Fixed PIE `esp_gmf_fft_forward` storing a wrapped DC in `data[0]` and the DC high half in `data[1]` on ESP32-S3, ESP32-P4 and ESP32-S31 (when `CONFIG_GMF_FFT_S31_USE_ASM` is enabled). `data[0]` and `data[1]` now hold saturated DC and Nyquist real as documented.
- Fixed PIE `esp_gmf_fft_inverse` truncating the DC plus or minus Nyquist unpack instead of saturating, matching the portable C and HP paths.
- `esp_gmf_fft_inverse` logs a warning and copies `data[n_fft] = data[1]` when the two Nyquist slots differ before inverse.

### Changes

- `esp_gmf_fft_inverse` now reads `data[n_fft]`, and may write it during Nyquist reconciliation, on all builds including the portable C implementation. The data buffer must hold `ESP_GMF_FFT_BUFFER_SIZE(n_fft)` elements, as already documented. Code that passed an `n_fft`-element buffer to inverse on non-PIE targets must grow the buffer.

## v1.1.0

### Features

- Added high-precision APIs `esp_gmf_fft_forward_hp` / `esp_gmf_fft_inverse_hp`.

### Bug Fixes

- Fixed PIE bit-reverse for real `N=4096` and `N=8192`. Hardware `ESP.FFT.BITREV` / `EE.BITREV` only reverse 3–10 bits (real `N` <= 2048); those sizes now use a software bit-reverse while PIE butterflies are unchanged.

### Breaking Changes

- On `ESP32-S31`, added `CONFIG_GMF_FFT_S31_USE_ASM` (default `n`) to choose between PIE assembly and the portable C implementation, because PIE exists only on Core 1: when enabled, related FFT/IFFT APIs must run on Core 1; when disabled, they can run on any core at lower performance.

## v1.0.0

### Features

- Added scalar C fallback for targets without PIE assembly, extending support to all ESP32 series.
- Added ESP32-S31 PIE assembly support

## v0.1.0

### Features
- Q15 real FFT / IFFT (`esp_gmf_fft_*`), PIE assembly for ESP32-S3 and ESP32-P4.
- Forward outputs half-spectrum + 1 (`fftr` packed, `N/2 + 1` bins).
- Supports ESP32-S3 and ESP32-P4.
