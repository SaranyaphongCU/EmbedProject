# MagicShelf

Web app for a smart bookshelf, built with Next.js (App Router, TypeScript). Thai UI, light library theme.

## Run locally

```bash
npm install
npm run dev      # http://localhost:3000
```

Production check: `npm run build` then `npm start`. Needs Node 18.18 or newer.

## Deploy to Vercel

1. Push this repository to GitHub.
2. In Vercel choose **Add New → Project**, import the repository. Vercel detects Next.js; keep the defaults (no environment variables are needed).
3. Click **Deploy**.

The build downloads the Athiti font from Google Fonts, so the build machine needs internet access (Vercel has it).

## Files

| Path | Purpose |
|---|---|
| `app/layout.tsx` | Page shell: Athiti font, header, shared state provider |
| `app/page.tsx` | Shelf page (`/`) |
| `app/dashboard/page.tsx` | Dashboard page (`/dashboard`) |
| `app/globals.css` | Library theme: light brown tones, wooden planks, catalog cards |
| `components/ShelfProvider.tsx` | State: books, pick log, settings, busy lock, import/export, `localStorage` |
| `components/Shelf.tsx` | Sorting, scan, pick buttons, settings panel |
| `components/Dashboard.tsx` | Statistics: most picked books, genres read |
| `components/SensorProvider.tsx` | Sensor readings, alert detection, pop-ups and alert history (runs on every page) |
| `components/SensorPanel.tsx` | Temperature and humidity panel at the top of the Dashboard (thermometer, droplet, alerts) |
| `components/Toasts.tsx` | Pop-up alert messages |
| `lib/sensors.ts` | Sensor list, safe ranges, alert rules, Thai messages and the simulator |
| `lib/books.ts` | Book validation (`normalizeBooks`), sorting, pick counts |
| `lib/api.ts` | The only code that talks to the shelf (test and real mode) |

## Features

- Shelf page: sort by title (default), left to right (slot), or category. Each book shows cover, title, author, type and genre.
- **แสกน** button sends a scan command. **เลือกเล่มนี้** sends a pick command; while a job runs, every select button and the scan button are disabled.
- Dashboard: most picked books, and which genres or book types have been read (click a genre to see its books). Statistics are stored in the browser (`localStorage`) and can be cleared. The shelf starts empty: press **แสกน** to load the books.

## Temperature and humidity panel

The top of the Dashboard shows the shelf's two sensors, one temperature sensor and one humidity sensor, each judged and shown on its own: a thermometer whose mercury rises and falls on a 10-45 °C scale (safe 20-28 °C shaded) and a droplet that fills to the humidity %.

- **Alerts** (Thai, with a suggested action): warning outside 20-28 °C / 40-60 %, danger below 16 or above 32 °C and below 30 or above 70 %, offline after 5 minutes without a reading. They appear as a banner in the panel, a pop-up on any page when a sensor gets worse, a red count badge on the Dashboard link, and a history of the last 10 events (kept in the browser).
- **Simulated data:** while `USE_SIMULATED_SENSORS` in `lib/sensors.ts` is `true`, readings are made up (a new one every 3 seconds) and each sensor has demo buttons (ร้อนเกิน or ชื้นเกิน, ออฟไลน์, ปกติ) so the alerts can be shown.
- **Real sensors:** set `USE_SIMULATED_SENSORS` to `false` and fill in `fetchReadings()` in `lib/sensors.ts` to return `[{ sensorId: "temp", value, at }, { sensorId: "humidity", value, at }]` (`value` in °C or %, `at` in milliseconds). Until it does, both sensors show as offline. Sensor names, safe ranges and the offline time are in the same file.

## Discord notification

When someone presses **แสกน** and the shelf returns its books, the site posts "scan finished, N books" and the numbered list of titles to a Discord channel. It sends nothing in test mode, when the scan finds no books, or when Discord is not set up.

1. In Discord: channel settings → Integrations → Webhooks → New Webhook → **Copy Webhook URL**.
2. Put it in an environment variable named `DISCORD_WEBHOOK_URL`: in `.env.local` for your computer (copy `.env.example`), and in Vercel under Project Settings → Environment Variables for the deployed site. Redeploy after adding it.

Details: the browser calls `POST /api/notify-scan` on our own server (`app/api/notify-scan/route.ts`), which posts to Discord, so the webhook address never reaches the browser. The list is cut to fit one Discord message (2000 characters), titles are escaped so they cannot ping anyone or add links, only the site's own pages may call the route, and it sends at most one message every 5 seconds. The webhook address is a secret: never commit it. If it leaks, delete the webhook in Discord and make a new one.

## Import and export

In **ตั้งค่า**, **ส่งออกข้อมูล** downloads `magicshelf-data.json` and **นำเข้าข้อมูล** loads one. Format:

```json
{ "books": [ { "id": 1, "slot": 1, "title": "...", "author": "...", "type": "นวนิยาย", "genre": "แฟนตาซี", "cover": "" } ],
  "log": [ { "id": 1, "t": 1731650000000 } ] }
```

`books` is required (a bare array of books also works); `log` holds the pick history and is optional. Rows without a title are skipped and missing fields are filled in. Importing replaces the current books and statistics.

## Test mode and real mode

Use the **ตั้งค่า** button on the shelf page.

- **Test mode** (default): each command waits 2 seconds and counts as done.
- **Real mode**: the app sends `POST <API base>/pick` with `{ "id", "slot" }` and `POST <API base>/scan`, then waits until the shelf replies. A 2xx reply means done. A scan reply may include `{ "books": [ ... ] }` in the same shape as the `Book` type in `lib/types.ts` to replace the list.

### Real mode on a deployed (https) site

The requests are made by the visitor's browser, so two browser rules apply:

- A page served over **https** (Vercel) cannot call an **http** address such as `http://192.168.1.50/api` (mixed content is blocked). The shelf needs an https address, for example through a cloud service or tunnel.
- The shelf (or the service in front of it) must send CORS headers allowing the site's origin and answer the `OPTIONS` preflight request.

Until the shelf is online, use test mode on the deployed site.
# EmbedProject
For Embed Final Project we will do Magic Shelf help people storge and easy to find book

# Resources

  - Report Document
https://chula-my.sharepoint.com/:w:/g/personal/6833250021_student_chula_ac_th/IQCEcKjZkGJSTIaJKhL4C3o4AYRFb1gFFxqs7FA5Y2OwT44?e=fW4xVG

  - Diagram
https://www.figma.com/board/K1TDwxT7dEvm3U4zc4eVpt/block-diagram?node-id=0-1&t=i7d8sqzXevCzcbi3-1

  - Presentation
https://canva.link/y6rz0tkhr1equu7

  - Sensor Log
https://docs.google.com/document/d/1eBUKyIknXkPH_oJqtiS-Vm4aKlzjjkmrdMn4oYDUgSw/edit?tab=t.0#heading=h.dj55gg8joqnl

  - Image Drive
https://drive.google.com/drive/folders/1M-RvyCgaBdAJKnalOveZMLejE-1Ahl7R

  - Test Drive For Ingestion Path (Log in with CU email)
https://drive.google.com/drive/u/2/folders/1-Xgxr6Hq0Q3czyphhq8RzeVUzc7uFMAJ
