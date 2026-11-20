"""
内存清理 · GUI

外观对齐清砚启动器「夜幕」主题：深色渐变玻璃、18px 圆角、
同一套文字层级与强调色。窗口无边框，标题栏自绘可拖动。

交互约定：
- 关闭按钮 = 隐藏到系统托盘，进程继续常驻（定时清理依赖它）
- 托盘左键单击打开界面；右键菜单提供立即清理 / 打开界面 / 暂停继续定时 / 退出
- 界面与托盘共用 data/last-result.json，静默清理的结果也能在这里查到
"""

import ctypes
import datetime
import os
import sys

# 修复 PyQt5 平台插件路径问题（共享 Python 运行时环境）
if hasattr(sys, 'frozen'):
    os.environ['QT_PLUGIN_PATH'] = os.path.join(sys._MEIPASS, 'PyQt5', 'Qt5', 'plugins')
else:
    try:
        import PyQt5

        _pyqt5_path = os.path.dirname(PyQt5.__file__)
        _qt_plugin_path = os.path.join(_pyqt5_path, 'Qt5', 'plugins')
        if os.path.exists(_qt_plugin_path):
            os.environ['QT_PLUGIN_PATH'] = _qt_plugin_path
    except Exception:
        pass

from PyQt5.QtCore import QFileSystemWatcher, QPointF, QRectF, Qt, QThread, QTimer, pyqtSignal
from PyQt5.QtGui import QColor, QIcon, QLinearGradient, QPainter, QPainterPath, QPen, QRadialGradient
from PyQt5.QtNetwork import QLocalServer, QLocalSocket
from PyQt5.QtWidgets import (
    QAbstractSpinBox,
    QApplication,
    QButtonGroup,
    QComboBox,
    QFrame,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QMenu,
    QMessageBox,
    QProgressBar,
    QPushButton,
    QScrollArea,
    QSpinBox,
    QSystemTrayIcon,
    QVBoxLayout,
    QWidget,
)

import memory_cleaner
import store

APP_DIR = os.path.dirname(os.path.abspath(__file__))
SCRIPT_PATH = os.path.join(APP_DIR, 'main.py')
ICON_PATH = os.path.join(APP_DIR, 'build', 'icon.png')
SERVER_NAME = 'QingYan.MemClean'

STATUS_TEXT = {
    'pending': '待清理',
    'running': '清理中…',
    'done': '已完成',
    'partial': '部分完成',
    'excluded': '未启用',
    'skipped': '已跳过',
    'failed': '失败',
}

STATUS_COLOR = {
    'pending': 'rgba(255, 255, 255, 44%)',
    'running': 'rgba(168, 186, 255, 94%)',
    'done': '#7ee0a0',
    'partial': '#ffc46b',
    'excluded': 'rgba(255, 255, 255, 30%)',
    'skipped': '#ffc46b',
    'failed': '#ff9d9d',
}

# 定时清理预设（分钟；None 表示自定义）
INTERVAL_PRESETS = (
    (0, '关闭'),
    (30, '每 30 分钟'),
    (60, '每 1 小时'),
    (120, '每 2 小时'),
    (360, '每 6 小时'),
    (None, '自定义…'),
)

# ---------------------------------------------------------------------------
# 外观主题 —— 对齐启动器「夜幕」色板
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

QLabel#availValue {
    font-size: 30px;
    font-weight: 600;
    color: #ffffff;
}

QLabel#availCaption {
    font-size: 11.5px;
    color: rgba(255, 255, 255, 44%);
}

QLabel#metaText {
    font-size: 11.5px;
    color: rgba(255, 255, 255, 44%);
}

QLabel#hint {
    font-size: 11px;
    color: rgba(255, 255, 255, 44%);
}

QLabel#rowTitle {
    font-size: 12.5px;
    font-weight: 600;
    color: rgba(255, 255, 255, 88%);
}

QLabel#rowLabel {
    font-size: 12.5px;
    color: rgba(255, 255, 255, 62%);
}

QLabel#rowHint {
    font-size: 11px;
    color: rgba(255, 255, 255, 44%);
}

QLabel#resultTitle {
    font-size: 21px;
    font-weight: 600;
    color: #ffffff;
}

QLabel#resultSub {
    font-size: 11.5px;
    color: rgba(255, 255, 255, 52%);
}

QLabel#footer {
    font-size: 10.5px;
    color: rgba(255, 255, 255, 30%);
}

QFrame#card {
    background: rgba(255, 255, 255, 3%);
    border: 1px solid rgba(255, 255, 255, 8%);
    border-radius: 16px;
}

QFrame#resultCard {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1,
                stop:0 rgba(126, 224, 160, 12%), stop:1 rgba(126, 224, 160, 4%));
    border: 1px solid rgba(126, 224, 160, 26%);
    border-radius: 16px;
}

QFrame#adminCard {
    background: rgba(255, 178, 92, 7%);
    border: 1px solid rgba(255, 178, 92, 22%);
    border-radius: 12px;
}

QFrame#row {
    border-bottom: 1px solid rgba(255, 255, 255, 5%);
}

QFrame#rowLast {
    border-bottom: none;
}

QPushButton {
    min-height: 30px;
    padding: 0 14px;
    border-radius: 9px;
    border: 1px solid rgba(255, 255, 255, 10%);
    background: rgba(255, 255, 255, 5%);
    color: rgba(255, 255, 255, 70%);
    font-size: 12px;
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

QPushButton#depthOption {
    min-height: 30px;
    padding: 0 18px;
    border-radius: 9px;
    border: 1px solid rgba(255, 255, 255, 8%);
    background: rgba(255, 255, 255, 4%);
    color: rgba(255, 255, 255, 58%);
    font-size: 12.5px;
}

QPushButton#depthOption:hover {
    background: rgba(255, 255, 255, 8%);
    color: rgba(255, 255, 255, 88%);
}

QPushButton#depthOption:checked {
    border-color: rgba(168, 186, 255, 42%);
    background: rgba(168, 186, 255, 18%);
    color: #ffffff;
    font-weight: 600;
}

QPushButton#primary {
    min-height: 46px;
    border-radius: 13px;
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #e7e8ee);
    border: 1px solid rgba(255, 255, 255, 55%);
    color: #14161b;
    font-size: 14.5px;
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
    color: rgba(255, 255, 255, 40%);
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

QPushButton#winClose {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ff6d63, stop:1 #f0524b);
}

QPushButton#winClose:hover {
    background: #ff8379;
}

QProgressBar#memoryBar, QProgressBar#stepBar {
    border: none;
    background: rgba(255, 255, 255, 7%);
    border-radius: 3px;
}

QProgressBar#memoryBar::chunk {
    border-radius: 3px;
    background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 rgba(168, 186, 255, 210), stop:1 rgba(122, 148, 255, 190));
}

QProgressBar#stepBar::chunk {
    border-radius: 2px;
    background: rgba(168, 186, 255, 210);
}

QComboBox, QSpinBox {
    min-height: 30px;
    padding: 0 9px;
    border-radius: 9px;
    border: 1px solid rgba(255, 255, 255, 8%);
    background: rgba(255, 255, 255, 4%);
    color: rgba(255, 255, 255, 94%);
    selection-background-color: rgba(168, 186, 255, 45%);
    selection-color: #ffffff;
}

QComboBox:hover, QSpinBox:hover {
    background: rgba(255, 255, 255, 6%);
}

QComboBox:focus, QSpinBox:focus {
    border-color: rgba(255, 255, 255, 20%);
    background: rgba(255, 255, 255, 9%);
}

QComboBox QLineEdit, QSpinBox QLineEdit {
    background: transparent;
    border: none;
    padding: 0;
    color: rgba(255, 255, 255, 94%);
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

QMenu {
    background: #16181f;
    border: 1px solid rgba(255, 255, 255, 12%);
    border-radius: 10px;
    padding: 6px;
    color: rgba(255, 255, 255, 88%);
}

QMenu::item {
    padding: 7px 24px 7px 14px;
    border-radius: 7px;
    font-size: 12.5px;
}

QMenu::item:selected {
    background: rgba(255, 255, 255, 12%);
    color: #ffffff;
}

QMenu::item:disabled {
    color: rgba(255, 255, 255, 30%);
}

QMenu::separator {
    height: 1px;
    background: rgba(255, 255, 255, 8%);
    margin: 5px 8px;
}

QScrollArea {
    background: transparent;
    border: none;
}

QScrollBar:vertical {
    background: transparent;
    width: 8px;
    margin: 2px;
}

QScrollBar::handle:vertical {
    background: rgba(255, 255, 255, 13%);
    border-radius: 4px;
    min-height: 28px;
}

QScrollBar::handle:vertical:hover {
    background: rgba(255, 255, 255, 22%);
}

QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {
    height: 0;
}

QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
    background: transparent;
}
"""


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

        mark = QLabel('存')
        mark.setObjectName('brandMark')
        mark.setFixedSize(30, 30)
        mark.setAlignment(Qt.AlignCenter)
        layout.addWidget(mark)

        text = QVBoxLayout()
        text.setContentsMargins(0, 0, 0, 0)
        text.setSpacing(0)
        name = QLabel('内存清理')
        name.setObjectName('brandName')
        sub = QLabel('MEMORY CLEANER')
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
        self.min_btn.setToolTip('最小化到托盘')
        self.min_btn.setCursor(Qt.PointingHandCursor)
        self.min_btn.clicked.connect(window.showMinimized)
        ctrl_layout.addWidget(self.min_btn)

        self.close_btn = QPushButton()
        self.close_btn.setObjectName('winClose')
        self.close_btn.setToolTip('关闭到托盘')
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


class CleanWorker(QThread):
    """在后台线程跑清理，避免界面卡顿"""

    stepStarted = pyqtSignal(int)
    stepFinished = pyqtSignal(int, str, str)
    allFinished = pyqtSignal(object)

    def __init__(self, depth, parent=None):
        super().__init__(parent)
        self._depth = depth

    def run(self):
        result = memory_cleaner.run_cleanup(
            on_step_start=lambda index: self.stepStarted.emit(index),
            on_step_result=lambda index, status, message: self.stepFinished.emit(index, status, message),
            depth=self._depth,
        )
        self.allFinished.emit(result)


class MemoryWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self._worker = None
        self._rows = []
        self._admin = memory_cleaner.is_admin()
        self._quitting = False
        self._tray_hint_shown = False
        self._tray_available = QSystemTrayIcon.isSystemTrayAvailable()
        self._loading_config = False
        self._last_minutes = None
        self._last_result = None
        self._displayed_at = None
        self._run_mode = 'manual'
        self._server = None
        self._depth = store.load_config()['depth']

        self._schedule_timer = QTimer(self)
        self._schedule_timer.timeout.connect(self.on_schedule_tick)

        self.init_ui()
        self.setup_tray()
        self.setup_watcher()
        self.load_config_into_ui()

        for index, step in enumerate(memory_cleaner.STEPS):
            self.set_row_hint(index, step['hint'])

        if self._admin:
            self.admin_card.hide()
        self.footer.setText(
            '管理员权限 · 全部清理项可执行；不会结束任何进程'
            if self._admin
            else '普通用户权限 · 系统级清理项将跳过；不会结束任何进程'
        )

        self.restore_last_result()
        self.refresh_memory()
        self.update_depth_ui()

    # ------------------------------------------------------------------ UI
    def init_ui(self):
        self.setWindowTitle('内存清理')
        self.setWindowFlags(Qt.FramelessWindowHint | Qt.Window)
        self.setAttribute(Qt.WA_TranslucentBackground, True)
        self.resize(580, 812)
        self.setMinimumSize(540, 750)

        if os.path.exists(ICON_PATH):
            self.setWindowIcon(QIcon(ICON_PATH))

        root = QWidget()
        self.setCentralWidget(root)
        outer = QVBoxLayout(root)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        outer.addWidget(TitleBar(self))

        # 内容可滚动：内容较长或屏幕较矮时不会被裁掉
        self.scroll = QScrollArea()
        self.scroll.setWidgetResizable(True)
        self.scroll.setFrameShape(QFrame.NoFrame)
        self.scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        # 滚动区视口默认用系统底色铺白；必须在 setWidget 之后再关掉自动填充，
        # 否则 QScrollArea 会重新打开它。样式规则只命中视口自身，避免级联覆盖子控件。
        body = QWidget()
        self.scroll.setWidget(body)
        viewport = self.scroll.viewport()
        viewport.setObjectName('contentViewport')
        for widget in (viewport, body):
            widget.setAutoFillBackground(False)
            widget.setAttribute(Qt.WA_NoSystemBackground, True)
        viewport.setStyleSheet('#contentViewport { background: transparent; }')
        outer.addWidget(self.scroll, 1)

        body_layout = QVBoxLayout(body)
        body_layout.setContentsMargins(22, 4, 22, 10)
        body_layout.setSpacing(11)

        # 标题
        header = QVBoxLayout()
        header.setContentsMargins(0, 0, 0, 2)
        header.setSpacing(3)
        title = QLabel('一键清理运行内存')
        title.setObjectName('pageTitle')
        subtitle = QLabel('修剪进程工作集 · 收回系统缓存与待机内存')
        subtitle.setObjectName('pageSubtitle')
        header.addWidget(title)
        header.addWidget(subtitle)
        body_layout.addLayout(header)

        # 内存概览
        stat_card = QFrame()
        stat_card.setObjectName('card')
        stat_layout = QVBoxLayout(stat_card)
        stat_layout.setContentsMargins(18, 14, 18, 15)
        stat_layout.setSpacing(10)

        stat_top = QHBoxLayout()
        stat_top.setContentsMargins(0, 0, 0, 0)
        stat_top.setSpacing(12)

        avail_box = QVBoxLayout()
        avail_box.setContentsMargins(0, 0, 0, 0)
        avail_box.setSpacing(2)
        caption = QLabel('当前可用内存')
        caption.setObjectName('availCaption')
        self.avail_value = QLabel('--')
        self.avail_value.setObjectName('availValue')
        avail_box.addWidget(caption)
        avail_box.addWidget(self.avail_value)
        stat_top.addLayout(avail_box)
        stat_top.addStretch(1)

        meta_box = QVBoxLayout()
        meta_box.setContentsMargins(0, 0, 0, 0)
        meta_box.setSpacing(3)
        self.total_label = QLabel('总内存 --')
        self.total_label.setObjectName('metaText')
        self.total_label.setAlignment(Qt.AlignRight)
        self.load_label = QLabel('占用 --')
        self.load_label.setObjectName('metaText')
        self.load_label.setAlignment(Qt.AlignRight)
        meta_box.addStretch(1)
        meta_box.addWidget(self.total_label)
        meta_box.addWidget(self.load_label)
        stat_top.addLayout(meta_box)
        stat_layout.addLayout(stat_top)

        self.memory_bar = QProgressBar()
        self.memory_bar.setObjectName('memoryBar')
        self.memory_bar.setTextVisible(False)
        self.memory_bar.setRange(0, 100)
        self.memory_bar.setFixedHeight(6)
        stat_layout.addWidget(self.memory_bar)
        body_layout.addWidget(stat_card)

        # 清理力度：轻度 / 深度二选一
        depth_card = QFrame()
        depth_card.setObjectName('card')
        depth_layout = QVBoxLayout(depth_card)
        depth_layout.setContentsMargins(18, 12, 18, 12)
        depth_layout.setSpacing(8)

        depth_row = QHBoxLayout()
        depth_row.setContentsMargins(0, 0, 0, 0)
        depth_row.setSpacing(8)
        depth_label = QLabel('清理力度')
        depth_label.setObjectName('rowLabel')
        depth_row.addWidget(depth_label, 0)
        depth_row.addSpacing(2)

        self.depth_group = QButtonGroup(self)
        self.depth_group.setExclusive(True)
        self.depth_light = QPushButton('轻度')
        self.depth_deep = QPushButton('深度')
        for button in (self.depth_light, self.depth_deep):
            button.setObjectName('depthOption')
            button.setCheckable(True)
            button.setCursor(Qt.PointingHandCursor)
            self.depth_group.addButton(button)
            depth_row.addWidget(button, 0)
        self.depth_light.clicked.connect(lambda: self.set_depth('light'))
        self.depth_deep.clicked.connect(lambda: self.set_depth('deep'))
        self.depth_light.setChecked(self._depth == 'light')
        self.depth_deep.setChecked(self._depth == 'deep')

        depth_row.addStretch(1)
        depth_layout.addLayout(depth_row)

        self.depth_hint = QLabel('')
        self.depth_hint.setObjectName('hint')
        self.depth_hint.setWordWrap(True)
        depth_layout.addWidget(self.depth_hint)
        body_layout.addWidget(depth_card)

        # 主操作按钮
        self.clean_btn = QPushButton('立即清理')
        self.clean_btn.setObjectName('primary')
        self.clean_btn.setCursor(Qt.PointingHandCursor)
        self.clean_btn.clicked.connect(lambda: self.start_clean('manual'))
        body_layout.addWidget(self.clean_btn)

        # 进度区
        progress_box = QVBoxLayout()
        progress_box.setContentsMargins(2, 0, 2, 0)
        progress_box.setSpacing(6)
        self.progress_label = QLabel('准备就绪，点击按钮开始')
        self.progress_label.setObjectName('hint')
        progress_box.addWidget(self.progress_label)
        self.step_bar = QProgressBar()
        self.step_bar.setObjectName('stepBar')
        self.step_bar.setTextVisible(False)
        self.step_bar.setRange(0, len(memory_cleaner.STEPS))
        self.step_bar.setValue(0)
        self.step_bar.setFixedHeight(4)
        progress_box.addWidget(self.step_bar)
        body_layout.addLayout(progress_box)

        # 结果卡片（最近一次清理）
        self.result_card = QFrame()
        self.result_card.setObjectName('resultCard')
        result_layout = QVBoxLayout(self.result_card)
        result_layout.setContentsMargins(18, 13, 18, 13)
        result_layout.setSpacing(3)
        self.result_title = QLabel('已释放 --')
        self.result_title.setObjectName('resultTitle')
        self.result_sub = QLabel('')
        self.result_sub.setObjectName('resultSub')
        result_layout.addWidget(self.result_title)
        result_layout.addWidget(self.result_sub)
        self.result_card.hide()
        body_layout.addWidget(self.result_card)

        # 清理项列表
        list_card = QFrame()
        list_card.setObjectName('card')
        list_layout = QVBoxLayout(list_card)
        list_layout.setContentsMargins(18, 12, 18, 12)
        list_layout.setSpacing(0)

        list_title = QLabel('清理项')
        list_title.setObjectName('rowTitle')
        list_layout.addWidget(list_title)
        list_layout.addSpacing(4)

        for index, step in enumerate(memory_cleaner.STEPS):
            row = QFrame()
            row.setObjectName('rowLast' if index == len(memory_cleaner.STEPS) - 1 else 'row')
            row_layout = QHBoxLayout(row)
            row_layout.setContentsMargins(0, 8, 0, 8)
            row_layout.setSpacing(12)

            text_box = QVBoxLayout()
            text_box.setContentsMargins(0, 0, 0, 0)
            text_box.setSpacing(2)
            name = QLabel(step['title'])
            name.setObjectName('rowTitle')
            hint = QLabel(step['hint'])
            hint.setObjectName('rowHint')
            hint.setWordWrap(True)
            text_box.addWidget(name)
            text_box.addWidget(hint)
            row_layout.addLayout(text_box, 1)

            status = QLabel(STATUS_TEXT['pending'])
            status.setAlignment(Qt.AlignRight | Qt.AlignVCenter)
            status.setMinimumWidth(56)
            status.setStyleSheet('font-size: 11.5px; color: %s;' % STATUS_COLOR['pending'])
            row_layout.addWidget(status, 0)

            list_layout.addWidget(row)
            self._rows.append({'hint': hint, 'status': status})

        # 定时清理放在清理项之前，设置项不用滚动就能看到；清理明细随后滚动查看

        # 定时清理
        schedule_card = QFrame()
        schedule_card.setObjectName('card')
        schedule_layout = QVBoxLayout(schedule_card)
        schedule_layout.setContentsMargins(18, 12, 18, 13)
        schedule_layout.setSpacing(8)

        schedule_head = QHBoxLayout()
        schedule_head.setContentsMargins(0, 0, 0, 0)
        schedule_head.setSpacing(10)
        schedule_title = QLabel('定时清理')
        schedule_title.setObjectName('rowTitle')
        self.schedule_status = QLabel('已关闭')
        self.schedule_status.setObjectName('hint')
        self.schedule_status.setAlignment(Qt.AlignRight | Qt.AlignVCenter)
        schedule_head.addWidget(schedule_title, 0)
        schedule_head.addStretch(1)
        schedule_head.addWidget(self.schedule_status, 0)
        schedule_layout.addLayout(schedule_head)

        schedule_row = QHBoxLayout()
        schedule_row.setContentsMargins(0, 0, 0, 0)
        schedule_row.setSpacing(9)
        interval_label = QLabel('清理间隔')
        interval_label.setObjectName('rowLabel')
        self.interval_combo = QComboBox()
        self.interval_combo.setCursor(Qt.PointingHandCursor)
        for _minutes, text in INTERVAL_PRESETS:
            self.interval_combo.addItem(text)
        self.interval_combo.setFixedWidth(128)
        self.interval_combo.currentIndexChanged.connect(self.on_interval_changed)

        self.custom_spin = QSpinBox()
        self.custom_spin.setRange(5, 1440)
        self.custom_spin.setSingleStep(5)
        self.custom_spin.setValue(store.DEFAULT_INTERVAL)
        self.custom_spin.setSuffix(' 分钟')
        self.custom_spin.setFixedWidth(100)
        self.custom_spin.setButtonSymbols(QAbstractSpinBox.NoButtons)
        self.custom_spin.valueChanged.connect(self.on_custom_minutes_changed)

        schedule_row.addWidget(interval_label, 0)
        schedule_row.addWidget(self.interval_combo, 0)
        schedule_row.addWidget(self.custom_spin, 0)
        schedule_row.addStretch(1)
        schedule_layout.addLayout(schedule_row)

        schedule_hint = QLabel('由常驻托盘的进程按间隔执行，关闭窗口后仍然生效')
        schedule_hint.setObjectName('hint')
        schedule_hint.setWordWrap(True)
        schedule_layout.addWidget(schedule_hint)
        body_layout.addWidget(schedule_card)
        body_layout.addWidget(list_card)

        # 未提权提示
        self.admin_card = QFrame()
        self.admin_card.setObjectName('adminCard')
        admin_layout = QHBoxLayout(self.admin_card)
        admin_layout.setContentsMargins(14, 10, 12, 10)
        admin_layout.setSpacing(10)
        admin_text = QLabel('系统级清理项需要管理员权限，当前会自动跳过。')
        admin_text.setObjectName('hint')
        admin_text.setWordWrap(True)
        admin_layout.addWidget(admin_text, 1)
        self.admin_btn = QPushButton('以管理员身份重启')
        self.admin_btn.setCursor(Qt.PointingHandCursor)
        self.admin_btn.clicked.connect(self.relaunch_as_admin)
        admin_layout.addWidget(self.admin_btn, 0)
        body_layout.addWidget(self.admin_card)

        body_layout.addStretch(1)

        # 固定底栏（不随内容滚动）
        footer_bar = QWidget()
        footer_layout = QHBoxLayout(footer_bar)
        footer_layout.setContentsMargins(24, 0, 24, 12)
        footer_layout.setSpacing(0)
        self.footer = QLabel('')
        self.footer.setObjectName('footer')
        footer_layout.addWidget(self.footer)
        outer.addWidget(footer_bar)

    # ------------------------------------------------------------------ 托盘
    def setup_tray(self):
        icon = QIcon(ICON_PATH) if os.path.exists(ICON_PATH) else self.windowIcon()
        self.tray = QSystemTrayIcon(icon, self)
        self.tray.setToolTip('内存清理')

        menu = QMenu()
        self.tray_open = menu.addAction('打开界面')
        self.tray_open.triggered.connect(self.show_window)
        self.tray_clean = menu.addAction('立即清理（轻度）')
        self.tray_clean.triggered.connect(lambda: self.start_clean('tray'))
        self.tray_depth = menu.addAction('深度清理模式（可能短暂变慢）')
        self.tray_depth.setCheckable(True)
        self.tray_depth.toggled.connect(self.on_tray_depth_toggled)
        menu.addSeparator()
        self.tray_toggle = menu.addAction('暂停定时清理')
        self.tray_toggle.triggered.connect(self.toggle_schedule)
        menu.addSeparator()
        self.tray_quit = menu.addAction('退出')
        self.tray_quit.triggered.connect(self.quit_app)

        self._tray_menu = menu
        self.tray.setContextMenu(menu)
        self.tray.activated.connect(self.on_tray_activated)
        if self._tray_available:
            self.tray.show()

    def on_tray_activated(self, reason):
        if reason in (QSystemTrayIcon.Trigger, QSystemTrayIcon.DoubleClick):
            self.show_window()

    def show_window(self):
        if self.isMinimized():
            self.showNormal()
        else:
            self.show()
        self.raise_()
        self.activateWindow()

    def set_depth(self, depth, save=True):
        depth = 'deep' if depth == 'deep' else 'light'
        if save and depth != store.load_config()['depth']:
            store.save_config({'depth': depth})
        self._depth = depth
        self.update_depth_ui()

    def on_tray_depth_toggled(self, checked):
        self.set_depth('deep' if checked else 'light')

    def update_depth_ui(self):
        deep = self._depth == 'deep'
        self.depth_light.setChecked(not deep)
        self.depth_deep.setChecked(deep)

        if deep:
            self.depth_hint.setText(
                '深度：包含进程工作集、系统工作集、文件缓存、已修改页面、待机列表共 5 项，'
                '清理后短时间内系统可能变慢，建议手动触发。'
            )
            self.depth_hint.setStyleSheet('color: #ffc46b;')
        else:
            self.depth_hint.setText('轻度：只修剪各进程工作集，不执行系统级清理，清理后不易卡顿。')
            self.depth_hint.setStyleSheet('')

        if self.clean_btn.text() != '正在清理…':
            self.clean_btn.setText('立即深度清理' if deep else '立即清理')
        self.tray_clean.setText('立即清理（深度）' if deep else '立即清理（轻度）')
        self.tray_depth.blockSignals(True)
        self.tray_depth.setChecked(deep)
        self.tray_depth.blockSignals(False)
        self.update_tray_tooltip()

    def update_tray_tooltip(self):
        if not self._tray_available:
            return
        parts = ['内存清理', '深度模式' if self._depth == 'deep' else '轻度模式']
        if self._last_result:
            delta = int(self._last_result.get('delta') or 0)
            parts.append('上次释放 %s' % store.format_bytes(delta) if delta > 0 else '上次无明显变化')
        config = store.load_config()
        if config['enabled'] and config['intervalMinutes'] > 0:
            parts.append('每 %s' % store.format_minutes(config['intervalMinutes']))
        self.tray.setToolTip(' · '.join(parts))

    # ------------------------------------------------------------------ 定时
    def load_config_into_ui(self):
        config = store.load_config()
        minutes = config['intervalMinutes'] or store.DEFAULT_INTERVAL
        self._last_minutes = minutes

        index = 0
        if config['enabled'] or config['paused']:
            index = len(INTERVAL_PRESETS) - 1
            for preset_index, (preset_minutes, _text) in enumerate(INTERVAL_PRESETS):
                if preset_minutes == minutes:
                    index = preset_index
                    break

        self._loading_config = True
        self.interval_combo.setCurrentIndex(index)
        self.custom_spin.setValue(min(max(minutes, 5), 1440))
        self.custom_spin.setVisible(INTERVAL_PRESETS[index][0] is None)
        self._loading_config = False

        self.apply_schedule(restart=True)

    def on_interval_changed(self, index):
        if self._loading_config:
            return
        custom = INTERVAL_PRESETS[index][0] is None
        self.custom_spin.setVisible(custom)

        if index == 0:
            minutes = self._last_minutes or store.load_config()['intervalMinutes'] or store.DEFAULT_INTERVAL
            enabled = False
        elif custom:
            minutes = self.custom_spin.value()
            enabled = True
        else:
            minutes = INTERVAL_PRESETS[index][0]
            enabled = True

        if minutes:
            self._last_minutes = minutes
        store.save_config({'enabled': enabled, 'paused': False, 'intervalMinutes': minutes})
        self.apply_schedule(restart=True)

    def on_custom_minutes_changed(self, value):
        if self._loading_config:
            return
        if INTERVAL_PRESETS[self.interval_combo.currentIndex()][0] is not None:
            return
        self._last_minutes = int(value)
        store.save_config({'enabled': True, 'paused': False, 'intervalMinutes': int(value)})
        self.apply_schedule(restart=True)

    def apply_schedule(self, restart=False):
        config = store.load_config()
        minutes = config['intervalMinutes']
        enabled = config['enabled'] and minutes > 0

        if enabled:
            self._next_run_at = datetime.datetime.now() + datetime.timedelta(minutes=minutes)
            if restart:
                self._schedule_timer.start(minutes * 60 * 1000)
            self.schedule_status.setText(
                '每 %s · 下次 %s'
                % (store.format_minutes(minutes), self._next_run_at.strftime('%H:%M'))
            )
            self.tray_toggle.setText('暂停定时清理')
            self.tray_toggle.setEnabled(True)
        else:
            self._next_run_at = None
            self._schedule_timer.stop()
            if minutes <= 0 or not config.get('configured'):
                self.schedule_status.setText('已关闭')
            elif config.get('paused'):
                self.schedule_status.setText('已暂停 · 每 %s' % store.format_minutes(minutes))
            else:
                self.schedule_status.setText('已关闭')
            self.tray_toggle.setText('继续定时清理')
            self.tray_toggle.setEnabled(minutes > 0)

        self.update_tray_tooltip()

    def toggle_schedule(self):
        config = store.load_config()
        if config['enabled']:
            store.save_config({'enabled': False, 'paused': True})
        else:
            minutes = config['intervalMinutes'] or self._last_minutes or store.DEFAULT_INTERVAL
            store.save_config({'enabled': True, 'paused': False, 'intervalMinutes': minutes})
            self._sync_interval_widgets(minutes)
        self.apply_schedule(restart=True)

    def _sync_interval_widgets(self, minutes):
        index = len(INTERVAL_PRESETS) - 1
        for preset_index, (preset_minutes, _text) in enumerate(INTERVAL_PRESETS):
            if preset_minutes == minutes:
                index = preset_index
                break
        self._loading_config = True
        self.interval_combo.setCurrentIndex(index)
        self.custom_spin.setValue(min(max(minutes, 5), 1440))
        self.custom_spin.setVisible(INTERVAL_PRESETS[index][0] is None)
        self._loading_config = False

    def on_schedule_tick(self):
        if self._worker is not None and self._worker.isRunning():
            # 上一次还没结束就顺延一轮，避免并发清理
            self.apply_schedule(restart=True)
            return
        self.start_clean('scheduled')

    # ------------------------------------------------------------- 内存显示
    def refresh_memory(self):
        try:
            status = memory_cleaner.memory_status()
        except OSError:
            return
        self.avail_value.setText(store.format_bytes(status['available']))
        self.total_label.setText('总内存 %s' % store.format_bytes(status['total']))
        self.load_label.setText('占用 %d%%' % status['load'])
        self.memory_bar.setValue(max(0, min(100, status['load'])))

    def set_row_hint(self, index, text):
        self._rows[index]['hint'].setText(text)

    def set_row_status(self, index, status):
        label = self._rows[index]['status']
        label.setText(STATUS_TEXT.get(status, status))
        label.setStyleSheet('font-size: 11.5px; color: %s;' % STATUS_COLOR.get(status, STATUS_COLOR['pending']))

    # ------------------------------------------------------------------ 清理
    def start_clean(self, mode='manual'):
        if self._worker is not None and self._worker.isRunning():
            return False

        # 以持久化设置为准，定时 / 托盘 / 界面手动都走同一份力度
        depth = store.load_config()['depth']
        if depth != self._depth:
            self._depth = depth
            self.update_depth_ui()

        self._run_mode = mode
        self.clean_btn.setEnabled(False)
        self.clean_btn.setText('正在清理…')
        self.result_card.hide()
        self.step_bar.setValue(0)
        self.progress_label.setText('正在执行%s清理…' % ('深度' if depth == 'deep' else '轻度'))

        for index, step in enumerate(memory_cleaner.STEPS):
            self.set_row_status(index, 'pending')
            self.set_row_hint(index, step['hint'])

        self._worker = CleanWorker(depth, self)
        self._worker.stepStarted.connect(self.on_step_started)
        self._worker.stepFinished.connect(self.on_step_finished)
        self._worker.allFinished.connect(self.on_all_finished)
        self._worker.finished.connect(self.on_worker_finished)
        self._worker.start()
        return True

    def on_worker_finished(self):
        # QThread 真正结束后再释放引用，避免销毁仍在运行的线程
        self._worker = None
        self._run_mode = 'manual'

    def on_step_started(self, index):
        self.set_row_status(index, 'running')
        self.progress_label.setText('正在%s…' % memory_cleaner.STEPS[index]['title'])

    def on_step_finished(self, index, status, message):
        self.set_row_status(index, status)
        self.set_row_hint(index, message)
        self.step_bar.setValue(index + 1)

    def on_all_finished(self, result):
        mode = self._run_mode
        saved = store.save_result(result, mode)
        self._last_result = saved
        self._displayed_at = saved['at']

        counts = result['counts']
        self.step_bar.setValue(len(memory_cleaner.STEPS))
        self.avail_value.setText(store.format_bytes(result['after']))
        self.total_label.setText('总内存 %s' % store.format_bytes(result['total']))
        self.load_label.setText('占用 %d%%' % result['load'])
        self.memory_bar.setValue(max(0, min(100, result['load'])))

        delta = result['delta']
        depth_text = '深度' if result.get('depth') == 'deep' else '轻度'
        if delta > 0:
            self.result_title.setText('已释放 %s' % store.format_bytes(delta))
        else:
            self.result_title.setText('可用内存无明显变化')
        self.result_sub.setText(
            '%s清理 · 清理前 %s · 清理后 %s · 用时 %.1f 秒'
            % (
                depth_text,
                store.format_bytes(result['before']),
                store.format_bytes(result['after']),
                result['elapsed'],
            )
        )
        self.result_card.show()

        finished = counts.get('done', 0) + counts.get('partial', 0)
        summary = '%s清理完成 · 完成 %d 项' % (depth_text, finished)
        if counts.get('partial'):
            summary += '（部分完成 %d 项）' % counts['partial']
        if counts.get('excluded'):
            summary += ' · 深度项未启用 %d 项' % counts['excluded']
        summary += ' · 跳过 %d 项 · 失败 %d 项' % (counts.get('skipped', 0), counts.get('failed', 0))
        self.progress_label.setText(summary + '（详见下方每项状态）')

        self.clean_btn.setEnabled(True)
        self.clean_btn.setText('再次深度清理' if depth_text == '深度' else '再次清理')
        self.refresh_memory()
        self.apply_schedule(restart=True)

        # 定时 / 托盘触发的清理用非模态通知告知结果，不弹任何对话框
        if mode in ('scheduled', 'tray') and self._tray_available:
            title = '%s%s清理完成' % ('定时' if mode == 'scheduled' else '', depth_text)
            self.tray.showMessage(title, store.summary_text(saved), QSystemTrayIcon.Information, 4000)

    # ------------------------------------------------------------- 最近结果
    def restore_last_result(self):
        data = store.load_last_result()
        if not data:
            return
        self._last_result = data
        self._displayed_at = data.get('at')
        self.show_stored_result(data)

    def show_stored_result(self, data):
        delta = int(data.get('delta') or 0)
        depth = data.get('depth')
        if depth in ('light', 'deep'):
            prefix = '上次%s清理' % ('深度' if depth == 'deep' else '轻度')
        else:
            prefix = '上次清理'
        if delta > 0:
            self.result_title.setText('%s · 释放 %s' % (prefix, store.format_bytes(delta)))
        else:
            self.result_title.setText('%s · 可用内存无明显变化' % prefix)

        counts = data.get('counts') or {}
        self.result_sub.setText(
            '%s · 清理前 %s → %s · 跳过 %d 项 · 失败 %d 项'
            % (
                store.time_text(data.get('at')),
                store.format_bytes(data.get('before')),
                store.format_bytes(data.get('after')),
                counts.get('skipped', 0),
                counts.get('failed', 0),
            )
        )
        self.result_card.show()

    def setup_watcher(self):
        # 静默清理（启动器卡片）由另一个进程写结果，这里监听目录及时刷新
        try:
            os.makedirs(store.DATA_DIR, exist_ok=True)
        except OSError:
            return
        self._watcher = QFileSystemWatcher(self)
        self._watcher.addPath(store.DATA_DIR)
        self._watcher.directoryChanged.connect(self.on_data_dir_changed)
        self._reload_timer = QTimer(self)
        self._reload_timer.setSingleShot(True)
        self._reload_timer.setInterval(400)
        self._reload_timer.timeout.connect(self.reload_last_result)

    def on_data_dir_changed(self, _path):
        self._reload_timer.start()

    def reload_last_result(self):
        if self._worker is not None and self._worker.isRunning():
            return
        data = store.load_last_result()
        if not data or data.get('at') == self._displayed_at:
            return
        self._last_result = data
        self._displayed_at = data.get('at')
        self.show_stored_result(data)
        self.update_tray_tooltip()

    # --------------------------------------------------------------- 单实例
    def start_server(self):
        # 走到这里说明没有已存在的实例，可以安全清理残留管道
        QLocalServer.removeServer(SERVER_NAME)
        self._server = QLocalServer(self)
        if self._server.listen(SERVER_NAME):
            self._server.newConnection.connect(self.on_new_connection)

    def on_new_connection(self):
        while self._server is not None and self._server.hasPendingConnections():
            socket = self._server.nextPendingConnection()
            try:
                if socket.waitForReadyRead(300):
                    command = bytes(socket.readAll()).decode('utf-8', 'ignore').strip()
                    if command == 'show':
                        self.show_window()
            finally:
                socket.disconnectFromServer()

    # ------------------------------------------------------------------ 提权
    def relaunch_as_admin(self):
        exe = sys.executable
        params = '' if getattr(sys, 'frozen', False) else '"%s"' % SCRIPT_PATH
        try:
            result = ctypes.windll.shell32.ShellExecuteW(None, 'runas', exe, params, APP_DIR, 1)
        except Exception as exc:
            QMessageBox.warning(self, '提权失败', '无法以管理员身份启动：%s' % exc)
            return

        if result > 32:
            self._quitting = True
            QApplication.instance().quit()
        else:
            QMessageBox.warning(
                self,
                '已取消提权',
                '没有获得管理员权限，系统级清理项仍会被跳过。',
            )

    # ------------------------------------------------------------------ 退出
    def quit_app(self):
        self._quitting = True
        self._schedule_timer.stop()
        if self._tray_available:
            self.tray.hide()
        if self._worker is not None and self._worker.isRunning():
            # 清理动作不可中断，等这一轮结束后再退出
            self._worker.allFinished.connect(lambda _result: QApplication.quit())
            return
        QApplication.quit()

    def closeEvent(self, event):
        if self._quitting:
            event.accept()
            return
        if not self._tray_available:
            # 没有托盘可用时关闭即退出，避免留下看不见的进程
            self._quitting = True
            event.accept()
            QApplication.quit()
            return
        # 关闭 = 收到托盘，进程与定时任务继续运行
        event.ignore()
        self.hide()
        if not self._tray_hint_shown:
            self.tray.showMessage(
                '内存清理',
                '已最小化到托盘，定时清理继续在后台运行',
                QSystemTrayIcon.Information,
                3000,
            )
            self._tray_hint_shown = True

    # ------------------------------------------------------------------ 绘制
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


def notify_existing_instance():
    """已有界面进程时把「打开界面」指令发过去"""
    socket = QLocalSocket()
    socket.connectToServer(SERVER_NAME)
    if not socket.waitForConnected(300):
        return False
    socket.write(b'show')
    socket.flush()
    socket.waitForBytesWritten(300)
    socket.disconnectFromServer()
    return True


def run_ui():
    QApplication.setAttribute(Qt.AA_EnableHighDpiScaling, True)
    QApplication.setAttribute(Qt.AA_UseHighDpiPixmaps, True)
    app = QApplication(sys.argv)
    app.setApplicationName('内存清理')
    # 关闭窗口只是隐藏到托盘，不能因此退出进程
    app.setQuitOnLastWindowClosed(False)
    app.setStyleSheet(THEME_QSS)

    if notify_existing_instance():
        return

    window = MemoryWindow()
    window.start_server()
    window.show()
    sys.exit(app.exec_())


if __name__ == '__main__':
    run_ui()
