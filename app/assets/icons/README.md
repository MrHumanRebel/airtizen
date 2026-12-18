# AirTizen icon assets

`../airtizen-logo.svg` is the source artwork (AirTizen "A" monogram with broadcast arcs on a glass tile). The PNG launcher/taskbar icons and `../airtizen-logo.png` are rasterized from that SVG at 64, 117, 128, 256 and 512 px.

Tizen launcher icon used by `config.xml` is `../../airtizen-launcher.png`: a 16:9 tile (960×540, opaque) rendered from `../airtizen-launcher.svg`, because the Samsung app list and taskbar show apps as wide 16:9 tiles:

```xml
<icon src="airtizen-launcher.png"/>
```

The Samsung TV menu caches an installed app's icon. After an upgrade it can keep showing the previous one; uninstalling AirTizen, unplugging the TV for 30 seconds and installing again refreshes it.
