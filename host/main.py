"""
OxyPulse — MAX30102 PPG Signal Acquisition & SpO2 Monitoring Host Application.

Native Windows desktop app powered by Edge WebView2 + Python pyserial/scipy backend.
"""

from __future__ import annotations

import argparse
import os
import sys

import webview

from core.bridge import HostBridgeApi


def _resource_path(rel_path: str) -> str:
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(base, rel_path)


def main() -> int:
    parser = argparse.ArgumentParser(description="OxyPulse — MAX30102 PPG & SpO2 Monitor")
    parser.add_argument(
        "--demo",
        action="store_true",
        help="Auto-start high-fidelity MAX30102 physiological simulation on launch",
    )
    args, _ = parser.parse_known_args()

    api = HostBridgeApi()
    html_url = _resource_path(os.path.join("web", "index.html"))
    icon_path = _resource_path(os.path.join("assets", "app_icon.ico"))

    window = webview.create_window(
        title="OxyPulse — MAX30102 PPG 与血氧监测上位机",
        url=html_url,
        js_api=api,
        width=1360,
        height=840,
        min_size=(1100, 680),
        background_color="#F3F5F8",
        text_select=False,
    )
    api.attach_window(window)

    def _on_started() -> None:
        if args.demo:
            api.start_simulation()

    def _on_closing() -> None:
        api.shutdown()

    window.events.closing += _on_closing

    start_kwargs = {"gui": "edgechromium", "debug": False, "http_server": True}
    if os.path.exists(icon_path):
        start_kwargs["icon"] = icon_path

    webview.start(_on_started, **start_kwargs)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
