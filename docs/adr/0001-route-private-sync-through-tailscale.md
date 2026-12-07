# Route private sync through Tailscale explicitly

The user opts into Tailscale for the configured CrossPoint Sync server. Resolve its HTTPS hostname through the existing Wi-Fi DNS path, require the selected IPv4 address to belong to a peer in the enrolled tailnet, and connect only through TailTiny while checking the original hostname against a publicly trusted TLS certificate. The explicit setting avoids inferring private routing from a shared IPv4 range and keeps sync credentials inside the intended path when DNS changes or the peer is unavailable.
