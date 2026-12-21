#!/usr/bin/env python3
"""
MateBook 14 (2024) SIL6250 fingerprint enrollment & test GUI (PyQt6 + open-fprintd D-Bus).
"""

import math
import os
import subprocess
import sys
import threading
import time
from pathlib import Path

from PyQt6.QtCore import Qt, QObject, QTimer, QRectF, QPointF, pyqtSignal
from PyQt6.QtGui import (
    QPainter, QPainterPath, QPen, QColor, QLinearGradient, QRadialGradient
)
from PyQt6.QtWidgets import (
    QApplication, QWidget, QVBoxLayout, QHBoxLayout, QLabel, QPushButton,
    QProgressBar, QTextEdit, QComboBox, QCheckBox
)

import dbus
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib


FINGER_CHOICES = [
    ("right-index-finger", "Right Index Finger (Power Button)"),
    ("right-thumb", "Right Thumb"),
    ("right-middle-finger", "Right Middle Finger"),
    ("left-index-finger", "Left Index Finger"),
    ("left-thumb", "Left Thumb"),
]


def play_sound(sound_name: str, enabled: bool = True):
    if not enabled:
        return
    path = f"/usr/share/sounds/freedesktop/stereo/{sound_name}.oga"
    if Path(path).exists():
        subprocess.Popen(["pw-play", path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


class AnimatedFingerprintWidget(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self.setFixedSize(220, 220)
        self.total_stages = 15
        self.current_stage = 0
        self.mode = "idle"

        self._phase = 0.0
        self._ripple_progress = -1.0
        self._ripple_color = QColor("#38bdf8")
        self._shake_t = -1.0
        self._bounce_t = -1.0
        self._flash_error_until = 0.0

        self._timer = QTimer(self)
        self._timer.timeout.connect(self._tick)
        self._timer.start(16)

    def set_state(self, stage: int, total: int, mode: str):
        self.current_stage = max(0, min(stage, total))
        self.total_stages = max(1, total)
        self.mode = mode
        self.update()

    def trigger_touch_pulse(self, completed: bool = False):
        self._ripple_progress = 0.0
        self._ripple_color = QColor("#22c55e" if completed else "#38bdf8")
        self._bounce_t = 0.0

    def trigger_error_shake(self):
        self._shake_t = 0.0
        self._flash_error_until = time.monotonic() + 0.40
        self._ripple_progress = 0.0
        self._ripple_color = QColor("#f59e0b")

    def _tick(self):
        self._phase = (self._phase + 0.035) % (2.0 * math.pi)
        if self._ripple_progress >= 0.0:
            self._ripple_progress += 0.038
            if self._ripple_progress > 1.0:
                self._ripple_progress = -1.0
        if self._bounce_t >= 0.0:
            self._bounce_t += 0.08
            if self._bounce_t > 1.0:
                self._bounce_t = -1.0
        if self._shake_t >= 0.0:
            self._shake_t += 0.06
            if self._shake_t > 1.0:
                self._shake_t = -1.0
        self.update()

    def paintEvent(self, _event):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing, True)

        cx, cy = self.width() / 2.0, self.height() / 2.0
        dx = 11.0 * math.sin(self._shake_t * math.pi * 5.0) * (1.0 - self._shake_t) if self._shake_t >= 0.0 else 0.0
        scale = 1.0 + 0.085 * math.sin(self._bounce_t * math.pi) if self._bounce_t >= 0.0 else 1.0

        p.save()
        p.translate(cx + dx, cy)
        p.scale(scale, scale)

        is_err_flash = time.monotonic() < self._flash_error_until

        glow = QRadialGradient(QPointF(0, 0), 98)
        if is_err_flash or self.mode == "error":
            glow.setColorAt(0.0, QColor(245, 158, 11, 55))
        elif self.mode in ("completed", "match"):
            glow.setColorAt(0.0, QColor(34, 197, 94, 65))
        elif self.mode in ("enrolling", "verifying"):
            glow.setColorAt(0.0, QColor(56, 189, 248, int(38 + 18 * math.sin(self._phase * 1.5))))
        else:
            glow.setColorAt(0.0, QColor(30, 41, 59, 45))
        glow.setColorAt(1.0, QColor(24, 28, 34, 0))
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(glow)
        p.drawEllipse(QPointF(0, 0), 98, 98)

        track_rect = QRectF(-82, -82, 164, 164)
        p.setPen(QPen(QColor("#263040"), 4.5, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
        p.setBrush(Qt.BrushStyle.NoBrush)
        p.drawEllipse(track_rect)

        ratio = 1.0 if self.mode in ("completed", "match") else (self.current_stage / float(self.total_stages))
        if ratio > 0.0:
            arc_color = QColor("#f59e0b") if is_err_flash else (QColor("#22c55e") if self.mode in ("completed", "match") else QColor("#38bdf8"))
            p.setPen(QPen(arc_color, 5.0, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
            p.drawArc(track_rect, 90 * 16, int(-360 * 16 * ratio))

        ridge_specs = [
            (10, 14, 6, 35, 290),
            (16, 22, 5, 20, 140), (16, 22, 5, 185, 150),
            (23, 30, 4, -10, 200), (23, 30, 4, 205, 130),
            (30, 38, 3, 15, 165), (30, 38, 3, 198, 135),
            (37, 46, 2, -5, 190), (37, 46, 2, 202, 130),
            (44, 53, 1, 18, 148), (44, 53, 1, 182, 142),
            (51, 60, 0, 25, 130), (51, 60, 0, 172, 135),
            (58, 66, -1, 35, 110), (58, 66, -1, 165, 112),
        ]

        for idx, (rx, ry, yoff, s_deg, span_deg) in enumerate(ridge_specs):
            lit = (self.mode in ("completed", "match")) or (idx < int(round(ratio * 15)))
            is_next = (self.mode == "enrolling") and (idx == int(round(ratio * 15)))

            if is_err_flash:
                col = QColor("#f59e0b") if lit or is_next else QColor("#3b2f23")
                width = 3.2
            elif lit:
                t = idx / 14.0
                col = QColor(int(56 * (1 - t) + 34 * t), int(189 * (1 - t) + 197 * t), int(248 * (1 - t) + 94 * t))
                width = 3.4
            elif is_next:
                col = QColor(56, 189, 248, int(130 + 95 * (0.5 + 0.5 * math.sin(self._phase * 2.4))))
                width = 3.0
            elif self.mode == "verifying":
                col = QColor(56, 189, 248, int(90 + 80 * (0.5 + 0.5 * math.sin(self._phase * 2.2 - idx * 0.25))))
                width = 2.8
            else:
                col = QColor("#2e3a4b")
                width = 2.6

            rect = QRectF(-rx, -ry + yoff, rx * 2, ry * 2)
            if lit and not is_err_flash:
                gcol = QColor(col)
                gcol.setAlpha(55)
                p.setPen(QPen(gcol, width + 4.0, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
                p.drawArc(rect, s_deg * 16, span_deg * 16)

            p.setPen(QPen(col, width, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
            p.drawArc(rect, s_deg * 16, span_deg * 16)

        if self.mode in ("enrolling", "verifying") and not is_err_flash:
            scan_y = 58.0 * math.sin(self._phase * 1.35)
            half_w = math.sqrt(max(0.0, 66.0 * 66.0 - (scan_y * 0.88) ** 2))
            beam = QLinearGradient(QPointF(-half_w, scan_y), QPointF(half_w, scan_y))
            beam.setColorAt(0.0, QColor(56, 189, 248, 0))
            beam.setColorAt(0.5, QColor(56, 189, 248, 190))
            beam.setColorAt(1.0, QColor(56, 189, 248, 0))
            p.setPen(QPen(beam, 2.4, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
            p.drawLine(QPointF(-half_w, scan_y), QPointF(half_w, scan_y))

        if self._ripple_progress >= 0.0:
            rad = 24.0 + 78.0 * self._ripple_progress
            rc = QColor(self._ripple_color)
            rc.setAlpha(int(210 * (1.0 - self._ripple_progress) ** 1.4))
            p.setPen(QPen(rc, 3.0 * (1.0 - 0.5 * self._ripple_progress)))
            p.setBrush(Qt.BrushStyle.NoBrush)
            p.drawEllipse(QPointF(0, 0), rad, rad)

        if self.mode in ("completed", "match"):
            p.setPen(Qt.PenStyle.NoPen)
            p.setBrush(QColor(20, 83, 45, 225))
            p.drawEllipse(QPointF(54, 54), 20, 20)
            p.setPen(QPen(QColor("#22c55e"), 3.2, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap, Qt.PenJoinStyle.RoundJoin))
            chk = QPainterPath()
            chk.moveTo(46, 54)
            chk.lineTo(52, 60)
            chk.lineTo(63, 48)
            p.drawPath(chk)

        p.restore()


class FprintDbusWorker(QObject):
    readyChanged = pyqtSignal(bool, int, str, list)
    touchEvent = pyqtSignal(int, int, str, bool, bool)
    verifyEvent = pyqtSignal(str, bool, bool)
    enrolledListChanged = pyqtSignal(list)
    logLine = pyqtSignal(str)

    def __init__(self):
        super().__init__()
        self._loop = None
        self._dev_iface = None
        self._total_stages = 15
        self._current_stage = 0
        self._claimed = False
        threading.Thread(target=self._run_loop, daemon=True).start()

    def _query_enrolled(self) -> list:
        if not self._dev_iface:
            return []
        try:
            return [str(f) for f in self._dev_iface.ListEnrolledFingers(os.environ.get("USER", ""))]
        except Exception:
            return []

    def _run_loop(self):
        DBusGMainLoop(set_as_default=True)
        self._loop = GLib.MainLoop()
        try:
            bus = dbus.SystemBus()
            mgr = dbus.Interface(
                bus.get_object("net.reactivated.Fprint", "/net/reactivated/Fprint/Manager"),
                "net.reactivated.Fprint.Manager",
            )
            dev_path = mgr.GetDefaultDevice()
            dev_obj = bus.get_object("net.reactivated.Fprint", dev_path)
            self._dev_iface = dbus.Interface(dev_obj, "net.reactivated.Fprint.Device")
            props = dbus.Interface(dev_obj, "org.freedesktop.DBus.Properties")

            name = str(props.Get("net.reactivated.Fprint.Device", "name"))
            stages = int(props.Get("net.reactivated.Fprint.Device", "num-enroll-stages"))
            self._total_stages = stages if stages > 0 else 15

            self._dev_iface.connect_to_signal("EnrollStatus", self._on_enroll_status)
            self._dev_iface.connect_to_signal("VerifyStatus", self._on_verify_status)

            enrolled = self._query_enrolled()
            self.readyChanged.emit(True, self._total_stages, name, enrolled)
            self.logLine.emit(f"[D-Bus] {name} ready (stages={self._total_stages}, enrolled={len(enrolled)})")
        except Exception as exc:
            self.readyChanged.emit(False, 15, f"Connection error: {exc}", [])
            self.logLine.emit(f"[ERROR] Failed to connect to open-fprintd/sil6250d: {exc}")
            return
        self._loop.run()

    def _on_enroll_status(self, result, done):
        res = str(result)
        is_done = bool(done)
        self.logLine.emit(f"[EnrollStatus] {res} (done={is_done})")

        if res == "enroll-stage-passed":
            self._current_stage += 1
            half = max(1, (self._total_stages * 55) // 100)
            msg = (
                f"Captured ({self._current_stage}/{self._total_stages}). Lift and place the center of your finger."
                if self._current_stage <= half
                else f"Captured ({self._current_stage}/{self._total_stages}). Now touch the edges and tip at slightly different angles."
            )
            self.touchEvent.emit(self._current_stage, self._total_stages, msg, True, False)
        elif res == "enroll-completed":
            self._current_stage = self._total_stages
            self._release_safe()
            self.enrolledListChanged.emit(self._query_enrolled())
            self.touchEvent.emit(
                self._total_stages, self._total_stages,
                "Fingerprint enrollment complete. Click 'Verify' to test.",
                True, True,
            )
        elif res == "enroll-finger-not-centered":
            self.touchEvent.emit(
                self._current_stage, self._total_stages,
                "Same area scanned — shift your finger slightly and touch again.",
                False, False,
            )
        elif "retry" in res or "short" in res:
            self.touchEvent.emit(
                self._current_stage, self._total_stages,
                "Weak scan — lift your finger and press firmly again.",
                False, False,
            )
        else:
            self.touchEvent.emit(self._current_stage, self._total_stages, f"Status: {res}", False, is_done)
            if is_done:
                self._release_safe()

    def _on_verify_status(self, result, done):
        res = str(result)
        is_done = bool(done)
        self.logLine.emit(f"[VerifyStatus] {res} (done={is_done})")
        if res == "verify-match":
            self.verifyEvent.emit("Match succeeded.", True, is_done)
        elif res == "verify-retry-scan":
            self.verifyEvent.emit("Weak touch, please try again...", False, False)
        elif res == "verify-no-match":
            self.verifyEvent.emit("No match. Check the sil6250d log below or try again.", False, is_done)
        else:
            self.verifyEvent.emit(f"Status: {res}", False, is_done)
        if is_done:
            self._release_safe()

    def _release_safe(self):
        if self._claimed and self._dev_iface:
            try:
                self._dev_iface.EnrollStop()
            except Exception:
                pass
            try:
                self._dev_iface.VerifyStop()
            except Exception:
                pass
            try:
                self._dev_iface.Release()
            except Exception:
                pass
            self._claimed = False

    def shutdown(self):
        def _do():
            self._release_safe()
            if self._loop and self._loop.is_running():
                self._loop.quit()
            return False
        if self._loop:
            GLib.idle_add(_do)

    def start_enroll(self, finger: str):
        def _do():
            if not self._dev_iface:
                return False
            try:
                self._release_safe()
                self._current_stage = 0
                self._dev_iface.Claim("")
                self._claimed = True
                self._dev_iface.EnrollStart(finger)
                self.touchEvent.emit(
                    0, self._total_stages,
                    f"Phase 1 (Center): Place and lift the center of your finger on the power button (0/{self._total_stages}).",
                    True, False,
                )
            except Exception as exc:
                self.touchEvent.emit(0, self._total_stages, f"Error: {exc}", False, False)
            return False
        if self._loop:
            GLib.idle_add(_do)

    def start_verify(self):
        def _do():
            if not self._dev_iface:
                return False
            try:
                self._release_safe()
                self._dev_iface.Claim("")
                self._claimed = True
                self._dev_iface.VerifyStart("any")
                self.verifyEvent.emit("Scanning active — place your enrolled finger on the power button...", False, False)
            except Exception as exc:
                self.verifyEvent.emit(f"Error: {exc}", False, True)
            return False
        if self._loop:
            GLib.idle_add(_do)

    def delete_enrolled(self):
        def _do():
            if not self._dev_iface:
                return False
            try:
                self._release_safe()
                self._dev_iface.Claim("")
                self._claimed = True
                self._dev_iface.DeleteEnrolledFingers2()
                self._release_safe()
                self.enrolledListChanged.emit(self._query_enrolled())
                self.touchEvent.emit(0, self._total_stages, "Enrolled fingerprints deleted.", True, False)
            except Exception as exc:
                self.logLine.emit(f"[ERROR] {exc}")
            return False
        if self._loop:
            GLib.idle_add(_do)


class FingerprintApp(QWidget):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("MateBook 14 (2024) - Fingerprint Setup (SIL6250)")
        self.resize(650, 680)
        self.setStyleSheet("""
            QWidget { background-color: #161920; color: #f1f5f9; font-family: sans-serif; font-size: 13px; }
            QPushButton { background-color: #232a35; border: 1px solid #384454; border-radius: 10px; padding: 10px 16px; font-weight: bold; }
            QPushButton:hover { background-color: #2d3746; border-color: #38bdf8; }
            QComboBox { background-color: #232a35; border: 1px solid #384454; border-radius: 8px; padding: 7px 12px; }
            QProgressBar { background-color: #0f1217; border: 1px solid #2d3748; border-radius: 8px; height: 14px; text-align: center; font-size: 11px; }
            QProgressBar::chunk { background-color: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #38bdf8, stop:1 #22c55e); border-radius: 7px; }
            QTextEdit { background-color: #0e1116; border: 1px solid #262f3d; border-radius: 10px; font-family: monospace; font-size: 11px; color: #94a3b8; }
        """)

        layout = QVBoxLayout(self)
        layout.setContentsMargins(26, 24, 26, 24)
        layout.setSpacing(12)

        header = QLabel("MateBook 14 (2024) - SIL6250 Fingerprint")
        header.setStyleSheet("font-size: 20px; font-weight: bold; color: #ffffff;")
        layout.addWidget(header)

        self.dev_label = QLabel("Connecting to sensor...")
        self.dev_label.setStyleSheet("color: #94a3b8; font-size: 12px;")
        layout.addWidget(self.dev_label)

        top_opts = QHBoxLayout()
        top_opts.addWidget(QLabel("Finger:"))
        self.finger_combo = QComboBox()
        for fid, flabel in FINGER_CHOICES:
            self.finger_combo.addItem(flabel, fid)
        top_opts.addWidget(self.finger_combo, 1)
        self.sound_cb = QCheckBox("Audio Feedback")
        self.sound_cb.setChecked(True)
        top_opts.addWidget(self.sound_cb)
        layout.addLayout(top_opts)

        self.scanner = AnimatedFingerprintWidget()
        scan_row = QHBoxLayout()
        scan_row.addStretch()
        scan_row.addWidget(self.scanner)
        scan_row.addStretch()
        layout.addLayout(scan_row)

        self.stage_counter = QLabel("0 / 15")
        self.stage_counter.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.stage_counter.setStyleSheet("font-size: 18px; font-weight: bold; color: #38bdf8;")
        layout.addWidget(self.stage_counter)

        self.progress = QProgressBar()
        self.progress.setRange(0, 15)
        layout.addWidget(self.progress)

        self.status_label = QLabel("Click 'Enroll Fingerprint' to begin.")
        self.status_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.status_label.setWordWrap(True)
        self.status_label.setStyleSheet("font-size: 14px; color: #e2e8f0; padding: 6px;")
        layout.addWidget(self.status_label)

        self.enrolled_label = QLabel("")
        self.enrolled_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.enrolled_label.setStyleSheet("font-size: 12px; color: #22c55e;")
        layout.addWidget(self.enrolled_label)

        btn_row = QHBoxLayout()
        self.btn_enroll = QPushButton("Enroll Fingerprint")
        self.btn_verify = QPushButton("Verify (Test)")
        self.btn_delete = QPushButton("Delete Enrolled")
        self.btn_diag = QPushButton("Daemon Logs (sil6250d)")
        for b in (self.btn_enroll, self.btn_verify, self.btn_delete, self.btn_diag):
            btn_row.addWidget(b)
        layout.addLayout(btn_row)

        self.log_box = QTextEdit()
        self.log_box.setReadOnly(True)
        self.log_box.setMaximumHeight(125)
        layout.addWidget(self.log_box)

        self.worker = FprintDbusWorker()
        self.worker.readyChanged.connect(self._on_ready)
        self.worker.touchEvent.connect(self._on_touch)
        self.worker.verifyEvent.connect(self._on_verify)
        self.worker.enrolledListChanged.connect(self._update_enrolled)
        self.worker.logLine.connect(self.log_box.append)

        self.btn_enroll.clicked.connect(lambda: self.worker.start_enroll(self.finger_combo.currentData()))
        self.btn_verify.clicked.connect(self.worker.start_verify)
        self.btn_delete.clicked.connect(self.worker.delete_enrolled)
        self.btn_diag.clicked.connect(self._show_logs)

    def _update_enrolled(self, fingers: list):
        self.enrolled_label.setText("Enrolled fingers: " + (", ".join(fingers) if fingers else "none"))

    def _on_ready(self, ok: bool, stages: int, name: str, enrolled: list):
        self.progress.setRange(0, stages)
        self.stage_counter.setText(f"0 / {stages}")
        self.scanner.set_state(0, stages, "idle")
        self.dev_label.setText(f"Device: {name} • {stages}-stage biometric enrollment")
        self._update_enrolled(enrolled)
        self.btn_enroll.setEnabled(ok)
        self.btn_verify.setEnabled(ok)

    def _on_touch(self, stage: int, total: int, msg: str, is_ok: bool, completed: bool):
        self.progress.setRange(0, total)
        self.progress.setValue(stage)
        self.status_label.setText(msg)
        if completed:
            self.stage_counter.setText(f"{total} / {total} • COMPLETED")
            self.stage_counter.setStyleSheet("font-size: 18px; font-weight: bold; color: #22c55e;")
            self.scanner.set_state(total, total, "completed")
            self.scanner.trigger_touch_pulse(completed=True)
            play_sound("complete", self.sound_cb.isChecked())
        else:
            self.stage_counter.setText(f"{stage} / {total}")
            self.stage_counter.setStyleSheet("font-size: 18px; font-weight: bold; color: #38bdf8;")
            self.scanner.set_state(stage, total, "enrolling")
            if not is_ok:
                self.scanner.trigger_error_shake()
                play_sound("dialog-warning", self.sound_cb.isChecked())
            elif stage > 0:
                self.scanner.trigger_touch_pulse(completed=False)
                play_sound("message-new-instant", self.sound_cb.isChecked())

    def _on_verify(self, msg: str, matched: bool, done: bool):
        self.status_label.setText(msg)
        if not done:
            self.stage_counter.setText("SCANNING...")
            self.scanner.set_state(0, self.scanner.total_stages, "verifying")
        elif matched:
            self.stage_counter.setText("VERIFIED")
            self.stage_counter.setStyleSheet("font-size: 18px; font-weight: bold; color: #22c55e;")
            self.scanner.set_state(self.scanner.total_stages, self.scanner.total_stages, "match")
            self.scanner.trigger_touch_pulse(completed=True)
            play_sound("complete", self.sound_cb.isChecked())
            self._show_logs()
        else:
            self.stage_counter.setText("NO MATCH")
            self.stage_counter.setStyleSheet("font-size: 18px; font-weight: bold; color: #ef4444;")
            self.scanner.set_state(0, self.scanner.total_stages, "error")
            self.scanner.trigger_error_shake()
            play_sound("dialog-warning", self.sound_cb.isChecked())
            self._show_logs()

    def closeEvent(self, event):
        self.worker.shutdown()
        super().closeEvent(event)

    def _show_logs(self):
        try:
            out = subprocess.check_output(["journalctl", "-u", "sil6250d", "-n", "12", "--no-pager"], text=True, stderr=subprocess.STDOUT, timeout=3)
            self.log_box.append("--- sil6250d ---\n" + out.strip())
        except Exception as exc:
            self.log_box.append(f"[journalctl] {exc}")


if __name__ == "__main__":
    app = QApplication(sys.argv)
    win = FingerprintApp()
    win.show()
    raise SystemExit(app.exec())
