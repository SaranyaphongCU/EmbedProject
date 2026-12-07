// Small change to the current Apps Script so the dashboard also gets the smoke sensor.
// Temperature and humidity already work through get_readings; this only adds smoke (and ldr).
// The gateway already sends "smoke" and "ldr" in the sensor JSON it posts; the script just never stored them.
//
// 1) doPost, in the "Raw Sensor" block: add two headers and two values.
//
//      const sensorSheet = getOrCreateSheet(ss, "SensorLog", [
//        "Timestamp", "Gateway", "Node", "GW_RSSI", "Node_RSSI", "Temp (t)", "Humidity (h)", "Distance (d)",
//        "Smoke (smoke)", "LDR (ldr)"                      // <- new (for a brand-new sheet)
//      ]);
//      sensorSheet.appendRow([
//        new Date(), data.gw ?? "", data.node ?? "", data.gw_rssi ?? "", data.node_rssi ?? "",
//        data.t ?? "", data.h ?? "", data.d ?? "",
//        data.smoke ?? "", data.ldr ?? ""                  // <- new: columns I and J
//      ]);
//
//    If the SensorLog tab already exists, type "Smoke (smoke)" in I1 and "LDR (ldr)" in J1 by hand.
//
// 2) doGet, in the get_readings block:
//      - read ten columns instead of eight:   getRange(sensorSheet.getLastRow(), 1, 1, 10)
//      - after the humidity block, before `return jsonOutput(readings);`, add:
//
//    const smoke = Number(lastRow[8]);
//    if (lastRow[8] !== "" && Number.isFinite(smoke)) {
//      readings.push({ sensorId: "smoke", value: Math.round(smoke), at: at });
//    }
//
// 3) Deploy -> Manage deployments -> pencil -> Version: New version -> Deploy (the /exec address stays the same).
//
// Note: this reads the SensorLog tab, which the gateway fills by posting to this script. The hardened
// gateway in firmware/ writes the RawSensors tab straight through the Sheets API instead; if that is the gateway in
// use, point get_readings at "RawSensors" (temperature K, humidity L, smoke N, newest row last).
