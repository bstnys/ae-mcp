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
| Covering Layers > Auto: All Layers Above | On by default. Every layer between an excluded layer and the adjustment layer stays in front of it and keeps the adjustment. Picking an Exclude Layer (or ticking Auto) fills the 16 Covering Layer slots with the 16 layers right below the adjustment layer. Only the ones that currently sit above an excluded layer are used, so reordering those keeps working; after adding layers, pick the Exclude Layer again to refresh. |
| Covering Layer 1-16 | With Auto off, pick the covering layers by hand. |

Skipped automatically: layers above the adjustment layer (they are already unaffected), hidden or
solo-excluded layers, layers outside their in/out points, and other adjustment layers.

Limits:
- The excluded layer is drawn with Normal blending; its blend mode and track matte are ignored.
- Auto covering uses the 16 layers right below the adjustment layer; a layer further down that sits
  in front of an excluded layer needs a manual slot (or move the adjustment layer closer).
  Semi-transparent overlaps are approximate, and a covering layer's track matte is ignored.
- Effects applied in 1.1: pick an Exclude Layer again once to switch the auto slots on.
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
