# Custom Sleep Images

[Choose a sleep screen in the User Guide](../USER_GUIDE.md#sleep-screen).

## Sleep screen modes

| Mode | What appears |
| --- | --- |
| Dark / Light | The CrossPoint logo on a dark or white background |
| Cover | The last book's cover, or Dark if the book has no usable cover |
| Custom | An image from the SD card, or Dark if the card has no usable image |
| Cover + Custom | The cover when you sleep from an open book. CrossPoint shows a custom image if the cover is missing or you sleep from another screen |
| Quick Resume | The current screen with a moon icon |
| Transparent | An image over the current screen, or Dark if the card has no usable overlay image |
| Cover + Transparent | An image over the last book's cover. Without a cover, CrossPoint uses Transparent. Without an overlay image, CrossPoint shows the cover by itself |
| None | A blank screen |

Turn on **Quick Resume on Timeout** to keep the current screen when the reader sleeps after a period of inactivity.

## Cover settings

When using **Custom**, **Cover**, **Cover + Custom** or **Cover + Transparent**, two additional settings apply:

- **Sleep Screen Cover Mode**: **Fit** (scale to fit, white borders) or **Crop** (scale and crop to fill the screen).
- **Sleep Screen Cover Filter**: **None** (grayscale), **Contrast** (black & white), or **Inverted** (inverted black & white).

## Custom images

To use custom sleep images, set the sleep screen mode to **Custom** or **Cover + Custom**, then place images on the SD card:

- **Multiple Images (recommended):** Create a `.sleep` directory in the root of the SD card and place any number of `.bmp` images inside. One will be randomly selected each time the device sleeps. (A directory named `sleep` is also accepted as a fallback.)
- **Single Image:** Place a file named `sleep.bmp` in the root directory. This takes priority over the `.sleep`/`sleep` directories.

Like book covers, custom images are scaled to the screen using **Sleep Screen Cover Mode**. The first sleep with a new image takes longer while it is converted.

## Transparent overlay images

To use transparent sleep overlays, set the sleep screen mode to **Transparent** or **Cover + Transparent**, then place BMP or PNG files on the SD card:

- **Multiple Images (recommended):** Create a `.sleep-overlay` directory in the root of the SD card and place any number of valid overlay `.bmp` or `.png` images inside. One will be randomly selected each time the device sleeps. A directory named `sleep-overlay` is also accepted as a fallback.
- **Single Image:** Place `sleep-overlay.bmp` or `sleep-overlay.png` in the root directory. A root BMP takes priority over a root PNG, and both take priority over the `.sleep-overlay`/`sleep-overlay` directories.

Transparent overlay files are intentionally separate from normal sleep images. Regular BMP formats supported by CrossPoint are accepted; white pixels leave the existing screen unchanged. For per-pixel alpha transparency, use a PNG with an alpha channel or a 32-bit BGRA BMP with both visible and non-opaque pixels. Opaque white pixels in alpha images erase the content behind them.

> [!TIP]
> For best results:
> - For non-transparent **Custom** mode, use uncompressed BMP files with 24-bit color depth.
> - For **Transparent** mode, use a PNG or uncompressed 32-bit BGRA BMP for per-pixel alpha, or a regular BMP for white-as-transparent artwork.
> - X4: Use a resolution of 480x800 pixels to match the device's screen resolution.
> - X3: Use a resolution of 528x792 pixels to match the device's screen resolution.

> [!TIP]
> Open a BMP or JPG/JPEG image in **Browse Files**. Press Confirm or hold the image to use it as a sleep image. In **Transparent** or **Cover + Transparent** mode, you can also use a PNG image.
