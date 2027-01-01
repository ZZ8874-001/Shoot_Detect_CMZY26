"""异常类型。所有异常消息面向操作者（中文为主）。"""


class RecorderToolError(Exception):
    """本工具所有可预期错误的基类。"""


class LayoutError(RecorderToolError):
    """布局清单加载或自检失败。"""


class IdentityMismatchError(RecorderToolError):
    """目标 RAM 身份与布局清单不一致（禁止任何 RAM 写入）。"""


class AddressNotAllowedError(RecorderToolError):
    """尝试访问布局清单白名单之外的地址。"""


class BackendError(RecorderToolError):
    """J-Link 后端通信错误基类。"""


class BackendUnavailableError(BackendError):
    """DLL 缺失、位数不符、无法加载，或缺少 pylink 依赖（不可重试直到环境修复）。"""


class TargetDisconnectedError(BackendError):
    """探针 USB 断开、目标掉线或 SDK 报告通信失败。"""


class AckTimeoutError(BackendError):
    """命令已提交但 2 s 内未等到 ack_seq。"""


class ReadyReadError(RecorderToolError):
    """READY 窗口读取/校验在最大重试次数后仍失败；MCU 保持 READY。"""

    def __init__(self, message: str, attempts: int, reason: str = ""):
        super().__init__(message)
        self.attempts = attempts
        self.reason = reason


class StorageError(RecorderToolError):
    """共享目录写入/校验失败。"""


class StorageConflictError(StorageError):
    """目标文件名已存在且内容不同（绝不覆盖）。"""


class RevisionConflictError(StorageError):
    """标注文件 revision 被外部修改（绝不覆盖）。"""

    def __init__(self, message: str, expected: int | None = None, actual: int | None = None):
        super().__init__(message)
        self.expected = expected
        self.actual = actual


class StorageUnavailableError(StorageError):
    """共享目录不可访问（断网、只读、无权限）。"""


class AnnotationError(RecorderToolError):
    """人工标注输入不合法（如弹速为空/0/负/NaN/Inf）。"""


class LockHeldError(RecorderToolError):
    """启动锁已存在（不自动删除、不抢占）。"""

    def __init__(self, message: str, path: str, info=None, raw_text: str = ""):
        super().__init__(message)
        self.path = path
        self.info = info
        self.raw_text = raw_text


class SessionExhaustedError(RecorderToolError):
    """request_seq 已耗尽，必须结束会话并重新连接。"""
