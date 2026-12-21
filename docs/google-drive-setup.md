# Setting up Google Drive backup

XType backs notes up to a folder named **XType** in your Google Drive.
Official firmware builds installed from the Web Flasher
(<https://xtype.aboutrussell.com/>) already have Google Drive OAuth built in—just
connect Wi-Fi on the device, choose **Sync / Save → Sync settings** and select
Google Drive if it is not already active, then choose **Sync now**, scan the QR
code with your phone, and enter the code it shows.

The steps below are only needed if you compile XType from source yourself
without built-in OAuth credentials or want to override them with your own
`/XType/config.json` on the SD card.

The app asks for the `drive.file` permission only: it can see and change files
it created itself, and nothing else in your Drive.

> Google renames console pages from time to time. If a label below does not
> match exactly, look for the nearest equivalent; the things to end up with are
> a project with the Drive API enabled and an OAuth client of type
> "TVs and Limited Input devices".

## 1. Create a project and enable the Drive API

1. Open <https://console.cloud.google.com/> and sign in with the Google account
   whose Drive you want to use.
2. Project picker (top bar) > **New project**. Name it `XType`. Create it and
   make sure it is selected.
3. **APIs & Services > Library**, search for **Google Drive API**, open it and
   press **Enable**.

## 2. Configure the consent screen

1. **APIs & Services > OAuth consent screen** (also shown as **Google Auth
   Platform**) > **Get started**.
2. App name `XType`, your email as support email.
3. Audience: **External**. ("Internal" is only offered to Google Workspace
   accounts and is not needed.)
4. Your email as contact, accept the policy, **Create**.
5. Open **Audience**. The publishing status reads **Testing**; leave it there.
   Under **Test users** press **Add users** and add your own Google address.

On the **Branding** page only the app name and support email are required.
Leave the logo and the app-domain links empty: a logo triggers Google's
verification process.

Because the app stays in Testing, Google expires its sign-in after 7 days.
When that happens the next sync shows the QR code again; scan it and carry on.
Avoiding this means publishing the app, which Google only allows once the
Branding page has a home page and privacy policy on a domain you own.

## 3. Create the client

1. **Clients** (or **Credentials**) > **Create client** (or **Create
   credentials > OAuth client ID**).
2. Application type: **TVs and Limited Input devices**. Name: `XType`.
3. **Create**, then copy the **Client ID** and **Client secret**.

## 4. Put them on the SD card

Create the file `/XType/config.json` on your device's SD card (the `XType` folder
appears after the app has run once; create it yourself otherwise) with this
content, using your two values:

```json
{
  "google_client_id": "1234567890-abcdefg.apps.googleusercontent.com",
  "google_client_secret": "GOCSPX-xxxxxxxxxxxxxxxx"
}
```

[`docs/config.example.json`](config.example.json) is a copy you can edit.

## 5. First sync

1. On your Xteink device (X3, X4 v1 (USB-C), X4 v2 ("Classic"), or X4 Pro): open **Wi-Fi**, pick your phone's hotspot (or home network), and type the password.
2. **Sync / Save**. A QR code and a code like `ABCD-EFGH` appear.
3. Scan the QR code with your phone (it opens `google.com/device`), sign in,
   type the code, and approve.
4. The device continues by itself and uploads your notes.

Later syncs upload only notes that changed, and skip steps 2 to 4 until the
weekly sign-in expiry comes round.

## Using a different Google account

On the home screen choose **Sync / Save → Sync settings**, then **Disconnect
Google Drive**. XType forgets the sign-in and which Drive folder and files your
notes went to.
The next **Sync now** shows the sign-in code again; sign in with whichever
Google account you want. Every note is then uploaded to that account's `XType`
folder. The files already in the first account's Drive are not touched.

## What sync does and does not do

- One way: device to Drive. Each note is a Rich Text (`.rtf`) file in the `XType` folder; a
  changed note replaces its Drive copy (Drive keeps earlier versions under
  **Manage versions**).
- Edits you make in Drive are **not** brought back to the device, and are
  overwritten the next time that note changes on the device.
- Notes are never deleted from Drive by the device.
- The keyboard disconnects while a sync runs (Bluetooth is switched off to free
  memory for the secure connection) and reconnects afterwards.

## Where the secrets live

- Client ID and secret: `/XType/config.json` on the SD card. For this client
  type Google does not treat the secret as confidential, but keep the card
  private anyway.
- The sign-in token and Wi-Fi passwords: in the device's internal flash, not on the
  card. To revoke the device's access, remove **XType** at
  <https://myaccount.google.com/connections>.

## Troubleshooting

| Message on the device | Meaning |
| --- | --- |
| *Google Drive is not set up* | `/XType/config.json` is missing, is not valid JSON, or lacks one of the two values. |
| *Google said: invalid_client* | The client ID or secret was copied incompletely, or the client is not of type "TVs and Limited Input devices". |
| *Google said: ... has not been used in project ... or it is disabled* | The Drive API is not enabled for the project (step 1.3). |
| *Could not get the time from the internet* | The Wi-Fi network has no internet access (for example a hotspot with mobile data off). |
| The QR screen comes back every week | Expected while the app is in *Testing* (see step 2). |
| *Google said: access_denied* right after approving on the phone | Your Google address is not listed under **Test users** (step 2.5). |
