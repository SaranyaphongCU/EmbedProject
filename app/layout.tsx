import type { Metadata } from "next";
import { Athiti } from "next/font/google";
import { Header } from "@/components/Header";
import { SensorProvider } from "@/components/SensorProvider";
import { ShelfProvider } from "@/components/ShelfProvider";
import { Toasts } from "@/components/Toasts";
import "./globals.css";

// The one font used everywhere. It has Thai letters (MedievalSharp and Winky Rough do not).
const athiti = Athiti({
  subsets: ["thai", "latin"],
  weight: ["400", "500", "600", "700"],
  display: "swap",
  variable: "--font-athiti",
});

export const metadata: Metadata = {
  title: "MagicShelf",
  description: "ห้องสมุดส่วนตัวอัจฉริยะ: ชั้นหนังสืออัจฉริยะที่เลือกและแสกนหนังสือได้",
};

export default function RootLayout({ children }: { children: React.ReactNode }) {
  return (
    <html lang="th" className={athiti.variable}>
      <body>
        <ShelfProvider>
          <SensorProvider>
            <Header />
            <Toasts />
            <main>{children}</main>
          </SensorProvider>
        </ShelfProvider>
      </body>
    </html>
  );
}
