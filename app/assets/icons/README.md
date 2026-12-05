# AirTizen icon assets

`../airtizen-logo.svg` is the source artwork (AirTizen "A" monogram with broadcast arcs on a glass tile). The PNG launcher/taskbar icons and `../airtizen-logo.png` are rasterized from that SVG at 64, 117, 128, 256 and 512 px.

Tizen launcher icon used by `config.xml` is `../../airtizen-tile.png`: a full-bleed, opaque 24-bit 512×512 PNG rendered from `../airtizen-tile.svg` (the logo without its rounded mask; the TV applies its own tile shape):

```xml
<icon src="airtizen-tile.png"/>
```

The Samsung TV menu caches an installed app's icon. After an upgrade it can keep showing the previous one; uninstalling AirTizen, unplugging the TV for 30 seconds and installing again refreshes it.
