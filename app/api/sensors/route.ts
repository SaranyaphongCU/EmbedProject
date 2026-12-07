import { buildLatest, parseGviz, rowsFromTable } from "@/lib/sheetParse";

// Latest sensor readings from the Google Sheet the gateway writes to. The browser calls this route, and the
// route reads the sheet on the server, so the sheet id never appears in client code.
//   SENSOR_SHEET_ID   spreadsheet id (required, see .env.example)
//   SENSOR_SHEET_TAB  tab name, default RawSensors
// The sheet must be shared as "Anyone with the link: Viewer" for this endpoint to read it.
export const dynamic = "force-dynamic";

const WINDOW = 40; // newest rows to look at

async function gviz(base: string, id: string, tab: string, query: string) {
  const url = `${base}/spreadsheets/d/${encodeURIComponent(id)}/gviz/tq?tqx=out:json&sheet=${encodeURIComponent(tab)}&tq=${encodeURIComponent(query)}`;
  const res = await fetch(url, { cache: "no-store" });
  if (res.status === 401 || res.status === 403) throw new Error("sheet_not_shared");
  if (!res.ok) throw new Error(`sheet_http_${res.status}`);
  const table = parseGviz(await res.text());
  if (!table) throw new Error("sheet_unreadable");
  return table;
}

export async function GET() {
  const id = process.env.SENSOR_SHEET_ID;
  if (!id) return Response.json({ error: "SENSOR_SHEET_ID is not set" }, { status: 500 });
  const tab = process.env.SENSOR_SHEET_TAB || "RawSensors";
  const base = process.env.SENSOR_GVIZ_BASE || "https://docs.google.com"; // overridden only by the local test server

  try {
    const count = await gviz(base, id, tab, "select count(A)");
    const n = Number(count.rows[0]?.c[0]?.v ?? 0);
    const offset = Math.max(0, (Number.isFinite(n) ? n : 0) - WINDOW);
    const table = await gviz(base, id, tab, `select A,K,L,M,N,O,P limit ${WINDOW} offset ${offset}`);
    return Response.json(buildLatest(rowsFromTable(table)), { headers: { "Cache-Control": "no-store" } });
  } catch (e) {
    const message = e instanceof Error ? e.message : "unknown";
    return Response.json({ error: message }, { status: 502 });
  }
}
