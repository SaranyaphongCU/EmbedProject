"use client";

import { LEVEL_LABEL } from "@/lib/sensors";
import { useSensors } from "./SensorProvider";

// Pop-up messages for new sensor alerts. They show on every page and close by themselves after a few seconds.
export function Toasts() {
  const { toasts, dismissToast } = useSensors();
  if (!toasts.length) return null;
  return (
    <div className="toasts" aria-live="polite">
      {toasts.map((t) => (
        <div key={t.id} className={`toast lv-${t.level}`} role={t.level === "danger" ? "alert" : "status"}>
          <div>
            <b>{LEVEL_LABEL[t.level]}</b>
            <p>{t.text}</p>
          </div>
          <button type="button" aria-label="ปิดการแจ้งเตือน" onClick={() => dismissToast(t.id)}>
            ×
          </button>
        </div>
      ))}
    </div>
  );
}
