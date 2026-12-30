# Record details

[Back to the README](../README.md)

In **Personal data**, open a record to edit it. Extra fields appear below the editable ones. Binary fields and long read-only values show their size.

For an overnight event, enter the end date as well as both times. For a one-day event, leave the end date empty. Leave both times empty for an all-day event. A task can have a due date with or without a time.

## Duplicates

In **Personal data**, choose **Find duplicates…** to compare records in the current profile. For a match, choose which record to keep. The merge fills in missing fields from the other record. **Keep separate** stops the same pair coming up again.

**Merge identical pairs** applies to the page you’re viewing. You can undo the last merge while the affected records are unchanged. The list leaves out private and archived records.

## Private records

An ordinary connection leaves private profile records off the handheld. To include them, connect once to identify the handheld, disconnect, then choose **Device settings**, **Sync private records…** for that device. This applies until you disconnect, including further HotSyncs on the same connection. A replacement handheld needs its own connection. Two handhelds with identical identifiers can be hard to tell apart.

A handheld can display a private contact as an ordinary contact. Pocket PC and Windows Mobile private memos stay here. Desktop services skip private and archived records. Marking something private doesn't erase earlier copies. A backup or an exported profile can contain private data.

## What travels

The tables use these terms.

- **Edit** means you can change the value here or exchange it with that destination.
- **Keep** means the original stays with the record, the handheld's sync link or the existing desktop item. A new copy on another system may lack it.
- **View** means you can inspect it here. Binary values show a byte count unless a viewer is available.
- **Skip** means the destination has no matching field or Frondly leaves the item alone.

The profile stores text in SQLite as UTF-8. Frond keeps extra bytes separately from the text and saves the native Pocket Outlook record in its sync link. A portable profile carries the fields, flags, extra bytes and links. The desktop JSON in scheduled Windows handheld backups carries fields, flags and extra bytes. It doesn't include the native sync links. Palm database backups and original note files keep their native formats.

## Export a record

Choose **Export…** in Personal data. Choose CSV to keep every field, category, privacy and archive flag, and extra bytes. A CSV file doesn't include the handheld's sync links. Choose a portable profile if you need those too.

- vCard carries the main contact fields, seven labelled number or email slots, three addresses and the first category. Use CSV for pictures, extra numbers, custom text and native options.
- iCalendar carries simple appointments, including an end date, and tasks with a due time. Use CSV for alarms, recurrence, completion dates, native zones and meeting details.
- Text carries one memo's text. Save the original file from a dated backup for ink and recordings.

## Field list

### Contacts

| Detail | Editor | Classic Palm | Garnet Palm | Pocket PC 2003 | Windows Mobile 5/6 | Desktop |
|---|---|---|---|---|---|---|
| First and last name, company, job title, note | Edit | Edit | Edit | Edit | Edit | Edit |
| Labelled numbers and email | Edit 7 | Edit 5 | Edit 7 | Edit 7, keep extra native numbers | Edit 7, keep extra native numbers | Edit 7, keep extras on existing cards |
| Street, city, province, postal code, country | Edit 3 | Edit 1 | Edit 3 | Edit 3 | Edit 3 | Edit up to 3 |
| Custom text | Edit 9 | Edit 4 | Edit 9 | Skip | Skip | Keep native properties |
| Birthday and website | Edit | Skip | Edit | Edit | Edit | Edit where supported |
| Two chat addresses | Edit | Skip | Edit | Skip | Edit where mapped | Keep on existing item |
| Picture | View size for binary data | Skip | Keep native tail | Keep unknown properties | Keep AirSync picture up to 48 KiB | Keep on existing item |
| Display slot, label options, birthday reminder | View | Keep supported options | Keep | Skip | Skip | Skip |
| Additional Outlook names, department, assistant, anniversary and family | View | Skip | Skip | Keep mapped fields | Keep mapped fields | Keep on existing item |

A Palm uses Windows-1252. Text that can't be encoded stays here. Classic and Garnet have separate flags and trailing bytes. A classic edit leaves fields such as the third address and ninth custom field in the profile.

### Calendar

| Detail | Editor | Palm | Pocket PC 2003 | Windows Mobile 5/6 | Desktop |
|---|---|---|---|---|---|
| Summary, note, date, times, one-day all-day event | Edit | Edit | Edit | Edit | Edit |
| Location | Edit | Garnet only | Edit | Edit | Edit |
| Timed event ending on another date | Edit | Skip event | Edit | Edit | Edit |
| Repeat type, interval, weekdays, end, deleted dates | View | Keep supported rules | Keep | Keep | Edit supported iCalendar rules |
| Moved occurrence | View stored size where available | Skip moved detail | Keep with native series | Keep with UID and original occurrence time | Skip series with detached occurrences |
| Time zone and daylight changes | View local times | Local clock | Keep native zone where available | Keep event zone | Keep existing zone, skip unsupported recurring zones |
| Attendees and meeting status | View stored details where available | Skip | Keep native properties | Keep | Skip meetings with guests |
| Busy status | View | Skip | Keep | Keep | Keep existing property |
| Alarm amount and unit | View | Keep | Keep | Keep | Keep one supported display alarm |

A moved occurrence belongs to its series. Editing its summary doesn't turn that occurrence into a new appointment. Avoid changing the series schedule on a device that can't show its exceptions. Repeated clock times at the autumn daylight change can be ambiguous.

### Tasks and memos

| Detail | Editor | Palm | Pocket PC 2003 | Windows Mobile 5/6 | Desktop |
|---|---|---|---|---|---|
| Task summary, note, due date, priority, completed | Edit | Edit | Edit, three priority levels | Edit, three priority levels | Edit where supported |
| Completion date | Edit | Garnet only | Edit | Edit | Edit, keep original seconds on other edits |
| Due time | Edit | Skip field | Edit FILETIME minutes | Edit local minutes | Edit iCalendar time |
| Repeat and reminder | View stored details | Garnet only | Keep | Keep native task values | Skip unsupported task rules and alarms |
| Memo text | Edit | Edit within limits | Edit supported typed notes | Edit supported typed files | Edit where supported |
| Ink, audio, rich text, unknown note data | View supported originals in backups | Keep database bytes | Keep originals | Keep originals | Keep native data where supported |

Google sync covers contacts and calendar. DAV and Evolution also use iCalendar tasks and journals where available. A date-only task and a handheld deadline at midnight can look the same. Frondly limits outgoing classic memos to 4,096 encoded bytes and Garnet memos to 32,768. Unsupported text and oversized memos stay in the profile.

### All four kinds

Category, private and archived are editable. A Palm has 15 named category slots, each with up to 15 encoded bytes. Outlook can have several categories. The first appears here and additional ones stay in native data. Archive is a profile state. Archiving can remove a synced handheld copy. Keep backups before using an overwrite action.

When a Palm can't store a record, check the sync result for the record number and reason. A list of unavailable fields means the handheld got a smaller copy. Frondly checks these limits when connecting to that Palm, so another handheld can use the same profile.
