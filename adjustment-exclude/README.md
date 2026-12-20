# Adjustment Exclude

Native After Effects effect (8/16/32 bpc, SmartFX, multi-frame rendering) that keeps chosen
layers looking **unaffected by an adjustment layer**.

After Effects merges everything below an adjustment layer before the adjustment runs, so an effect
on the lower layer can never opt out. This effect goes **on the adjustment layer instead, as the last
effect in its stack**: every layer picked in *Exclude Layer 1-5* is drawn back over the adjusted
image using the layer's own transform (parenting, 3D layers through the comp camera), opacity and
visibility.

| Control | What it does |
| --- | --- |
| Exclude Layer 1-5 | Layers to protect. Leave the layer menu on *Effects & Masks* so their own effects/masks are kept. |
| Amount | 100% = fully original, lower values blend back toward the adjusted look. |
| Use Layer Opacity | Respect the excluded layer's Opacity (on by default). |
| View | *Result*, *Exclusion Matte* (white where a layer is restored) or *Excluded Layers Only*. |

Skipped automatically: layers above the adjustment layer (they are already unaffected), hidden or
solo-excluded layers, layers outside their in/out points, and other adjustment layers.

Limits (same as moving the layer above the adjustment layer):
- The excluded layer is drawn with Normal blending; its blend mode and track matte are ignored.
- Anything between the excluded layer and the adjustment layer that covers it ends up underneath it.
- Adjustments that spread pixels (blur, glow) still bleed the layer's blurred edge around it.
- Motion blur of the excluded layer is not reproduced.

## Build

- Windows (cross-compile from Linux with MinGW-w64):
  `AE_SDK=/path/to/AfterEffectsSDK/Examples native/build_windows.sh`
- macOS universal (arm64 + x86_64): `AE_SDK=/path/to/AfterEffectsSDK/Examples native/build_mac.sh`
- Tests (stub host, ASan/UBSan, 2D/3D/downsampled/opacity/view cases):
  `AE_SDK=/path/to/AfterEffectsSDK/Examples tests/run_tests.sh`

Install: copy `AdjustmentExclude.plugin` (Mac) or `AdjustmentExclude.aex` (Windows) into
After Effects' `Plug-ins` folder and restart AE. It appears under **Effect > Utility > Adjustment Exclude**.
