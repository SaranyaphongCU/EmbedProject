"use client";

import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState, type ReactNode } from "react";
import {
  DEMO_HIGH_TARGET, LEVELS, LEVEL_RANK, LIMITS, SENSORS, USE_SIMULATED_SENSORS,
  alertText, evaluate, evaluatePresence, fetchLatest, initialSim, statusSignature, stepSim, toReading,
  type AlertEvent, type DistanceSample, type Level, type PresenceState, type Reading, type SensorId, type SensorStatus, type SimState,
} from "@/lib/sensors";

// v3: a smoke sensor was added, so older events no longer fit.
const K_HISTORY = "ms-alert-history-v3";
const SIM_EVERY_MS = 3000; // simulated sensors report this often
const REAL_EVERY_MS = 5000; // real sensors are asked this often
const TOAST_MS = 10000;

export type DemoAction = "high" | "offline" | "normal";
export type Toast = { id: number; level: Level; text: string };
type Readings = Partial<Record<SensorId, Reading>>;

type SensorState = {
  ready: boolean; // false until the first render in the browser
  simulated: boolean;
  now: number; // updated every second
  readings: Readings;
  statuses: Record<SensorId, SensorStatus>;
  presence: PresenceState; // HC-SR04: is someone in front of the shelf
  alertCount: number; // sensors that are not "ok"
  history: AlertEvent[];
  toasts: Toast[];
  dismissToast: (id: number) => void;
  demo: (sensorId: SensorId, action: DemoAction) => void; // only does anything while simulated
  demoPresence: () => void; // flips the simulated person in front of the shelf
};

const Ctx = createContext<SensorState | null>(null);

export function useSensors(): SensorState {
  const v = useContext(Ctx);
  if (!v) throw new Error("useSensors must be used inside <SensorProvider>");
  return v;
}

const isSensorId = (v: unknown): v is SensorId => SENSORS.some((s) => s.id === v);

// Storage can throw or come back empty, so every access is guarded.
function loadHistory(): AlertEvent[] {
  try {
    const raw = JSON.parse(localStorage.getItem(K_HISTORY) ?? "null");
    if (!Array.isArray(raw)) return [];
    return raw
      .filter((e): e is AlertEvent => !!e && typeof e.id === "string" && typeof e.at === "number" && isSensorId(e.sensorId) && typeof e.text === "string" && LEVELS.includes(e.level))
      .slice(0, LIMITS.historySize);
  } catch {
    return [];
  }
}
function saveHistory(h: AlertEvent[]) {
  try {
    localStorage.setItem(K_HISTORY, JSON.stringify(h));
  } catch {
    /* storage may be blocked; the history just will not survive a reload */
  }
}

export function SensorProvider({ children }: { children: ReactNode }) {
  const [ready, setReady] = useState(false);
  const [now, setNow] = useState(0);
  const [readings, setReadings] = useState<Readings>({});
  const [distances, setDistances] = useState<DistanceSample[]>([]);
  const simPersonRef = useRef(false);
  const [history, setHistory] = useState<AlertEvent[]>([]);
  const [toasts, setToasts] = useState<Toast[]>([]);

  // Refs hold the latest values for timers, which would otherwise see old ones.
  const sims = useRef<Partial<Record<SensorId, SimState>>>({});
  const readingsRef = useRef<Readings>({});
  const historyRef = useRef<AlertEvent[]>([]);
  const lastSignatures = useRef<Record<string, string> | null>(null);
  const lastLevels = useRef<Record<string, Level>>({});
  const toastId = useRef(0);

  const putReadings = useCallback((next: Readings) => {
    readingsRef.current = next;
    setReadings(next);
  }, []);

  useEffect(() => {
    historyRef.current = loadHistory();
    setHistory(historyRef.current);
    setNow(Date.now());

    let feed: ReturnType<typeof setInterval>;
    if (USE_SIMULATED_SENSORS) {
      const start: Readings = {};
      SENSORS.forEach((s) => {
        const sim = initialSim(s.id);
        sims.current[s.id] = sim;
        start[s.id] = toReading(s.id, sim, Date.now());
      });
      putReadings(start);
      setDistances([{ cm: 240, at: Date.now() }]);
      feed = setInterval(() => {
        setDistances([{ cm: simPersonRef.current ? 45 : 240, at: Date.now() }]);
        const next: Readings = { ...readingsRef.current };
        SENSORS.forEach((s) => {
          const sim = sims.current[s.id];
          if (!sim || sim.paused) return; // a paused sensor stays silent
          const stepped = stepSim(sim, Math.random);
          sims.current[s.id] = stepped;
          next[s.id] = toReading(s.id, stepped, Date.now());
        });
        putReadings(next);
      }, SIM_EVERY_MS);
    } else {
      const pull = async () => {
        try {
          const latest = await fetchLatest();
          setDistances(latest.distances);
          if (!latest.readings.length) return;
          const next: Readings = { ...readingsRef.current };
          latest.readings.forEach((r) => {
            if (isSensorId(r.sensorId)) next[r.sensorId] = r;
          });
          putReadings(next);
        } catch {
          /* keep the last readings; a sensor shows offline once its reading is old enough */
        }
      };
      void pull();
      feed = setInterval(pull, REAL_EVERY_MS);
    }

    const clock = setInterval(() => setNow(Date.now()), 1000);
    setReady(true);
    return () => {
      clearInterval(feed);
      clearInterval(clock);
    };
  }, [putReadings]);

  const statuses = useMemo(() => {
    const out = {} as Record<SensorId, SensorStatus>;
    SENSORS.forEach((s) => (out[s.id] = evaluate(s.id, readings[s.id], now)));
    return out;
  }, [readings, now]);

  const presence = useMemo(() => evaluatePresence(distances, now), [distances, now]);

  const alertCount = SENSORS.filter((s) => statuses[s.id].level !== "ok").length;

  const dismissToast = useCallback((id: number) => setToasts((t) => t.filter((x) => x.id !== id)), []);

  // Raise an alert when a sensor's status changes: history for every change, a pop-up for new problems.
  useEffect(() => {
    if (!ready || now === 0) return;
    const current: Record<string, string> = {};
    const levelsBefore = lastLevels.current;
    const levelsNow: Record<string, Level> = {};
    SENSORS.forEach((s) => {
      current[s.id] = statusSignature(statuses[s.id]);
      levelsNow[s.id] = statuses[s.id].level;
    });
    const before = lastSignatures.current;
    lastSignatures.current = current;
    lastLevels.current = levelsNow;
    if (!before) return; // first look: just remember how things are

    SENSORS.forEach((s) => {
      if (before[s.id] === current[s.id]) return;
      const status = statuses[s.id];
      const text = status.level === "ok" ? `${s.name}: กลับสู่ปกติ` : alertText(s, status, readingsRef.current[s.id]);
      const event: AlertEvent = { id: `${Date.now()}-${s.id}-${current[s.id]}`, at: Date.now(), sensorId: s.id, level: status.level, text };
      historyRef.current = [event, ...historyRef.current].slice(0, LIMITS.historySize);
      setHistory(historyRef.current);
      saveHistory(historyRef.current);

      // Pop up for a new or worse problem; recovery (danger -> warning, back to ok) goes to the history only.
      if (status.level !== "ok" && LEVEL_RANK[status.level] >= LEVEL_RANK[levelsBefore[s.id] ?? "ok"]) {
        const id = ++toastId.current;
        setToasts((t) => [...t, { id, level: status.level, text }]);
        setTimeout(() => dismissToast(id), TOAST_MS);
      }
    });
  }, [statuses, ready, now, dismissToast]);

  const demo = useCallback(
    (sensorId: SensorId, action: DemoAction) => {
      const sim = sims.current[sensorId];
      if (!USE_SIMULATED_SENSORS || !sim) return;
      if (action === "offline") {
        sims.current[sensorId] = { ...sim, paused: true };
        const last = readingsRef.current[sensorId];
        // Age the last reading so it counts as "no news for 5 minutes" straight away.
        if (last) putReadings({ ...readingsRef.current, [sensorId]: { ...last, at: Date.now() - LIMITS.offlineAfterMs - 1000 } });
        return;
      }
      const next = { ...sim, target: action === "high" ? DEMO_HIGH_TARGET[sensorId] : sim.base, paused: false };
      sims.current[sensorId] = next;
      // A sensor that was offline reports again straight away.
      putReadings({ ...readingsRef.current, [sensorId]: toReading(sensorId, next, Date.now()) });
    },
    [putReadings],
  );

  const demoPresence = useCallback(() => {
    if (!USE_SIMULATED_SENSORS) return;
    simPersonRef.current = !simPersonRef.current;
    setDistances([{ cm: simPersonRef.current ? 45 : 240, at: Date.now() }]);
  }, []);

  return (
    <Ctx.Provider
      value={{ ready, simulated: USE_SIMULATED_SENSORS, now, readings, statuses, presence, alertCount, history, toasts, dismissToast, demo, demoPresence }}
    >
      {children}
    </Ctx.Provider>
  );
}
