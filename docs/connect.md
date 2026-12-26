# Connect your handheld

[Back to the README](../README.md)

[Palm with a USB cable](#palm-with-a-usb-cable) · [Palm with a serial cradle](#palm-with-a-serial-cradle) · [Palm over a network](#palm-over-a-network) · [Windows Mobile](#windows-mobile) · [Pocket PC 2003](#pocket-pc-2003) · [Allow port 990 on Linux](#allow-port-990-on-linux) · [When Frondly asks something](#when-frondly-asks-something) · [Move your profiles](#move-your-profiles)

Add the handheld with **Add device…** on the **Devices** page. **Edit…** changes its settings later.

## Palm with a USB cable

This only works on Linux. I've tested it with a Palm TX.

1. Set **Connection** to **USB cable**. You don't have to pick a port.
2. Click **Listen for HotSync**.
3. Plug in the Palm and start HotSync on it, or press the button on its USB cradle.

Frondly keeps waiting for the next HotSync until you click **Disconnect**. Connect one Palm at a time.

### Allow the port on Linux

If Frondly says it isn't allowed to use a USB or serial port, run the command it shows, then log out and back in. The group is `dialout` on Debian and Fedora.

```sh
sudo usermod -aG dialout $USER
```

If you've done that already, Frondly only asks you to log out and back in.

## Palm with a serial cradle

1. Set **Connection** to **Serial cradle**.
2. Pick the **Serial port**. Click **Refresh ports** if you plugged the adapter in after opening the window.
3. Click **Listen for HotSync** and press the button on the cradle.

Frondly syncs at up to 115200 if the Palm and the port can do it. This has only been tried with a simulated Palm.

## Palm over a network

1. Set **Connection** to **Network HotSync**.
2. Enter the **Computer IPv4 address** and the **Handheld IPv4 address**. The computer's address is the one on the same network as the Palm.
3. On the Palm, set the primary PC address in its HotSync settings to the computer's address.
4. Click **Listen for HotSync** and start HotSync on the Palm.

Frondly only accepts connections from the handheld address you enter. Use a network you control. If the computer has a firewall, let in UDP port 14237 and TCP port 14238.

## Windows Mobile

If the handheld has a password, it depends on the version:

- Windows Mobile 5: Frondly asks for it each time you connect. It isn't saved.
- Windows Mobile 6: unlock the handheld itself when Frondly tells you to.

### With a USB cable

This only works on Linux, with Windows Mobile 5 and 6. I've tested it with an iPAQ rx5915. Frondly only finds handhelds with the USB ID `03f0:1016`, `lsusb` shows yours. If the computer sees the handheld as a network connection (RNDIS), connect [over a network](#over-a-network) instead.

1. Set **Handheld** to **Windows Mobile** and **Connection** to **USB cable**.
2. Plug it in and click **Connect**.
3. Answer the partnership question. **Yes** sets one up and syncs Pocket Outlook. **Connect as guest** only does files and apps.

If Frondly isn't allowed to use the port, see [Allow the port on Linux](#allow-the-port-on-linux). For a build from source, copy `packaging/70-frondly.rules` to `/etc/udev/rules.d/` first.

### Over a network

The handheld needs an IPv4 connection to the computer, like PPP, or USB when the computer sees it as a network connection.

1. Set **Handheld** to **Windows Mobile** and **Connection** to **ActiveSync over IP**. Enter the **Computer IPv4 address** and the **Handheld IPv4 address** on that connection.
2. Click **Connect**. Frondly wakes the handheld, so you don't have to start anything there.
3. Answer the partnership question, same as with a USB cable.

If it hasn't answered after about 10 seconds, Frondly shows the address it's trying. Check that the handheld is on and the address is right.

| Port | Used for |
|---|---|
| UDP 5679 on the handheld | Waking it up |
| TCP 990 on the computer | ActiveSync |
| TCP 26675 on the computer | Pocket Outlook |

## Pocket PC 2003

This only works on Linux, with an HP iPAQ on a USB cable. Contacts, calendar, tasks, memos, files and apps sync. Files need [names Windows Mobile can use](files-and-apps.md#copy-files-to-windows-mobile). Set **Handheld** to **Pocket PC 2003**, plug it in and click **Connect**. For a build from source, copy `packaging/70-frondly.rules` to `/etc/udev/rules.d/` first.

Some things in a record stay on the handheld and don't show in Frondly:

- Attendees and busy status.
- The end of an appointment that ends on a later day.
- A new time for just one day of a repeating appointment. Frondly keeps showing the old time for that day. The sync result counts the days you changed.
- Drawings in a note. You see the typed text here, but if you edit it, the edit doesn't go to the handheld.

Typed notes on the handheld become memos in Frondly, and changes go both ways. The note's folder is the memo's category.

**Send this profile's memos to the handheld** in the device's settings also sends the memos you already have in Frondly and the ones you add there. If it's off, only notes that came from the handheld sync, and memos that went over before. The sync result counts the memos that stay.

- A note with a drawing, recording or formatting shows its text here. Editing or deleting it here doesn't change it on the handheld.
- A note with only handwriting, a drawing or a recording stays on the handheld. The sync result counts these, apart from sound files.
- Private memos, ones over about 45 KB and ones with letters outside Latin-1 (€ is fine) stay in Frondly.

If you change the time zone on the handheld, appointment times in Frondly change with it at the next sync.

If the handheld has a password, Frondly asks for it each time you connect. It isn't saved.

## Allow port 990 on Linux

This is only for Windows Mobile with **ActiveSync over IP**. A USB cable doesn't need it.

With the .deb or .rpm package you don't have to do anything, it lets Frondly use port 990.

With this permission, a Wine that needs `LD_LIBRARY_PATH` doesn't get it from Frondly, and Evolution sync only works if the session bus is in its standard place, `$XDG_RUNTIME_DIR/bus`. If either is a problem, remove the permission with this command and use one of the other ways below for Windows Mobile. Updating the package adds it again.

```sh
sudo setcap -r /usr/bin/frondly
```

Most Linux systems keep ports below 1024 for administrators, so a build from source can't listen on 990 by itself. Frondly then shows the command that allows it for Frondly only, with the path of the program you're running. Start Frondly again after it, and do it again after each build.

```sh
sudo setcap cap_net_bind_service=ep build/frondly
```

On Debian, `setcap` is in the `libcap2-bin` package. If the package warned about port 990 when you installed it, the disk it's on may not support this, so use one of the other ways.

You can let every program use ports from 990 up. This lasts until you restart the computer.

```sh
sudo sysctl net.ipv4.ip_unprivileged_port_start=990
```

Or forward TCP 990 to a higher port on the same network interface with your firewall, and start Frondly with that port.

```sh
frondly --activesync-port 19990
```

## When Frondly asks something

- If another handheld answers, or a Palm that is new or was reset, Frondly asks before syncing it with the saved profile. **Use this handheld** syncs its records with that profile from now on.
- If you close Frondly during a sync, choose **Stop and close** to stop it. Frondly finishes the change it's making first. **Keep open** lets the sync go on.

## Move your profiles

Use `--sync-root` to keep profiles and saved handhelds in another folder.

```sh
frondly --sync-root /path/to/folder
```

On Windows, try a folder with only plain ASCII letters in its path if the default one fails to open.
