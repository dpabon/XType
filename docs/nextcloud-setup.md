# Syncing notes with Nextcloud Notes

XType can sync notes both ways with one category in the
[Nextcloud Notes](https://apps.nextcloud.com/apps/notes) app, using a Nextcloud
**app password**. The connection is manual: XType joins Wi-Fi only for the
duration of a sync or conflict resolution you start, and switches Wi-Fi off
again afterwards.

## What it does

- **Two-way sync.** New and changed notes on XType upload to Nextcloud; new and
  changed notes in Nextcloud download to XType. Unchanged notes are skipped.
- **One category.** The default category is `XType`. Notes outside it are never
  read or changed. A Nextcloud note moved to another category stops syncing and
  is left on the device. A note with the same title on both sides is never
  overwritten silently: it becomes a conflict.
- **Conflicts are stopped, not merged.** If a note changed on both sides since
  the last sync, or was deleted on one side and edited on the other, that note
  is left untouched and reported. See [Conflicts](#conflicts).
- **Markdown in Nextcloud, local format kept.** Rich Text (`.rtf`) notes stay
  Rich Text on XType: Markdown downloaded from Nextcloud is converted back.
  Markdown (`.md`) notes stay Markdown, and notes that exist only in Nextcloud
  are created as `.md`. Headings, bold, italic, underline, inline code, lists,
  quotes and horizontal rules come through; formatting XType itself cannot hold
  is not added.
- **Renames and deletions go both ways.** Renaming a note updates the other
  side. Deleting a note on XType deletes its Nextcloud note, unless that note
  was changed in Nextcloud in the meantime. Deleting a note in Nextcloud
  deletes the local copy, unless it was changed on XType. Either mismatch is a
  conflict.
- **Notes up to 48 KB**, the same limit as the editor. A larger note from
  Nextcloud is reported and left alone.
- **Nothing runs in the background.** No timer, autosave, boot or sleep starts a
  sync. Only **Sync now** under **Sync / Save**, **Save / Sync** inside a note,
  or resolving a conflict does.

## Before you start

You need:

1. A Nextcloud account with the **Notes** app installed and enabled.
2. The base address of your Nextcloud over **HTTPS**, for example
   `https://cloud.example.com` or `https://example.com/nextcloud`. The server's
   certificate must be trusted by the device (for example Let's Encrypt).
   Self-signed certificates are not supported.
3. A Nextcloud **app password**:
   - In Nextcloud, open **Settings → Security → Devices & sessions**.
   - Under **Create new app password**, enter a name such as `XType` and create
     it.
   - Copy the generated password. It is shown only once. Use this app password,
     not your normal account password.

## Enter the details on XType

The setup form is part of the Share page, so the browser must be able to reach
the device while sharing:

1. On XType open **Sync / Save**.
2. Choose **Share by hotspot** (the device makes its own Wi-Fi network; no
   internet is needed) or **Share over Wi-Fi** (the device joins a saved
   network). Join the hotspot or open the address shown on the device.
3. In the browser page, open the **Nextcloud** tab.
4. Enter:
   - **Server address**: the base address, beginning with `https://`.
   - **User name**: your Nextcloud user name.
   - **App password**: the password from the step above.
   - **Category**: optional; defaults to `XType`. Use a single folder name
     without a slash.
5. Press **Save**. The details are stored on the device. Nothing is uploaded
   yet, and saving does not contact Nextcloud. Saving also selects Nextcloud as
   the sync service.
6. Stop the sharing screen (any button or tap).

The app password is kept in the device's internal NVS storage and is never sent
back to the browser. The server address, user name and category are in
`/XType/config.json`.

## Sync

1. Make sure a Wi-Fi network is saved on XType (**Wi-Fi → Find a network**) and
   that the device can reach your Nextcloud server over HTTPS.
2. Open **Sync / Save** and press **Sync now**. From an open note, **Note
   settings → Save / Sync** starts the same sync.
3. XType saves the open note, disconnects Bluetooth, joins Wi-Fi, checks the
   time, uploads, downloads and deletes notes as needed, and shows a result.
4. Wi-Fi is switched off and Bluetooth is restored when the sync finishes,
   fails, or is cancelled. Nothing stays connected afterwards.

If Google Drive is also set up, **Sync settings** on the Sync / Save screen
chooses which service **Sync now** and **Save / Sync** use.

The first sync with a new server, user or category uploads every local note
and downloads every note in the category. Later syncs compare each note with
the state agreed at its last sync: the local file's checksum and the
Nextcloud ETag. Updates to Nextcloud carry `If-Match`, so a note changed there
while XType was uploading becomes a conflict instead of being overwritten. The
sync record is kept in `/XType/nextcloud.json`; it holds Nextcloud note ids,
ETags, text checksums and times, never the app password.

## Conflicts

When a note cannot be synced safely, XType leaves both copies as they are and
adds the note to **Sync settings → Conflicts**. The sync result says how many
notes need attention and which ones.

Open **Sync settings → Conflicts** and choose a note to see why it stopped:

- **Edited on both sides** — changed on XType and in Nextcloud since the last
  sync.
- **Deleted here, changed in Nextcloud** — deleted on XType, but Nextcloud has
  a newer version.
- **Changed here, deleted in Nextcloud** — edited on XType, but deleted in
  Nextcloud.
- **Title clash** — the Nextcloud title matches another local note.

Then choose what to keep:

- **Use XType version** — upload the local note, replacing the Nextcloud copy;
  creates a new Nextcloud note if it was deleted there. If the local note is
  gone, deletes the Nextcloud copy instead.
- **Use Nextcloud version** — download and replace the local note, restoring it
  if it was deleted locally; if the Nextcloud note is gone, deletes the local
  copy instead.
- **Keep both** — available when both copies exist. Saves the Nextcloud version
  as a second local note (its name ends in `(Nextcloud)`), uploads the local
  version to the original Nextcloud note, and leaves the second local note to
  upload as a new Nextcloud note on the next sync.

Resolving a conflict is a one-time network action, like a sync: XType joins
Wi-Fi, makes the change, and turns Wi-Fi off again. If it fails, the conflict
stays in the list and the device says why. A conflicted note is skipped by
normal syncs until it is resolved.

## Limit access with a dedicated user

A standard Nextcloud app password is an account-wide credential: it can be
revoked, but it cannot be limited to the Notes app, the Notes folder or the
`XType` category. To keep the app password away from the rest of your account,
use a separate Nextcloud user for XType and share only the notes category with
it.

1. On your main Nextcloud account, create the folder `XType` inside `Notes`
   (if you already use an `XType` category, that folder is the one).
2. Share the `XType` folder with a new dedicated user (for example
   `xtype-notes`) and give that user **edit** permission.
3. Log in as the dedicated user, accept the share, and move the shared `XType`
   folder into that user's own `Notes` folder, so its path is `Notes/XType`.
   The Notes app only shows notes inside the account's own notes folder.
4. On XType's **Nextcloud** setup tab, enter the server address, the dedicated
   user's name, an app password created for that user, and category `XType`.

XType then writes into `Notes/XType` through the dedicated account, while your
main account sees those notes in its own **XType** category. If you use a
different category name, share and move that folder and enter the same name on
XType.

Keep the dedicated account otherwise empty: its app password still has full
access to that account. An administrator can set a small storage quota on it,
and deleting its app password immediately stops XType from syncing.

## Forget the password

Open **Sync / Save → Sync settings → Forget Nextcloud password**. This removes
the app password from the device and clears the Nextcloud sync records. Notes
already in Nextcloud stay there. To stop access from the server side as well,
delete the `XType` app password in Nextcloud under **Settings → Security →
Devices & sessions**.

## Troubleshooting

| Message on the device | What to check |
| --- | --- |
| *Nextcloud refused the app password* | Re-enter the user name and a newly created app password on the Share page. |
| *Nextcloud Notes not found* | Install and enable the Notes app. Check that the server address is the base address of Nextcloud, not a page inside it. |
| *Nextcloud refused the request* | Use one category folder name without a slash. |
| *Secure connection blocked* | The certificate must be publicly trusted and the clock right. Captive Wi-Fi login pages can also cause this; try a phone hotspot. |
| *Can't reach Nextcloud* | The device must be able to reach the server from the saved Wi-Fi network. A home server needs a reachable address and port. |
| *Nextcloud storage is full* | Free up space in Nextcloud, then sync again. |
| *Nextcloud note is locked* | Close the note in Nextcloud or another client, then sync again. |
| Nothing happens after Save | Saving only stores the details. Start the sync from the device with **Sync now** or **Save / Sync**. |
