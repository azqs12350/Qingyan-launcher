"""
鼠标连点器 GUI 界面模块
使用 PyQt5 创建用户界面
"""

import sys
import os

# 修复PyQt5平台插件路径问题
if hasattr(sys, 'frozen'):
    os.environ['QT_PLUGIN_PATH'] = os.path.join(sys._MEIPASS, 'PyQt5', 'Qt5', 'plugins')
else:
    try:
        import PyQt5
        pyqt5_path = os.path.dirname(PyQt5.__file__)
        qt_plugin_path = os.path.join(pyqt5_path, 'Qt5', 'plugins')
        if os.path.exists(qt_plugin_path):
            os.environ['QT_PLUGIN_PATH'] = qt_plugin_path
    except Exception:
        pass

from PyQt5.QtWidgets import (QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
                             QPushButton, QLabel, QSpinBox, QComboBox,
                             QMessageBox, QSystemTrayIcon, QMenu,
                             QAction, QApplication, QListWidget, QFrame,
                             QStackedWidget, QSizeGrip, QAbstractSpinBox,
                             QDialog, QLineEdit, QCheckBox,
                             QDialogButtonBox, QFormLayout)
from PyQt5.QtCore import Qt, QTimer, pyqtSignal, QObject, QLocale, QRectF, QPointF
from PyQt5.QtGui import (QIcon, QColor, QPainter, QPainterPath,
                         QLinearGradient, QRadialGradient, QPen, QPalette)

from mouse_clicker import MouseClicker, HotkeyManager
from keyboard_player import KeyboardPlayer, parse_sequence, key_to_str
from config import ConfigManager


def get_icon_path():
    """获取图标文件路径"""
    if hasattr(sys, 'frozen'):
        base_path = sys._MEIPASS
    else:
        base_path = os.path.dirname(os.path.abspath(__file__))
    for icon_name in ['连点器.ico', 'icon.ico', 'app.ico']:
        icon_path = os.path.join(base_path, icon_name)
        if os.path.exists(icon_path):
            return icon_path
    if hasattr(sys, 'frozen'):
        exe_dir = os.path.dirname(sys.executable)
        for icon_name in ['连点器.ico', 'icon.ico', 'app.ico']:
            icon_path = os.path.join(exe_dir, icon_name)
            if os.path.exists(icon_path):
                return icon_path
    return None


# ---------------------------------------------------------------------------
# 外观主题 —— 对齐清砚启动器「夜幕」色板
# ---------------------------------------------------------------------------
THEME_QSS = """
QWidget {
    color: rgba(255, 255, 255, 94%);
    font-family: "Microsoft YaHei UI";
    font-size: 13px;
}

QMainWindow {
    background: transparent;
}

QFrame#hairline {
    background: rgba(255, 255, 255, 6%);
    border: none;
}

QLabel#brandMark {
    border-radius: 9px;
    border: 1px solid rgba(255, 255, 255, 22%);
    background: qlineargradient(x1:0, y1:0, x2:1, y2:1,
                stop:0 rgba(168, 186, 255, 42%), stop:1 rgba(255, 255, 255, 5%));
    color: #ffffff;
    font-size: 13px;
    font-weight: 600;
}

QLabel#brandName {
    font-size: 15px;
    font-weight: 600;
    color: rgba(255, 255, 255, 96%);
}

QLabel#brandSub {
    font-size: 9px;
    color: rgba(255, 255, 255, 44%);
}

QLabel#pageTitle {
    font-size: 20px;
    font-weight: 600;
    color: #ffffff;
}

QLabel#pageSubtitle {
    font-size: 11.5px;
    color: rgba(255, 255, 255, 44%);
}

QPushButton#navItem {
    min-height: 36px;
    padding: 0 16px;
    border-radius: 10px;
    border: 1px solid transparent;
    background: transparent;
    color: rgba(255, 255, 255, 62%);
    font-size: 13px;
    outline: none;
}

QPushButton#navItem:hover {
    background: rgba(255, 255, 255, 5%);
    color: #ffffff;
}

QPushButton#navItem:checked {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1,
                stop:0 rgba(255, 255, 255, 14%), stop:1 rgba(255, 255, 255, 8%));
    border-color: rgba(255, 255, 255, 11%);
    color: #ffffff;
    font-weight: 600;
}

QFrame#card {
    background: rgba(255, 255, 255, 3%);
    border: 1px solid rgba(255, 255, 255, 8%);
    border-radius: 16px;
}

QLabel#cardTitle {
    font-size: 12.5px;
    font-weight: 600;
    color: rgba(255, 255, 255, 88%);
}

QFrame#row {
    border-bottom: 1px solid rgba(255, 255, 255, 5%);
}

QFrame#rowLast {
    border-bottom: none;
}

QLabel#rowLabel {
    font-size: 12.5px;
    color: rgba(255, 255, 255, 62%);
}

QLabel#hint {
    font-size: 11px;
    color: rgba(255, 255, 255, 44%);
}

QSpinBox, QComboBox, QLineEdit {
    min-height: 30px;
    padding: 0 10px;
    border-radius: 9px;
    border: 1px solid rgba(255, 255, 255, 8%);
    background: rgba(255, 255, 255, 4%);
    color: rgba(255, 255, 255, 94%);
    selection-background-color: rgba(168, 186, 255, 45%);
    selection-color: #ffffff;
}

QSpinBox:hover, QComboBox:hover, QLineEdit:hover {
    background: rgba(255, 255, 255, 6%);
}

/* SpinBox 内部自带 QLineEdit，避免内外两层边距/文字叠加 */
QSpinBox QLineEdit, QComboBox QLineEdit {
    background: transparent;
    border: none;
    padding: 0;
    color: rgba(255, 255, 255, 94%);
    selection-background-color: rgba(168, 186, 255, 45%);
    selection-color: #ffffff;
}

QSpinBox:focus, QComboBox:focus, QLineEdit:focus {
    border-color: rgba(255, 255, 255, 20%);
    background: rgba(255, 255, 255, 9%);
}

QSpinBox:disabled, QComboBox:disabled, QLineEdit:disabled {
    color: rgba(255, 255, 255, 28%);
    background: rgba(255, 255, 255, 2%);
    border-color: rgba(255, 255, 255, 5%);
}

QComboBox::drop-down {
    width: 22px;
    border: none;
    background: transparent;
}

QComboBox QAbstractItemView {
    background: #14161c;
    border: 1px solid rgba(255, 255, 255, 10%);
    border-radius: 10px;
    padding: 4px;
    color: rgba(255, 255, 255, 86%);
    selection-background-color: rgba(255, 255, 255, 14%);
    selection-color: #ffffff;
    outline: none;
}

QPushButton {
    min-height: 32px;
    padding: 0 14px;
    border-radius: 10px;
    border: 1px solid rgba(255, 255, 255, 10%);
    background: rgba(255, 255, 255, 5%);
    color: rgba(255, 255, 255, 62%);
    font-size: 12.5px;
    outline: none;
}

QPushButton:hover {
    background: rgba(255, 255, 255, 10%);
    color: #ffffff;
}

QPushButton:pressed {
    background: rgba(255, 255, 255, 7%);
}

QPushButton:disabled {
    background: rgba(255, 255, 255, 2%);
    border-color: rgba(255, 255, 255, 5%);
    color: rgba(255, 255, 255, 24%);
}

QPushButton#primary {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #e7e8ee);
    border: 1px solid rgba(255, 255, 255, 55%);
    color: #14161b;
    font-weight: 600;
}

QPushButton#primary:hover {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #f4f5f9);
}

QPushButton#primary:pressed {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #eceef4, stop:1 #dfe1e8);
}

QPushButton#primary:disabled {
    background: rgba(255, 255, 255, 12%);
    border-color: rgba(255, 255, 255, 8%);
    color: rgba(255, 255, 255, 35%);
}

QPushButton#danger {
    background: rgba(255, 92, 92, 14%);
    border-color: rgba(255, 92, 92, 28%);
    color: #ff9d9d;
}

QPushButton#danger:hover {
    background: rgba(255, 92, 92, 22%);
    color: #ffc2c2;
}

QPushButton#danger:disabled {
    background: rgba(255, 255, 255, 2%);
    border-color: rgba(255, 255, 255, 5%);
    color: rgba(255, 255, 255, 24%);
}

QPushButton#winMin, QPushButton#winClose {
    min-width: 13px;
    max-width: 13px;
    min-height: 13px;
    max-height: 13px;
    padding: 0;
    border: none;
    border-radius: 6px;
}

QPushButton#winMin {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffcf4d, stop:1 #f0b32a);
}

QPushButton#winMin:hover {
    background: #ffd768;
}

QPushButton#winMin:pressed {
    background: #e5a923;
}

QPushButton#winClose {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ff6d63, stop:1 #f0524b);
}

QPushButton#winClose:hover {
    background: #ff8379;
}

QPushButton#winClose:pressed {
    background: #d9453f;
}

QListWidget {
    background: transparent;
    border: none;
    outline: none;
    font-family: "Cascadia Mono", "Consolas", "Microsoft YaHei UI";
}

QListWidget::item {
    padding: 7px 9px;
    border-radius: 8px;
    color: rgba(255, 255, 255, 74%);
    font-size: 11.5px;
}

QListWidget::item:hover {
    background: rgba(255, 255, 255, 5%);
}

QListWidget::item:selected {
    background: rgba(255, 255, 255, 14%);
    color: #ffffff;
}

QLabel#statusValue {
    font-size: 19px;
    font-weight: 600;
    color: rgba(255, 255, 255, 62%);
}

QLabel#countValue {
    font-size: 12px;
    color: rgba(255, 255, 255, 44%);
}

QLabel#stateDot {
    background: rgba(255, 255, 255, 28%);
    border-radius: 4px;
}

QStatusBar {
    background: transparent;
    border-top: 1px solid rgba(255, 255, 255, 5%);
    color: rgba(255, 255, 255, 30%);
    font-size: 10.5px;
    padding-left: 16px;
}

QStatusBar QLabel {
    color: rgba(255, 255, 255, 30%);
    font-size: 10.5px;
}

QStatusBar::item {
    border: none;
}

QDialog {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #1f212a, stop:1 #0e0f14);
}

QLabel#dialogTitle {
    font-size: 14px;
    font-weight: 600;
    color: rgba(255, 255, 255, 94%);
}

QCheckBox {
    color: rgba(255, 255, 255, 62%);
    font-size: 12.5px;
    spacing: 8px;
}

QCheckBox::indicator {
    width: 16px;
    height: 16px;
    border-radius: 5px;
    border: 1px solid rgba(255, 255, 255, 16%);
    background: rgba(255, 255, 255, 5%);
}

QCheckBox::indicator:hover {
    border-color: rgba(255, 255, 255, 28%);
}

QCheckBox::indicator:checked {
    background: rgba(168, 186, 255, 85%);
    border-color: rgba(255, 255, 255, 40%);
}

QDialogButtonBox QPushButton {
    min-width: 74px;
}

QMenu {
    background: #14161c;
    border: 1px solid rgba(255, 255, 255, 10%);
    border-radius: 10px;
    padding: 6px;
}

QMenu::item {
    padding: 6px 20px;
    border-radius: 7px;
    color: rgba(255, 255, 255, 72%);
}

QMenu::item:selected {
    background: rgba(255, 255, 255, 10%);
    color: #ffffff;
}

QMenu::separator {
    height: 1px;
    background: rgba(255, 255, 255, 6%);
    margin: 4px 8px;
}

QToolTip {
    background-color: #101117;
    color: rgba(255, 255, 255, 90%);
    border: 1px solid rgba(255, 255, 255, 13%);
    padding: 5px 8px;
}
"""


def apply_theme(app):
    """把「夜幕」主题（色板 / 字体 / 控件样式）套用到整个 Qt 应用"""
    if app is None:
        return
    app.setStyle('Fusion')

    palette = QPalette()
    palette.setColor(QPalette.Window, QColor(20, 22, 28))
    palette.setColor(QPalette.WindowText, QColor(240, 241, 245))
    palette.setColor(QPalette.Base, QColor(16, 17, 22))
    palette.setColor(QPalette.AlternateBase, QColor(28, 30, 38))
    palette.setColor(QPalette.Text, QColor(240, 241, 245))
    palette.setColor(QPalette.Button, QColor(28, 30, 38))
    palette.setColor(QPalette.ButtonText, QColor(240, 241, 245))
    palette.setColor(QPalette.Highlight, QColor(122, 148, 255, 150))
    palette.setColor(QPalette.HighlightedText, QColor(255, 255, 255))
    palette.setColor(QPalette.ToolTipBase, QColor(16, 17, 23))
    palette.setColor(QPalette.ToolTipText, QColor(240, 241, 245))
    palette.setColor(QPalette.PlaceholderText, QColor(255, 255, 255, 112))
    app.setPalette(palette)

    app.setStyleSheet(THEME_QSS)


def _use_dark_title_bar(widget):
    """把原生对话框标题栏切换成深色（仅 Windows，失败时静默跳过）"""
    if sys.platform != 'win32':
        return
    try:
        import ctypes
        hwnd = int(widget.winId())
        value = ctypes.c_int(1)
        ctypes.windll.dwmapi.DwmSetWindowAttribute(
            hwnd, 20, ctypes.byref(value), ctypes.sizeof(value)
        )
    except Exception:
        pass


class ThemedComboBox(QComboBox):
    """QComboBox 在深色 QSS 下会丢掉默认箭头，这里自绘一个细折角"""

    def paintEvent(self, event):
        super().paintEvent(event)
        painter = QPainter(self)
        painter.setRenderHint(QPainter.Antialiasing, True)
        painter.setPen(QPen(QColor(255, 255, 255, 150), 1.4))
        x = self.width() - 16
        y = self.height() / 2 - 1
        painter.drawLine(int(x - 4), int(y - 2), int(x), int(y + 2))
        painter.drawLine(int(x), int(y + 2), int(x + 4), int(y - 2))


class TitleBar(QWidget):
    """无边框窗口的自定义标题栏：品牌区 + 窗口控制圆点，可拖动"""

    def __init__(self, window):
        super().__init__(window)
        self._window = window
        self._drag_offset = None
        self.setFixedHeight(56)

        layout = QHBoxLayout(self)
        layout.setContentsMargins(18, 0, 16, 0)
        layout.setSpacing(10)

        mark = QLabel('连')
        mark.setObjectName('brandMark')
        mark.setFixedSize(30, 30)
        mark.setAlignment(Qt.AlignCenter)
        layout.addWidget(mark)

        text = QVBoxLayout()
        text.setContentsMargins(0, 0, 0, 0)
        text.setSpacing(0)
        name = QLabel('连点器')
        name.setObjectName('brandName')
        sub = QLabel('CLICKER')
        sub.setObjectName('brandSub')
        text.addWidget(name)
        text.addWidget(sub)
        layout.addLayout(text)
        layout.addStretch(1)

        controls = QWidget()
        ctrl_layout = QHBoxLayout(controls)
        ctrl_layout.setContentsMargins(0, 0, 0, 0)
        ctrl_layout.setSpacing(8)

        self.min_btn = QPushButton()
        self.min_btn.setObjectName('winMin')
        self.min_btn.setToolTip('最小化')
        self.min_btn.setCursor(Qt.PointingHandCursor)
        self.min_btn.clicked.connect(window.showMinimized)
        ctrl_layout.addWidget(self.min_btn)

        self.close_btn = QPushButton()
        self.close_btn.setObjectName('winClose')
        self.close_btn.setToolTip('关闭')
        self.close_btn.setCursor(Qt.PointingHandCursor)
        self.close_btn.clicked.connect(window.close)
        ctrl_layout.addWidget(self.close_btn)

        layout.addWidget(controls)

    def mousePressEvent(self, event):
        if event.button() == Qt.LeftButton:
            self._drag_offset = event.globalPos() - self._window.frameGeometry().topLeft()
            event.accept()
            return
        super().mousePressEvent(event)

    def mouseMoveEvent(self, event):
        if self._drag_offset is not None and event.buttons() & Qt.LeftButton:
            self._window.move(event.globalPos() - self._drag_offset)
            event.accept()
            return
        super().mouseMoveEvent(event)

    def mouseReleaseEvent(self, event):
        self._drag_offset = None
        super().mouseReleaseEvent(event)


# ---------------------------------------------------------------------------
# 触发键输入对话框 —— 用 pynput 全局监听捕获任意键
# ---------------------------------------------------------------------------
class CaptureKeyDialog(QDialog):
    """弹出后等用户按一个键（全局捕获），返回键名字符串（'f6', 'a' 等）"""

    def __init__(self, parent=None, skip_keys=None):
        super().__init__(parent)
        self.setWindowTitle('设置触发键')
        self.setModal(True)
        self.setFixedSize(340, 170)
        self.result_key = ''
        self.skip_keys = skip_keys or []
        self._listener = None

        layout = QVBoxLayout()
        layout.setContentsMargins(24, 22, 24, 22)
        layout.setSpacing(10)
        self.prompt = QLabel('请按下要设置的触发键…')
        self.prompt.setObjectName('dialogTitle')
        self.prompt.setAlignment(Qt.AlignCenter)
        layout.addWidget(self.prompt)

        hint = QLabel('按 Esc 取消 · 可切到别的窗口再按键')
        hint.setObjectName('hint')
        hint.setAlignment(Qt.AlignCenter)
        hint.setWordWrap(True)
        layout.addWidget(hint)
        layout.addStretch(1)
        self.setLayout(layout)

    def showEvent(self, event):
        super().showEvent(event)
        _use_dark_title_bar(self)
        # 对话框显示后，启动 pynput 全局监听
        from pynput import keyboard as _kb
        self._listener = _kb.Listener(on_press=self._on_press_global)
        self._listener.start()

    def closeEvent(self, event):
        # 关闭时停止监听
        if self._listener:
            try:
                self._listener.stop()
            except Exception:
                pass
            self._listener = None
        super().closeEvent(event)

    def _on_press_global(self, key):
        """pynput 全局按键回调"""
        try:
            name = HotkeyManager.key_to_name(key)
        except Exception:
            return
        if not name:
            return
        if name == 'esc':
            # Esc 取消
            QTimer.singleShot(0, self.reject)
            return
        if name in self.skip_keys:
            # 被占用
            QTimer.singleShot(0, lambda: (
                self.prompt.setText(f'"{name}" 已被占用，请按另一个键'),
                self.prompt.setStyleSheet('color: #ff9d9d;'),
            ))
            return
        # 成功捕获
        self.result_key = name
        QTimer.singleShot(0, self.accept)


# ---------------------------------------------------------------------------
# 键盘映射编辑对话框
# ---------------------------------------------------------------------------
class KeyMappingDialog(QDialog):
    """新增 / 编辑单条键盘映射（支持多个触发键）"""

    def __init__(self, parent=None, triggers=None, mapping=None, skip_keys=None):
        super().__init__(parent)
        self.setWindowTitle('键盘映射设置')
        self.setModal(True)
        self.setFixedSize(460, 400)
        self.skip_keys = skip_keys or []
        self._captured = []  # 已捕获的触发键列表

        self.trigger_edit = QLineEdit()
        self.trigger_edit.setPlaceholderText('点击右侧"捕获按键"按钮，然后按键')
        self.trigger_edit.setReadOnly(True)
        # 初始触发键
        if triggers:
            self._captured = list(triggers)
            self._sync_trigger_edit()

        self.capture_btn = QPushButton('捕获按键')
        self.capture_btn.clicked.connect(self._capture_key)

        self.clear_btn = QPushButton('清空')
        self.clear_btn.clicked.connect(self._clear_triggers)

        trigger_row = QHBoxLayout()
        trigger_row.setSpacing(8)
        trigger_row.addWidget(self.trigger_edit, 1)
        trigger_row.addWidget(self.capture_btn)
        trigger_row.addWidget(self.clear_btn)

        hint_label = QLabel('支持多个触发键，用逗号分隔，任何一个按下都会触发')
        hint_label.setObjectName('hint')
        hint_label.setWordWrap(True)

        self.sequence_edit = QLineEdit()
        self.sequence_edit.setPlaceholderText('示例: a, b, c, ctrl+c, enter')
        self.sequence_edit.setToolTip(
            '按键之间用英文逗号分隔\n'
            '组合键用 + 连接，例如 ctrl+c, alt+tab\n'
            '支持: a~z、0~9、f1~f12、ctrl、shift、alt、\n'
            '      enter、space、tab、esc、backspace、\n'
            '      delete、home、end、up/down/left/right…'
        )

        self.interval_spin = QSpinBox()
        self.interval_spin.setRange(10, 5000)
        self.interval_spin.setSuffix(' ms')
        self.interval_spin.setSingleStep(10)
        self.interval_spin.setValue(50)
        self.interval_spin.setButtonSymbols(QAbstractSpinBox.NoButtons)

        self.repeat_spin = QSpinBox()
        self.repeat_spin.setRange(0, 10000)
        self.repeat_spin.setSpecialValueText('无限循环')
        self.repeat_spin.setValue(0)  # 默认无限
        self.repeat_spin.setButtonSymbols(QAbstractSpinBox.NoButtons)

        self.enabled_cb = QCheckBox('启用此映射')
        self.enabled_cb.setChecked(True)

        # 回填已有值
        if mapping:
            self.sequence_edit.setText(self._sequence_to_str(mapping.get('sequence', [])))
            self.interval_spin.setValue(mapping.get('interval_ms', 50))
            self.repeat_spin.setValue(mapping.get('repeat', 0))
            self.enabled_cb.setChecked(mapping.get('enabled', True))

        form = QFormLayout()
        form.setContentsMargins(0, 0, 0, 0)
        form.setHorizontalSpacing(12)
        form.setVerticalSpacing(10)
        form.addRow('触发键:', self._wrap(trigger_row))
        form.addRow('', hint_label)
        form.addRow('按键序列:', self.sequence_edit)
        form.addRow('按键间隔:', self.interval_spin)
        form.addRow('循环次数:', self.repeat_spin)
        form.addRow('', self.enabled_cb)

        buttons = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        ok_btn = buttons.button(QDialogButtonBox.Ok)
        cancel_btn = buttons.button(QDialogButtonBox.Cancel)
        ok_btn.setText('保存')
        ok_btn.setObjectName('primary')
        cancel_btn.setText('取消')
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)

        root = QVBoxLayout()
        root.setContentsMargins(20, 18, 20, 16)
        root.setSpacing(12)
        root.addLayout(form)
        root.addStretch(1)
        root.addWidget(buttons)
        self.setLayout(root)

    def showEvent(self, event):
        super().showEvent(event)
        _use_dark_title_bar(self)

    @staticmethod
    def _wrap(layout):
        w = QWidget()
        w.setLayout(layout)
        return w

    @staticmethod
    def _sequence_to_str(seq) -> str:
        parts = []
        for item in seq:
            if isinstance(item, list):
                parts.append('+'.join(key_to_str(k) for k in item))
            else:
                parts.append(key_to_str(item))
        return ', '.join(parts)

    def _sync_trigger_edit(self):
        self.trigger_edit.setText(', '.join(self._captured))

    def _capture_key(self):
        cap = CaptureKeyDialog(self, skip_keys=self.skip_keys + self._captured)
        if cap.exec_() == QDialog.Accepted and cap.result_key:
            self._captured.append(cap.result_key)
            self._sync_trigger_edit()

    def _clear_triggers(self):
        self._captured.clear()
        self._sync_trigger_edit()

    def get_result(self):
        """返回 (triggers_list, mapping_dict)"""
        triggers = list(self._captured)
        if not triggers:
            return None, None
        seq_parsed = parse_sequence(self.sequence_edit.text())
        if not seq_parsed:
            return None, None
        seq_storable = []
        for item in seq_parsed:
            if isinstance(item, list):
                seq_storable.append([key_to_str(k) for k in item])
            else:
                seq_storable.append(key_to_str(item))
        mapping = {
            'triggers': triggers,
            'sequence': seq_storable,
            'interval_ms': self.interval_spin.value(),
            'repeat': self.repeat_spin.value(),
            'enabled': self.enabled_cb.isChecked(),
        }
        return triggers, mapping


# ---------------------------------------------------------------------------
# 主窗口
# ---------------------------------------------------------------------------
class ClickerSignals(QObject):
    status_changed = pyqtSignal(str, int)


class ClickerGUI(QMainWindow):

    def __init__(self):
        super().__init__()
        apply_theme(QApplication.instance())
        self.config = ConfigManager()
        self.clicker = MouseClicker()
        self.key_player = KeyboardPlayer()

        # 键盘映射配置从 config 加载
        mappings = self.config.get('key_mappings', []) or []

        self.hotkey_manager = HotkeyManager(
            toggle_callback=self.toggle_clicking,
            stop_callback=self.stop_clicking,
            key_mappings=mappings,
            on_key_mapping=self._on_key_mapping_triggered,
        )

        self.signals = ClickerSignals()
        self.signals.status_changed.connect(self.update_status_display)
        self.clicker.set_status_callback(self._on_status_update)

        self.init_ui()
        self.load_config()
        self._refresh_mapping_list()
        self.hotkey_manager.start()
        self.setup_tray()

    # ------------------------------------------------------------------ UI
    def init_ui(self):
        self.setWindowTitle('鼠标连点器')
        self.setWindowFlags(Qt.FramelessWindowHint | Qt.Window)
        self.setAttribute(Qt.WA_TranslucentBackground, True)
        self.resize(480, 660)
        self.setMinimumSize(440, 580)
        icon_path = get_icon_path()
        if icon_path:
            self.setWindowIcon(QIcon(icon_path))

        root = QWidget()
        root.setObjectName('root')
        outer = QVBoxLayout(root)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        outer.addWidget(TitleBar(self))

        hairline = QFrame()
        hairline.setObjectName('hairline')
        hairline.setFixedHeight(1)
        outer.addWidget(hairline)

        body = QWidget()
        body_layout = QVBoxLayout(body)
        body_layout.setContentsMargins(18, 14, 18, 10)
        body_layout.setSpacing(12)

        nav = QHBoxLayout()
        nav.setSpacing(6)
        self.clicker_nav = QPushButton('鼠标连点')
        self.clicker_nav.setObjectName('navItem')
        self.clicker_nav.setCheckable(True)
        self.clicker_nav.setChecked(True)
        self.clicker_nav.setCursor(Qt.PointingHandCursor)
        self.keyboard_nav = QPushButton('键盘映射')
        self.keyboard_nav.setObjectName('navItem')
        self.keyboard_nav.setCheckable(True)
        self.keyboard_nav.setCursor(Qt.PointingHandCursor)
        nav.addWidget(self.clicker_nav)
        nav.addWidget(self.keyboard_nav)
        nav.addStretch(1)
        body_layout.addLayout(nav)

        self.pages = QStackedWidget()
        self.pages.addWidget(self._build_clicker_tab())
        self.pages.addWidget(self._build_keyboard_tab())
        body_layout.addWidget(self.pages, 1)

        outer.addWidget(body, 1)
        self.setCentralWidget(root)

        self.clicker_nav.clicked.connect(lambda: self._switch_page(0))
        self.keyboard_nav.clicked.connect(lambda: self._switch_page(1))

        # 状态栏
        self.statusBar().setFixedHeight(34)
        self.statusBar().showMessage('就绪')
        self.statusBar().addPermanentWidget(self._status_meta())
        grip = QSizeGrip(self.statusBar())
        grip.setFixedSize(14, 14)
        self.statusBar().addPermanentWidget(grip)

    def _switch_page(self, index):
        self.pages.setCurrentIndex(index)
        self.clicker_nav.setChecked(index == 0)
        self.keyboard_nav.setChecked(index == 1)

    def _status_meta(self):
        meta = QLabel('F8 开始 / F9 停止')
        meta.setObjectName('statusMeta')
        return meta

    @staticmethod
    def _page_header(title, subtitle):
        header = QWidget()
        layout = QVBoxLayout(header)
        layout.setContentsMargins(2, 0, 2, 0)
        layout.setSpacing(4)
        title_label = QLabel(title)
        title_label.setObjectName('pageTitle')
        subtitle_label = QLabel(subtitle)
        subtitle_label.setObjectName('pageSubtitle')
        subtitle_label.setWordWrap(True)
        layout.addWidget(title_label)
        layout.addWidget(subtitle_label)
        return header

    @staticmethod
    def _card(title=None):
        card = QFrame()
        card.setObjectName('card')
        layout = QVBoxLayout(card)
        layout.setContentsMargins(18, 14, 18, 14)
        layout.setSpacing(0)
        if title:
            head = QLabel(title)
            head.setObjectName('cardTitle')
            layout.addWidget(head)
            layout.addSpacing(6)
        return card, layout

    @staticmethod
    def _row(label_text, widget, last=False):
        row = QFrame()
        row.setObjectName('rowLast' if last else 'row')
        layout = QHBoxLayout(row)
        layout.setContentsMargins(0, 9, 0, 9)
        layout.setSpacing(12)
        label = QLabel(label_text)
        label.setObjectName('rowLabel')
        layout.addWidget(label, 1)
        layout.addWidget(widget, 0, Qt.AlignRight | Qt.AlignVCenter)
        return row

    def paintEvent(self, event):
        painter = QPainter(self)
        painter.setRenderHint(QPainter.Antialiasing, True)

        radius = 0 if self.isMaximized() else 18
        rect = QRectF(self.rect()).adjusted(0.5, 0.5, -0.5, -0.5)
        path = QPainterPath()
        if radius:
            path.addRoundedRect(rect, radius, radius)
        else:
            path.addRect(rect)

        # 底色：夜幕渐变
        base = QLinearGradient(0, 0, self.width(), self.height())
        base.setColorAt(0.0, QColor(31, 33, 42))
        base.setColorAt(1.0, QColor(14, 15, 20))
        painter.fillPath(path, base)

        painter.save()
        painter.setClipPath(path)

        # 三处柔光，对应启动器的 glow-1 / glow-2 / glow-3
        max_dim = max(self.width(), self.height())
        glows = (
            (QPointF(self.width() * 0.08, -self.height() * 0.10), max_dim * 0.95, QColor(122, 148, 255, 66)),
            (QPointF(self.width() * 1.02, -self.height() * 0.05), max_dim * 0.62, QColor(255, 150, 198, 41)),
            (QPointF(self.width() * 0.50, self.height() * 1.12), max_dim * 0.72, QColor(94, 122, 255, 46)),
        )
        for center, glow_radius, color in glows:
            gradient = QRadialGradient(center, glow_radius)
            gradient.setColorAt(0.0, color)
            fade = QColor(color)
            fade.setAlpha(0)
            gradient.setColorAt(1.0, fade)
            painter.fillRect(self.rect(), gradient)

        # 顶部高光
        sheen = QLinearGradient(0, 0, 0, self.height() * 0.42)
        sheen.setColorAt(0.0, QColor(255, 255, 255, 26))
        sheen.setColorAt(1.0, QColor(255, 255, 255, 0))
        painter.fillPath(path, sheen)
        painter.restore()

        # 1px 描边
        painter.setPen(QPen(QColor(255, 255, 255, 31), 1))
        if radius:
            painter.drawRoundedRect(rect, radius, radius)
        else:
            painter.drawRect(rect)

    # ------------------------------------------------------ 鼠标连点页
    def _build_clicker_tab(self):
        page = QWidget()
        v = QVBoxLayout(page)
        v.setContentsMargins(0, 0, 0, 0)
        v.setSpacing(12)

        v.addWidget(self._page_header('鼠标连点', '设置点击参数，F8 开始或停止，F9 紧急停止'))

        # 点击设置
        settings_card, sg_layout = self._card('点击设置')

        self.interval_spinbox = QSpinBox()
        self.interval_spinbox.setRange(10, 10000)
        self.interval_spinbox.setValue(self.config.get('click_interval', 100))
        self.interval_spinbox.setSuffix(' ms')
        self.interval_spinbox.setSingleStep(10)
        self.interval_spinbox.setButtonSymbols(QAbstractSpinBox.NoButtons)
        self.interval_spinbox.setFixedWidth(118)
        self.interval_spinbox.setToolTip('两次点击之间的间隔，可直接输入或用滚轮调整')
        self.interval_spinbox.valueChanged.connect(self.save_config)
        sg_layout.addWidget(self._row('点击间隔', self.interval_spinbox))

        self.button_combo = ThemedComboBox()
        self.button_combo.addItems(['左键', '右键', '中键'])
        button_map = {'left': 0, 'right': 1, 'middle': 2}
        cur_btn = self.config.get('click_button', 'left')
        self.button_combo.setCurrentIndex(button_map.get(cur_btn, 0))
        self.button_combo.setFixedWidth(118)
        self.button_combo.currentIndexChanged.connect(self.save_config)
        sg_layout.addWidget(self._row('点击按钮', self.button_combo))

        self.max_clicks_spinbox = QSpinBox()
        self.max_clicks_spinbox.setRange(0, 1000000)
        self.max_clicks_spinbox.setValue(self.config.get('max_clicks', 0))
        self.max_clicks_spinbox.setSpecialValueText('无限')
        self.max_clicks_spinbox.setButtonSymbols(QAbstractSpinBox.NoButtons)
        self.max_clicks_spinbox.setFixedWidth(118)
        self.max_clicks_spinbox.setToolTip('0 表示不限制次数')
        self.max_clicks_spinbox.valueChanged.connect(self.save_config)
        sg_layout.addWidget(self._row('最大点击次数', self.max_clicks_spinbox, last=True))

        v.addWidget(settings_card)

        # 运行状态
        status_card, st_layout = self._card('运行状态')
        state_row = QHBoxLayout()
        state_row.setSpacing(10)
        self.state_dot = QLabel()
        self.state_dot.setObjectName('stateDot')
        self.state_dot.setFixedSize(8, 8)
        self.status_label = QLabel('已停止')
        self.status_label.setObjectName('statusValue')
        self.count_label = QLabel('已点击 0 次')
        self.count_label.setObjectName('countValue')
        state_row.addWidget(self.state_dot)
        state_row.addWidget(self.status_label)
        state_row.addStretch(1)
        state_row.addWidget(self.count_label, 0, Qt.AlignVCenter)
        st_layout.addLayout(state_row)
        v.addWidget(status_card)

        # 控制按钮
        ctrl_row = QHBoxLayout()
        ctrl_row.setSpacing(10)

        self.start_button = QPushButton('开始 (F8)')
        self.start_button.setObjectName('primary')
        self.start_button.setFixedHeight(38)
        self.start_button.setCursor(Qt.PointingHandCursor)
        self.start_button.clicked.connect(self.start_clicking)
        ctrl_row.addWidget(self.start_button, 3)

        self.stop_button = QPushButton('停止 (F9)')
        self.stop_button.setObjectName('danger')
        self.stop_button.setFixedHeight(38)
        self.stop_button.setCursor(Qt.PointingHandCursor)
        self.stop_button.clicked.connect(self.stop_clicking)
        self.stop_button.setEnabled(False)
        ctrl_row.addWidget(self.stop_button, 2)

        v.addLayout(ctrl_row)

        tips = QLabel('按 F8 开始或停止连点，按 F9 紧急停止。')
        tips.setObjectName('hint')
        tips.setWordWrap(True)
        v.addWidget(tips)
        v.addStretch(1)
        return page

    # ------------------------------------------------------ 键盘映射页
    def _build_keyboard_tab(self):
        page = QWidget()
        v = QVBoxLayout(page)
        v.setContentsMargins(0, 0, 0, 0)
        v.setSpacing(12)

        v.addWidget(self._page_header('按键映射', '按下触发键即可自动执行一段按键序列'))

        card, cl = self._card('映射列表')
        self.mapping_list = QListWidget()
        self.mapping_list.setSelectionMode(QListWidget.SingleSelection)
        self.mapping_list.setFrameShape(QFrame.NoFrame)
        self.mapping_list.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.mapping_list.setSpacing(2)
        cl.addWidget(self.mapping_list, 1)
        cl.addSpacing(12)

        # 按钮行
        row = QHBoxLayout()
        row.setSpacing(8)
        row.addStretch(1)
        self.add_btn = QPushButton('新增')
        self.add_btn.setObjectName('primary')
        self.add_btn.setCursor(Qt.PointingHandCursor)
        self.edit_btn = QPushButton('编辑')
        self.edit_btn.setCursor(Qt.PointingHandCursor)
        self.delete_btn = QPushButton('删除')
        self.delete_btn.setObjectName('danger')
        self.delete_btn.setCursor(Qt.PointingHandCursor)
        self.test_btn = QPushButton('测试')
        self.test_btn.setCursor(Qt.PointingHandCursor)
        for b in (self.add_btn, self.edit_btn, self.delete_btn, self.test_btn):
            row.addWidget(b)
        cl.addLayout(row)
        v.addWidget(card, 1)

        hint = QLabel(
            '新增映射后，按下触发键即依次执行按键序列；'
            '组合键用 + 连接（如 ctrl+c），每步间隔可单独设置。'
        )
        hint.setObjectName('hint')
        hint.setWordWrap(True)
        v.addWidget(hint)

        # 信号
        self.add_btn.clicked.connect(self._add_mapping)
        self.edit_btn.clicked.connect(self._edit_mapping)
        self.delete_btn.clicked.connect(self._delete_mapping)
        self.test_btn.clicked.connect(self._test_mapping)
        self.mapping_list.itemDoubleClicked.connect(lambda _: self._edit_mapping())

        return page

    # ------------------------------------------ 键盘映射增删改查
    def _current_mappings(self) -> list:
        return self.config.get('key_mappings', []) or []

    def _save_mappings(self, mappings: list):
        self.config.set('key_mappings', mappings)
        self.config.save_config()
        self.hotkey_manager.set_key_mappings(mappings)

    def _used_trigger_keys(self) -> list:
        """所有已被占用的触发键（包括系统热键）"""
        keys = []
        for m in self._current_mappings():
            keys.extend(m.get('triggers', []))
        return keys + ['f8', 'f9']

    @staticmethod
    def _format_mapping_item(mapping: dict) -> str:
        triggers_display = ', '.join(mapping.get('triggers', []))
        seq_display = KeyMappingDialog._sequence_to_str(mapping.get('sequence', []))
        enabled_mark = '✓' if mapping.get('enabled', True) else '✗'
        repeat = mapping.get('repeat', 0)
        repeat_str = '∞' if repeat == 0 else repeat
        return f' [{enabled_mark}] {triggers_display:12s}  →  {seq_display}  ×{repeat_str}'

    def _refresh_mapping_list(self):
        self.mapping_list.clear()
        for mapping in self._current_mappings():
            self.mapping_list.addItem(self._format_mapping_item(mapping))

    def _selected_index(self) -> int:
        return self.mapping_list.currentRow()

    def _add_mapping(self):
        existing = self._current_mappings()
        dlg = KeyMappingDialog(self, skip_keys=self._used_trigger_keys())
        if dlg.exec_() == QDialog.Accepted:
            triggers, mapping = dlg.get_result()
            if triggers and mapping:
                existing.append(mapping)
                self._save_mappings(existing)
                self._refresh_mapping_list()
                self.statusBar().showMessage(f'已添加触发键: {", ".join(triggers)}', 2000)

    def _edit_mapping(self):
        idx = self._selected_index()
        if idx < 0:
            QMessageBox.information(self, '提示', '请先选择一条映射')
            return
        existing = self._current_mappings()
        old = existing[idx]
        # 编辑时，其他映射的触发键仍然不能冲突
        other_keys = []
        for i, m in enumerate(existing):
            if i != idx:
                other_keys.extend(m.get('triggers', []))
        other_keys += ['f8', 'f9']

        dlg = KeyMappingDialog(
            self, triggers=old.get('triggers', []), mapping=old,
            skip_keys=other_keys,
        )
        if dlg.exec_() == QDialog.Accepted:
            triggers, mapping = dlg.get_result()
            if triggers and mapping:
                existing[idx] = mapping
                self._save_mappings(existing)
                self._refresh_mapping_list()
                self.statusBar().showMessage(f'已更新触发键: {", ".join(triggers)}', 2000)

    def _delete_mapping(self):
        idx = self._selected_index()
        if idx < 0:
            return
        existing = self._current_mappings()
        triggers = ', '.join(existing[idx].get('triggers', []))
        reply = QMessageBox.question(
            self, '确认', f'确定删除触发键 "{triggers}" 的映射？',
            QMessageBox.Yes | QMessageBox.No, QMessageBox.No,
        )
        if reply == QMessageBox.Yes:
            existing.pop(idx)
            self._save_mappings(existing)
            self._refresh_mapping_list()

    def _test_mapping(self):
        idx = self._selected_index()
        if idx < 0:
            QMessageBox.information(self, '提示', '请先选择一条映射')
            return
        mapping = self._current_mappings()[idx]
        # 测试只跑 1 次，不无限循环
        test_mapping = dict(mapping)
        test_mapping['repeat'] = 1
        self._execute_mapping(test_mapping)

    # ------------------------------------------ 执行键盘映射
    def _execute_mapping(self, mapping: dict):
        sequence = parse_sequence(mapping.get('sequence', []))
        interval_ms = mapping.get('interval_ms', 50)
        repeat = mapping.get('repeat', 0)
        if not sequence:
            return
        self.key_player.execute(
            sequence=sequence,
            interval_ms=interval_ms,
            repeat=repeat,
            async_exec=True,
        )

    def _on_key_mapping_triggered(self, mapping: dict):
        """HotkeyManager 触发键盘映射时的回调"""
        self._execute_mapping(mapping)

    # ------------------------------------------------ 鼠标连点逻辑
    def load_config(self):
        position, size = self.config.get_window_geometry()
        if position:
            self.move(position[0], position[1])
        if size:
            self.resize(size[0], size[1])
        self.hotkey_manager.set_enabled(self.config.get('hotkey_enabled', True))

    def save_config(self):
        self.config.set('click_interval', self.interval_spinbox.value())
        btn_map = {0: 'left', 1: 'right', 2: 'middle'}
        self.config.set('click_button', btn_map[self.button_combo.currentIndex()])
        self.config.set('max_clicks', self.max_clicks_spinbox.value())
        self.config.save_config()

    def start_clicking(self):
        interval = self.interval_spinbox.value() / 1000.0
        btn_map = {'左键': 'left', '右键': 'right', '中键': 'middle'}
        button = btn_map[self.button_combo.currentText()]
        max_clicks = self.max_clicks_spinbox.value()

        self.clicker.set_interval(interval)
        self.clicker.set_button(button)
        self.clicker.set_max_clicks(max_clicks if max_clicks > 0 else None)
        self.clicker.reset_count()
        self.save_config()

        self.interval_spinbox.setEnabled(False)
        self.button_combo.setEnabled(False)
        self.max_clicks_spinbox.setEnabled(False)

        if self.clicker.start_clicking():
            self.statusBar().showMessage('连点已开始！按 F8 切换或 F9 紧急停止', 3000)

    def stop_clicking(self):
        if self.clicker.stop_clicking():
            self.interval_spinbox.setEnabled(True)
            self.button_combo.setEnabled(True)
            self.max_clicks_spinbox.setEnabled(True)
            self.statusBar().showMessage('连点已停止', 2000)

    def toggle_clicking(self):
        if self.clicker.is_running:
            self.stop_clicking()
        else:
            self.start_clicking()

    # ------------------------------------------------ 状态更新
    def _on_status_update(self, status: str, count: int):
        self.signals.status_changed.emit(status, count)

    def update_status_display(self, status: str, count: int):
        text_map = {
            '运行中': '运行中',
            '已停止': '已停止',
            '已完成': '已完成',
        }
        self.status_label.setText(text_map.get(status, status))
        if status == '运行中':
            self.status_label.setStyleSheet('color: #7ef0a0;')
            self.state_dot.setStyleSheet('background: #48d17a; border-radius: 4px;')
            self.start_button.setEnabled(False)
            self.stop_button.setEnabled(True)
        elif status == '已停止':
            self.status_label.setStyleSheet('color: rgba(255, 255, 255, 62%);')
            self.state_dot.setStyleSheet('background: rgba(255, 255, 255, 28%); border-radius: 4px;')
            self.start_button.setEnabled(True)
            self.stop_button.setEnabled(False)
        elif status == '已完成':
            self.status_label.setStyleSheet('color: #a8baff;')
            self.state_dot.setStyleSheet('background: #a8baff; border-radius: 4px;')
            self.start_button.setEnabled(True)
            self.stop_button.setEnabled(False)
        self.count_label.setText(f'已点击 {count} 次')
        self.statusBar().showMessage(f'{status} · 已点击 {count} 次')

    # ------------------------------------------------ 托盘 / 关闭
    def setup_tray(self):
        if not QSystemTrayIcon.isSystemTrayAvailable():
            return
        self.tray_icon = QSystemTrayIcon(self)
        self.tray_icon.setToolTip('鼠标连点器')
        icon_path = get_icon_path()
        if icon_path:
            self.tray_icon.setIcon(QIcon(icon_path))
        tray_menu = QMenu()
        show_action = QAction('显示窗口', self)
        show_action.triggered.connect(self.show)
        tray_menu.addAction(show_action)
        quit_action = QAction('退出', self)
        quit_action.triggered.connect(self.close)
        tray_menu.addAction(quit_action)
        self.tray_icon.setContextMenu(tray_menu)
        self.tray_icon.show()
        self.tray_icon.activated.connect(self._tray_activated)

    def _tray_activated(self, reason):
        if reason == QSystemTrayIcon.DoubleClick:
            self.show()

    def closeEvent(self, event):
        if self.clicker.is_running:
            reply = QMessageBox.question(
                self, '确认退出', '连点正在进行中，确定要退出吗？',
                QMessageBox.Yes | QMessageBox.No, QMessageBox.No,
            )
            if reply != QMessageBox.Yes:
                event.ignore()
                return
            self.clicker.stop_clicking()

        self.hotkey_manager.stop()
        self.config.save_window_geometry(
            self.x(), self.y(), self.width(), self.height()
        )
        event.accept()


def main():
    # 在 QApplication 创建之前设置全局默认区域
    # 强制 C locale，避免中文系统下 SpinBox 渲染成全角数字
    QLocale.setDefault(QLocale(QLocale.C))
    app = QApplication(sys.argv)
    icon_path = get_icon_path()
    if icon_path:
        app.setWindowIcon(QIcon(icon_path))
    if not QSystemTrayIcon.isSystemTrayAvailable():
        QMessageBox.critical(None, '系统托盘', '系统托盘不可用，某些功能可能无法使用。')
    window = ClickerGUI()
    window.show()
    sys.exit(app.exec_())


if __name__ == '__main__':
    main()
