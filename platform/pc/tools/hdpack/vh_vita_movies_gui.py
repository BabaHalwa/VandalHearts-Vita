#!/usr/bin/env python3
"""Portable Windows front end for the existing Vita FMV conversion pipeline."""
import argparse
import json
import os
from pathlib import Path
import queue
import sys
import threading
import tkinter as tk
from tkinter import filedialog, ttk

from vh_vita_movies import NAME_TO_SECTOR, convert, save_manifest, verified_disc


def tools_directory():
    return (Path(sys.executable) if getattr(sys, "frozen", False) else Path(__file__)).parent / "tools"


def convert_movies(disc_path, out, tools, notify):
    ffmpeg, ffprobe = (tools / f"{name}.exe" for name in ("ffmpeg", "ffprobe"))
    if not ffmpeg.is_file() or not ffprobe.is_file():
        raise ValueError("The bundled video tools are missing. Extract the entire ZIP and reopen the converter.")
    manifest, failed = [], []
    notify(0, "Checking the USA disc image…")
    with verified_disc(disc_path) as (disc, movies):
        out.mkdir(parents=True, exist_ok=True)
        for completed, name in enumerate(sorted(movies, key=NAME_TO_SECTOR.get)):
            target = out / f"{NAME_TO_SECTOR[name]:x}.mp4"
            notify(completed, f"Checking {target.name} ({name})")
            try:
                info = None
                if target.is_file():
                    try:
                        info = convert(disc, movies[name], ffmpeg, ffprobe, target, True)
                    except (OSError, ValueError, KeyError):
                        pass
                if info is None:
                    notify(completed, f"Converting and verifying {target.name} ({name})")
                    info = convert(disc, movies[name], ffmpeg, ffprobe, target, False)
                manifest.append({"movie": name, **info})
                notify(completed + 1, f"Verified {target.name} · {info['frames']} frames")
            except (OSError, ValueError, KeyError) as error:
                message = f"{target.name}: {error}"
                failed.append(message)
                notify(completed + 1, message)
    if not failed:
        save_manifest(disc_path, out, manifest)
    return len(manifest), failed


class ConverterWindow:
    def __init__(self, root):
        self.root = root
        self.events = queue.Queue()
        self.disc = tk.StringVar()
        self.parent = tk.StringVar()
        self.status = tk.StringVar(value="Choose the USA disc and where to create the movies folder.")
        self.output = None
        self.busy = False
        root.title("Vandal Hearts FMV Converter")
        root.minsize(620, 365)
        root.protocol("WM_DELETE_WINDOW", self.close)
        panel = ttk.Frame(root, padding=18)
        panel.pack(fill="both", expand=True)
        panel.columnconfigure(1, weight=1)
        panel.rowconfigure(5, weight=1)
        ttk.Label(panel, text="Vandal Hearts FMV Converter", font=("Segoe UI", 17, "bold")).grid(
            row=0, column=0, columnspan=3, sticky="w", pady=(0, 13))
        self.inputs = []
        for row, title, value, command in (
            (1, "USA disc BIN", self.disc, self.choose_disc),
            (2, "Output location", self.parent, self.choose_folder),
        ):
            ttk.Label(panel, text=title).grid(row=row, column=0, sticky="w", padx=(0, 10), pady=4)
            entry = ttk.Entry(panel, textvariable=value)
            entry.grid(row=row, column=1, sticky="ew", padx=(0, 8))
            button = ttk.Button(panel, text="Browse…", command=command)
            button.grid(row=row, column=2)
            self.inputs.extend((entry, button))
        self.progress = ttk.Progressbar(panel, maximum=16)
        self.progress.grid(row=3, column=0, columnspan=3, sticky="ew", pady=(12, 4))
        ttk.Label(panel, textvariable=self.status, wraplength=570).grid(
            row=4, column=0, columnspan=3, sticky="w", pady=(0, 6))
        log_panel = ttk.Frame(panel)
        log_panel.grid(row=5, column=0, columnspan=3, sticky="nsew")
        self.log = tk.Text(log_panel, height=7, wrap="word", font=("Segoe UI", 10), state="disabled")
        self.log.pack(side="left", fill="both", expand=True)
        scroll = ttk.Scrollbar(log_panel, command=self.log.yview)
        scroll.pack(side="right", fill="y")
        self.log["yscrollcommand"] = scroll.set
        self.open_button = ttk.Button(panel, text="Open movies folder", state="disabled", command=self.open_folder)
        self.open_button.grid(row=6, column=0, columnspan=2, sticky="w", pady=(12, 0))
        self.start_button = ttk.Button(panel, text="Convert movies", command=self.start)
        self.start_button.grid(row=6, column=2, sticky="e", pady=(12, 0))
        self.root.after(60, self.update)

    def choose_disc(self):
        path = filedialog.askopenfilename(title="Select your Vandal Hearts USA disc",
                                          filetypes=[("PlayStation BIN", "*.bin"), ("All files", "*")])
        if path:
            self.disc.set(path)

    def choose_folder(self):
        path = filedialog.askdirectory(title="Choose where to create the movies folder")
        if path:
            self.parent.set(path)

    def open_folder(self):
        if self.output and self.output.is_dir():
            os.startfile(self.output)

    def close(self):
        if not self.busy:
            self.root.destroy()

    def start(self):
        if not self.disc.get().strip() or not self.parent.get().strip():
            self.status.set("Select both a USA BIN and an output location.")
            return
        disc = Path(self.disc.get().strip())
        folder = Path(self.parent.get().strip())
        self.output = folder if folder.name.lower() == "movies" else folder / "movies"
        self.busy = True
        for widget in (*self.inputs, self.start_button, self.open_button):
            widget["state"] = "disabled"
        self.progress["value"] = 0
        threading.Thread(target=self.worker, args=(disc, self.output), daemon=True).start()

    def worker(self, disc, out):
        try:
            completed, failed = convert_movies(disc, out, tools_directory(),
                                                lambda n, text: self.events.put(("progress", n, text)))
        except (OSError, ValueError, KeyError) as error:
            completed, failed = 0, [str(error)]
            self.events.put(("progress", 0, str(error)))
        self.events.put(("done", completed, failed))

    def update(self):
        while True:
            try:
                action, count, value = self.events.get_nowait()
            except queue.Empty:
                break
            if action == "progress":
                self.progress["value"] = count
                self.status.set(f"{count}/16 processed")
                self.log["state"] = "normal"
                self.log.insert("end", value + "\n")
                self.log.see("end")
                self.log["state"] = "disabled"
            else:
                self.busy = False
                for widget in (*self.inputs, self.start_button):
                    widget["state"] = "normal"
                if self.output.is_dir():
                    self.open_button["state"] = "normal"
                if value:
                    self.start_button["text"] = "Retry / verify"
                    self.status.set(f"{count}/16 verified. Review the errors, then retry.")
                else:
                    self.start_button["text"] = "Verify again"
                    self.status.set("All 16 verified. Copy the movies folder to ux0:data/vandalhearts/.")
        self.root.after(60, self.update)


def main():
    if len(sys.argv) > 1:
        # Build verification uses the same worker pipeline as the window.
        parser = argparse.ArgumentParser()
        parser.add_argument("--verify-package", nargs=3, metavar=("BIN", "MOVIES", "REPORT"),
                            type=Path, required=True)
        disc, out, report = parser.parse_args().verify_package
        try:
            completed, failed = convert_movies(disc, out, tools_directory(), lambda *_: None)
        except (OSError, ValueError, KeyError) as error:
            completed, failed = 0, [str(error)]
        report.write_text(json.dumps({"verified": completed, "errors": failed}), encoding="utf-8")
        return int(bool(failed))
    root = tk.Tk()
    ConverterWindow(root)
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
