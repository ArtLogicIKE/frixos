FRIXOS — FOUR NEW VISUAL WORLDS

These are pixel-exact artistic CONCEPT DRAFTS for choosing a direction.
They are not deployed, optically calibrated, or production-approved themes.
No existing artwork/fonts or spiffs files were changed.

Start here:
  overview.png             All four families and all three shared scenes
  compare-day.png          10:23, few clouds, 18 degrees C
  compare-night.png        2:20, clear-night crescent, -8 degrees C
  compare-weather.png      07:45, rain, 12 degrees C

Values, positions, sizes and auxiliary text are identical across all families.
The actual scenes are 128 x 128 pixels; previews use nearest-neighbour
enlargement. Black represents unlit pixels. These are not wall photographs
or simulations of focus, brightness, colour shift, wall texture or projection.

Families:
  waterlight   Rounded custom numeral skeletons with broad pastel patches;
               softly overlapping clouds and luminous reflected colours.
  dreamsky     Substantial serif numeral silhouettes containing sky/cloud
               colour, with cream edging and restrained surreal atmosphere.
  orbit        Custom geometric numeral skeletons, coral/amber/blue blocks,
               segmented colour, geometric weather and supporting symbols.
  tide-ink     Slanted serif/brush-like silhouettes with wave marks, ivory,
               turquoise and vermilion, curling clouds and tapered arrows.

Every family folder contains:
  family-board.png         Digits, weather and supporting icon overview
  assets/                  Lossless PNG masters and quality-100 4:4:4 JPEGs
  previews/                Three native 128px scenes and 6x enlarged copies

Core asset geometry matches the existing Frixos atlases:
  font       234 x 36       13 cells of 18 x 36: 0..9, minus, degree-C, degree-F
  weather    256 x 22       8 cells of 32 x 22
  moon       112 x 14       8 cells of 14 x 14
  trend       60 x 14       5 cells of 12 x 14
  ampm        20 x 24       2 cells of 10 x 24
  ampmtext    20 x 24       Text alternative
  dot          4 x 4
  units       24 x 24
  wifi-off    20 x 20
  settings    32 x 32
  grid        32 x 32
  glucose     56 x 20
  graph      180 x 80       Decorative concept graph; not a live reading
  snow        32 x 22       Standalone duplicate of the snow direction
  wind        32 x 22       Supplemental icon, not added to runtime atlas

Weather order follows main/f-wifi.c map_weather_icon:
  0 clear, 1 few clouds, 2 scattered clouds, 3 broken/overcast,
  4 rain, 5 thunderstorm, 6 snow, 7 fog.
Moon phase order: new, waxing crescent, first quarter, waxing gibbous,
full, waning gibbous, last quarter, waning crescent.
Trend order: down, down-right, right, up-right, up.

Integration is intentionally not performed. Final production work should
verify icon semantics/phase orientation in firmware, improve individual
glyphs after selection, and test the artwork on the physical projector.
The clock's small message font has not been replaced. Shared Arial labels
in the concept scenes serve comparison only, not exact firmware text output.

Reproduce: python artwork/font-concepts/render_concepts.py
Requires Pillow, numpy, and Windows Arial/Georgia font availability.
The renderer uses custom paths for Waterlight/Orbit and system Georgia
silhouettes for Dreamsky/Tide; no font binaries are included.
Output sizes are recorded in manifest.json; validation.json records the
decoded asset checks and hashes. The script writes only beneath this folder.
