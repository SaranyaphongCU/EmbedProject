// Browser side of the Discord notification: asks our own server route to post, so the webhook stays secret.
export type NotifyResult = "sent" | "not_configured" | "too_soon" | "error";

export async function notifyScan(titles: string[]): Promise<NotifyResult> {
  try {
    const res = await fetch("/api/notify-scan", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ titles }),
      signal: AbortSignal.timeout(10_000),
    });
    const body = (await res.json().catch(() => null)) as { status?: string } | null;
    if (body?.status === "sent" || body?.status === "not_configured" || body?.status === "too_soon") return body.status;
    return "error";
  } catch {
    return "error";
  }
}

// Tells Discord which book was just taken off the shelf ("ทำการเลือกหนังสือ XXX ออกจากชั้น"). Never throws.
export async function notifyPick(title: string): Promise<NotifyResult> {
  try {
    const res = await fetch("/api/notify-pick", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ title }),
      signal: AbortSignal.timeout(10_000),
    });
    const body = (await res.json().catch(() => null)) as { status?: string } | null;
    if (body?.status === "sent" || body?.status === "not_configured" || body?.status === "too_soon") return body.status;
    return "error";
  } catch {
    return "error";
  }
}
