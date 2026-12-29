# LAN Play (Home Network)

Use **Local Play** to play with up to four people on the same home network (Wi-Fi or Ethernet). Nothing goes over the internet, and the game never connects to Nintendo's servers.

**Local Play** works between Windows PCs, Linux PCs, and Steam Decks on the same local network. It does not depend on the **Online Play uses** setting in **F1 > Network**.

For the shared controls at the radio and raid steps, see the [Multiplayer Guide](multiplayer.md).

## What you need

- All devices connected to the same home network.
- The same version of SPR Recomp and the same version of the game on every device.
- On Windows PCs, a Windows Firewall rule allowing Local Play on your home network (see below).

## How to play over LAN

1. On each PC or Steam Deck, start the game and go to camp.
2. Walk to the radio on the mast, press **A**, and choose **Local Play**.
3. One player presses **Y** to create a room and confirms.
4. The other players open the room list, press **X** to refresh if needed, and pick the room to join.
5. The leader steps away from the radio, holds **A** (**Done Recruiting Players**), presses **X**, opens the **Treasure Map**, and picks a raid.
6. Every player holds **A** (**Raid Prep Complete!**).

To leave a room, hold **MINUS**. To close Local Play so the radio offers **Local Play** and **Online Play** again, hold **ZR** in the room list.

## Firewall setup

Local Play uses two UDP ports:

- **UDP 35000** to find rooms on your home network.
- **UDP 49152** for the game session itself.

Both ports are only open while the game is in Local Play.

### Windows

Never turn Windows Firewall off.

If your home network is marked as a **Public** network in Windows, Windows Firewall can block Local Play packets silently without asking you. Every Windows PC that plays over LAN needs an inbound rule allowing those two UDP ports on the local network.

To add the rule in PowerShell:

1. Open the Start menu, type **PowerShell**, right-click **Windows PowerShell**, and choose **Run as administrator**.
2. Run this command:

```powershell
New-NetFirewallRule -DisplayName "SPR Recomp LAN Play" -Direction Inbound -Protocol UDP -LocalPort 35000,49152 -RemoteAddress LocalSubnet -Action Allow
```

This only allows UDP ports `35000` and `49152` from devices on your own local network (`LocalSubnet`), not from the internet.

### Steam Deck

On Steam Deck, `firewalld` is enabled and already allows ports `1024` to `65535`. Both Local Play ports (`35000` and `49152`) work without adding a firewall rule.

## VPN or multiple network adapters (`lan_addr`)

By default, Local Play picks the network adapter that handles your PC's default route. If you run a VPN or have more than one network adapter (for example, Ethernet, Wi-Fi, and a virtual adapter), the game can pick the wrong one and fail to see other players at home.

You can check the current mode in **F1 > Network** under **Local Play**:

- "Network adapter selected automatically." means no manual address is set.
- "A LAN adapter address is set with lan_addr." means a specific adapter is set in `dkb.ini`.

To fix a wrong adapter:

1. Turn off your VPN while playing over LAN, or pick your home adapter explicitly with `lan_addr`.
2. To set `lan_addr`, find your PC's local IPv4 address on your home network (for example, `192.168.1.50`).
3. Open `dkb.ini` next to the game and add `lan_addr` under `[diagnostics]`:

```ini
[diagnostics]
lan_addr = 192.168.1.50
```

4. Save `dkb.ini` and restart the game.

Packets sent with `lan_addr` never leave that adapter's local network. If your router later assigns your PC a different local address, update `lan_addr` or reserve a fixed local address for the PC in your router.

## Common problems

- **Other players cannot see your room:**
  - Press **X** in the room list to refresh it.
  - Make sure one player pressed **Y** to create a room inside the game.
  - Confirm that every Windows PC has the inbound firewall rule for UDP `35000` and `49152` on `LocalSubnet`.
  - Check that no VPN is active, or set `lan_addr` in `dkb.ini` to each PC's home-network IPv4 address.
  - Make sure everyone is running the same version of SPR Recomp and the same game version.
- **The radio does not show Local Play and Online Play again:** Hold **ZR** in the room list to close the current network session first.
- **Playing with friends outside your home:** Local Play only works on your local network. To play over the internet, see [Steam and Epic](multiplayer-steam-epic.md) or [Direct Connection](multiplayer-direct.md).

## Safety

Only play with people you trust. Even on a home network, the game itself reads whatever packets admitted players send, and it was made for a console rather than a PC.
