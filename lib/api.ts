import type { Book, Settings } from "./types";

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

  // 2. สั่งถ่ายรูปใหม่ + ดึงรายชื่อหนังสือล่าสุด (POST scan_shelf -> รอประมวลผล -> GET get_books)
  async function scanAndFetchBooks(): Promise<ScanReply> {
    if (settings.mode === "test") {
      await sleep(2000);
      return {};
    }
    const base = getBaseUrl();

    // ขั้นตอน A: ส่งคำสั่ง scan_shelf ไปที่ Backend เพื่อสั่ง ESP32-CAM ถ่ายรูป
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

    if (!triggerRes.ok) {
      throw new Error(`สั่งสแกนผิดพลาด (${triggerRes.status})`);
    }

    // ขั้นตอน B: รอให้กล้องถ่ายภาพ -> อัปโหลด -> Gemini วิเคราะห์ลง Sheets (ปรับเวลาเพิ่มได้หากเน็ตช้า)
    await sleep(6000);

    // ขั้นตอน C: ดึงรายชื่อหนังสือชุดใหม่จาก Google Sheets มาอัปเดตหน้าเว็บ
    let res: Response;
    try {
      res = await fetch(`${base}?action=get_books`, {
        method: "GET",
      });
    } catch {
      throw new Error("ดึงรายชื่อหนังสือหลังสแกนไม่สำเร็จ");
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
          x: Number(item.x) || 0,
          y: Number(item.y) || 0,
        };
      });

      return { books: mappedBooks };
    } catch {
      return { books: [] };
    }
  }

  return {
    pick: (b: Book) => pickBook(b),
    scan: () => scanAndFetchBooks(),
  };
}