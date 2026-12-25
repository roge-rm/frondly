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

The handheld needs an IPv4 connection to the computer, like PPP, or USB when the computer sees it as a network connection. The one I tested with, an iPAQ rx5915, used PPP over USB serial.

1. Enter the **Computer IPv4 address** and the **Handheld IPv4 address** on that connection.
2. Click **Connect**. Frondly wakes the handheld, so you don't have to start anything there.
3. Answer the partnership question. **Yes** sets one up and syncs Pocket Outlook. **Connect as guest** only does files and apps.

If it hasn't answered after about 10 seconds, Frondly shows the address it's trying. Check that the handheld is on and the address is right.

| Port | Used for |
|---|---|
| UDP 5679 on the handheld | Waking it up |
| TCP 990 on the computer | ActiveSync |
| TCP 26675 on the computer | Pocket Outlook |

## Pocket PC 2003

This only works on Linux, with a USB cable, and only does files and apps. Files need [names Windows Mobile can use](files-and-apps.md#copy-files-to-windows-mobile). Set **Handheld** to **Pocket PC 2003**, plug it in and click **Connect**. For a build from source, copy `packaging/70-frondly.rules` to `/etc/udev/rules.d/` first.

If the handheld has a password, Frondly asks for it each time you connect. It isn't saved.

## Allow port 990 on Linux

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
