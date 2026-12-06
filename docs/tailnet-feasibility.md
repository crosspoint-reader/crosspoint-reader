# Native tailnet feasibility

Research date: 2026-12-05. Firmware examined: `develop` at
`68d2bc00c167d9f02d485093dff67446fdb1e9c4`.
This is a source-based investigation, not an implementation or a hardware result.

## Assessment

Native membership looks feasible on supported ESP32-S3 devices with PSRAM, using
an existing unofficial embedded client. X3/X4 support is uncertain: the ESP32-C3
must fit the VPN alongside CrossPoint's display, Wi-Fi, HTTP transport and sync
state. Reliable reconnects and network-map updates matter as much as joining once.
The first decision should follow a memory and transport experiment on hardware.

For this requirement, native support means the reader has its own tailnet identity
and can reach the private sync server from ordinary Wi-Fi without another local
gateway. It needs enrollment, saved identity, direct and relayed connectivity,
peer updates, usable server naming, and recovery after sleep. It does not inherently
require implementing every desktop Tailscale feature. Broader parity, including
IPv6, arbitrary subnet routing and exit-node use, needs a separate compatibility
target.

## Existing firmware constraints

References below use file line numbers at the firmware revision above.

| Evidence | Implication |
| --- | --- |
| [Resource guidance](../.agents/rules/hardware-resources.md), lines 5–14: C3 baseline has about 380 KB usable RAM, no PSRAM; X4 framebuffer is 48,000 bytes, X3 is 52,272 bytes | Total RAM is not the free heap available to a VPN. The existing renderer and runtime already consume it. |
| [Sync client](../lib/KOReaderSync/KOReaderSyncClient.cpp), lines 18–23 and 43–52: request preflight requires 35,000 free bytes and a 20,000-byte largest block | A VPN that can connect alone may leave insufficient memory for sync. These are margins, not measured handshake peaks. |
| [Extension transport](../src/sync/SyncRequest.cpp), lines 12–32, and [buffer contract](../src/sync/SyncRequest.h), lines 9–15: 32 KiB request/response buffer; C3 borrows framebuffer scratch; preflight requires 40,000 free bytes and a 20,000-byte block | VPN map parsing and HTTP sync can overlap. Framebuffer scratch is already owned during sync and cannot be independently promised to both. |
| [Manual sync](../src/activities/reader/KOReaderSyncActivity.cpp), lines 106–160 and 368–375 | Wi-Fi precedes sync; C3 networking borrows the framebuffer with rendering locked. Exiting a sync that activated Wi-Fi disconnects and restarts into the reader. |
| [Sleep networking](../src/main.cpp), lines 404–455, 510–536 and 618–625 | Sleep sync has another Wi-Fi entry point, and deep sleep tears Wi-Fi down. A hook only in the Wi-Fi selection screen would miss this path. |
| [Build configuration](../platformio.ini), lines 204–226 | The existing C3 build already trades Wi-Fi throughput for reclaimed internal RAM. Another large runtime needs measurements rather than assuming unused capacity. |
| [HAL memory API](../lib/hal/HalMemory.h), lines 9–26 | Measure internal heap, PSRAM and largest blocks independently on S3. |

The server URL and sync protocol already exist:
[KOReaderCredentialStore.cpp](../lib/KOReaderSync/KOReaderCredentialStore.cpp),
lines 147–168. The main work would sit below the application protocol.

The SDK submodule is **uninitialized**, pinned to
`fe8d01fd4ceaa18fa60f9eed5d2577f25d7103d8`. The firmware depends on its SecureNet
library ([platformio.ini](../platformio.ini), line 175). The
[SDK index](https://freeink.org/llms.txt) identifies the networking documentation,
but the pinned source could not be retrieved through the available web reader.
Consequently, the exact SecureNet socket-injection and routing contract remains
unverified. No SDK update is proposed.

## Reusable implementations

The official [libtailscale](https://github.com/tailscale/libtailscale) has a C API
but builds the Go implementation as a C archive or shared library. This does not
remove the Go runtime or supply an ESP-IDF port. The
[Go target matrix](https://go.dev/doc/install/source#environment) does not include
FreeRTOS or riscv32. It is not a drop-in C3 dependency.

The most relevant unofficial implementations are:

| Candidate | Why investigate it | Main reservation |
| --- | --- | --- |
| [MicroLink](https://github.com/CamM2325/microlink) | ESP-IDF C component with control-plane registration, WireGuard, STUN/DISCO and DERP. Documents hosted Tailscale and self-hosted control servers. | README calls it beta; maintainer testing centers on S3 with PSRAM. C3 support has contributor reports. |
| [TailTiny](https://github.com/Asimmirzac/tailtiny) | MicroLink fork that reports testing on C3 without PSRAM. Strong first candidate for X3/X4. | Its documented control server is hosted Tailscale; do not assume Headscale compatibility. |
| [ESPHome Tailscale](https://github.com/Csontikka/esphome-tailscale) | Useful experimental C3 memory work and integration experience. | Its ESPHome wrapper is not an appropriate CrossPoint dependency; evaluate underlying changes separately. |

MicroLink's [component build](https://github.com/CamM2325/microlink/blob/main/components/microlink/CMakeLists.txt)
uses lwIP, mbedTLS, ESP-IDF services and bundled WireGuard crypto. Its
[manifest](https://github.com/CamM2325/microlink/blob/main/components/microlink/idf_component.yml)
requires IDF >=5.3 and declares MIT AND BSD-3-Clause licensing. CrossPoint selects
Arduino through PlatformIO and wolfSSL for SecureNet
([platformio.ini](../platformio.ini), lines 10–12 and 83).
IDF component integration, Kconfig, dependencies and the cost of retaining both TLS
implementations need checking against the actual framework package. A compiler
version match alone is insufficient.

MicroLink documents IPv4 endpoint traffic, bounded peer tables, local peer-name
lookup rather than full MagicDNS, manual DERP region selection, and no use of
another node's exit node/subnet routes. These limitations preclude claiming
desktop-client parity. See its
[limitations](https://github.com/CamM2325/microlink#status-and-limitations).

## What the resource evidence establishes

These are other projects' reported measurements, not reproduced CrossPoint data.

TailTiny's [RAM experiment](https://github.com/Asimmirzac/tailtiny/blob/main/CHANGELOG.md)
held back memory on a C3 and forced a control reconnect. About 185 KB free after
Wi-Fi supported joining and rejoining, reaching about 25 KB free. With about
164 KB it joined but could not rejoin because the peer list did not fit
contiguously; about 156 KB allowed a first join only. This is a workload-specific
warning about peak allocation and fragmentation, not a universal minimum.

The [ESPHome experiment](https://github.com/Csontikka/esphome-tailscale#can-i-run-this-on-a-board-with-no-psram-eg-by-disabling-the-psram-check)
started with about 205 KB free internal heap and a 115 KB largest block on a C3.
With a 14-node hosted tailnet and four peer slots, it reported about 74 KB free
and a 47 KB largest block. Sixteen slots left about 32–55 KB free and 10–27 KB
largest blocks. Some later full maps of about 28 KB could not be applied. These
figures come from a different application and modified client; they cannot be
subtracted directly from CrossPoint's RAM budget.

MicroLink [reports](https://github.com/CamM2325/microlink#memory) four task stacks
totaling 42 KB, plus 4 KB per UDP receive socket. Its reported 105–130 KB of own
code/strings on S3 is not the complete linked dependency cost or a measured
CrossPoint flash increase.

The peak to measure includes Wi-Fi, control connection and parsing, relay TLS,
WireGuard state, task stacks, application HTTP/TLS, sync JSON and framebuffer
ownership. Control updates may arrive during a sync request. Limiting peer slots
helps but does not by itself bound the serialized map the control server sends.
PSRAM can hold some large buffers on S3; it does not eliminate internal-memory,
stack, socket or CPU constraints.

## Integration work

The following is an engineering proposal, not a description of implemented APIs.

1. **Build and resource isolation.** Pin one client revision, integrate its IDF
   component, retain license notices, and make disabled builds avoid its code and
   static RAM. Exclude its unrelated web UI, cellular and router features.
2. **Identity and enrollment.** Provide auth-key or browser-assisted enrollment,
   persistent machine/node keys, visible status, reauthorization and removal.
   Preserve identity across deep sleep; avoid creating a new machine each wake.
   Check NVS capacity and failure behavior before choosing storage. Existing
   sync credentials are application credentials, not VPN identity.
3. **Network lifecycle.** Start after Wi-Fi for both manual and sleep sync, wait
   for a usable peer path, bound failure/cancellation time, and stop before Wi-Fi
   teardown. Keep the tunnel alive through each exchange. Always-on operation
   while reading requires an additional battery and coexistence design.
4. **Routing and names.** Prove ordinary SecureNet HTTP/HTTPS sockets use the VPN.
   MicroLink's [TCP implementation](https://github.com/CamM2325/microlink/blob/main/components/microlink/src/ml_tcp.c)
   binds sockets to the VPN address and initiates a peer handshake. An unchanged
   HTTP client may need peer preparation or transport adaptation. Preserve
   ordinary internet access for control/DERP servers. Resolve tailnet names
   without routing public DNS incorrectly; local peer lookup is not general
   split DNS.
5. **Policy and recovery.** Verify peer revocation and access-policy updates,
   direct-to-relay fallback, Wi-Fi changes, stale sessions, node-key expiry and
   clock bootstrap. Do not mistake a successful registration or ICMP ping for
   working authenticated HTTP sync.

Using HTTP inside WireGuard may reduce application TLS overhead if the server
offers it, but control and relay TLS costs remain. Keep HTTPS working as part of
the stated server compatibility requirement. The current sync client's
`setInsecure()` behavior must not be copied into control-server authentication.

There is a concrete dependency maintenance cost: MicroLink's
[November 2026 advisory](https://github.com/CamM2325/microlink/security/advisories/GHSA-jxrh-hg4w-g4rm)
covers endpoint hijacking and cryptokey-routing issues through 2.1.0, patched in
2.2.0. TailTiny's [3.3.0 changelog](https://github.com/Asimmirzac/tailtiny/blob/main/CHANGELOG.md)
reports incorporating applicable fixes. A prototype must use an inspected,
immutable revision containing the fixes; these version numbers are evidence of
resolved issues, not a complete security assessment.

## Bounded next experiment

Before building a settings UI, use an isolated experimental build and an actual
X3/X4, with an S3+PSRAM device for comparison:

1. Record free/minimum internal heap and largest block after boot, Wi-Fi join,
   reader teardown, and sync preparation. Record PSRAM separately on S3.
2. Join a small test tailnet using a pinned TailTiny or MicroLink revision. Record
   peak heap, largest blocks, task stack high-water marks, flash delta and join
   time. Load representative book/sync state rather than using an empty app.
3. Authenticate and sync against the real server by IP, then by tailnet name,
   using both the deployed HTTP/HTTPS configuration and representative payloads.
4. Block direct peer UDP while allowing the control and relay connections to
   force DERP, and repeat. Direct-only success does not satisfy roaming use.
5. Repeat join/sync/stop and deep-sleep/wake cycles; force control reconnect and
   full map refresh while sync is active. Change peers/policy and test an expired
   or revoked identity. Check that failures terminate within an agreed deadline.
6. Confirm the tunnel releases resources and ordinary reading, public networking
   and sleep remain usable. Measure energy and wake-to-sync time on hardware.

Pass only with sufficient heap for the existing sync preflights, successful
allocation at observed peaks, no progressive loss across cycles, and correct
relay/reconnect/policy behavior. Fix the supported peer/map bounds explicitly.
If C3 only joins once or needs a nearly empty firmware, it has not passed.

## Effort and product decision

Rough planning estimates for one engineer familiar with ESP-IDF, assuming reuse
of a working embedded client and available hardware:

| Milestone | Indicative effort | Uncertainty |
| --- | --- | --- |
| Memory/transport feasibility experiment | 1–2 engineer-weeks | Could identify a C3 blocker early. |
| Usable native enrollment and on-demand sync on S3+PSRAM | An additional 4–8 engineer-weeks | Build, transport, lifecycle, UI and real-network validation; assumes no major client rewrite. |
| Reliable C3 support | Estimate after the experiment | May require substantial parser/buffer work or a smaller supported tailnet; may be infeasible with the required workload. |
| Broad client parity or always-on operation across devices | Multiple months, with ongoing maintenance | Existing libraries do not demonstrate the full compatibility target. |

These estimates are judgment, not benchmark results or delivery commitments.
For the original private-sync requirement, begin with native on-demand membership
and direct/relay sync. Require the C3 experiment before committing to X3/X4
support; S3 feasibility does not establish it.

The current [scope policy](../SCOPE.md), line 35, closes new external network
protocols/connectors. Native tailnet support appears to fall under that policy.
An upstream feature would need a separate scope decision; a downstream experiment
can still answer feasibility without changing that policy.

## Investigation limits

No firmware, dependencies, settings or build configuration were changed. No
build, device test, current measurement or independent client security audit was
performed. External repository `main` links are moving references, and web
sources may have different cache dates. Resolve an immutable client revision and
the pinned SDK before relying on exact implementation details in a prototype.
