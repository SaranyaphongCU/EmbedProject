import type { Metadata } from "next";
import { Dashboard } from "@/components/Dashboard";
import { SensorPanel } from "@/components/SensorPanel";

export const metadata: Metadata = { title: "Dashboard | MagicShelf" };

export default function DashboardPage() {
  return (
    <>
      <SensorPanel />
      <Dashboard />
    </>
  );
}
