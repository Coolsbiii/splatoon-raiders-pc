# Multiplayer Guide

SPR Recomp lets up to four players run raids together on PC. The game never connects to Nintendo's servers.

At the radio in camp, you will see two choices:

- **Local Play** always uses your home network (LAN). Nothing goes over the internet.
- **Online Play** uses the service you pick in **F1 > Network**: Steam, Epic Online Services, or Direct connection.

## Which way should you choose?

| Method | Radio choice | What players need | Who sees IP addresses | Setup effort | Guide |
| --- | --- | --- | --- | --- | --- |
| Home network (LAN) | **Local Play** | Same home network; firewall rule on Windows | Devices on your own home network | Low | [LAN Play](multiplayer-lan.md) |
| Steam | **Online Play** | Steam account, Steam friends with the host, Valve's Steam SDK file | Valve's relay servers only (players do not see each other's IP) | Low | [Steam and Epic](multiplayer-steam-epic.md) |
| Epic Online Services | **Online Play** | One group member creates a free Epic product; everyone shares its five values and adds Epic's library | Epic's relay servers only (players do not see each other's IP) | Medium | [Steam and Epic](multiplayer-steam-epic.md) |
| Direct connection | **Online Play** | Host has a public IPv4 address (no CGNAT) and forwards one UDP port; friends need no router setup | Host and friends see each other's IP address | High (for host) | [Direct Connection](multiplayer-direct.md) |

If you want to play over the internet, try **Steam** first. It hides IP addresses and needs no router setup.

## What every player needs

- The same version of SPR Recomp.
- The same version of the game.
- Up to four players per room.
- For Steam and Epic: a build that includes their helper programs. If `net/steam/` or `net/eos/` next to the game has no helper program, see [Steam and Epic](multiplayer-steam-epic.md#is-the-helper-program-there).
- If anyone changes `raid_wait` in `dkb.ini`, everyone needs the same value.

## How to play together (step by step)

Once your chosen method is set up, every session follows the same steps at the radio in camp.

### 1. Go to the radio and connect

1. In camp, walk up to the radio on the mast and press **A** to connect.
2. Choose **Local Play** for your home network, or **Online Play** for Steam, Epic, or Direct connection.
3. If you chose **Online Play**, follow the prompt to host or join:
   - **Steam:** The host chooses **Host for friends** first and waits for "You opened a room." Friends then choose **Join a friend**.
   - **Epic:** The host chooses **Host a room** and sends the 12-character code to friends. Friends copy the code and choose **Join with a code**.
   - **Direct connection:** The host chooses **Host a room** and sends an invitation to friends. Friends copy the invitation, choose **Join with an invitation**, and compare the six-digit code with the host.

### 2. Create or join a room

1. Once everyone is connected and sees the game's room list, one player presses **Y** to create a room.
2. The other players pick that room from the list. Press **X** to refresh the list if you do not see it right away.

### 3. Start a raid together

1. When everyone is in the room, the leader steps away from the radio and holds **A** (**Done Recruiting Players**).
2. The leader presses **X**, opens the **Treasure Map**, and picks a raid.
3. Every player holds **A** (**Raid Prep Complete!**).
4. Raids wait up to 90 seconds for players who are still loading. If you see "Still waiting for the other players to load. Please leave the game open.", wait without closing the game.

### 4. Leave a room or switch modes

- Hold **MINUS** to leave the current room.
- In the room list, hold **ZR** to close the network connection. You must do this before the radio offers **Local Play** and **Online Play** again.

## Settings in F1 > Network

Press **F1** in the game and open the **Network** tab to view and change multiplayer settings.

### Top setting

- **Online Play uses**: Picks which service **Online Play** uses at the radio. Changes apply the next time you choose **Online Play**.
  - **Automatic** (default): Picks **Steam Networking** if it is installed, otherwise **Epic Online Services** if it is installed. It never picks **Direct connection** automatically.
  - **Steam Networking**
  - **Epic Online Services**
  - **Direct connection**

### Local Play

- Shows whether your network adapter is selected automatically or set with `lan_addr` in `dkb.ini`. See the [LAN Play guide](multiplayer-lan.md) if you have a VPN or multiple network adapters.

### Steam Networking

- **Steam room**: Controls what happens when you choose **Online Play** with Steam.
  - **Ask each time** (default): Asks whether to **Host for friends** or **Join a friend** at the radio.
  - **Automatic**: Searches for a friend's room for 12 seconds, then opens a room for friends if none is found.
  - **Host for friends**: Opens a room that direct Steam friends can join.
  - **Host, invitation only**: Opens a room for invited Steam friends only.
  - **Join a friend**: Searches for a friend's room and accepts invitations for 45 seconds.
- **Steam SDK file**: Shows whether Steam files are **Installed**, **Missing files**, **Not installed**, or **Failed**.
- **Open the Steam folder**: Opens `net/steam/` next to the game.

### Epic Online Services

- **Epic room**: Controls what happens when you choose **Online Play** with Epic.
  - **Ask each time** (default): Asks whether to **Host a room** or **Join with a code** at the radio.
  - **Host a room**: Opens a room and gives you a room code.
  - **Join with a code**: Joins the room whose code you pasted in the **Network** tab.
- **Copy room code**: Copies the code of your currently open room again.
- **Paste room code**: Reads a 12-character code from your clipboard. Codes are never saved.
- **Epic SDK**: Shows install status. On Windows, selecting it can download Epic's library after you confirm.
- **Open the Epic folder**: Opens `net/eos/` next to the game.

### Direct connection

- **Room**: **Ask each time** (default), **Host**, or **Join**.
- **Copy invitation for: Internet** and **Copy invitation for: My home**: Copies a new invitation while hosting.
- **Internet address** and **Show internet address**: Stores the host's public IPv4 address locally in `net/direct/` and can reveal it for 10 seconds.
- **Port**: The UDP port the host forwards in their router (default `28472`, allowed range `1024` to `65535`, except `35000` and `49152`).
- **Ask before letting somebody in**: On by default. Lets you check a six-digit code before admitting a friend.
- **Show join requests over the game**: On by default. Shows join requests over the game in camp instead of only a notice.
- **One invitation for the squad**: Off by default. Lets one invitation cover up to three join requests.
- **Paste invitation**: Takes a host's invitation from your clipboard.
- **Players in your room**: While hosting, lists **Player 2**, **Player 3**, and **Player 4** with a **Remove** button for each.

### Raid loading wait (`raid_wait` in `dkb.ini`)

By default, a raid waits up to 90 seconds for slow players to load (the original game's wait is 20 seconds). If your group needs more or less time, set `raid_wait` under `[diagnostics]` in `dkb.ini` to a number from `20` to `300`. Every player's own game counts the timer, so everyone in the group must use the same number.

## Common problems

- **The radio does not ask for Local Play or Online Play again:** Hold **ZR** in the room list to close the current network connection first.
- **Friends do not see your room in the list:** Press **X** in the room list to refresh. Make sure one player actually pressed **Y** to create a room inside the game after connecting.
- **Two players on Steam cannot find each other:** If both players saw "You opened a room.", you opened two separate rooms. Hold **ZR** in the room list, let the host go first, and have everyone else choose **Join a friend**.
- **A raid times out while loading:** Wait without closing the game when you see the loading notice. If a slower PC still times out after 90 seconds, raise `raid_wait` in `dkb.ini` to the same higher value (up to `300`) for every player.
- **"A player left the game."**: One player quit. A raid that is running goes on for the others.
- **"A player left the game, so the session has ended."**: One player closed the game or left the room. This is not a connection error; return to the radio and start a new room.
- **Method-specific connection issues:** See [LAN Play](multiplayer-lan.md), [Steam and Epic](multiplayer-steam-epic.md), or [Direct Connection](multiplayer-direct.md).

## Safety

Only play with people you trust.

All online modes keep strangers out of your room, and Steam and Epic hide your IP address from other players. However, the game itself reads whatever packets admitted players send, and it was made for a console rather than a PC. Do not join rooms hosted by strangers, and do not invite people you do not trust.

## Next steps

- Playing at home on Wi-Fi or Ethernet: [LAN Play](multiplayer-lan.md)
- Playing online with Steam or Epic: [Steam and Epic](multiplayer-steam-epic.md)
- Playing online without Steam or Epic: [Direct Connection](multiplayer-direct.md)
