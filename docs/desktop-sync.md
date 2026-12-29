# Sync with desktop calendars and address books

[Back to the README](../README.md)

[Set it up](#set-it-up) · [Deletions](#deletions) · [What gets skipped](#what-gets-skipped) · [Evolution or GNOME](#evolution-or-gnome) · [Thunderbird or Kontact](#thunderbird-or-kontact) · [Google Contacts or Calendar](#google-contacts-or-calendar)

For Windows, Mac and Microsoft 365 test builds see [Desktop hosts](desktop-hosts.md). The instructions below cover Linux. Contacts, calendar, tasks and memos can each stay in Frondly or sync with one collection somewhere else, which is an address book, calendar, task list or memo list.

## Set it up

Start with a test address book or calendar.

1. Choose a profile in **Personal data**, then open **Organiser accounts** in **Accounts & sync**.
2. Pick the kind of records under **Records**, and where they sync under **Choose a source**.
3. Click **Test and load collections**, select a collection and click **Save source**.
4. Click **Preview desktop sync…** to see each record that will change and why others are skipped. For a conflict, compare both versions and pick what to keep under **Choice**.
5. Click **Sync desktop changes** when you're ready.

<img src="img/accounts.png" alt="Organiser accounts before adding a desktop source" width="640">

To include a handheld, choose [Sync everything](connect.md#sync-everything) in **Devices**. It checks your desktop sources before and after the handheld sync.

### Reconnect a saved source

Choose the profile and kind of record, check **Current source** and click **Reconnect saved source…**. For DAV, enter your password again if asked. For Google, sign in to the same account. Frondly checks the saved collection and opens a preview if there are changes. This keeps the links to records you've already synced.

If you lose the connection, wait for the service to come back and reconnect. If you were using **Sync everything**, you can also choose **Retry unfinished sync**. Use **Test and load collections** and **Save source** when you want to change collections.

## Deletions

For a manual desktop sync, tick **Include deletions** or pick a choice that deletes in the preview. **Sync everything** automatically shows a preview when a desktop sync would delete records.

Before deleting a large share of your records, or when the desktop list comes back empty, it asks first. **Sync without deleting** keeps those records and syncs the rest.

## What gets skipped

- Private and archived records.
- Tasks with an unsupported alarm or repeat rule.
- Multi-day all-day events, meetings with guests, changed occurrences and recurring events in another time zone.

Palm limits apply when you sync that handheld. See [Record details](record-details.md) for the fields each device can use.

## Evolution or GNOME

Choose **Evolution and GNOME** for local collections stored in Evolution Data Server on this computer. Click **Test and load collections** for each kind of record. Check that you chose the same address book, calendar, task list or memo list you use in Evolution or GNOME.

If a collection disappears, check that it is still enabled in Evolution. Once you can open it there, reconnect the saved source in Frondly. For a remote calendar or address book, use DAV instead.

- Finish editing in Evolution before syncing. In local calendars and some address books, a sync can overwrite an edit made after Frondly's last check.
- Deleting a record on the handheld leaves the Evolution copy in place.

## Thunderbird or Kontact

1. In Thunderbird or Kontact, open the properties of the address book or calendar you want to sync. Copy its CardDAV or CalDAV URL. For an account with several collections, you can also use the DAV address from the server.
2. In Frondly, choose **CardDAV and CalDAV**. Enter the URL and username separately. Click **Test and load collections** and enter the password when asked. Frondly keeps it until you close the app or reconnect.
3. Choose the same collection in both apps. If two names match, check the address beside each name. A read-only collection can send records to Frondly.
4. Make a test contact or appointment in the desktop app. Wait for it to reach the server. Run **Sync everything**, check the handheld, then edit the record there. Sync again and refresh the desktop app. You should see one copy with your edit.

For Nextcloud, try the account DAV address, such as `https://cloud.example.org/remote.php/dav/`. For Radicale, you can use a collection address such as `https://dav.example.org/dan/calendar/`. Remote servers need HTTPS. A server running on this computer can use HTTP on localhost.

If the server goes offline or a collection is missing, check the server and your access first. Reconnect the saved source when the collection is available again. In a local Radicale test, a pending contact edit survived a server restart, lost permissions and a missing address book. It synced once when access returned. This check didn't use Thunderbird, Kontact or Nextcloud.

Tasks need a collection that accepts VTODO and memos need one that accepts VJOURNAL. If the server lists only VEVENT, the collection appears under Calendar alone.

Local Thunderbird address books and calendars, local Kontact folders and mail stay in those apps. To sync local records, copy them to a shared collection first. Check the copy before removing anything.

## Google Contacts or Calendar

Google sync has only been tested against a stand-in server so far, so try it with a test account or calendar first.

You need your own Google Cloud project for this. [Google's desktop OAuth setup](https://developers.google.com/identity/protocols/oauth2/native-app) covers the first two steps.

1. Enable the People API for contacts, or the Calendar API for events.
2. Create a **Desktop app** OAuth client and download its JSON file. If the consent screen is in testing, add your account as a test user.
3. In Frondly, choose **Google** and click **Test and load collections**.
4. Select the JSON file and sign in with your browser.

Frondly doesn't save the sign-in, so do it again when it expires or you restart Frondly.

Some things have to be done in Google itself:

- deleting contacts
- editing formatted addresses
- deleting recurring events or changing their times

Frondly also skips Google events with attachments, single changed dates of a recurring event, and times that a clock change makes ambiguous.

## Recover old desktop data

In Personal data, open Profile tools and choose Recover desktop data. Add files or folders. You can include a portable Frondly profile to combine records from two sources. Each import makes a new profile with sync paused. Leave the handheld disconnected.

Check the source paths in the preview, especially if two people used the same computer. Clear a file's tick box to leave out all its records. Check the mapped fields and dates before importing. For private records the preview hides the field values. To recover two users separately, run the wizard once per user.

- Palm Desktop, J-Pilot and pilot-link folders can contain classic and Garnet PDBs. For complete copies of the same database in one folder with matching creation times, the newest modification time wins. J-Pilot changes in a matching .pc3 file need a separate export. Check the base records before selecting them.
- The experimental Palm Desktop reader handles Windows 1.0 address, memo, task and simple datebook tables in .dat, .bak, .aba, .mpa, .tda and .dba files. It assumes Windows-1252 and uses the computer's time zone. Export repeating calendars separately.
- Use vCard for contacts, iCalendar for simple events and tasks or Frond CSV for all four kinds. English Outlook contact CSV supports names, company, job title, business address, email, phones, web page, notes, categories and privacy. Check the skipped columns in the Format column. Text files use UTF-8, UTF-16 with a byte order mark or a Windows-1252 fallback. Select a .txt file directly to import it as a memo.
- Pocket Word and Notes files stay in Offline/Documents in the new profile. Portable profiles contribute personal records only.
- On Linux, install pst-utils, select a trusted Outlook .pst file directly and tick **Preview the first selected PST file with readpst (no import)**. Frondly runs /usr/bin/readpst on a temporary copy for up to 15 seconds. The experimental preview looks for contacts and appointments. It can miss records or lose fields, including privacy settings. Frondly skips this preview for PST files found in a folder scan.
- To import from Outlook PST or OST files or ActiveSync STG backups, export the records first with a program that can open them.

The selected count covers records you can import. Preview-only and skipped rows are counted separately. An unreadable file gets one row. Hold the pointer over **Result** to see the full reason.

Exact duplicates start unticked. If you untick the selected copy, tick the one you want instead. Deleted and archived records stay out. The wizard reads up to 32 MiB per ordinary file, 128 MiB per batch and 50,000 preview rows. Choose smaller folders for larger collections.

Use Review imported profile to open the profile folder. DesktopImport.json lists the inputs, results and selections. Keep it private. You can export the records before resuming sync. To undo the batch, delete the new profile. This also removes any later edits in it.
