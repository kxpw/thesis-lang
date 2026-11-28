"use client";

import { lazy, useLayoutEffect, useRef } from "react";
import type { DefaultSearchDialogProps } from "fumadocs-ui/components/dialog/search-default";

const SearchDialog = lazy(() => import("fumadocs-ui/components/dialog/search-default"));

export function DocsSearchDialog(props: DefaultSearchDialogProps) {
  const trigger = useRef<HTMLElement | null>(null);

  useLayoutEffect(() => {
    if (props.open) {
      const active = document.activeElement;
      trigger.current = active instanceof HTMLElement ? active : null;
    }
  }, [props.open]);

  return <SearchDialog {...props} onOpenChange={(open) => {
    props.onOpenChange(open);
    if (!open) {
      const previous = trigger.current;
      requestAnimationFrame(() => {
        if (previous?.isConnected) previous.focus({ preventScroll: true });
      });
    }
  }} />;
}
