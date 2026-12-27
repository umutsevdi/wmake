type ThemeMode = "light" | "dark";

const THEME_STORAGE_KEY = "wm-theme";

function currentTheme(): ThemeMode {
    return document.documentElement.classList.contains("dark")
        ? "dark"
        : "light";
}

function applyTheme(mode: ThemeMode): void {
    document.documentElement.classList.toggle("dark", mode === "dark");
    localStorage.setItem(THEME_STORAGE_KEY, mode);
    const btn = document.getElementById("theme-toggle");
    if (btn) {
        btn.setAttribute("aria-pressed", String(mode === "dark"));
    }
}

function initThemeToggle(): void {
    const btn = document.getElementById("theme-toggle");
    if (!btn) {
        return;
    }
    btn.setAttribute("aria-pressed", String(currentTheme() === "dark"));
    btn.addEventListener("click", () => {
        applyTheme(currentTheme() === "dark" ? "light" : "dark");
    });
}

function initPostFilter(): void {
    const input = document.getElementById(
        "post-filter",
    ) as HTMLInputElement | null;
    if (!input) {
        return;
    }

    const cards = Array.from(
        document.querySelectorAll<HTMLElement>("[data-post-card]"),
    );
    const emptyState = document.getElementById("post-filter-empty");

    input.addEventListener("input", () => {
        const query = input.value.trim().toLowerCase();
        let visible = 0;

        for (const card of cards) {
            const haystack = (card.dataset.search ?? "").toLowerCase();
            const matched = query.length === 0 || haystack.includes(query);
            card.classList.toggle("hidden", !matched);
            if (matched) {
                ++visible;
            }
        }

        if (emptyState) {
            emptyState.classList.toggle("hidden", visible > 0);
        }
    });
}

function initCodeCopyButtons(): void {
    const blocks = document.querySelectorAll<HTMLPreElement>(".prose pre");
    for (const pre of blocks) {
        const wrapper = document.createElement("div");
        wrapper.className = "relative group";
        pre.parentNode?.insertBefore(wrapper, pre);
        wrapper.appendChild(pre);

        const btn = document.createElement("button");
        btn.type = "button";
        btn.textContent = "Copy";
        btn.className =
            "absolute right-2.5 top-2.5 rounded border border-zinc-300 bg-white/90 px-2 py-0.5 text-xs font-medium text-zinc-700 opacity-0 transition group-hover:opacity-100 hover:text-zinc-950 dark:border-zinc-700 dark:bg-zinc-900/90 dark:text-zinc-300 dark:hover:text-white cursor-pointer";

        btn.addEventListener("click", async () => {
            const text = pre.textContent ?? "";
            await navigator.clipboard.writeText(text);
            btn.textContent = "Copied";
            window.setTimeout(() => {
                btn.textContent = "Copy";
            }, 1400);
        });

        wrapper.appendChild(btn);
    }
}

initThemeToggle();
initPostFilter();
initCodeCopyButtons();
