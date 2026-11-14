/* ============================================================
   thesis — site behaviour
   no dependencies. everything here is progressive enhancement.
   ============================================================ */

(function () {
  "use strict";

  /* ----------------------------------------------------------
     colour scheme
     two-state toggle: follow the system, or pin the opposite.
     the <meta name="color-scheme"> is the data model; CSS maps it
     back onto `color-scheme`, so the page never depends on a class.
     ---------------------------------------------------------- */

  var meta = document.querySelector('meta[name="color-scheme"]');
  var themeBtn = document.querySelector("[data-theme-toggle]");
  var darkQuery = window.matchMedia("(prefers-color-scheme: dark)");

  function systemMode() {
    return darkQuery.matches ? "dark" : "light";
  }

  function storedMode() {
    try {
      var value = localStorage.getItem("color-scheme");
      return value === "dark" || value === "light" ? value : null;
    } catch (error) {
      return null;
    }
  }

  function renderTheme() {
    var mode = storedMode() || systemMode();
    if (themeBtn) {
      themeBtn.dataset.mode = mode;
      themeBtn.setAttribute(
        "aria-label",
        mode === "dark" ? "切换到浅色主题" : "切换到深色主题"
      );
      themeBtn.setAttribute(
        "title",
        mode === "dark" ? "切换到浅色主题" : "切换到深色主题"
      );
    }
  }

  if (meta) {
    renderTheme();

    if (themeBtn) {
      themeBtn.addEventListener("click", function () {
        var target = (storedMode() || systemMode()) === "dark" ? "light" : "dark";
        var system = systemMode();

        try {
          if (target === system) {
            localStorage.removeItem("color-scheme");
            meta.setAttribute("content", "light dark");
          } else {
            localStorage.setItem("color-scheme", target);
            meta.setAttribute("content", target);
          }
        } catch (error) {
          // storage blocked: still honour the click for this page view
          meta.setAttribute("content", target);
        }

        renderTheme();
      });
    }

    // a second tab changed the choice
    window.addEventListener("storage", function (event) {
      if (event.key !== "color-scheme") return;
      meta.setAttribute("content", storedMode() || "light dark");
      renderTheme();
    });

    // the OS switched while we were open: the resolved mode may have flipped
    var onSystemChange = function () {
      renderTheme();
    };

    if (darkQuery.addEventListener) {
      darkQuery.addEventListener("change", onSystemChange);
    } else if (darkQuery.addListener) {
      darkQuery.addListener(onSystemChange);
    }
  }

  /* ----------------------------------------------------------
     mobile navigation
     ---------------------------------------------------------- */

  var navToggle = document.getElementById("navToggle");
  var nav = document.getElementById("nav");

  function setNav(open) {
    if (!nav || !navToggle) return;
    if (open) {
      nav.dataset.open = "true";
    } else {
      delete nav.dataset.open;
    }
    navToggle.setAttribute("aria-expanded", String(open));
    navToggle.textContent = open ? "关闭" : "菜单";
  }

  if (nav && navToggle) {
    navToggle.addEventListener("click", function () {
      setNav(nav.dataset.open !== "true");
    });

    nav.addEventListener("click", function (event) {
      if (event.target.closest("a")) setNav(false);
    });

    document.addEventListener("click", function (event) {
      if (nav.dataset.open !== "true") return;
      if (nav.contains(event.target) || navToggle.contains(event.target)) return;
      setNav(false);
    });

    document.addEventListener("keydown", function (event) {
      if (event.key === "Escape" && nav.dataset.open === "true") {
        setNav(false);
        navToggle.focus();
      }
    });

    window.addEventListener("resize", function () {
      if (window.innerWidth > 760) setNav(false);
    });
  }

  /* ----------------------------------------------------------
     copy buttons
     invoker commands where available, one delegated click path otherwise
     ---------------------------------------------------------- */

  var timers = new WeakMap();
  var lastMessage = "";

  function targetText(element) {
    if (element.matches("input, textarea")) return element.value;
    var text = element.innerText != null ? element.innerText : element.textContent;
    return (text || "").trim();
  }

  function report(button, ok) {
    var tip = button.nextElementSibling;

    if (tip && !tip.hasAttribute("role")) tip = null;
    clearTimeout(timers.get(button));
    button.removeAttribute("data-copied");
    button.removeAttribute("data-failed");

    var message = ok ? "已复制" : "复制失败";
    if (tip) tip.textContent = "";

    // restart the fade even on a repeat click
    void button.offsetWidth;

    button.setAttribute(ok ? "data-copied" : "data-failed", "");

    if (tip) {
      if (message === lastMessage) message += "\u00a0";
      lastMessage = message;
      requestAnimationFrame(function () {
        tip.textContent = message;
      });
    }

    timers.set(
      button,
      setTimeout(function () {
        button.removeAttribute("data-copied");
        button.removeAttribute("data-failed");
        if (tip) tip.textContent = "";
      }, 2000)
    );
  }

  async function copyFrom(button, target) {
    if (!button || !target) return;
    var text = targetText(target);
    if (!text) return;

    try {
      await navigator.clipboard.writeText(text);
      report(button, true);
    } catch (error) {
      report(button, false);
    }
  }

  if ("CommandEvent" in window) {
    document.addEventListener(
      "command",
      function (event) {
        if (!event.command || !event.command.startsWith("--copy")) return;
        copyFrom(event.source, event.target);
      },
      true
    );
  } else {
    document.addEventListener("click", function (event) {
      var button = event.target.closest('button[command^="--copy"]');
      if (!button) return;
      var target = document.getElementById(button.getAttribute("commandfor"));
      copyFrom(button, target);
    });
  }

  /* ----------------------------------------------------------
     docs: table of contents highlighting
     native scroll-target-group first, scroll position fallback
     ---------------------------------------------------------- */

  var toc = document.querySelector(".doc-toc");

  if (toc) {
    var tocLinks = Array.prototype.slice.call(
      toc.querySelectorAll('a[href^="#"]')
    );
    var sections = tocLinks
      .map(function (link) {
        return document.getElementById(link.getAttribute("href").slice(1));
      })
      .filter(Boolean);

    var setCurrent = function (id) {
      tocLinks.forEach(function (link) {
        var on = link.getAttribute("href") === "#" + id;
        if (on) {
          link.setAttribute("aria-current", "true");
        } else {
          link.setAttribute("aria-current", "false");
        }
        link.classList.toggle("is-current", on);
      });
    };

    // one deterministic rule: the last section whose top passed the line
    var ticking = false;

    var updateFromScroll = function () {
      ticking = false;
      var line = 140;
      var active = sections[0];
      sections.forEach(function (section) {
        if (section.getBoundingClientRect().top <= line) active = section;
      });
      if (active) setCurrent(active.id);
    };

    var requestUpdate = function () {
      if (ticking) return;
      ticking = true;
      requestAnimationFrame(updateFromScroll);
    };

    updateFromScroll();
    document.addEventListener("scroll", requestUpdate, { passive: true });
    window.addEventListener("resize", requestUpdate);
    window.addEventListener("hashchange", requestUpdate);
  }
})();
