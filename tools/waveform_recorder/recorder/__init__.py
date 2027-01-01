"""单发弹丸波形录制上位机（GUI + J-Link RAM 协议 + 共享目录存档）。

设计依据：Docs/Waveform_Recording_Plan.md。
本包所有模块只依赖标准库、numpy、PySide6、pyqtgraph 与 pylink-square（pylink 延迟导入）。
"""

from .version import TOOL_VERSION

__all__ = ["TOOL_VERSION"]
