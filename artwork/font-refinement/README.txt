Frixos font optical refinement

Updated files: ../fonts/*-font.jpg (eleven strips, including the Bold/Default duplicate).
Every strip remains 234 x 36 pixels, with thirteen fixed 18 x 36 cells.
Cell order: 0 1 2 3 4 5 6 7 8 9 minus degree-C degree-F.

Original byte-for-byte files are in originals/. These are captured once.
Lossless refined masters are in masters/. JPEG exports use quality 100 and
4:4:4 chroma, to avoid additional colour subsampling in these small glyphs.

before-after.png: original and refined strips, enlarged 4x without smoothing.
temperature-readings.png: -8 C, -12 F and 28 C examples, plus a 0.5-source-pixel
Gaussian blur check in the last column. This is NOT a calibrated projection
simulation; wall texture, focus, colour, brightness and distance require
testing with the actual device.

Changes
- All new unit glyphs: open degree ring above the letter, with wider readable
  letter structure, clear separation and a straight-topped F.
- Minus: family-specific stroke weight and terminals, centred vertically.
- Bold/Default: slight opening of antialiased interior bowl edges in 6/8/9.
- Light: strengthen weaker edge coverage while retaining its thin weight.
- LCD: retain numeral geometry, clean JPEG haze, segmented C/F and minus.
- Nixie: lift weaker digit cores; regenerate unit glow locally around strokes.
- Ficasso: lift dark coloured strokes; simpler angular units and colour planes.
- Lichten: restrained contrast lift; white/yellow/blue unit treatment.
- Robrito: restrained dark-stroke lift; broader colour patches in units.
- Kablame: slight contrast lift; continuous letter stems with terminal ornament.
- Kablamo: clarify tiny enclosed holes; simplify units and keep terminal ornament.
- Kaboom: lift dark digit regions; brighter orange/pink unit gradients.

Validation includes exact dimensions, JPEG decoding, hollow degree centres,
open C apertures, per-cell changed-pixel counts, hashes, and identical
Bold/Default exports. See validation.json for the recorded results.

Rebuild: python artwork/font-refinement/refine_fonts.py
Requires Pillow and numpy. Rebuilds always start from originals/, avoiding
cumulative JPEG loss. The script also regenerates the previews and validation.

Only artwork/fonts was updated. The runtime copies under spiffs were not
changed by this refinement, and nothing was flashed or deployed.
