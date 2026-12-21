# Frondly

Frondly syncs physical handhelds with a computer. It uses Frond’s Sync Manager for local contacts, calendars, tasks, memos, backups and app installs, with a desktop app for Linux, Windows and macOS.

[Quick start](#quick-start) · [Device connections](#device-connections) · [Copy files](#copy-files) · [Install applications](#install-applications) · [Sync with other desktop software](#sync-with-other-desktop-software) · [Open OneNote 2010 in Wine](#open-onenote-2010-in-wine) · [Build from source](#build-from-source)

## Quick start

1. [Build Frondly](#build-from-source) and open it.
2. Open **Devices** and click **Add a device…**. Choose a Palm or Windows Mobile handheld and enter its [connection settings](#device-connections).
3. Choose a sync profile or create one in the setup dialog. Its records and queued installs live on this computer.
4. For Palm, click **Listen for HotSync** and start HotSync on the handheld. For Windows Mobile, click **Connect** and accept the partnership to sync Pocket Outlook.

## Device connections

| Handheld | Connection | What syncs |
|---|---|---|
| Palm OS | Serial cradle or serial adapter exposed as a computer port, or Network HotSync | Contacts, calendar, tasks, memos, database backups and PRC/PDB installs |
| Windows Mobile with the WM5-style ActiveSync IP connection | A device link with IPv4 connectivity, such as a USB network interface if the host exposes one | Pocket Outlook, profile files and CAB installs |

The Linux build has been checked with simulated Palm and ActiveSync connections. Physical handhelds and native Windows and macOS builds still need verification.

For Network HotSync, set the Palm’s primary PC address to the computer address entered in Frondly. Use a link you control. Frondly accepts connections from the handheld address you enter.

For ActiveSync, the device needs to be able to reach TCP ports 990 and 26675 on the computer address. The computer sends the wakeup to UDP port 5679 on the device address. On Linux hosts that restrict low ports, you can have the host forward TCP 990 to a higher port on the same interface, then set Frondly’s listener with `--activesync-port`, for example `--activesync-port 19990`.

## Copy files

- For Palm databases, use **Backups** to export a PRC or PDB after a HotSync. Use **Install queue** to send one to the Palm.
- For Windows Mobile, select the handheld in **Devices**, open **Files** and choose **Open sync folder…** to enable and open the profile’s file folder. ActiveSync exchanges its contents with `My Documents\Frond Sync` on the device. Frond’s file exchange handles files up to 16 MB with portable ASCII names and keeps both versions when both sides change a file.

## Install applications

In **Apps**, choose **Queue files…** for a Palm PRC/PDB, Windows Mobile CAB, or a supported installer archive. Connect the handheld and sync to send it. Finish CAB installs on the handheld when prompted.

Choose **Run Windows installer…** for an installer that expects Palm Desktop or ActiveSync. Frondly uses Frond’s compatibility helpers to collect the files the installer hands over. On Unix, this also needs a working Wine installation with `wine` and `wineserver` on the PATH. The helpers need a Wine build that can run their Windows architecture.

## Sync with other desktop software

Open **Contacts**, **Calendar**, **Tasks** or **Memos** to view or edit the selected profile. **Sync sources** shows where the profile stores its data. Profiles use a local SQLite database and support import and export. Frond’s Palm conduit support can also run compatible third-party Palm conduits registered by an installer. Available conduits depend on the installer and Windows or Wine. Direct connections to external PIM services are open work.

Use `--sync-root FOLDER` to store profiles in a different folder. On Windows, use a path made up of ASCII characters if the default profile path fails to open.

### Open OneNote 2010 in Wine

If OneNote 2010 says the Desktop Experience feature is missing, close OneNote and add the InkDisp type library registry value to the Wine prefix where Office is installed. This let OneNote finish first-run setup and create a local notebook in a 32-bit prefix on Wine 10.0. [Wine bug 47135, comment 11](https://bugs.winehq.org/show_bug.cgi?id=47135#c11)

Replace `/path/to/office-prefix` with your existing Office prefix. Use `$HOME/.wine` if you installed Office in Wine’s default prefix.

```sh
WINEPREFIX="/path/to/office-prefix" wine reg add \
  'HKLM\Software\Classes\CLSID\{937C1A34-151D-4610-9CA6-A8CC9BDB5D83}\TypeLib' \
  /ve /t REG_SZ /d '{7D868ACD-1A5D-4a47-A247-F39741353012}' /reg:32
```

Open OneNote again using the same prefix. OneNote Mobile sync with Frondly is still being tested.

## Build from source

Install CMake 3.20 or later, Git, a C++17 compiler and Qt 6.4 or later with Widgets and Network. Add Qt Serial Port for serial cradles. Use MinGW-w64 with Qt on Windows, and run the fetch script from a POSIX shell such as Git Bash. Building Windows installer helpers also needs GNU make and MinGW-w64. The 32-bit tools build the Palm conduit host and support older installers. Use checkout and build paths without spaces when building the installer helpers.

```sh
tools/fetch-frond.sh
cmake -S . -B build
cmake --build build
```

Pass a local Frond checkout to `tools/fetch-frond.sh` to use its copy of the pinned revision. Frond is the upstream source for the sync engine and profile window. Update `frond-revision` to take an upstream revision, fetch it, and rebuild. CMake applies Frondly’s changes to build copies of the files that need them.

Frondly uses Frond’s GPLv3 sync engine and desktop code. See [LICENSE](LICENSE) and [Frond](https://github.com/roge-rm/frond).
