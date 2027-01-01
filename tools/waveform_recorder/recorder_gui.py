"""入口脚本：从工具根目录（本文件绝对路径父目录）派生全部路径并启动 GUI。

- 在导入 Qt/pylink 之前把临时目录重定向到共享 runtime/<computer>/tmp；
- 不复制工作副本到本地、不使用 QSettings、不自动安装依赖；
- 启动前获取共享单会话锁，人工确认后才允许重命名旧锁（不自动抢占）；
- 任何启动/未捕获异常都写入共享 logs/startup_errors.log 并显示错误对话框，
  避免窗口直接消失而无法记录错误（launch.cmd 在非零退出时也会 pause）。
"""
from __future__ import annotations

import os
import socket
import sys
import threading
import traceback
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")


def log_path() -> Path:
    return ROOT / "logs" / "startup_errors.log"


def log_startup_error(text: str) -> None:
    """把错误堆栈追加写入共享工具根目录 logs/startup_errors.log（失败也不抛出）。"""
    try:
        path = log_path()
        path.parent.mkdir(parents=True, exist_ok=True)
        stamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        with open(path, "a", encoding="utf-8") as handle:
            handle.write(f"\n===== {stamp} pid={os.getpid()} argv={sys.argv!r} =====\n")
            handle.write(text.rstrip() + "\n")
            handle.flush()
            try:
                os.fsync(handle.fileno())
            except OSError:
                pass
    except Exception:
        pass


def _install_excepthooks() -> None:
    def _hook(exc_type, exc, tb):
        text = "".join(traceback.format_exception(exc_type, exc, tb))
        log_startup_error("[uncaught]\n" + text)
        try:
            sys.__excepthook__(exc_type, exc, tb)
        except Exception:
            pass

    def _thread_hook(args):
        text = "".join(traceback.format_exception(args.exc_type, args.exc_value, args.exc_traceback))
        log_startup_error(f"[thread {getattr(args.thread, 'name', '?')}]\n" + text)

    sys.excepthook = _hook
    try:
        threading.excepthook = _thread_hook
    except Exception:
        pass


def _show_error_dialog(title: str, message: str) -> None:
    """优先 Qt 对话框（若已创建 QApplication），否则尝试 tkinter；都不可用则仅打印。"""
    try:
        from PySide6 import QtWidgets

        app = QtWidgets.QApplication.instance()
        if app is not None:
            QtWidgets.QMessageBox.critical(None, title, message)
            return
    except Exception:
        pass
    try:
        import tkinter
        from tkinter import messagebox

        root = tkinter.Tk()
        root.withdraw()
        messagebox.showerror(title, message)
        root.destroy()
    except Exception:
        pass


def _fail(message: str, *, dialog: bool = True) -> int:
    full = f"{message}\n错误日志：{log_path()}"
    log_startup_error(f"[fail] {message}")
    print(full, file=sys.stderr)
    if dialog:
        try:
            _show_error_dialog("波形录制工具启动失败", full)
        except Exception:
            pass
    return 2


def _run(argv: list[str] | None) -> int:
    from recorder.paths import ToolPaths

    paths = ToolPaths(ROOT, socket.gethostname())
    try:
        paths.ensure_runtime_dirs()
    except OSError as exc:
        print(f"警告：无法创建共享 runtime 目录 {paths.tmp_dir}: {exc}", file=sys.stderr)
    tmp = str(paths.tmp_dir)
    for key in ("TEMP", "TMP", "TMPDIR"):
        os.environ[key] = tmp
    os.environ.setdefault("PYLINK_USE_TMPCPY", "0")
    os.environ.setdefault("QT_ENABLE_HIGHDPI_SCALING", "1")

    if tuple(sys.version_info[:2]) < (3, 10):
        return _fail(f"需要 64 位 Python 3.10+，当前 {sys.version}")
    if sys.maxsize <= 2 ** 32:
        return _fail("必须使用 64 位 Python（当前为 32 位），以匹配 JLink_x64.dll")

    missing = []
    for module in ("numpy", "PySide6", "pyqtgraph"):
        try:
            __import__(module)
        except Exception as exc:  # noqa: BLE001
            missing.append(f"{module}: {exc}")
    if missing:
        return _fail(
            "缺少运行依赖（不会自动安装）：\n" + "\n".join(missing) +
            "\n请确认已安装 PySide6、pyqtgraph、NumPy、pylink-square。"
        )

    from PySide6 import QtWidgets

    from recorder.archive import SessionLock, SettingsStore
    from recorder.clock import SystemClock
    from recorder.errors import LockHeldError
    from recorder.gui import RecorderWindow
    from recorder.layout import LayoutError, load_layout

    app = QtWidgets.QApplication.instance() or QtWidgets.QApplication(argv or sys.argv)
    clock = SystemClock()
    lock_store = SessionLock(paths, clock)
    try:
        lock_store.acquire()
    except LockHeldError as exc:
        box = QtWidgets.QMessageBox()
        box.setIcon(QtWidgets.QMessageBox.Warning)
        box.setWindowTitle("共享工具目录已有会话锁")
        box.setText(str(exc))
        recover_btn = box.addButton("我已确认无其它会话：重命名旧锁并重试", QtWidgets.QMessageBox.AcceptRole)
        box.addButton("退出", QtWidgets.QMessageBox.RejectRole)
        box.exec()
        if box.clickedButton() is recover_btn:
            try:
                SessionLock.manual_clear(Path(exc.path))
                lock_store = SessionLock(paths, clock)
                lock_store.acquire()
            except Exception as exc2:
                log_startup_error("[lock] " + traceback.format_exc())
                QtWidgets.QMessageBox.critical(None, "无法恢复会话锁", str(exc2))
                return 1
        else:
            return 1
    except Exception as exc:
        return _fail(f"无法访问共享工具目录：{exc}")

    try:
        settings_store = SettingsStore(paths)
        try:
            settings = settings_store.load()
        except Exception as exc:  # noqa: BLE001
            log_startup_error("[settings]\n" + traceback.format_exc())
            print(f"警告：读取设置失败，使用默认设置：{exc}", file=sys.stderr)
            from recorder.archive import Settings

            settings = Settings()
        try:
            manifest, resolved = load_layout(ROOT, settings.layout_path or None)
            window = RecorderWindow(ROOT, manifest=manifest, layout_path=str(resolved),
                                    settings=settings, settings_store=settings_store, clock=clock)
        except LayoutError as exc:
            # 仍打开窗口显示清单错误；禁止任何连接写命令，直到清单修复
            window = RecorderWindow(ROOT, settings=settings, settings_store=settings_store, clock=clock)
            window.layout_error = str(exc)
            window._message(f"布局清单错误：{exc}")
            window._update_controls()
        window.show()
        return int(app.exec())
    finally:
        lock_store.release()


def main(argv: list[str] | None = None) -> int:
    _install_excepthooks()
    try:
        return _run(argv)
    except SystemExit:
        raise
    except BaseException:  # noqa: BLE001 - 启动/运行期异常必须留痕并提示
        text = traceback.format_exc()
        log_startup_error("[fatal]\n" + text)
        summary = text.strip().splitlines()[-1] if text.strip() else "未知错误"
        try:
            _show_error_dialog(
                "波形录制工具发生错误",
                f"{summary}\n\n详细堆栈已写入：\n{log_path()}\n\n窗口将保留此提示；请把该日志文件反馈以便排查。",
            )
        except Exception:
            pass
        print(text, file=sys.stderr)
        print(f"错误日志：{log_path()}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
