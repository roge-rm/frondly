# Files, apps and backups

[Back to the README](../README.md)

[Install apps](#install-apps) · [Run a Windows installer](#run-a-windows-installer) · [Copy files to Windows Mobile](#copy-files-to-windows-mobile) · [Back up and restore a Palm](#back-up-and-restore-a-palm)

These are tabs on the handheld's page in **Devices**. They can't be used while that handheld is syncing.

## Install apps

1. Open **Apps** and click **Queue files…**.
2. Pick a Palm PRC or PDB, a Windows Mobile CAB, or an installer or archive with those inside.
3. Sync the handheld.

Each Windows Mobile sync sends one CAB, so sync again for the next one. Finish the install on the handheld when it asks. **Apps** shows a CAB as **Sent**, as the handheld doesn't report whether it was installed.

On Linux, these packages let Frondly open more kinds of installers. The names are the same on Debian and Fedora.

| Package | Opens |
|---|---|
| `7zip` | 7z archives, self-extracting installers and most setup programs |
| `innoextract` | Inno Setup installers |
| `unshield` | InstallShield cabinets |
| `msitools` | File names in MSI installers |
| `wine` | Installers that have to run, and OneNote |

For RAR archives on Debian, add `7zip-rar` from the non-free section.

## Run a Windows installer

Some installers only work if they find Palm Desktop or ActiveSync. Click **Run Windows installer…** in **Apps** for these. Frondly stands in for the program the installer wants and collects the files it would send.

On Linux and macOS this needs `wine` and `wineserver` on your `PATH`, and a Wine build that supports the installer helpers, which are 32-bit and 64-bit Windows programs.

Some Palm installers also add a conduit, a small program that syncs their own data during HotSync. Frondly can run compatible ones, and **Run Palm conduits** in **Apps** turns them on or off. Whether one works depends on the installer and your Windows or Wine setup.

## Copy files to Windows Mobile

Open **Files** and click **Open sync folder…**. From then on, that folder syncs with the `Frond Sync` folder in the handheld's documents folder, usually `My Documents`. **Files** shows its full name after the first sync.

- File names can only use plain ASCII characters that Windows allows, and files can be up to 16 MB.
- Subfolders are skipped.
- Deleting a file on one side deletes it on the other. Replaced and deleted files are kept in `.frond-recovery` in the folder they were in.
- If both sides change a file, each side keeps its own version.

Notes made in the handheld's Notes app and saved in `Frond Sync` (`.pwi` files) also show up in **Memos** if they're plain text, in the `WM5 Notes` category. Give a memo that category to send it to the handheld as a note. On Pocket PC 2003 this needs [**Send this profile's memos to the handheld**](connect.md#pocket-pc-2003) on. If it's off, a memo that isn't on the handheld yet stays in Frondly.

## Back up and restore a Palm

Each HotSync backs up the Palm's databases. Open **Backups** to see them.

- **Export database…** saves one as a PRC or PDB. To send it to a Palm again, queue it in **Apps**.
- **Queue restore…** puts all the backups back on the next HotSync, like after a hard reset. This replaces the databases on the Palm with the backups.

If a profile has no saved handheld, or has backups from a Palm it used before, find these under **Profile tools** in **Personal data**.
