# Parallax: app icon concepts

> **Chosen: [02 Facet](concept-02-facet/)** (2026-12-06). Its folder also has a `notification.svg`, a 24 dp white glyph for the status bar (`ic_stat_*`). That glyph uses 7 faces instead of 10, so its gaps stay a full 1 dp wide at 24 px. Wiring it into `mipmap-anydpi-v26` and renaming the app are a separate, later task.

Ten candidate icons for the app's new name, **Parallax**. The app builds textured 3D models with an ordinary phone camera. Depth comes from parallax, the shift between views as the phone moves, and all processing happens on the phone. None of the concepts reuse the original 3D Live Scanner icon (a gradient circle with "3D" in it).

Open **[preview.html](preview.html)** in a browser. It is self-contained and shows every concept:
- at 192, 96, 48 and 24 px;
- under circle, squircle and rounded-square masks;
- on light and dark wallpapers;
- as an Android 13+ themed icon and as a 24 dp notification glyph;
- in a mock home-screen row labelled "Parallax".

Tick **Show the 66 dp safe circle** to check clipping.

## Files

Each concept folder `concept-NN-<slug>/` holds three layers for an Android adaptive icon. Each layer is a 108 × 108 dp canvas.

| File | Purpose |
|---|---|
| `foreground.svg` | The key art. It stays inside the 66 dp safe circle (centre 54,54, radius 33), so circle, squircle and rounded-square masks don't clip it. |
| `background.svg` | A solid colour or a simple two-stop gradient. |
| `monochrome.svg` | A single-colour (`#000`) silhouette for themed icons. Android uses only its alpha. Concept 04 and the floor in concept 08 use partial alpha on purpose. |

The SVGs are plain paths, polygons and circles. They contain no fonts, no raster images and no masks or filters, so Android Studio's Vector Asset import should convert them cleanly. The one exception is the scan-line gradient in concept 09. VectorDrawable supports gradients, but check it after import.

The geometry for all ten concepts is in [`tools/generate.py`](tools/generate.py). To regenerate the 30 SVGs and `preview.html`, change a number there and run:

```
python branding/parallax/tools/generate.py
```

The script warns if any tracked point leaves the safe circle. `tools/preview_template.html` is the page shell.

## The concepts

| # | Name | Direction | Rationale | Palette |
|---|---|---|---|---|
| 01 | **Shift** | Parallax shift | Two views of the same scene, shifted sideways. The overlap is where parallax turns into depth. | `#151A3D` ink bg · `#6F7DFF` far view · `#FF6A4D` near view · `#FFE3D9` overlap |
| 02 | **Facet** | Triangle mesh | A low-poly icosahedron: the triangle mesh every scan becomes, cut like a gem. | `#0B3B46` teal bg · `#B8F5E6` lit · `#3FD6BE` mid · `#12897C` shadow |
| 03 | **Stripe** | Depth lines / contour stack | Straight light stripes bend as they cross an object. Depth is drawn as a contour stack. | `#F3EDE2` paper bg · `#1B2F52` ink · `#E5484D` accent stripe |
| 04 | **Block P** | 3D lettermark | A solid, extruded "P". Its side faces show the depth the app recovers from a flat camera. | `#FFB627`→`#FF8A1F` amber bg · `#FFFFFF` face · `#6B2A00` depth |
| 05 | **Lens Cube** | Lens + 3D shape | A plain camera with a cube in its lens: an ordinary phone camera that sees in 3D. | `#1D2731` slate bg · `#F4F6F8` body · `#7DD3FC` / `#0EA5E9` / `#075985` cube |
| 06 | **Cloud** | Point cloud | A sphere made only of sampled points, with near points drawn larger. This is what the scanner sees before meshing. | `#0E1A14` night-green bg · `#D9F99D` near · `#65C466` far |
| 07 | **Baseline** | Stereo viewpoints | Two viewpoints a short baseline apart, their sight lines meeting on one point: stereo depth in its simplest form. | `#0B5D4B` green bg · `#FFFFFF` eyes and rays · `#FFD166` target |
| 08 | **Diorama** | Isometric geometry | An isometric cut-away room with one object inside. The app scans spaces, not only things. | `#0B2545` navy bg · `#FFB703` floor · `#8ECAE6` / `#3C8DB5` walls · `#FB5607` object |
| 09 | **Sweep** | Scan line | A scan line passes over a vase. Above it is wireframe, below it the solid captured model: the moment of scanning. | `#0A1C22` deep bg · `#F1F5F9` surface · `#7DA3AE` wireframe · `#FF4F7B` scan line |
| 10 | **Tunnel** | Abstract gradient depth | Nested arches step from hot to bright toward a vanishing point. Depth shown only through colour and perspective. | `#1A1210` warm-black bg · `#D9480F` → `#F08C00` → `#FFC53D` → `#FFF3BF` |

### Small-size and similarity notes (from the rendered preview)

- **Strongest at 24 px:** 01 Shift, 04 Block P, 05 Lens Cube, 09 Sweep and 10 Tunnel. Their silhouettes still read in the notification glyph.
- **Facet after it was chosen:** its monochrome gaps went from 2.6 to 3 dp, and it gained the dedicated 7-face notification glyph described above. Both now read as a faceted gem at 24 px.
- **Weakest at 24 px:**
  - 07 Baseline thins to a "∧" with dots. Its rays were thickened to 4.5 dp to help.
  - 06 Cloud becomes a dotted disc: it still looks round, but you can no longer tell it is points.
  - 02 Facet's mesh lines merged in the cropped monochrome glyph; its dedicated `notification.svg` fixes this.
- **Resemblance to check before choosing:**
  - 08 Diorama has a hexagonal, cube-like silhouette, the shape most common among 3D-scanner logos.
  - 05 Lens Cube is a fairly generic camera glyph.
  - 01's monochrome version (a chevron and a diamond) should be compared with existing chevron and diamond marks.
  - 10's monochrome arch can read as a door or a padlock.
- **Kept apart deliberately:** no purple-to-blue gradient circle (the original app's icon), no "3D" text, and no cyan-on-black scan look.

## Recommendation before the choice: top 3

Facet was chosen afterwards; this was the original shortlist.

1. **01 Shift.** It is the most literal picture of the name: two views offset sideways, with depth in the overlap. It is abstract enough to own, has a crisp silhouette at every size, and its monochrome version (chevron and diamond) stays clear as a notification icon.
2. **04 Block P.** It is the boldest and most legible at 24 px. As a lettermark it builds name recognition, and the extrusion carries the "depth from a flat image" idea. The amber colour also stands out from the dark or blue icons common in this category.
3. **09 Sweep.** It is the clearest picture of what the app does: an object becoming a model as a scan line passes over it. It is distinctive among scanner icons because it shows a real object rather than a cube. Its silhouette holds at small sizes.

Runner-up: **08 Diorama**, the best "rooms" story, held back by its cube-like silhouette.

## Name check: "Parallax" (report only, not legal clearance)

From a web search on 2026-12-06. Store results are regional and partial. The US trademark details come from secondary sources, because the USPTO search site needs JavaScript. EUIPO, TMview and CIPO were not checked.

- **Crowded as a bare name.** The closest conflict is **"Parallax: 3D Photo Editor"** by Zed Italia on the iOS App Store. It turns photos into 3D and has a "3D Camera" mode. It has about 5.6K ratings. ([App Store](https://apps.apple.com/us/app/-/id1477551336))
- **Google Play** has 20+ "parallax" apps:
  - Two are named simply "Parallax" (an AI app and a utility).
  - Many are parallax wallpapers.
  - Some are 3D-photo apps, e.g. "3D Photo — Depth & Parallax" and "STAR 3D Photo Maker: Parallax".
  - None found does 3D scanning.
- **Other camera- and 3D-adjacent products:**
  - "Parallax Monitor", a remote live view for Nikon cameras (iOS and Play).
  - "Parallax 3D", an iOS puzzle game.
  - "Parallax Layers", an iPad animation app.
  - **Parallax Worlds**, a startup that turns videos into 3D environments. It is conceptually close to this app. ([The Robot Report](https://www.therobotreport.com/parallax-worlds-raises-4m-stress-test-robots-hyper-realistic-digital-twins/))
- **F-Droid / IzzyOnDroid:** no app named Parallax. The closest is a parallax live wallpaper.
- **GitHub:** about 35k repos have "parallax" in the name, mostly web scrolling effects such as parallax.js. None found is a photogrammetry app named exactly "Parallax".
- **Trademarks (US):**
  - Several live **PARALLAX** registrations, including some in Class 9 (software and electronics). Examples are Reg. 4189356 (Parallax, Inc., the microcontroller and education company) and Reg. 4805114.
  - Live SaaS registrations 6486756 and 6259268.
  - Several marks that contain PARALLAX.
  - Whether any of these would conflict is a question for a trademark professional.

**Variations, from a quick check:**

| Name | Findings |
|---|---|
| Parallax Scan / ParallaxScan | No store app found; 1 GitHub repo with 0 stars. Least crowded. |
| Parallax Capture | No store app found; 1 small GitHub repo. Fairly open. |
| Parallax 3D | Taken: an iOS puzzle game, a Play wallpaper app, and about 400 GitHub repos. |
| Parallax Studio | No store app found, but crowded on GitHub, including a 2.5D image-animation project. |

The decision on the name is still open.
