"use client";

import { LEVEL_LABEL, LIMITS, PRESENCE_MAX_CM, SENSORS, alertText, clamp, timeAgo, worstLevel, type Level, type PresenceState, type SensorInfo } from "@/lib/sensors";
import { useSensors, type DemoAction } from "./SensorProvider";

// ---------- thermometer: a glass tube whose mercury rises and falls with the temperature ----------
const TUBE_TOP = 24; // y of the top of the scale (the maximum temperature)
const TUBE_BOTTOM = 190; // y of the bottom of the scale (the minimum temperature)
const { min: T_MIN, max: T_MAX } = LIMITS.scale;
const yOf = (t: number) => TUBE_BOTTOM - ((clamp(t, T_MIN, T_MAX) - T_MIN) / (T_MAX - T_MIN)) * (TUBE_BOTTOM - TUBE_TOP);
const TICKS = Array.from({ length: (T_MAX - T_MIN) / 5 + 1 }, (_, i) => T_MIN + i * 5);

function Thermometer({ temp, level }: { temp: number | undefined; level: Level }) {
  const fraction = temp === undefined ? 0 : (clamp(temp, T_MIN, T_MAX) - T_MIN) / (T_MAX - T_MIN);
  return (
    <svg className={`thermo lv-${level}`} viewBox="0 0 96 240" role="img" aria-label={temp === undefined ? "ไม่มีค่าอุณหภูมิ" : `อุณหภูมิ ${temp.toFixed(1)} องศาเซลเซียส`}>
      {/* the safe band, shaded behind the tube */}
      <rect className="thermo-safe" x="22" y={yOf(LIMITS.tempSafe[1])} width="40" height={yOf(LIMITS.tempSafe[0]) - yOf(LIMITS.tempSafe[1])} />
      {/* glass */}
      <rect className="thermo-glass" x="34" y="14" width="16" height="190" rx="8" />
      <circle className="thermo-glass" cx="42" cy="206" r="19" />
      {/* mercury: the bulb, the short stem into it, and the column that grows with the temperature */}
      <circle className="thermo-mercury" cx="42" cy="206" r="14" />
      <rect className="thermo-mercury" x="38" y={TUBE_BOTTOM} width="8" height="16" />
      <rect className="thermo-mercury thermo-col" x="38" y={TUBE_TOP} width="8" height={TUBE_BOTTOM - TUBE_TOP} style={{ transform: `scaleY(${fraction})` }} />
      {/* scale */}
      {TICKS.map((t) => (
        <g key={t}>
          <line className="thermo-tick" x1="52" x2={t % 10 === 0 ? 62 : 58} y1={yOf(t)} y2={yOf(t)} />
          {t % 10 === 0 && (
            <text className="thermo-label" x="66" y={yOf(t) + 3}>
              {t}°
            </text>
          )}
        </g>
      ))}
    </svg>
  );
}

// ---------- droplet: fills up with the humidity ----------
const DROP = "M32 4 C32 4 8 34 8 54 a24 24 0 0 0 48 0 C56 34 32 4 32 4 Z";

function Droplet({ humidity, level }: { humidity: number | undefined; level: Level }) {
  const fraction = humidity === undefined ? 0 : clamp(humidity, 0, 100) / 100;
  return (
    <svg className={`drop lv-${level}`} viewBox="0 0 64 84" role="img" aria-label={humidity === undefined ? "ไม่มีค่าความชื้น" : `ความชื้น ${humidity} เปอร์เซ็นต์`}>
      <defs>
        <clipPath id="drop-clip">
          <path d={DROP} />
        </clipPath>
      </defs>
      <path className="drop-glass" d={DROP} />
      <g clipPath="url(#drop-clip)">
        <rect className="drop-water" x="0" y="6" width="64" height="72" style={{ transform: `scaleY(${fraction})` }} />
      </g>
      <path className="drop-outline" d={DROP} />
    </svg>
  );
}

// ---------- smoke: a tube that fills with grey as the reading rises, with marks at the warning and danger values ----------
const SMOKE_TOP = 14;
const SMOKE_BOTTOM = 204;
const ySmoke = (v: number) => SMOKE_BOTTOM - (clamp(v, 0, LIMITS.smokeScaleMax) / LIMITS.smokeScaleMax) * (SMOKE_BOTTOM - SMOKE_TOP);

function SmokeMeter({ value, level }: { value: number | undefined; level: Level }) {
  const fraction = value === undefined ? 0 : clamp(value, 0, LIMITS.smokeScaleMax) / LIMITS.smokeScaleMax;
  return (
    <svg className={`smoke lv-${level}`} viewBox="0 0 96 240" role="img" aria-label={value === undefined ? "ไม่มีค่าควัน" : `ค่าควัน ${value}`}>
      <rect className="thermo-glass" x="30" y={SMOKE_TOP} width="26" height={SMOKE_BOTTOM - SMOKE_TOP} rx="8" />
      <rect className="smoke-fill thermo-col" x="33" y={SMOKE_TOP + 3} width="20" height={SMOKE_BOTTOM - SMOKE_TOP - 6} rx="6" style={{ transform: `scaleY(${fraction})` }} />
      <line className="smoke-mark warn" x1="26" x2="62" y1={ySmoke(LIMITS.smokeWarn)} y2={ySmoke(LIMITS.smokeWarn)} />
      <line className="smoke-mark danger" x1="26" x2="62" y1={ySmoke(LIMITS.smokeDanger)} y2={ySmoke(LIMITS.smokeDanger)} />
      <text className="thermo-label" x="66" y={ySmoke(LIMITS.smokeWarn) + 3}>เตือน</text>
      <text className="thermo-label" x="66" y={ySmoke(LIMITS.smokeDanger) + 3}>อันตราย</text>
    </svg>
  );
}

// ---------- one sensor: its gauge, its number, when it last reported, and its demo buttons ----------
const DEMO_HIGH_LABEL = { temp: "ร้อนเกิน", humidity: "ชื้นเกิน", smoke: "ควันมาก" } as const;
const UNIT = { temp: "°C", humidity: "%", smoke: "" } as const;

function SensorGauge({ sensor }: { sensor: SensorInfo }) {
  const { readings, statuses, now, simulated, demo } = useSensors();
  const reading = readings[sensor.id];
  const status = statuses[sensor.id];
  const buttons: [DemoAction, string][] = [
    ["high", DEMO_HIGH_LABEL[sensor.id]],
    ["offline", "ออฟไลน์"],
    ["normal", "ปกติ"],
  ];
  return (
    <figure className={`gauge lv-${status.level}`} aria-label={`เซนเซอร์${sensor.name}`}>
      <figcaption className="gauge-head">
        <h3>{sensor.name}</h3>
        <span className="chip">{LEVEL_LABEL[status.level]}</span>
      </figcaption>
      {sensor.id === "temp" ? (
        <Thermometer temp={reading?.value} level={status.level} />
      ) : sensor.id === "humidity" ? (
        <Droplet humidity={reading?.value} level={status.level} />
      ) : (
        <SmokeMeter value={reading?.value} level={status.level} />
      )}
      <p className="gauge-value">
        <b>{reading ? (sensor.id === "temp" ? reading.value.toFixed(1) : reading.value) : "–"}</b> {UNIT[sensor.id]}
      </p>
      <p className="ago">{reading ? `${status.level === "offline" ? "ข้อมูลล่าสุด" : "อัปเดต"} ${timeAgo(now, reading.at)}` : "ยังไม่เคยได้รับข้อมูล"}</p>
      {simulated && (
        <div className="demo" role="group" aria-label={`ปุ่มจำลองของเซนเซอร์${sensor.name}`}>
          {buttons.map(([action, label]) => (
            <button key={action} type="button" onClick={() => demo(sensor.id, action)}>
              {label}
            </button>
          ))}
        </div>
      )}
    </figure>
  );
}

// ---------- presence: HC-SR04 distance -> is someone in front of the shelf ----------
const PRESENCE_TEXT = { present: "มีคนอยู่หน้าชั้น", absent: "ไม่มีคนอยู่หน้าชั้น", unknown: "ไม่มีข้อมูลระยะ" } as const;

function PersonIcon({ present }: { present: boolean }) {
  return (
    <svg className="person" viewBox="0 0 64 64" role="img" aria-label={present ? "มีคน" : "ไม่มีคน"}>
      <circle cx="32" cy="18" r="10" className={present ? "person-on" : "person-off"} />
      <path d="M12 58 C12 40 22 32 32 32 C42 32 52 40 52 58 Z" className={present ? "person-on" : "person-off"} />
    </svg>
  );
}

function PresenceCard({ presence }: { presence: PresenceState }) {
  const { now, simulated, demoPresence } = useSensors();
  const cls = presence.state === "present" ? "lv-present" : presence.state === "absent" ? "lv-ok" : "lv-offline";
  return (
    <article className={`sensor-card presence ${cls}`} aria-label="ตรวจจับคนหน้าชั้นหนังสือ" aria-live="polite">
      <div className="presence-row">
        <PersonIcon present={presence.state === "present"} />
        <div>
          <h3>{PRESENCE_TEXT[presence.state]}</h3>
          <p className="gauge-value">
            {presence.cm !== null ? (
              <>
                <b>{presence.cm.toFixed(0)}</b> ซม. (นับว่ามีคนเมื่อใกล้กว่า {PRESENCE_MAX_CM} ซม.)
              </>
            ) : (
              "ไม่มีเสียงสะท้อนกลับ หรือไม่ได้รับข้อมูลล่าสุด"
            )}
          </p>
          <p className="ago">
            {presence.at !== null ? `วัดล่าสุด ${timeAgo(now, presence.at)}` : "ยังไม่เคยได้รับข้อมูล"}
            {presence.lastPresentAt !== null && presence.state !== "present" ? ` · พบคนล่าสุด ${timeAgo(now, presence.lastPresentAt)}` : ""}
          </p>
        </div>
      </div>
      {simulated && (
        <div className="demo">
          <button type="button" onClick={demoPresence}>
            สลับคนเข้า/ออก
          </button>
        </div>
      )}
    </article>
  );
}

// ---------- the panel ----------
export function SensorPanel() {
  const { ready, simulated, readings, statuses, history, presence } = useSensors();
  const [tMin, tMax] = LIMITS.tempSafe;
  const [hMin, hMax] = LIMITS.humiditySafe;
  const problems = SENSORS.filter((s) => statuses[s.id].level !== "ok");

  return (
    <section className="sensors" aria-labelledby="sensors-title" aria-busy={!ready}>
      <div className="sensors-head">
        <div>
          <h2 id="sensors-title">สภาพอากาศในชั้นหนังสือ</h2>
          <p>
            ค่าที่เหมาะกับหนังสือ: {tMin}–{tMax} °C · ความชื้น {hMin}–{hMax} % · ควันต่ำกว่า {LIMITS.smokeWarn}
          </p>
        </div>
        {simulated && <span className="sim-badge">ข้อมูลจำลอง</span>}
      </div>

      {ready && (
        <>
          <ul className="sensor-alerts" aria-live="polite">
            {problems.length === 0 ? (
              <li className="lv-ok">เซนเซอร์ทุกตัวอยู่ในเกณฑ์ปกติ</li>
            ) : (
              problems.map((s) => (
                <li key={s.id} className={`lv-${statuses[s.id].level}`} role={statuses[s.id].level === "danger" ? "alert" : undefined}>
                  <b>{LEVEL_LABEL[statuses[s.id].level]}</b> {alertText(s, statuses[s.id], readings[s.id])}
                </li>
              ))
            )}
          </ul>

          <div className="sensor-grid">
            <article className={`sensor-card lv-${worstLevel(SENSORS.map((s) => statuses[s.id].level))}`} aria-label="เซนเซอร์ในชั้นหนังสือ">
              <div className="gauges">
                {SENSORS.map((s) => (
                  <SensorGauge key={s.id} sensor={s} />
                ))}
              </div>
            </article>
            <PresenceCard presence={presence} />
          </div>

          <div className="alert-history">
            <h3>ประวัติการแจ้งเตือน ({LIMITS.historySize} รายการล่าสุด)</h3>
            {history.length === 0 ? (
              <p className="empty">ยังไม่มีการแจ้งเตือน</p>
            ) : (
              <ol>
                {history.map((e) => (
                  <li key={e.id} className={`lv-${e.level}`}>
                    <time dateTime={new Date(e.at).toISOString()}>{new Date(e.at).toLocaleTimeString("th-TH")}</time>
                    <span className="chip">{LEVEL_LABEL[e.level]}</span>
                    <span>{e.text}</span>
                  </li>
                ))}
              </ol>
            )}
          </div>
        </>
      )}
    </section>
  );
}
