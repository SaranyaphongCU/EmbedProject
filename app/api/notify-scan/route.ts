// POST /api/notify-scan  { titles: string[] }  ->  posts "scan finished, N books" and the list to Discord.
// It runs on the server so the webhook address (DISCORD_WEBHOOK_URL) stays secret.
import { formatScanMessage, postToDiscord } from "../../../lib/discord";

export const dynamic = "force-dynamic";

const MAX_TITLES = 300;
const MAX_TITLE_CHARS = 100;
const MAX_BODY_BYTES = 64 * 1024;
const MIN_GAP_MS = 5000; // at most one message per 5 seconds (per server instance)
let lastSentAt = 0;

const json = (body: unknown, status = 200) =>
  new Response(JSON.stringify(body), { status, headers: { "content-type": "application/json", "cache-control": "no-store" } });

// Accept only { titles: string[] }; return the cleaned titles, or null when the request is not usable.
function parseTitles(body: unknown): string[] | null {
  const titles = body && typeof body === "object" ? (body as { titles?: unknown }).titles : undefined;
  if (!Array.isArray(titles) || titles.length === 0 || titles.length > MAX_TITLES) return null;
  const out: string[] = [];
  for (const t of titles) {
    if (typeof t !== "string") return null;
    out.push(t.trim().slice(0, MAX_TITLE_CHARS) || "(ไม่มีชื่อ)");
  }
  return out;
}

export async function POST(req: Request) {
  // Only this site's own pages may call it. A browser always sends Origin on a POST; this is a deterrent against
  // casual misuse, not a login, so the rate limit below and the sanitising in lib/discord.ts also matter.
  const origin = req.headers.get("origin");
  const host = req.headers.get("x-forwarded-host") ?? req.headers.get("host");
  let sameOrigin = false;
  try {
    sameOrigin = !!origin && !!host && new URL(origin).host === host;
  } catch {
    /* a malformed Origin header counts as not the same origin */
  }
  if (!sameOrigin) return json({ status: "forbidden" }, 403);

  const webhook = process.env.DISCORD_WEBHOOK_URL;
  if (!webhook) return json({ status: "not_configured" }); // not an error: the page just stays quiet

  if (Number(req.headers.get("content-length") ?? 0) > MAX_BODY_BYTES) return json({ status: "too_large" }, 413);
  let body: unknown;
  try {
    body = await req.json();
  } catch {
    return json({ status: "bad_request" }, 400);
  }
  const titles = parseTitles(body);
  if (!titles) return json({ status: "bad_request" }, 400);

  const now = Date.now();
  if (now - lastSentAt < MIN_GAP_MS) return json({ status: "too_soon" }, 429);
  lastSentAt = now;

  return (await postToDiscord(webhook, formatScanMessage(titles))) ? json({ status: "sent" }) : json({ status: "error" }, 502);
}
