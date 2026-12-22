# Tessera T3 bridge

Shows your T3 Code threads on the panel's T3 screen when the laptop is off. It runs on a home server (a Zima box,
a NAS, a Raspberry Pi) next to T3 Code and reaches the panel over Wi-Fi. The panel knows it as a **server**
device: it can drive the T3 screen and nothing else. It can't change the keys, the Wi-Fi or the firmware.

Image: `ghcr.io/supersonicsnail/tessera-t3-bridge:latest` (linux/amd64 and linux/arm64). It contains no settings.
The panel key and the T3 sign-in live in the `/data` volume you mount.

## Set it up

1. **Pair it.** In the editor, open **Panel → Wi-Fi and devices → More → Add a server for the T3 screen** and click
   *Make a setup line*. The panel must be paired with your laptop and on Wi-Fi. Copy the line. Treat it like a
   password.
2. **Store the line and the T3 Code address**:

   ```sh
   docker volume create tessera-bridge
   docker run --rm -v tessera-bridge:/data ghcr.io/supersonicsnail/tessera-t3-bridge setup 'tessera-link:{…}'
   docker run --rm -v tessera-bridge:/data ghcr.io/supersonicsnail/tessera-t3-bridge t3 http://zima.local:3773
   ```

3. **Sign in to T3 Code once.** The bridge prints an address. Open it in a browser that is signed in to T3 Code and
   approve Tessera. T3 Code then sends the browser back to the bridge on port 3781:

   ```sh
   docker run --rm -it -p 3781:3781 -v tessera-bridge:/data ghcr.io/supersonicsnail/tessera-t3-bridge \
     sign-in --callback http://zima.local:3781
   ```

   Use the server's name or IP address as your browser reaches it. The sign-in lasts as long as T3 Code's token.
   When it runs out, the panel says *Sign in to T3 Code*: run this step again.
4. **Run it**:

   ```sh
   docker run -d --name tessera-t3-bridge --restart unless-stopped -v tessera-bridge:/data \
     ghcr.io/supersonicsnail/tessera-t3-bridge
   ```

The same as a compose file:

```yaml
services:
  tessera-t3-bridge:
    image: ghcr.io/supersonicsnail/tessera-t3-bridge:latest
    restart: unless-stopped
    volumes:
      - tessera-bridge:/data
    # environment:
    #   TESSERA_PANEL_ADDRESS: 192.168.1.40   # only if the panel's address changed since the setup line
volumes:
  tessera-bridge:
```

## Good to know

- **The laptop wins the T3 screen while it's on.** Taps go to whichever device last sent the T3 screen. Both show
  the same threads, so it doesn't matter which one answers.
- **Finding the panel**: the address in the setup line first, then `tessera.local` (mDNS). If the panel's address
  changes, give the router a fixed lease for it, or set `TESSERA_PANEL_ADDRESS`.
- **Secrets**: a container has no keyring, so the bridge keeps the T3 token and the panel key as plain files in
  `/data`, readable only by its user (uid 10001). Keep the volume private. To revoke the bridge, forget it in the
  editor's device list. The panel then refuses its key.
- **Logs**: `docker logs tessera-t3-bridge`. Passwords and keys are never logged.

### Optional T3 prompt suggestions

Enable prompt suggestions in T3 Code. The host and bridge can subscribe to the open thread on T3's app
WebSocket when both environment variables are set in the running process.

- `TESSERA_T3_APP_URL` must match the configured T3 server address, including the scheme and any path prefix.
- `TESSERA_T3_APP_TOKEN` is a private T3 app bearer session with orchestration read access. T3 refuses the
  normal MCP sign-in token on this endpoint. Keep the session secret and use HTTPS across untrusted networks.

Without these settings, or if the app stream is unavailable, regular T3 actions continue without suggestions.
Update the panel firmware alongside the host or bridge. Answers from older firmware lack a question key and
will be refused to prevent a delayed tap from answering a different question.
