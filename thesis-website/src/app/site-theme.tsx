"use client";

import { Moon, Sun } from "lucide-react";
import { ThemeProvider, useTheme } from "next-themes";
import type { ReactNode } from "react";

export function SiteTheme({ children }: { children: ReactNode }) {
  return <ThemeProvider attribute={["data-theme", "class"]}>{children}</ThemeProvider>;
}

export function ThemeToggle() {
  const { resolvedTheme, setTheme } = useTheme();
  return (
    <button className="icon-button" type="button" aria-label="切换深色或浅色主题"
      onClick={() => setTheme(resolvedTheme === "dark" ? "light" : "dark")}>
      <Moon className="moon" aria-hidden="true" size={18} />
      <Sun className="sun" aria-hidden="true" size={18} />
    </button>
  );
}
