FRIXOS — CONSTRUCTION-LED CONCEPTS, V2

Four new folders; all prior fonts and V1 concepts remain unchanged.
These are artistic concept drafts, not deployed or optically calibrated themes.

Start with overview.png, then compare-day.png, compare-night.png and
compare-weather.png. Each family has family-board.png, assets/ and previews/.
construction-preview.png shows the numeral constructions beside weather icons.

DESIGN
Dreamsky / Cloudbuilt: numeral strokes are unions of uneven billowing lobes,
with cream upper surfaces and icy blue undersides; they are not stock letters
with clouds painted inside. The same billowing structure builds the weather,
fog, settings ring and grid symbols.

Living Reef: custom cyan coral stems have explicit digit-specific forked
branches, violet edges and luminous tips. A branched stalk forms the 1;
antlers, curls and shoots distinguish the other digits. Minus remains simple.
Jellyfish bells replace cloud silhouettes, rain becomes luminous droplets,
the moon is pearl-like and settings uses a sea-anemone form.

Impossible Fold: planar ribbon polygons overlap at corners. Ivory fronts,
coral turning panels, blue undersides and visible creases form both the
numeral silhouettes and angular weather icons. Supporting icons retain the
folded construction.

Solstice Workshop: 0/6/8/9 use gold glass-ornament loops with small caps/hooks;
the other digits use striped candy tubes with selected snowy caps and pine
sprigs. The sun/moon become ornaments, clouds suggest snowy fir boughs,
settings becomes a wreath and the grid becomes wrapped gifts.

No system-font bases were used for the large numerals. The renderer uses
explicit paths, circles, panels and branches. Arial is used only for small
comparison labels and tiny auxiliary unit text.

COMPARISON SCENES
All families use identical 128 x 128 pixel layouts and values:
  Day:     10:23, few clouds, 18 degrees C
  Night:   2:20, clear-night crescent, -8 degrees C
  Weather: 07:45, rain, 12 degrees C
Enlarged files use nearest-neighbour scaling. They are not projection photos
or simulations of wall texture, focus, brightness, optics or colour shift.
The firmware message font is not replaced; shared auxiliary text is illustrative.

ASSETS
Each family includes PNG masters and JPEG exports (quality 100, 4:4:4):
  font       234x36       thirteen fixed 18x36 cells: 0..9, minus, degree C/F
  weather    256x22       eight 32x22 cells
  moon       112x14       eight 14x14 cells
  trend       60x14       five 12x14 cells
  ampm        20x24       two 10x24 cells
  ampmtext    20x24       text alternative
  dot          4x4
  units       24x24
  wifi-off    20x20
  settings    32x32
  grid        32x32
  glucose     56x20
  graph      180x80       decorative concept graph, not live data
  snow        32x22       standalone duplicate for review
  wind        32x22       supplemental icon; runtime atlas not extended

Weather order follows main/f-wifi.c map_weather_icon:
  clear, few clouds, scattered clouds, broken/overcast, rain, thunder, snow, fog.
Moon order: new, waxing crescent, first quarter, waxing gibbous, full,
waning gibbous, last quarter, waning crescent.
Trends: down, down-right, right, up-right, up.

VALIDATION AND LIMITS
All 120 PNG/JPEG asset files were decoded and dimension-checked. Twelve native
128x128 scenes were created and visually inspected, along with all family
boards and enlarged numeral strips. Individual glyphs are rendered into
18x36 canvases before atlas assembly, so no glyph can enter a neighbour cell.
See manifest.json and validation.json for dimensions, semantic order and hashes.

Production work still needs user selection, per-glyph refinement where needed,
firmware integration/semantic verification and a real projector check. The
coral branches are intentionally more delicate than the broad cloud strokes.
No existing artwork/fonts or spiffs files were changed, and nothing was flashed.

REPRODUCE
  python artwork/font-concepts-v2/render_concepts.py
Requires Pillow, numpy and Windows Arial for labels. This renderer imports
only shared layout/contact-sheet helpers from ../font-concepts/render_concepts.py;
none of the V1 numeral masks or artwork are used.
