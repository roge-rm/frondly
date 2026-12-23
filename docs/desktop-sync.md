# Sync with desktop calendars and address books

[Back to the README](../README.md)

[Set it up](#set-it-up) · [Deletions](#deletions) · [What gets skipped](#what-gets-skipped) · [Evolution or GNOME](#evolution-or-gnome) · [Thunderbird or Kontact](#thunderbird-or-kontact) · [Google Contacts or Calendar](#google-contacts-or-calendar)

This works on Linux. Contacts, calendar, tasks and memos can each stay in Frondly or sync with one collection somewhere else, which is an address book, calendar, task list or memo list.

## Set it up

Start with a test address book or calendar.

1. Choose a profile in **Personal data**, then open **Desktop PIM** in **Sync sources**.
2. Pick the kind of records under **Records**, and where they sync under **Choose a source**.
3. Click **Load collections**, select a collection and click **Use source**.
4. Click **Preview desktop sync…** to see each record that will change and why others are skipped. For a conflict, compare both versions and pick what to keep under **Choice**.
5. Click **Sync desktop changes** when you're ready.

<img src="img/desktop-preview.png" alt="The desktop sync preview, with a contact changed in both places and five other changes" width="640">

This doesn't sync the handheld. Sync it from **Devices** afterwards, then run the desktop sync again to send its edits back.

## Deletions

Frondly only deletes records if you tick **Include deletions**, or pick a choice that deletes in the preview.

Before deleting a large share of your records, or when the desktop list comes back empty, it asks first. **Sync without deleting** keeps those records and syncs the rest.

## What gets skipped

- Private and archived records.
- Tasks with a due time or an alarm.
- Events over more than one day, events with guests, and recurring events in another time zone.
- Records past the Palm's text, date, size or category limits. If a profile only has Windows Mobile handhelds, these are kept.

## Evolution or GNOME

Choose **Evolution and GNOME** for collections stored in Evolution Data Server on this computer.

- Finish editing in Evolution before syncing. In local calendars and some address books, a sync can overwrite an edit made after Frondly's last check.
- Deleting a record on the handheld leaves the Evolution copy in place.

## Thunderbird or Kontact

Frondly syncs with the CardDAV or CalDAV server these use. Choose **CardDAV and CalDAV**, then enter the server URL and username from Thunderbird or Kontact. Frondly asks for the password and keeps it until you close it.

Remote servers have to use HTTPS. If you don't have a server, you can run one on your computer, like Radicale, which is what I tested with.

Tasks need a task collection. Memos need a collection that supports journal entries.

## Google Contacts or Calendar

Google sync has only been tested against a stand-in server so far, so try it with a test account or calendar first.

You need your own Google Cloud project for this. [Google's desktop OAuth setup](https://developers.google.com/identity/protocols/oauth2/native-app) covers the first two steps.

1. Enable the People API for contacts, or the Calendar API for events.
2. Create a **Desktop app** OAuth client and download its JSON file. If the consent screen is in testing, add your account as a test user.
3. In Frondly, choose **Google** and click **Load collections**.
4. Select the JSON file and sign in with your browser.

Frondly doesn't save the sign-in, so do it again when it expires or you restart Frondly.

Some things have to be done in Google itself:

- deleting contacts
- editing formatted addresses
- deleting recurring events or changing their times

Frondly also skips Google events with attachments, single changed dates of a recurring event, and times that a clock change makes ambiguous.
