# Web Server Guide

This guide explains how to use CrossPoint Reader's built-in web server for file
transfer, device settings, Wi-Fi/OPDS management, and SD-card font management.

## Overview

The web server is available while the device is in **File Transfer** or
**Calibre Wireless** mode. It can:

- Upload, download, rename, move, and delete files on the SD card
- Create folders
- Edit many device settings from a browser
- Manage saved Wi-Fi networks and OPDS servers
- Upload and delete SD-card font families
- Accept WebDAV clients and Calibre wireless uploads

The server does not require authentication. Use it only on trusted private
networks or in hotspot mode when you control who is connected.

## Starting File Transfer

1. From the Home screen, select **File Transfer**.
2. Choose one of the available modes:

| Mode | Use when |
|------|----------|
| **Join Network** | You want the reader to join an existing Wi-Fi network. |
| **Calibre Wireless** | You want to receive books from the CrossPoint Calibre plugin workflow. |
| **Create Hotspot** | You want the reader to create its own open Wi-Fi network. |

## Join Network Mode

1. Select **Join Network**.
2. If you have saved Wi-Fi credentials, CrossPoint first tries the last
   connected network, then other visible saved networks in signal-strength
   order. Press **Back** to cancel or **Confirm** to stop auto-connect and show
   the network list.
3. If the network list is shown, pick a 2.4 GHz Wi-Fi network from the scan
   results.
4. Enter the password if prompted.
5. Save credentials if you want the reader to reconnect automatically next time.

After connection, the reader shows:

- The connected SSID
- A QR code for the web URL
- The direct IP URL, for example `http://192.168.1.102/`
- The mDNS fallback URL, usually `http://crosspoint.local/`

Use either URL from a phone, tablet, or computer on the same network.

## Create Hotspot Mode

1. Select **Create Hotspot**.
2. Connect your phone or computer to the open Wi-Fi network:

```text
CrossPoint-Reader
```

3. Open the URL shown on the reader. `http://crosspoint.local/` is preferred
   when supported; the fallback IP is typically `http://192.168.4.1/`. Some
   phones and computers open the reader's home page automatically after
   joining.

The hotspot's IPv4 network can be changed when 192.168.4.x collides with
another network. Set `"apCidr"` in `/.crosspoint/settings.json` on the SD
card, in CIDR notation with a /24 to /28 prefix. The address is the reader's
own IP on the hotspot — typically the subnet's first host address:

```json
{
  "apCidr": "10.0.0.1/24"
}
```

The file is read once at startup: edit it with the reader off, or restart the
reader after editing and before changing other settings. An invalid or
unusable value is ignored and the default 192.168.4.1/24 network is used.

The reader displays one QR code for joining the hotspot and another QR code for
opening the web interface.

## Calibre Wireless Mode

Calibre Wireless starts the same web server in station mode, then displays setup
instructions and upload progress on the reader. Use this mode with the
CrossPoint Calibre plugin or other clients that speak the documented WebSocket
upload protocol.

For Calibre OPDS browsing, add `/opds` to the catalog URL when configuring an
OPDS server.

## Web Interface

The browser UI has five primary pages.

### Home

The Home page shows firmware status, network mode, IP address, device type,
uptime, and free heap.

### File Manager

The File Manager page can:

- Browse SD-card folders
- Upload files, using WebSocket upload when available and HTTP upload as a fallback
- Create folders
- Download files
- Rename files
- Move files into existing folders
- Delete one or more selected files or empty folders, hidden ones included
  (shown when **Show Hidden Files** is on)

Uploads do not replace a file that has the same name: the upload fails with
"File already exists". API clients can replace a file with
`POST /upload?overwrite=1` (see `webserver-endpoints.md`). When EPUB files are
replaced, moved, renamed, or deleted through the web server, the matching book
cache is cleared so stale metadata is not reused.

### Settings

The Settings page exposes many firmware settings in the browser. It also has
cards for:

- Saved Wi-Fi networks
- OPDS servers, with the download folder and filename format below the server list

Brightness and the frontlight switch appear in a Frontlight card only on
boards that have a frontlight.

Passwords are accepted when adding or editing entries, but saved passwords are
not returned by the API.

### Fonts

The Fonts page lists installed SD-card font families and lets you upload
`.cpfont` files, plus `.ttf` and `.otf` files on devices with external RAM.
Choose the folder that contains one font family; the picker selects folders,
not single files. The server validates the font family name, filename, and
font magic bytes before accepting the upload.

Installed fonts appear in **Settings > Reader > Font Family** after the font
registry refreshes.

On devices with external RAM enabled in CrossPoint, you can use TTF/OTF/TTC
fonts directly.
Copy them into `/fonts/` or `/.fonts/` on the SD card. The Fonts page and
`/api/fonts/upload` accept `.ttf` and `.otf` files but not `.ttc`. See the
[SD card font guide](./sd-card-fonts.md) for the direct font folder layout.
To remove a loose direct font, delete its file from the SD card. The Fonts page
can delete a family stored in a subfolder.

### Plugins

The Plugins page shows the web settings cards of installed SD-card plugins.
Its navigation link appears only while **Settings > Connectivity > Plugins** is
enabled on the device. See [SD-card plugins](./sd-plugins.md).

## Command Line Use

Power users can use `curl`, WebDAV clients, or WebSocket clients while the web
server is running.

Endpoint details are documented in [webserver-endpoints.md](./webserver-endpoints.md).

## Security Notes

- The HTTP server runs on port 80.
- The WebSocket upload server runs on port 81.
- There is no authentication.
- Anyone on the same network can access the web interface while it is running.
- The server stops when you exit File Transfer or Calibre Wireless mode.
- Hotspot mode creates an open network for connectivity fallback; disconnect when done.

## Tips

1. Use **Create Hotspot** when no trusted network is available.
2. Prefer `crosspoint.local` when available, but keep the displayed IP address as a fallback.
3. Move closer to the router if upload progress stalls in Join Network mode.
4. Upload custom fonts through the Fonts page or copy them to `/.fonts/` or `/fonts/` on the SD card.
5. Exit File Transfer mode when finished to conserve battery.

## Related Documentation

- [User Guide](../USER_GUIDE.md)
- [Webserver Endpoints](./webserver-endpoints.md)
- [SD Card Fonts](./sd-card-fonts.md)
- [Troubleshooting](./troubleshooting.md)
