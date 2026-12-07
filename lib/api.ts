import type { Book, Settings } from "./types";

export const DEFAULT_API_BASE = "https://script.google.com/macros/s/AKfycbwUTfLWiSOpoexiBEPcy8OBG8EnYU28h0krA70qm-HYLkpANWjU6Jvtf9e0a_V4QRzO/exec";

const sleep = (ms: number) => new Promise<void>((r) => setTimeout(r, ms));

type ScanReply = { books?: Book[] };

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

  // 2. ดึงรายชื่อหนังสือปัจจุบันจาก Google Sheets (GET get_books) ใช้กับปุ่ม "ดูชั้นหนังสือ"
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

  // ถ่ายรูปใหม่ก่อน (POST scan_shelf) รอประมวลผล แล้วค่อยดึงรายชื่อ ยังไม่มีปุ่มใช้งาน
  async function scanAndFetchBooks(): Promise<ScanReply> {
    if (settings.mode === "test") {
      await sleep(2000);
      return {};
    }
    const base = getBaseUrl();
    let triggerRes: Response;
    try {
      triggerRes = await fetch(base, {
        method: "POST",
        headers: { "Content-Type": "text/plain;charset=utf-8" },
        body: JSON.stringify({ action: "scan_shelf" }),
      });
    } catch {
      throw new Error("สั่งสแกนชั้นหนังสือไม่ได้ (ตรวจที่อยู่ API และสิทธิ์การ Deploy)");
    }
    if (!triggerRes.ok) throw new Error(`สั่งสแกนผิดพลาด (${triggerRes.status})`);
    await sleep(6000); // camera shoots -> uploads -> Gemini writes to Sheets
    return fetchBooks();
  }

  return {
    pick: (b: Book) => pickBook(b),
    view: () => fetchBooks(),
    scan: () => scanAndFetchBooks(),
  };
}