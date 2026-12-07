import type { Book, Settings } from "./types";

const sleep = (ms: number) => new Promise<void>((r) => setTimeout(r, ms));

type ScanReply = { books?: Book[] };

const SCAN_POLL_MS = 2500; // how often the scan status is asked
const SCAN_TIMEOUT_MS = 120_000; // camera + upload + Gemini normally take well under this

// The Apps Script web app the shelf and the dashboard both talk to.
export const DEFAULT_API_BASE = "https://script.google.com/macros/s/AKfycbwUTfLWiSOpoexiBEPcy8OBG8EnYU28h0krA70qm-HYLkpANWjU6Jvtf9e0a_V4QRzO/exec";

// The address saved in the browser by the settings button, or the default. Read-only, never throws.
export function savedApiBase(): string {
  try {
    const saved = JSON.parse(localStorage.getItem("ms-settings-v2") ?? "null") as { apiBase?: unknown } | null;
    if (saved && typeof saved.apiBase === "string" && saved.apiBase.trim()) return saved.apiBase.trim().replace(/[/]$/, "");
  } catch {
    /* storage can be blocked or hold junk: fall back to the default */
  }
  return DEFAULT_API_BASE;
}

export function shelfApi(settings: Settings) {
  function getBaseUrl(): string {
    const base = settings.apiBase.trim().replace(/\/$/, "");
    if (!base) throw new Error("ยังไม่ได้ตั้งที่อยู่ API ของชั้น (ปุ่มตั้งค่า)");
    if (typeof location !== "undefined" && location.protocol === "https:" && /^http:\/\//i.test(base)) {
      throw new Error("หน้าเว็บเป็น https แต่ที่อยู่ API เป็น http เบราว์เซอร์จะบล็อก ต้องใช้ https");
    }
    return base;
  }

  // 1. ส่งคำสั่งเลือกหนังสือ (POST -> Apps Script -> Firebase)
  async function pickBook(b: Book): Promise<ScanReply> {
    if (settings.mode === "test") {
      await sleep(2000);
      return {};
    }
    if (b.x === undefined) throw new Error("ชั้นไม่ได้ส่งตำแหน่งของหนังสือเล่มนี้มา กด “ดูชั้นหนังสือ” ใหม่");
    const base = getBaseUrl();

    const payload = {
      action: "select_book",
      order: b.slot,
      title: b.title,
      x: b.x ?? 0,
      y: b.y ?? 0,
    };

    let res: Response;
    try {
      res = await fetch(base, {
        method: "POST",
        headers: { "Content-Type": "text/plain;charset=utf-8" },
        body: JSON.stringify(payload),
      });
    } catch {
      throw new Error("เชื่อมต่อชั้นไม่ได้ (ตรวจที่อยู่ API และสิทธิ์การ Deploy)");
    }

    if (!res.ok) throw new Error(`ชั้นตอบกลับผิดพลาด (${res.status})`);
    try {
      return (await res.json()) as ScanReply;
    } catch {
      return {};
    }
  }

  // 2. ดึงรายชื่อหนังสือปัจจุบันจาก Google Sheets (GET get_books)
  async function fetchBooks(): Promise<ScanReply> {
    if (settings.mode === "test") {
      await sleep(2000);
      return {};
    }
    const base = getBaseUrl();

    let res: Response;
    try {
      res = await fetch(`${base}?action=get_books`, {
        method: "GET",
      });
    } catch {
      throw new Error("เชื่อมต่อชั้นไม่ได้ (ตรวจที่อยู่ API และสิทธิ์การ Deploy)");
    }

    if (!res.ok) throw new Error(`ชั้นตอบกลับผิดพลาด (${res.status})`);
    try {
      const rawData = await res.json();
      if (!Array.isArray(rawData)) return { books: [] };

      const mappedBooks: Book[] = rawData.map((item: any, idx: number) => {
        const orderNum = Number(item.order) || idx + 1;
        return {
          id: orderNum,
          slot: orderNum,
          title: item.title || `หนังสือเล่มที่ ${orderNum}`,
          author: item.author || "ไม่ระบุผู้แต่ง",
          type: item.type || "หนังสือทั่วไป",
          genre: item.genre || "ทั่วไป",
          cover: "",
          x: item.x === "" || item.x === null || item.x === undefined || !Number.isFinite(Number(item.x)) ? undefined : Number(item.x),
          y: item.y === "" || item.y === null || item.y === undefined || !Number.isFinite(Number(item.y)) ? undefined : Number(item.y),
        };
      });

      return { books: mappedBooks };
    } catch {
      return { books: [] };
    }
  }

  // 2b. สั่งแสกน: POST scan_shelf (Apps Script เขียนคำสั่ง capture ลง Firebase) แล้วรอจนสถานะเป็น done
  //     (กล้องถ่าย -> เกตเวย์อัปโหลด -> Gemini วิเคราะห์ -> เขียนลง Sheet) จึงค่อยดึงรายชื่อหนังสือชุดใหม่
  async function scanAndFetchBooks(): Promise<ScanReply> {
    if (settings.mode === "test") {
      await sleep(2000);
      return {};
    }
    const base = getBaseUrl();

    let trigger: { status?: string; message?: string; triggeredAt?: number } = {};
    try {
      const res = await fetch(base, {
        method: "POST",
        headers: { "Content-Type": "text/plain;charset=utf-8" },
        body: JSON.stringify({ action: "scan_shelf" }),
      });
      if (!res.ok) throw new Error(`สั่งสแกนผิดพลาด (${res.status})`);
      trigger = await res.json().catch(() => ({}));
    } catch (e) {
      throw e instanceof Error && e.message.startsWith("สั่งสแกน") ? e : new Error("สั่งสแกนชั้นหนังสือไม่ได้ (ตรวจที่อยู่ API และสิทธิ์การ Deploy)");
    }
    if (trigger.status === "error") throw new Error(trigger.message || "ส่งคำสั่งถ่ายภาพไม่สำเร็จ");
    const triggeredAt = Number(trigger.triggeredAt) || Date.now();

    // Wait for this scan to finish. The status is "pending" from the moment scan_shelf returns, so an older "done" is ignored.
    const deadline = Date.now() + SCAN_TIMEOUT_MS;
    while (Date.now() < deadline) {
      await sleep(SCAN_POLL_MS);
      let st: { scanStatus?: string; triggeredAt?: number; error?: string } | null = null;
      try {
        const res = await fetch(`${base}?action=get_scan_status`, { method: "GET" });
        if (res.ok) st = await res.json();
      } catch {
        /* a missed poll is fine, try again */
      }
      if (!st || Number(st.triggeredAt) < triggeredAt) continue;
      if (st.scanStatus === "done") return fetchBooks();
      if (st.scanStatus === "error") throw new Error(st.error || "แสกนไม่สำเร็จ");
    }
    throw new Error("หมดเวลารอผลแสกน (ตรวจว่ากล้องและเกตเวย์ทำงาน แล้วลองใหม่)");
  }

  return {
    pick: (b: Book) => pickBook(b),
    scan: () => scanAndFetchBooks(),
    fetchBooks: () => fetchBooks(),
  };
}