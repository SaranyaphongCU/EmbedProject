// Helpers for posting a message to a Discord channel through its webhook.
// Server-side only: the webhook address is a secret (anyone who has it can post to the channel),
// so it must never be sent to the browser.

export const DISCORD_MAX_CHARS = 1900; // Discord allows 2000 characters in one message; keep some room
// https://discord.com/api/webhooks/<id>/<token>, optionally with a query such as ?thread_id=...
export const DISCORD_WEBHOOK_PATTERN = /^https:\/\/(?:discord|discordapp)\.com\/api\/webhooks\/\d+\/[\w-]+(?:\?[\w=&-]*)?$/;

// Book titles come from a photo of book spines, so treat them as untrusted text:
// keep them on one line and stop Discord from turning them into formatting, links or pings.
export function escapeDiscord(text: string): string {
  return text
    .replace(/\s+/g, " ")
    .trim()
    .replace(/[\\*_~`|>#[\]()]/g, "\\$&")
    .replace(/@/g, "@" + String.fromCharCode(0x200b)); // a zero-width space after "@" stops "@everyone"-style pings
}

// "N books were found" plus a numbered list. Whole lines only; says how many did not fit in one message.
export function formatScanMessage(titles: string[]): string {
  let text = `📚 แสกนชั้นหนังสือเสร็จ พบ ${titles.length} เล่ม\n`;
  let shown = 0;
  for (let i = 0; i < titles.length; i++) {
    const line = `${i + 1}. ${escapeDiscord(titles[i])}\n`;
    if ((text + line).length > DISCORD_MAX_CHARS - 40) break;
    text += line;
    shown++;
  }
  if (shown < titles.length) text += `…และอีก ${titles.length - shown} เล่ม`;
  return text.trim();
}

// "Book XXX was taken off the shelf." The title is untrusted text (it comes from a photo of spines or an edit box).
export function formatPickMessage(title: string): string {
  return `ทำการเลือกหนังสือ ${escapeDiscord(title).slice(0, 200) || "(ไม่มีชื่อ)"} ออกจากชั้น`;
}

// Never throws. Returns true when Discord accepted the message (it answers 204 with no body).
export async function postToDiscord(webhookUrl: string, text: string, fetchImpl: typeof fetch = fetch): Promise<boolean> {
  if (!DISCORD_WEBHOOK_PATTERN.test(webhookUrl)) {
    console.error("DISCORD_WEBHOOK_URL is not a Discord webhook address");
    return false;
  }
  try {
    const res = await fetchImpl(webhookUrl, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      // allowed_mentions with an empty "parse" list means nothing in the text can ping anyone
      body: JSON.stringify({ content: text.slice(0, 2000), allowed_mentions: { parse: [] } }),
      signal: AbortSignal.timeout(8000),
    });
    if (res.status === 204 || res.status === 200) return true;
    console.error(`Discord answered ${res.status}`); // never log the address: it is a secret
    return false;
  } catch (err) {
    console.error("Discord post failed:", err instanceof Error ? err.message : err);
    return false;
  }
}
