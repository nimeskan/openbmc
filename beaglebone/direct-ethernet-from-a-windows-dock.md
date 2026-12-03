# Direct Ethernet: Windows PC (through a docking station) ↔ BeagleBone

One Ethernet cable from your docking station's Ethernet port to the
BeagleBone, with no router. This adds dock-specific steps to section B of
[`connecting-from-a-windows-pc.md`](connecting-from-a-windows-pc.md).

A dock's Ethernet port is usually a **USB network chip inside the dock**.
Windows treats it as its own network adapter, separate from any port built
into the laptop. Most of the work is finding that adapter and making sure
every setting goes on it.

> **Status:** the board-side facts were checked in our image: automatic
> `169.254.x.y` addresses (`LinkLocalAddressing=yes`), the name
> `evb-beaglebone.local` (avahi), and the 100 Mbps Ethernet port. The Windows
> commands are standard Windows 10/11 commands, but they haven't been run on
> this exact PC and dock.

**Use PowerShell**, not Command Prompt. Right-click **Start → Terminal**; the
prompt starts with **`PS`**. Commands marked **(Admin)** need right-click
**Start → Terminal (Admin)**.

> **Tip:** type the start of a command, e.g. `Get-NetAd`, and press **Tab**.
> PowerShell completes the name, so it can't be misspelled. It's
> `Get-NetAdapter`: Net + **Adapter**.

---

## 1. Find the dock's Ethernet adapter

```powershell
Get-NetAdapter | Format-Table Name, InterfaceDescription, Status, LinkSpeed
```

| Option or column | Meaning |
| --- | --- |
| `Get-NetAdapter` | Lists every network adapter Windows knows |
| `\| Format-Table …` | Shows only these columns |
| `Name` | The name you'll use in later commands, e.g. `Ethernet 3` |
| `InterfaceDescription` | The actual chip, e.g. "Realtek USB GbE Family Controller". This tells you it's the dock's. |
| `Status` | `Up` = cable connected with a live link; `Disconnected` = no link |
| `LinkSpeed` | The speed both ends agreed on |

If you can't tell which row is the dock, unplug the dock's USB-C or
Thunderbolt cable and run the command again. The row that disappears is the
dock's port.

If no dock adapter appears at all, look in **Device Manager → Network
adapters**. A missing or yellow-flagged entry means the dock needs its driver
or firmware update from the dock maker (Dell, Lenovo, HP …).

**In Command Prompt instead:**

| Command | Shows |
| --- | --- |
| `netsh interface show interface` | Each adapter's name and **State** (`Connected` / `Disconnected`) |
| `ipconfig /all` | Each adapter's **Description** (the chip), its **IPv4 address**, and "Media disconnected" if there's no cable link |

Below, the dock's adapter is called **`Ethernet 3`**. Use your own name, in
quotes.

## 2. Check the port and cable with the board

1. Plug the cable into the dock and into the BeagleBone, then power the board
   on.
2. After about 30 seconds, run the `Get-NetAdapter` command again. Expected
   for the dock's row: **Status `Up`, LinkSpeed `100 Mbps`**. The
   BeagleBone's Ethernet maxes out at 100 Mbps, so 100 confirms you're linked
   to the board.
3. The lights on both Ethernet jacks should be lit or blinking.

If it stays `Disconnected`:
* Unplug and replug the cable **at the board end**. That fixed "no carrier"
  on this board before.
* Try another cable, or the laptop's built-in port if it has one, to tell a
  dock problem from a cable or board problem.

## 3. Get addresses: automatic first

There's no router on this cable, so both sides give themselves an automatic
**`169.254.x.y`** address:
* the board, because its network settings have `LinkLocalAddressing=yes`;
* Windows, after about a minute ("APIPA").

No setup is needed. Check the PC's side:

```powershell
Get-NetIPAddress -InterfaceAlias "Ethernet 3" -AddressFamily IPv4
```

| Option | Meaning |
| --- | --- |
| `-InterfaceAlias "Ethernet 3"` | Only the dock's adapter |
| `-AddressFamily IPv4` | Only IPv4 addresses |

Expected: an `IPAddress` of `169.254.something`.

Then find the board by its name:

```powershell
ping evb-beaglebone.local
```

The board announces the name `evb-beaglebone.local` on the cable (mDNS,
through avahi). If ping answers:
1. Browse to **`https://evb-beaglebone.local/`**.
2. Accept the certificate warning (Edge or Chrome: **Advanced → Continue**).
3. Log in with `root` / `0penBmc` (zero, not the letter O).

For SSH: `ssh root@evb-beaglebone.local`.

**If the name doesn't resolve,** look for the board's address in the list of
devices Windows has seen on that adapter:

```powershell
Get-NetNeighbor -InterfaceAlias "Ethernet 3" -AddressFamily IPv4 | Where-Object IPAddress -like "169.254.*"
```

| Part | Meaning |
| --- | --- |
| `Get-NetNeighbor` | Windows' table of nearby devices on that adapter (the ARP table) |
| `Where-Object IPAddress -like "169.254.*"` | Keep only automatic addresses |

The serial console's `ip addr show eth0` shows the board's address for
certain.

## 4. Optional: fixed addresses that are easy to remember

Automatic addresses change, so for regular use, fixed ones are nicer.

**On the PC (Admin),** on the dock's adapter only:

```powershell
New-NetIPAddress -InterfaceAlias "Ethernet 3" -IPAddress 192.168.50.1 -PrefixLength 24
```

| Option | Meaning |
| --- | --- |
| `-IPAddress 192.168.50.1` | The PC's address on this cable |
| `-PrefixLength 24` | The network is `192.168.50.x` (subnet mask 255.255.255.0) |
| (no `-DefaultGateway`) | Nothing on this cable leads to the internet, so your internet keeps using Wi-Fi |

Pick another range if your home network already uses `192.168.50.x`.

**On the board,** while connected through step 3:
1. In the web UI, open **Settings → Network**.
2. Add a static IPv4 address `192.168.50.2` with prefix length `24`.
3. **Leave DHCP on.** Then the automatic address keeps working as a way back
   in.

This is saved on the board and survives reboots. Then use
`https://192.168.50.2/` or `ssh root@192.168.50.2`.

**To give the dock port back to your home network (Admin):**

```powershell
Remove-NetIPAddress -InterfaceAlias "Ethernet 3" -IPAddress 192.168.50.1 -Confirm:$false
Set-NetIPInterface -InterfaceAlias "Ethernet 3" -Dhcp Enabled
```

## Common problems with docks

| Symptom | Likely cause and fix |
| --- | --- |
| `… is not recognized as the name of a cmdlet` | A typo. It's `Get-NetAdapter`, not "Adapater"; use **Tab** to complete. In Command Prompt (no `PS` in the prompt), PowerShell commands don't exist: type `powershell` first. |
| The adapter's name changed | Docks can show up under a new name after replugging or a Windows update. Run `Get-NetAdapter` again. |
| The link drops after a while | USB power saving. In **Device Manager → Network adapters →** the dock's adapter **→ Power Management**, untick "Allow the computer to turn off this device to save power". |
| `Status Up` but no `169.254` address yet | Windows waits about a minute for a DHCP server before choosing its own address. Wait, or use step 4. |
| `ping evb-beaglebone.local` can't find the host | Use the `Get-NetNeighbor` step, the serial console, or step 4's fixed addresses. |
| Internet stops working while the board is connected | The dock's port was also your connection to the home network. With the board plugged in, the internet has to come over Wi-Fi. |
