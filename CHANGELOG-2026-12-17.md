# Watch Dogs — General Performance Optimizations

## 2026-12-17 (experimental)

- Updated standard and Windy City II vector blur shaders to 8/16 samples.
- Reduced the custom motion blur sampling budget; removed the 32-sample custom preset from the updated path.
- Existing visual controls and rejection behavior retained where applicable.

### Validation
GitHub Actions compilation succeeded for the optimization commit. In-game performance and visual stability have not yet been validated. No measured FPS improvement is claimed.
