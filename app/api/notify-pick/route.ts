// POST /api/notify-pick  { title: string }  ->  posts "ทำการเลือกหนังสือ <title> ออกจากชั้น" to Discord.
// Called by the page after the move command was accepted. It runs on the server so the webhook address
// (DISCORD_WEBHOOK_URL) stays secret.
import { formatPickMessage, postToDiscord } from "../../../lib/discord";

export const dynamic = "force-dynamic";

const MAX_BODY_BYTES = 4 * 1024;
const MIN_GAP_MS = 2000; // at most one message per 2 seconds (per server instance)
let lastSentAt = 0;

const json = (body: unknown, status = 200) =>
  new Response(JSON.stringify(body), { status, headers: { "content-type": "application/json", "cache-control": "no-store" } });

export async function POST(req: Request) {
  // Only this site's own pages may call it (a deterrent, not a login; the rate limit and sanitising also matter).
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
  let body: { title?: unknown } | null;
  try {
    body = await req.json();
  } catch {
    return json({ status: "bad_request" }, 400);
  }
  const title = typeof body?.title === "string" ? body.title.trim().slice(0, 100) : "";
  if (!title) return json({ status: "bad_request" }, 400);

  const now = Date.now();
  if (now - lastSentAt < MIN_GAP_MS) return json({ status: "too_soon" }, 429);
  lastSentAt = now;

  return (await postToDiscord(webhook, formatPickMessage(title))) ? json({ status: "sent" }) : json({ status: "error" }, 502);
}
