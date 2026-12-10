# Controls

Open **Settings → Controls** to configure buttons and touch input. The available
options depend on the device.

- **Home button gestures** opens the existing gesture assignments.
- **Power button** contains **Short click** and **Double click**.
- **Front buttons** contains remapping, orientation, Back behavior, and the two
  long-press settings at the bottom.
- **Side buttons** contains the reader layout, orientation, and page-turn long press.
- **Taps and gestures** contains **Touch controls while reading** and the page/menu gestures.

On OnePage, the front buttons are Back, Left, Right, and Confirm from left to
right. The remapping preview follows this order.

**Page turn long press** is shared by Front buttons and Side buttons. Changing it
in either group changes the same setting.

**Double click** offers the same actions as **Short click**, plus **Frontlight**
to toggle the light on devices that have one. It is not offered where the power
button is also Confirm. It defaults to Frontlight on X4 Pro and EEGO A4 and to
Ignore elsewhere. With a double-click action enabled, a single
click waits up to half a second before its action runs. A double click runs only
its assigned action. Set Double click to **Ignore** to remove this wait.
Reader actions such as page turn and footnotes apply while reading. Sleep,
screen refresh, Confirm, and the frontlight retain their usual behavior.

On X4 Pro, set **Home button gestures → Tap → Browse Files** to return from
a reading page to the folder containing the current book. You can also assign
Browse Files to Double Tap or Long Press. These assignments apply while reading;
the default Tap action remains Home. Set Double Tap to Ignore if you want a
single tap to act without waiting for a possible second tap.

## XTC and XTCH reader modes

In Normal mode on the Xteink X3 and original X4, a page wider than the screen is
scaled down to fit the screen width. Pages that already fit are unchanged. If a scaled
page is at most 10 pixels taller than the available screen area, it is scaled a
little further to fit and centered. For taller pages, the page-turn buttons move
through the page by about half the screen height. At the bottom, the next press
opens the next page at its top. At the top, a backward press opens the previous
page at its bottom. Bluetooth remote page turns still change pages without
panning.

On other devices, oversized pages are not automatically scaled or panned; page
turns continue to change pages.

The explicit Zoom and Rotation modes are available on the **Xteink X3 and original X4** e-readers,
including X3 units that use the newer UC8279 display controller. They are not
available on the **X4 Pro** or **X4 Classic**. In an XTC or XTCH book, **short
press Confirm** opens the reader menu. **Select Chapter** appears when the book has
selectable chapters. Choose **Zoom** or **Rotation**; these modes are mutually
exclusive. The **Long-Confirm action** row chooses which mode a long Confirm
enters from Normal mode. It defaults to Zoom. In either active mode, **long
press Back** or **long press Confirm** returns to portrait Normal mode.

### Zoom

Zoom magnifies the Normal-mode page by 2×. **Short press Back** pans left,
**short press Confirm** pans right, **front Left** pans up, and **front Right**
pans down. Each press moves about half a screen. A page that fills the Normal
viewport has a 3×3 grid of views. A taller page has additional vertical views
so no section is skipped. At an edge, navigation wraps to the next column or
row. An image axis that fits inside the
zoom viewport stays centered. Side page buttons continue to turn pages, and
each new page starts at the top-left corner.

### Rotation

Rotation fits the original page width to the landscape screen width while
preserving its aspect ratio. The visible screen is a vertical viewport over the
scaled page. It starts counter-clockwise at the top of the page. **Short press
Back** or **short press Confirm** switches between clockwise and counter-clockwise
landscape and returns to the top. Logical front **Left** and **Right** pan
vertically by about half the screen; on the default button layout these are the
physical navigation buttons on the right, but remapping can change their positions. At the bottom,
Down enters the next page at its top; at the top, Up enters the previous page at
its bottom. There is no within-page wrap. The configured Long-Confirm action
affects entry from Normal mode only; it does not change how an active mode exits.
