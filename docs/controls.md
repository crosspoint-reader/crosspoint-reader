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

## XTC and XTCH page zoom

This feature is available on the **Xteink X3 and original X4** e-readers,
including X3 units that use the newer UC8279 display controller. It is not
available on the **X4 Pro** or **X4 Classic**. On supported devices, open an XTC
or XTCH book and **long press Confirm** to enter or leave fixed 2× zoom. While
zoomed, **short press Back** pans left, **short press Confirm** pans right,
**front Left** pans up, and **front Right** pans down. Zoom starts at the
top-left corner and moves between four corner views:

- **Right:** top-left → top-right → bottom-left → bottom-right → top-left.
- **Down:** top-left → bottom-left → top-right → bottom-right → top-left.
- **Left** reverses the Right sequence; **Up** reverses the Down sequence.

Navigation wraps in all four directions. An image axis that fits inside the
zoom viewport stays centred; navigation cycles through the remaining views.

The side page buttons keep turning book pages normally. Zoom stays enabled after
a page turn, and the new page starts at the top-left corner. **Long press Back** or **long press
Confirm** leaves zoom; the release after either long press is ignored.

See [XTC and XTCH Page Zoom](../USER_GUIDE.md#xtc-and-xtch-page-zoom) in the user guide.
