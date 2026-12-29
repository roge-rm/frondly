# Files, apps and backups

[Back to the README](../README.md)

[Browse storage](#browse-storage) · [Sync folders](#sync-folders) · [Install apps](#install-apps) · [Run a Windows installer](#run-a-windows-installer) · [Copy files to Windows Mobile](#copy-files-to-windows-mobile) · [Back up and restore a Palm](#back-up-and-restore-a-palm)

These are tabs on the handheld's page in **Devices**. They can't be used while that handheld is syncing.

## Browse storage

1. On **Devices**, pick a handheld with a profile. Open **Files** and click **Browse handheld…**.
2. Start HotSync on a Palm, or connect your Pocket PC or Windows Mobile handheld. Check the handheld name before opening its files.
3. Choose the storage and double-click a folder to open it. On Windows Mobile and Pocket PC, look for the card in the top folder.
4. Use **Back**, **Forward** and **Up** to change folders. Click a heading to sort the list.
5. Drag files from your computer into the list or click **Send…**. To copy a file back, select it and click **Save as…**. To copy several files, select them with Ctrl or Shift and click **Save copies…**. Choose a folder without matching names. Click **Stop** to cancel a file transfer. Frondly finishes the current read or write, and keeps completed files. On uploads the progress bar starts again while Frondly checks the copy. Once the file has its final name, Frondly finishes checking it. For Palm databases, **Stop after this file** lets the current database finish.

To back up a card, open its top folder and choose **Back up folder…**. You can also start in a subfolder. Frondly checks each copy, then saves a dated folder under `Storage/<device hash>/Backups` in your sync folder. The window shows the full path. Open `Files` there to see the copies. The file `manifest.json` lists the folders, file sizes and SHA-256 checksums.

Leave the card in place until the backup finishes. Cancelling discards the unfinished backup. These copies are separate from automatic backups. Keep them private and remove old ones yourself.

To recover files without connecting the handheld, choose **Personal data**, **Profile tools**, **Recover a folder backup…**. Open the dated folder’s `manifest.json`. Select files with Ctrl or Shift, click **Copy selected…** and pick a folder outside the backup. Frondly checks the copies against the manifest and puts them in a new `Recovered-…` folder. If a check fails, it discards the unfinished copies.

This connection leaves contacts, appointments and other syncs alone. Close the window when you're done. You can make folders. Choose **Enable edits…** to rename items or delete individual files. Frondly puts a temporary file in the folder to check for a card swap and removes it when you leave or refresh. Deleting a file keeps a recovery copy on your computer. The window shows where it went.

For a Palm, choose **Internal databases** to save databases or install new ones. The list shows the creator, type and backup status reported by the Palm. **Confirmed** means Frondly read the installed contents back. For **Sent, unconfirmed**, check the Palm before trying again. Use **Apps** to replace an existing database or install something that needs a reset. Sending a PRC to a card copies the file there.

Palm cards need VFS over HotSync. Windows Mobile doesn't report free space or file times through the current connection. Frondly checks the copy before renaming it. Stopping an upload or losing the connection can leave a file called `frondly-….part`. Check it and the recovery copies before removing it.

Choose **Computer folder…** to see the two folders together. Select files on one side and choose **Copy to computer**, **Send to handheld** or **Install databases**. Click a folder in the path to go back to it.

## Sync folders

1. Open the handheld folder in **Files**, **Browse handheld…**. Use a separate folder from `Frond Sync`.
2. Click **Set up folder sync…** and choose a folder on your computer.
3. Choose **All files**, **Photos**, **Recordings** or **Music** and a direction. To skip names, enter patterns separated by semicolons, for example `*.bak;Cache`.
4. Select the pair and click **Sync folders**. Repeat for other folders. Pairs run when you click this button.

To keep a dated copy before applying changes, choose **Rules…** and tick **Back up the whole handheld folder before applying changes**. This includes subfolders and files excluded from sync. If the backup fails, the pair stops. Keep the card in place throughout.

Subfolders are included. Click **Rules…** to change the direction or turn a pair off. **Sync file deletions** starts off. Turn it on to remove the other copy of a previously synced file if that copy hasn't changed. Check **Show Details** before accepting. Removed files have a recovery copy. Empty folders stay. If both copies changed, the window lists both recovery paths. Compare the files and put the version you want on both sides.

Keep `frondly-folder.id` in both folders. If a card is missing or the file doesn't match, the pair stops. A cloned card with the same marker looks like the original. **Forget pair…** leaves the files in place. To reuse the folders after forgetting a pair, remove the two marker files.

Files can exceed 16 MiB. The upper limit is 4 GiB less one byte, and the handheld may have a lower limit. Windows Mobile accepts Unicode names. Palm card names need to fit in Latin-1. Avoid names that differ only by case.

## Install apps

Use the filter in **Apps** to see queued, sent or installed, or failed items. **Sent** means the CAB reached the handheld. Check the installer there. For a failed transfer, check the handheld first, then select the row and click **Retry…**. If the destination wasn't recorded, add the installer again for the right device.

1. Open **Apps** and click **Queue files…**.
2. Pick a Palm PRC or PDB, a Windows Mobile CAB, or an installer or archive with those inside.
3. Sync the handheld.

Before installing or restoring a Palm database, Frondly checks that the handheld can accept each record and resource. It stops if a live record or resource is empty, two records share a nonzero ID, two resources have the same type and ID, or a request is too large. Check the original file before retrying. Frondly leaves an existing database in place if the check fails.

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

Keep the combined set of files within 1,024 entries. If the exchange would overflow either folder, Frondly stops the exchange. For larger folders, use **Browse handheld…** to copy selected files.

- File names can only use plain ASCII characters that Windows allows, and files can be up to 16 MB.
- Subfolders are skipped.
- Deleting a file on one side deletes it on the other if [sync rules](connect.md#sync-rules-and-history) allow it. Replaced and deleted files are kept in `.frond-recovery` in the folder they were in.
- If both sides change a file, each side keeps its own version.

Notes made in the handheld's Notes app and saved in `Frond Sync` (`.pwi` files) also show up in **Memos** if they're plain text, in the `WM5 Notes` category. Give a memo that category to send it to the handheld as a note. Both **Memos** and **Frond Sync** must allow sending.

## Back up and restore a Palm

Each HotSync backs up the Palm's databases. Open **Backups** to see them.

- **Export database…** saves one as a PRC or PDB. To send it to a Palm again, queue it in **Apps**.
- **Queue restore…** puts all the backups back on the next HotSync, like after a hard reset. This replaces the databases on the Palm with the backups.

If a profile has no saved handheld, or has backups from a Palm it used before, find these under **Profile tools** in **Personal data**.
