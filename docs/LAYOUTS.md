# Screen layouts

The **Layout** page (in the web interface's menu) changes where things go on the main screen, how big
they are and which font they use. Changes take effect right away: no reboot and no flashing.

- **Screen Layout** picks the layout: Standard (the built-in screen), Mirrored, Clean (no alert table),
  or Custom. Choosing one previews it; **Use This Layout** puts it on the display.
- **Custom Layout** is your own, written in JSON. **Preview** shows it without saving; **Save and
  Apply** saves it on the display and switches to it.
- **Preview** draws a sample alert (a Ka photo radar alert, with two more in the alert table) with a
  layout, in landscape or portrait, without changing the display. **Show Display** shows what the
  display shows right now.
- **Moving things with the mouse (or a finger):** on a preview, click an element to select it and
  drag it. Arrow keys move the selected one a pixel at a time (Shift: 10). The new `x` and `y` go
  into the Custom Layout editor, in `elements` for a landscape preview or `portrait` → `elements` for
  a portrait one, and the preview is drawn again. If the preview was a preset or your saved Custom,
  dragging first copies it into the editor. **Undo** takes back the last move (or a button that
  replaced the editor's text). Nothing changes on the display until **Save and Apply**.
  - Inside a container (the band labels in bandInfo, the arrows): clicking picks the smallest thing
    under the pointer. To move the whole container, choose it in the element list next to the
    preview, then drag anywhere on it.
  - The bars and the alert table's rows move as one block (their `x` and `y`; `dx` and `dy` stay).
  - The mode name and letter aren't in the sample alert (they show only when there's no alert), so
    they can't be dragged; set them in the JSON.

If a layout goes wrong, choose **Standard** and **Use This Layout**: your custom layout stays saved.

## Writing a layout

A layout lists only what it changes. Everything else stays where Standard puts it, so removing a
setting from your layout puts that element back.

```json
{
  "version": 1,
  "name": "Big frequency, no table",
  "elements": {
    "frequency": { "font": "alarmclock_96", "y": 356 },
    "alertTable": { "visible": false },
    "signalBars": { "x": 430, "y": 100, "w": 150, "bars": { "w": 120 } }
  }
}
```

**Start from Standard** fills the editor with every element and its current setting, which is the
easiest place to start. Keep what you change and delete the rest.

The screen is 600 x 450 in landscape. Positions are in pixels from the top left of the element's container,
unless `align` says to count from somewhere else (for example `"align": "top_right"` with `"x": -10`
puts the element 10 pixels in from the right edge).

### Portrait

With Screen Orientation set to a portrait setting (Configuration page), the screen is 450 x 600 and a
layout's `elements` don't apply: they're landscape positions. Portrait starts from a built-in portrait
arrangement instead (the bogey counter, arrows and bars across the top, the frequency under them, the
alert table and the photo radar icon at the bottom), and a layout changes it with its `portrait`
section:

```json
{
  "version": 1,
  "elements": { "alertTable": { "visible": false } },
  "portrait": {
    "elements": { "alertTable": { "visible": false }, "frequency": { "y": 400 } }
  }
}
```

**Start from Standard** includes what the built-in portrait arrangement sets. Only the main screen
has a portrait arrangement: the settings screens are still drawn for landscape.

### Settings

| Setting | Takes | Elements |
|---|---|---|
| `x`, `y` | -1000 to 1000 | all |
| `align` | `top_left`, `top_mid`, `top_right`, `left_mid`, `center`, `right_mid`, `bottom_left`, `bottom_mid`, `bottom_right` | all |
| `visible` | `true` / `false` | all |
| `w`, `h` | 0 to 1000, or `"content"` | containers and bars |
| `font` | a font name (below) | text |
| `scale` | percent, 10 to 400 | images |

### Elements

| Name | What it is | Inside |
|---|---|---|
| `frequency` | Priority alert frequency (or LASER) | screen |
| `statusIcons` | Bluetooth, Wi-Fi, GPS and mute icons, a row from right to left. Also takes `gap` (space between icons; negative overlaps them) and `iconScale` | screen |
| `photoType` | Photo radar type | screen |
| `photoIcon` | Camera icon for photo radar | screen |
| `modeName` | V1 mode name | screen |
| `modeLetter` | V1 mode letter (Use Default V1 Mode Display on) | screen |
| `customFreqDot` | The dot after the mode letter when custom sweeps are on | screen |
| `alertTable` | Alert table, the other alerts. Also takes `rows` and `rowArrows` | screen |
| `signalBars` | Signal strength bars. Also takes `bars` | screen |
| `arrows` | Direction arrows | screen |
| `arrowFront`, `arrowSide`, `arrowRear` | The three arrows | `arrows` |
| `bandInfo` | Bogey counter and band labels | screen |
| `bogeyCount` | Bogey counter | `bandInfo` |
| `bandKa`, `bandK`, `bandX` | Band labels | `bandInfo` |

An element inside a container moves with it, and is cut off at the container's edges: make the
container bigger (`w`, `h`) before moving something past them.

### Repeated items

`bars` (in `signalBars`, 6 bars), `rows` and `rowArrows` (in `alertTable`, 4 each) set the first item's
`x` and `y`, and `dx` and `dy`, the step to the next one. Bar 0 is the weakest. Standard stacks the bars
upwards (`"dy": -30`); `"dx": 30, "dy": 0` lines them up left to right instead. `bars` also takes `w` and
`h`, `rows` takes `font` and `rowArrows` takes `scale`.

### Fonts

| Name | Characters |
|---|---|
| `alarmclock_32`, `alarmclock_36`, `alarmclock_48`, `alarmclock_96` | all |
| `alarmclock_112`, `alarmclock_128` | digits, A-Z, `. / :` only: for the frequency, bogey counter and mode letter |
| `noto_speed_32`, `noto_speed_36` | all |
| `montserrat_12`, `_14`, `_16`, `_24`, `_32`, `_36` | all |

The Layout page lists each font's height.

### What a layout can't change

Colours, and when things show and hide, stay with the display settings and the alert logic. A layout
can only hide an element for good (`"visible": false`). New fonts and images need a firmware build.

### Mistakes

The page checks a layout before saving it. Something it can't use at all (not JSON, `elements` not an
object) is refused. Anything else it doesn't understand, like a misspelt name or a number out of
range, is listed under "Skipped", and the rest of the layout is applied.

## For developers

- Firmware: `src/screen_layout.cpp`. Built-in layouts are the `PRESETS` table there, and the portrait
  arrangement is `PORTRAIT_BASE`; Standard is whatever `create_screen_main()` in `src/ui/screens.c`
  builds. Previews use a second copy of that screen, built on first use and never shown.
- The custom layout is `/layout.json` on the display's file system, at most 8 KB. The chosen layout is
  the `layout` key in the `settings` preferences.
- API: `GET /api/layout` (layouts, fonts, the Standard values); `POST /api/layout` with
  `{"active": "<id>" | "custom", "layout": {...}}`, either or both; `POST /api/layout-preview` with
  `{"id": "<id>" | "custom"}` or `{"layout": {...}}`, and `"orientation": "landscape" | "portrait"`,
  draws a preview; `POST /api/screenshot` takes a
  screenshot on the next loop and `GET /api/screenshot` fetches it (202 until it's ready). The
  screenshot format is described in `screen_layout.cpp`. A preview's screenshot also carries where
  each element is (its area on the screen and its current `x` and `y`), which the page uses for
  dragging; `x` and `y` change by the distance dragged whatever the element's `align`.
