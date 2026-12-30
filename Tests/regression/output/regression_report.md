# UnicornEngine Visual Regression Report

- **Mode**: `verify`
- **Total Time**: `24.99s`
- **SSIM Threshold**: `0.985`
- **Overall**: `FAIL`

| Case | Status | Time | ValidationErrors | SSIM | PSNR | Health (NaN/Luma/Clip/Seam) | Note |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- | :--- |
| `sponza_preset0_atrium_gi` | FAIL | 1.77s | 0 | 0.56124 | 25.49 dB | `nan=0 luma=18.4 clip=0.00% seam=0.00/0.07` | diff saved: sponza_preset0_atrium_gi_diff.png |
| `sponza_preset1_sky_cloud` | FAIL | 1.72s | 0 | 0.77621 | 26.61 dB | `nan=0 luma=43.4 clip=0.00% seam=0.21/0.79` | diff saved: sponza_preset1_sky_cloud_diff.png |
| `sponza_preset2_shadows` | FAIL | 1.74s | 0 | 0.73169 | 25.30 dB | `nan=0 luma=20.2 clip=0.00% seam=0.07/0.21` | diff saved: sponza_preset2_shadows_diff.png |
| `sponza_preset3_dynamic_fx` | FAIL | 1.98s | 0 | 0.72073 | 24.33 dB | `nan=0 luma=26.5 clip=0.00% seam=0.07/0.21` | diff saved: sponza_preset3_dynamic_fx_diff.png |
| `sponza_preset0_taa_off_smoke` | PASS | 1.72s | 0 | - | - | `nan=0 luma=19.1 clip=0.00% seam=0.00/0.07` |  |
| `sponza_dlss_sr_smoke` | PASS | 2.95s | 0 | - | - | `nan=0 luma=19.2 clip=0.00% seam=0.00/0.07` |  |
| `sponza_restir_dlrr_smoke` | PASS | 2.94s | 0 | - | - | `nan=0 luma=20.4 clip=0.00% seam=0.07/0.21` |  |
| `cornell_restir_smoke` | PASS | 2.34s | 0 | - | - | `nan=0 luma=173.0 clip=0.15% seam=0.29/1.14` |  |
| `cornell_ssgi_smoke` | PASS | 2.36s | 0 | - | - | `nan=0 luma=147.8 clip=0.13% seam=0.75/1.21` |  |
| `cornell_ddgi_smoke` | PASS | 2.41s | 0 | - | - | `nan=0 luma=164.1 clip=0.13% seam=1.00/2.28` |  |
