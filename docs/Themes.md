# Display Themes & VU Meters

PanoTune drives a `640×480` 60 Hz console (`80×30` characters with an optional `256×256` album art sprite) over VGA on Panologic G1 and DVI/VGA on Panologic G2. You can select the **UI Theme**, **VU Meter Mode**, **VU Bar Style**, and **VU Color Theme** from **General Configuration → VGA Display**.

## UI Themes

The UI theme controls the 24-bit RGB888 text/card palette, screen layout offsets, and automatic album-art tinting. Enable **VGA Theme follows LED Color** on `/lightshow` to rotate the UI palette hue with the Pano button LED.

### PanoTune Default

Deep navy backdrop (`#001122`) with slate-blue card borders, cyan labels, and gold song titles. Album art stays in full color.

![PanoTune Default](images/theme-default.png)

*Shown with Full-Range Stereo VU meters (`Standard Traffic-Light` color theme, `Segmented LED` style).*

### Cable Music

Uses pure black (`#000000`) background and card borders, hides the card frames, and moves the Now Playing and VU Meter cards down by one row. When Network and USB status indicators hide, you can show your custom device name and an optional `12h`/`24h` clock in the top banner.

![Cable Music](images/theme-cable-music.png)

*Shown with device name `Cable Music 14: Smooth Jazz`, Network and USB status hidden, `12:00 PM` banner clock, and VU Meters set to `Disabled`.*

### Green Phosphor

Monochrome green CRT phosphor palette. Incoming album art is automatically tinted to match the green phosphor curve.

![Green Phosphor](images/theme-green-phosphor.png)

*Shown with Full-Range Stereo VU meters (`Green Phosphor (Solid)` color theme, `Dot Matrix` style).*

### Gas Plasma

Monochrome warm amber-orange gas plasma palette. Incoming album art is automatically tinted to match the amber phosphor curve.

![Gas Plasma](images/theme-gas-plasma.png)

*Shown with Full-Range Stereo VU meters (`Gas Plasma Phosphor (Solid)` color theme, `Twin Stripe` style).*

---

## VU Meter Modes & Styles

- **VU Meter Modes**:
  - **Full-Range Stereo**: Two wide 30-column horizontal bars for Left (`L`) and Right (`R`).
  - **Bass / Treble Stereo**: Center-out mirrored stereo bars with Treble (`~3 kHz`) on top (`T`) and Bass (`~300 Hz`) on bottom (`B`).
  - **Disabled**: Hides the VU Meter card completely.
- **VU Bar Styles** (applied in hardware without altering CPU load):
  - **Solid Bar**: Continuous sub-character bar with center track dots and narrow peak ticks.
  - **Segmented LED**: Vertical gaps break each character cell into two crisp LED segments per column.
  - **Dot Matrix**: Both horizontal and vertical gaps render each bar as a glowing 2×2 pixel dot grid.
  - **Twin Stripe**: Horizontal center gap splits each bar into two parallel glowing lines.

---

## VU Meter Color Themes

All 12 VU Color Themes below are captured inside the **Cable Music** UI theme, cropped to the VU Meter card (`320×96`), and rotated across all four bar styles and both stereo modes. Enable **VU Meters follow LED Color** on `/lightshow` to sync the VU palette hue with the LED independently from the UI theme.

| VU Color Theme | Description | Style & Mode Shown | Preview |
| :--- | :--- | :--- | :---: |
| **Standard Traffic-Light** | Stepped green, yellow, and red zones with white peak hold. | Solid Bar · Full-Range Stereo | ![Standard Traffic-Light](images/vu-standard.png) |
| **Traffic-Light Gradient** | Smooth green-to-yellow-to-orange-to-red blend. | Segmented LED · Bass / Treble | ![Traffic-Light Gradient](images/vu-traffic-smooth.png) |
| **Warm Fire** | Deep ember red through orange and gold to pale flame highlights. | Dot Matrix · Full-Range Stereo | ![Warm Fire](images/vu-warm.png) |
| **Cool Ocean** | Royal blue through azure and cyan to bright ice highlights. | Twin Stripe · Bass / Treble | ![Cool Ocean](images/vu-cool.png) |
| **Green Phosphor (Solid)** | Uniform monochrome phosphor green with dim unlit grid cells. | Segmented LED · Full-Range Stereo | ![Green Phosphor Solid](images/vu-green-phosphor-solid.png) |
| **Green Phosphor (Gradient)** | Deep CRT green rising to bright mint phosphor highlights. | Twin Stripe · Bass / Treble | ![Green Phosphor Gradient](images/vu-green-phosphor.png) |
| **Gas Plasma (Solid)** | Uniform monochrome neon-amber with dim unlit grid cells. | Dot Matrix · Full-Range Stereo | ![Gas Plasma Solid](images/vu-gas-plasma-solid.png) |
| **Gas Plasma (Gradient)** | Deep amber-red rising through neon orange to warm gold. | Solid Bar · Bass / Treble | ![Gas Plasma Gradient](images/vu-gas-plasma.png) |
| **Blue-to-Red** | Deep cobalt blue transitioning through violet and magenta to red. | Twin Stripe · Full-Range Stereo | ![Blue-to-Red](images/vu-blue-red.png) |
| **Cyan-to-Magenta** | Electric cyan sweeping through blue and purple to hot magenta. | Dot Matrix · Bass / Treble | ![Cyan-to-Magenta](images/vu-cyan-magenta.png) |
| **Color Gradient** | Smooth `120°` hue sweep anchored by the **VU Gradient Hue** slider (`198°` shown). | Solid Bar · Full-Range Stereo | ![Color Gradient](images/vu-gradient.png) |
| **Full Rainbow** | Full `300°` spectrum sweep across all active bar slots. | Segmented LED · Bass / Treble | ![Full Rainbow](images/vu-rainbow.png) |
