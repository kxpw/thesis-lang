import type { Metadata } from "next";
import "@fontsource-variable/inter";
import "@fontsource-variable/jetbrains-mono";
import { SiteTheme } from "./site-theme";
import "./globals.css";

export const metadata: Metadata = {
  title: "thesis — 先说意图，再给例子",
  description: "thesis 是一门把意图、例子和结果写进语法的编程语言。",
};

export default function RootLayout({ children }: LayoutProps<"/">) {
  return (
    <html lang="zh-CN" suppressHydrationWarning>
      <body><SiteTheme>{children}</SiteTheme></body>
    </html>
  );
}
