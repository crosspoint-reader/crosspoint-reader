# Private CrossPoint Sync on BOOX Picco

Design confirmed on 2026-12-05. Implementation and device validation are pending.

## Agreed scope

- Develop on the CrossPoint Reader fork. The BOOX Picco is the first hardware target. Support for other readers can come later.
- Use TailTiny to give the reader its own identity in a tailnet coordinated by hosted Tailscale. The user operates the private CrossPoint Sync server on that same tailnet.
- Use the existing manual reading-progress sync flow for the first demo and release. Sync on Sleep is follow-up work. While private sync is selected, show that Sync on Sleep is unavailable and preserve its saved preference for when the user switches back.
- Use the configured HTTPS hostname. Ordinary DNS on Wi-Fi resolves it to the server's Tailscale IPv4 address. Connect to that address through TailTiny and use the original hostname for TLS SNI and server certificate verification.
- For manual sync, start TailTiny after Wi-Fi connects, keep it active through the exchange, and stop it when the sync flow exits. Preserve the reader identity across sleep. A connection failure must end the sync within a bounded time and let the user return to the book.
- In Sync Settings, **Join tailnet** displays the hosted Tailscale sign-in URL as a QR code. The user scans it and approves the reader in their phone browser. Offer **Join tailnet with auth key** for manual enrollment with a one-use key. Save the enrolled reader identity and discard the sign-in URL or auth key after a successful join. Verify that the reader reconnects using its saved identity alone.
- Use an explicit **Use Tailscale for sync** setting and require a publicly trusted certificate. See [the routing decision](adr/0001-route-private-sync-through-tailscale.md).
- Provide **Forget tailnet** in Sync Settings. Clear the local reader identity and cached peers, preserve the sync account and server URL, and keep private routing selected so the next sync asks for enrollment. The old node can be removed from the Tailscale admin console.
- Use the existing account check over the same verified HTTPS path as manual progress sync. The first release uses an existing server account. Account creation is handled on the server.

## First demo

On a BOOX Picco connected to a phone hotspot, scan the enrollment QR code and approve the reader in the browser. Enter the server's HTTPS hostname in the existing sync URL field. Use the existing sync account to pull a saved reading position from the private server. Advance a page, push progress, and verify the saved position on another client. After deep sleep, repeat with the same reader identity and check that Tailscale still shows a single reader node.

The [Picco build profile](../platformio.ini#L712) selects an ESP32-S3 with PSRAM and uses the [stock application partition](../partitions_picco.csv#L8). The [feasibility notes](tailnet-feasibility.md) cover the transport, build, and device measurements that still need verification in CrossPoint.

## Implementation prerequisites

- Inspect the pinned FreeInk SDK and TailTiny source. Prove TailTiny builds with the Picco toolchain and that the HTTPS transport can use a TailTiny connection while preserving the configured hostname for SNI and certificate checks. Verify that TailTiny can reconnect without the one-use enrollment key and that local reset touches only TailTiny's stored state.
- Verify the app fits the Picco's stock partition. Measure internal heap, largest free internal block, PSRAM, and task stack headroom during enrollment, relay setup, and HTTPS sync. Repeat cleanup and wake cycles to check for resource growth.

## Release acceptance on Picco

- On a phone hotspot, enroll from Sync Settings, verify the existing sync account, and pull and push progress through verified HTTPS. Repeat over a confirmed direct path and a confirmed DERP relay path, including after deep sleep. Check that the same reader node is reused.
- Exercise an incorrect certificate or hostname, a DNS answer outside the enrolled tailnet, and a denied or unavailable peer. Confirm that failures end without sending credentials over Wi-Fi outside the tunnel. Exercise Forget tailnet and verify that re-enrollment restores sync.
- Measure connection, cancellation, and cleanup times on device before setting the release timeout. Confirm that the reader returns to the book, that repeated syncs release resources, and that ordinary sync remains available when private routing is disabled.

## Follow-up

Add Sync on Sleep after the Picco release. Use the same enrolled identity and verified transport. Measure connection, sync, teardown, and energy costs in the deep-sleep entry path before deciding its timeout and retry behavior.
