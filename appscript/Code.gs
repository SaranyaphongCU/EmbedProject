// Put your Gemini API key in Project Settings -> Script Properties as GEMINI_API_KEY,
// or replace YOUR_GEMINI_API_KEY below before deploying in Google Apps Script.
const GEMINI_API_KEY = "YOUR_GEMINI_API_KEY";
const FOLDER_ID = "1M-RvyCgaBdAJKnalOveZMLejE-1Ahl7R";
const SHEET_ID = "1uViIOZTeSFFGBXBuD1bsC_l5S6VULWEO2zlDFWtkp8c";

const FIREBASE_URL = "https://embed-project-75756-default-rtdb.asia-southeast1.firebasedatabase.app/";

function jsonOutput(payload) {
  return ContentService.createTextOutput(JSON.stringify(payload))
    .setMimeType(ContentService.MimeType.JSON);
}

function getGeminiApiKey() {
  const fromProps = PropertiesService.getScriptProperties().getProperty("GEMINI_API_KEY");
  const key = (fromProps || GEMINI_API_KEY || "").trim();
  if (!key || key === "YOUR_GEMINI_API_KEY") {
    throw new Error("ยังไม่ได้ตั้งค่า GEMINI_API_KEY ใน Apps Script");
  }
  return key;
}

function getOrCreateSheet(ss, name, headers) {
  let sheet = ss.getSheetByName(name);
  if (!sheet) {
    sheet = ss.insertSheet(name);
    if (headers && headers.length) {
      sheet.appendRow(headers);
    }
  }
  return sheet;
}

function clamp(num, min, max) {
  return Math.min(max, Math.max(min, num));
}

// 1. รับ Request แบบ POST (จาก ESP32 ส่งรูป/Sensor หรือ Frontend สั่ง Scan / เลือกหนังสือ)
function doPost(e) {
  try {
    const rawBody = e && e.postData && e.postData.contents ? e.postData.contents : "";
    let data = {};
    let isRawBase64 = false;

    // ลองแปลงเป็น JSON ก่อน ถ้าแปลงไม่ได้ (เช่น ขึ้นต้นด้วย /9j/4AAQSk...) ให้ถือว่าเป็นรูปภาพ Base64 ดิบๆ
    try {
      data = JSON.parse(rawBody);
    } catch (err) {
      if (rawBody.trim().length > 0) {
        isRawBase64 = true;
      }
    }

    const ss = SpreadsheetApp.openById(SHEET_ID);
    const props = PropertiesService.getScriptProperties();

    // =========================================================================
    // ฟังก์ชันที่ 1: กดปุ่ม Scan บนหน้าเว็บ -> ยิงคำสั่งให้บอร์ดถ่ายรูปส่งกลับมา
    // =========================================================================
    if (data.action === "scan_shelf") {
      const triggeredAt = Date.now();
      props.setProperties({
        scanStatus: "pending",
        scanTriggerAt: String(triggeredAt),
        scanError: ""
      });

      try {
        const payload = {
          action: "capture",
          timestamp: triggeredAt
        };
        UrlFetchApp.fetch(`${FIREBASE_URL}command.json`, {
          method: "put",
          contentType: "application/json",
          payload: JSON.stringify(payload)
        });
      } catch (err) {
        props.setProperties({
          scanStatus: "error",
          scanUpdatedAt: String(Date.now()),
          scanError: "ส่งคำสั่งไป Firebase ไม่สำเร็จ: " + err.toString()
        });
        return jsonOutput({
          status: "error",
          message: "ส่งคำสั่งไป Firebase ไม่สำเร็จ: " + err.toString()
        });
      }

      return jsonOutput({
        status: "capture_triggered",
        triggeredAt: triggeredAt
      });
    }

    // =========================================================================
    // ฟังก์ชันที่ 2: กดเลือกหนังสือ -> คำนวณ % แกน X แล้วส่งไปที่ Firebase
    // =========================================================================
    if (data.action === "select_book") {
      const bookSheet = ss.getSheetByName("Books");
      let realX = Number(data.x) || 0;
      let realY = Number(data.y) || 0;

      if (bookSheet) {
        const bookRows = bookSheet.getDataRange().getValues();
        let found = false;

        for (let i = 1; i < bookRows.length; i++) {
          if (bookRows[i][0] == data.order) {
            realX = Number(bookRows[i][2]) || 0;
            realY = Number(bookRows[i][3]) || 0;
            found = true;
            break;
          }
        }

        if (!found && data.title) {
          for (let i = 1; i < bookRows.length; i++) {
            if (bookRows[i][1] === data.title) {
              realX = Number(bookRows[i][2]) || 0;
              realY = Number(bookRows[i][3]) || 0;
              break;
            }
          }
        }
      }

      // แปลงพิกัด X (0 - 1000) เป็นเปอร์เซ็นต์ (0.00 - 100.00)
      const percentX = clamp(Number(((realX / 1000) * 100).toFixed(2)), 0, 100);

      // บันทึกประวัติลง Sheet 'Command'
      const cmdSheet = getOrCreateSheet(ss, "Command", ["Status", "Order", "Title", "PercentX", "Y"]);
      cmdSheet.getRange("A2:E2").setValues([["SENT", data.order ?? "", data.title ?? "", percentX + "%", realY]]);

      // ส่งค่าเปอร์เซ็นต์ (%) ไปที่ Firebase เพื่อให้บอร์ดดึงไปคำนวณ Step ทันที
      try {
        const payload = {
          action: "move",
          percent: percentX,
          timestamp: Date.now()
        };
        UrlFetchApp.fetch(`${FIREBASE_URL}command.json`, {
          method: "put",
          contentType: "application/json",
          payload: JSON.stringify(payload)
        });
      } catch (err) {
        return jsonOutput({
          status: "error",
          message: "ส่งค่าตำแหน่งไป Firebase ไม่สำเร็จ: " + err.toString()
        });
      }

      return jsonOutput({
        status: "pushed",
        percent: percentX
      });
    }

    // =========================================================================
    // ส่วนรับภาพเข้ามา -> บันทึก Drive -> Gemini วิเคราะห์ -> ลง Sheet 'Books'
    // =========================================================================
    if (data.action === "upload_image" || isRawBase64) {
      const base64Image = (isRawBase64 ? rawBody : (data.image || "")).trim();
      let fileUrl = "Uploaded via Gateway";

      try {
        const folder = DriveApp.getFolderById(FOLDER_ID);

        // ลบไฟล์ภาพเก่าทั้งหมดในโฟลเดอร์ก่อน เพื่อให้เหลือเฉพาะภาพล่าสุด
        const oldFiles = folder.getFiles();
        while (oldFiles.hasNext()) {
          oldFiles.next().setTrashed(true);
        }

        const blob = Utilities.newBlob(Utilities.base64Decode(base64Image), "image/jpeg", "shelf_" + Date.now() + ".jpg");
        const file = folder.createFile(blob);
        file.setSharing(DriveApp.Access.ANYONE_WITH_LINK, DriveApp.Permission.VIEW);
        fileUrl = file.getUrl();
      } catch (driveErr) {
        Logger.log("ข้ามขั้นตอน DriveApp: " + driveErr);
      }

      let booksList = [];
      try {
        booksList = analyzeShelfWithGemini(base64Image);
      } catch (geminiErr) {
        props.setProperties({
          scanStatus: "error",
          scanUpdatedAt: String(Date.now()),
          scanError: "Gemini วิเคราะห์ภาพไม่สำเร็จ: " + geminiErr.toString()
        });
        return jsonOutput({
          status: "error",
          message: "Gemini วิเคราะห์ภาพไม่สำเร็จ: " + geminiErr.toString()
        });
      }

      // บันทึกลง Sheet 'Books'
      const bookSheet = getOrCreateSheet(ss, "Books", ["Order", "Title", "X_Center", "Y_Center", "Image_URL", "Author", "Type", "Genre"]);
      bookSheet.clearContents();
      bookSheet.appendRow(["Order", "Title", "X_Center", "Y_Center", "Image_URL", "Author", "Type", "Genre"]);

      booksList.forEach((book, index) => {
        bookSheet.appendRow([
          index + 1,
          book.title,
          book.x,
          book.y,
          fileUrl,
          book.author,
          book.type,
          book.genre
        ]);
      });

      props.setProperties({
        scanStatus: "done",
        scanUpdatedAt: String(Date.now()),
        scanError: ""
      });

      return jsonOutput({ status: "success", count: booksList.length });
    }

    // =========================================================================
    // ส่วนรับข้อมูล Raw Sensor เข้ามา -> บันทึกลง Sheet 'SensorLog'
    // =========================================================================
    if (data.gw !== undefined || data.node !== undefined || data.t !== undefined || data.h !== undefined) {
      const sensorSheet = getOrCreateSheet(ss, "SensorLog", [
        "Timestamp",
        "Gateway",
        "Node",
        "GW_RSSI",
        "Node_RSSI",
        "Temp (t)",
        "Humidity (h)",
        "Distance (d)"
      ]);

      sensorSheet.appendRow([
        new Date(),
        data.gw ?? "",
        data.node ?? "",
        data.gw_rssi ?? "",
        data.node_rssi ?? "",
        data.t ?? "",
        data.h ?? "",
        data.d ?? ""
      ]);

      return jsonOutput({ status: "sensor_saved" });
    }

    return jsonOutput({ status: "ignored", message: "Unknown payload format" });
  } catch (globalErr) {
    return jsonOutput({
      status: "error",
      message: globalErr.toString()
    });
  }
}

// 2. รับ Request แบบ GET (Frontend ขอลิสต์หนังสือ, สถานะการสแกน, ค่าเซ็นเซอร์ หรือ ESP32 polling)
function doGet(e) {
  const action = e && e.parameter && e.parameter.action ? e.parameter.action : "";
  const ss = SpreadsheetApp.openById(SHEET_ID);

  // Frontend ดึงรายชื่อหนังสือทั้งหมด
  if (action === "get_books") {
    const bookSheet = ss.getSheetByName("Books");
    if (!bookSheet || bookSheet.getLastRow() < 2) {
      return jsonOutput([]);
    }
    const rows = bookSheet.getDataRange().getValues();
    const books = rows.slice(1).map((r) => ({
      order: r[0],
      title: r[1],
      x: r[2],
      y: r[3],
      img: r[4],
      author: r[5] || "",
      type: r[6] || "",
      genre: r[7] || ""
    }));
    return jsonOutput(books);
  }

  // Frontend เช็กสถานะการสแกนล่าสุด (pending / done / error)
  if (action === "get_scan_status") {
    const props = PropertiesService.getScriptProperties();
    return jsonOutput({
      scanStatus: props.getProperty("scanStatus") || "idle",
      triggeredAt: Number(props.getProperty("scanTriggerAt") || 0),
      updatedAt: Number(props.getProperty("scanUpdatedAt") || 0),
      error: props.getProperty("scanError") || ""
    });
  }

  // Frontend ดึงค่าอุณหภูมิและความชื้นล่าสุดจาก Sheet 'SensorLog'
  if (action === "get_readings") {
    const sensorSheet = ss.getSheetByName("SensorLog");
    if (!sensorSheet || sensorSheet.getLastRow() < 2) {
      return jsonOutput([]);
    }
    const lastRow = sensorSheet.getRange(sensorSheet.getLastRow(), 1, 1, 8).getValues()[0];
    const parsedTime = lastRow[0] instanceof Date ? lastRow[0].getTime() : new Date(lastRow[0]).getTime();
    const at = Number.isFinite(parsedTime) ? parsedTime : Date.now();
    const readings = [];

    const temp = Number(lastRow[5]);
    if (lastRow[5] !== "" && Number.isFinite(temp)) {
      readings.push({ sensorId: "temp", value: Math.round(temp * 10) / 10, at: at });
    }

    const humidity = Number(lastRow[6]);
    if (lastRow[6] !== "" && Number.isFinite(humidity)) {
      readings.push({ sensorId: "humidity", value: Math.round(humidity), at: at });
    }

    return jsonOutput(readings);
  }

  // ESP32 polling endpoint for both movement and capture (legacy fallback)
  if (action === "poll_command") {
    const response = {
      has_command: false,
      x: null,
      should_capture: false
    };

    const cmdSheet = ss.getSheetByName("Command");
    if (cmdSheet && cmdSheet.getLastRow() >= 2) {
      const cmd = cmdSheet.getRange("A2:E2").getValues()[0];
      if (cmd[0] === "PENDING") {
        cmdSheet.getRange("A2").setValue("DONE");
        response.has_command = true;
        response.x = cmd[3];
      }
    }

    const snapSheet = ss.getSheetByName("SnapshotCommand");
    if (snapSheet && snapSheet.getLastRow() >= 2) {
      const snapStatus = snapSheet.getRange("A2").getValue();
      if (snapStatus === "PENDING") {
        snapSheet.getRange("A2").setValue("DONE");
        response.should_capture = true;
      }
    }

    return jsonOutput(response);
  }

  return jsonOutput({ status: "ok", message: "MagicShelf Apps Script is running" });
}

// ฟังก์ชันเรียก Gemini API เพื่อหาพิกัดและข้อมูลหนังสือ
function analyzeShelfWithGemini(base64Image) {
  const apiKey = getGeminiApiKey();
  const url = `https://generativelanguage.googleapis.com/v1beta/models/gemini-3-flash-preview:generateContent?key=${apiKey}`;

  const prompt = `
    ตรวจจับหนังสือทุกเล่มที่วางอยู่บนชั้นหนังสือในภาพนี้
    กำหนดให้มุมบนซ้ายสุดของชั้นหนังสือคือพิกัด (x: 0, y: 0) และมุมล่างขวาของชั้นหนังสือคือ (x: 1000, y: 1000)
    ให้เรียงลำดับหนังสือจากซ้ายไปขวา (ค่า x น้อยไปมาก)
    ตอบกลับเป็น JSON Array เท่านั้น ห้ามมีข้อความอื่น โดยใช้โครงสร้างนี้:
    [
      {
        "title": "ชื่อหนังสือที่อ่านได้บนสันปก ถ้าอ่านไม่ออกให้ระบุสีหรือเอกลักษณ์ของเล่ม",
        "author": "ชื่อผู้แต่งถ้าเห็นบนสันปก ถ้าไม่เห็นให้ใส่ ไม่ระบุผู้แต่ง",
        "type": "ประเภทหนังสือเป็นภาษาไทย เช่น นวนิยาย, สารคดี, พัฒนาตนเอง, วิทยาศาสตร์, ตำราอาหาร, วรรณกรรมเยาวชน, หนังสือทั่วไป",
        "genre": "แนวหนังสือเป็นภาษาไทย เช่น แฟนตาซี, สืบสวน, จิตวิทยา, คอมพิวเตอร์และเทคโนโลยี, ทั่วไป",
        "x": 500,
        "y": 500
      }
    ]
  `;

  const payload = {
    contents: [{
      parts: [
        { text: prompt },
        { inline_data: { mime_type: "image/jpeg", data: base64Image } }
      ]
    }],
    generationConfig: { response_mime_type: "application/json" }
  };

  const options = {
    method: "post",
    contentType: "application/json",
    payload: JSON.stringify(payload)
  };

  const response = UrlFetchApp.fetch(url, options);
  const json = JSON.parse(response.getContentText());
  const resultText = json.candidates[0].content.parts[0].text;
  const parsed = JSON.parse(resultText);
  if (!Array.isArray(parsed)) return [];

  return parsed
    .map((b, idx) => {
      const rawX = b && b.x !== undefined ? Number(b.x) : b && b.percent !== undefined ? Number(b.percent) * 10 : 0;
      const rawY = b && b.y !== undefined ? Number(b.y) : 500;
      return {
        title: String((b && b.title) || `หนังสือเล่มที่ ${idx + 1}`).trim(),
        author: String((b && b.author) || "ไม่ระบุผู้แต่ง").trim(),
        type: String((b && b.type) || "หนังสือทั่วไป").trim(),
        genre: String((b && b.genre) || "ทั่วไป").trim(),
        x: clamp(Number.isFinite(rawX) ? Math.round(rawX) : 0, 0, 1000),
        y: clamp(Number.isFinite(rawY) ? Math.round(rawY) : 500, 0, 1000)
      };
    })
    .sort((a, b) => a.x - b.x);
}

function forceAuthorizeAll() {
  DriveApp.getFolderById(FOLDER_ID);
  SpreadsheetApp.openById(SHEET_ID);
  UrlFetchApp.fetch("https://www.google.com");
}
