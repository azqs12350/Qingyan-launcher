"""
系统优化 · GUI

外观对齐清砚启动器「夜幕」主题：customtkinter + qingyan_theme.json，
深色背景、无边框自绘标题栏、14px 圆角卡片、#A8BAFF 强调色。
"""

import datetime
import os
import sys
import threading

# customtkinter 的 high dpi + 深色外观全局设置，必须在 import 之后立即执行
import customtkinter as ctk

APP_DIR = os.path.dirname(os.path.abspath(__file__))
THEME_FILE = os.path.join(APP_DIR, 'qingyan_theme.json')
ctk.set_appearance_mode('dark')
if os.path.exists(THEME_FILE):
    ctk.set_default_color_theme(THEME_FILE)

import optimizer


# -------------------------------------------------------------- 颜色常量（和主题 JSON 同步）
COLOR_BG       = '#121419'
COLOR_SURFACE  = '#1A1C23'
COLOR_SURFACE2 = '#1F2129'
COLOR_BORDER   = '#262933'
COLOR_TEXT     = '#F0F1F5'
COLOR_TEXT_2   = '#A3A7B3'
COLOR_TEXT_3   = '#70747F'
COLOR_ACCENT   = '#A8BAFF'
COLOR_OK       = '#7ee0a0'
COLOR_WARN     = '#ffc46b'
COLOR_FAIL     = '#ff9d9d'

ADMIN_BADGE_OK = '✓ 已获取管理员权限'
ADMIN_BADGE_NO = '✗ 未获取（需管理员才能修改 HKLM / sc）'


class OptimizeApp(ctk.CTk):
    def __init__(self):
        super().__init__()

        self._running = False
        self._selected: dict[str, ctk.BooleanVar] = {}
        # 预装推广应用勾选：默认全选
        self._bloat_selection = [item['id'] for item in optimizer.BLOATWARE_CATALOG]
        self._bloat_vars: dict[str, ctk.BooleanVar] = {}
        self._param_vars = {
            'pagefile_drive':      ctk.StringVar(value='D'),
            'pagefile_initial':    ctk.StringVar(value='4096'),
            'pagefile_max':        ctk.StringVar(value='8192'),
            'migrate_target':      ctk.StringVar(value=r'D:\用户文件夹'),
        }

        self.title('清砚 · 系统优化')
        self.geometry('880x720')
        self.minsize(780, 620)
        self.configure(fg_color=COLOR_BG)

        # 标准系统窗口（和 Dedupe 一致），任务栏/Alt+Tab 正常显示
        self._center_window(880, 720)

        self._build_body()
        self._update_admin_badge()

    def _center_window(self, w, h):
        self.update_idletasks()
        sw = self.winfo_screenwidth()
        sh = self.winfo_screenheight()
        x = (sw - w) // 2
        y = (sh - h) // 2
        self.geometry(f'{w}x{h}+{x}+{y}')

    def _build_body(self):
        body = ctk.CTkFrame(self, fg_color=COLOR_BG, corner_radius=0)
        body.pack(side='top', fill='both', expand=True, padx=14, pady=(10, 10))

        body.grid_columnconfigure(0, weight=3, uniform='col')
        body.grid_columnconfigure(1, weight=2, uniform='col')
        body.grid_rowconfigure(0, weight=1)
        body.grid_rowconfigure(1, weight=1)

        # 左上：模块勾选
        self._build_modules_panel(body, row=0, col=0, sticky='nsew',
                                  padx=(0, 7), pady=(0, 7))

        # 右上：参数 + 状态
        self._build_params_panel(body, row=0, col=1, sticky='nsew',
                                 padx=(7, 0), pady=(0, 7))

        # 左下：日志
        self._build_log_panel(body, row=1, col=0, colspan=2, sticky='nsew',
                              padx=(0, 0), pady=(7, 0))

    def _build_modules_panel(self, parent, row, col, sticky, padx, pady, colspan=1):
        card = ctk.CTkFrame(parent, fg_color=COLOR_SURFACE, corner_radius=14,
                            border_width=1, border_color=COLOR_BORDER)
        card.grid(row=row, column=col, columnspan=colspan, sticky=sticky,
                  padx=padx, pady=pady)

        header = ctk.CTkFrame(card, fg_color='transparent')
        header.pack(fill='x', padx=16, pady=(14, 6))

        ctk.CTkLabel(header, text='优化模块', font=ctk.CTkFont(size=13, weight='bold'),
                     text_color=COLOR_TEXT).pack(side='left')

        sel_all = ctk.CTkButton(header, text='全选', width=48, height=26, corner_radius=8,
                                fg_color='transparent', hover_color=COLOR_SURFACE2,
                                text_color=COLOR_TEXT_2, font=ctk.CTkFont(size=12),
                                command=self._select_all)
        sel_all.pack(side='right', padx=(8, 0))

        sel_none = ctk.CTkButton(header, text='清空', width=48, height=26, corner_radius=8,
                                 fg_color='transparent', hover_color=COLOR_SURFACE2,
                                 text_color=COLOR_TEXT_2, font=ctk.CTkFont(size=12),
                                 command=self._select_none)
        sel_none.pack(side='right')

        # 滚动区放 checkbox
        scroll = ctk.CTkScrollableFrame(card, fg_color='transparent', corner_radius=0,
                                        border_width=0, scrollbar_button_color=COLOR_BORDER)
        scroll.pack(fill='both', expand=True, padx=10, pady=(0, 14))

        for mod in optimizer.MODULE_DEFS:
            var = ctk.BooleanVar(value=mod['id'] in ('explorer', 'taskbar', 'taskbar_always_combined',
                                                     'privacy', 'performance', 'restart_explorer',
                                                     'no_reboot', 'firewall', 'pagefile',
                                                     'hide_extensions'))
            self._selected[mod['id']] = var

            row_frame = ctk.CTkFrame(scroll, fg_color='transparent', corner_radius=0)
            row_frame.pack(fill='x', padx=8, pady=2)

            cb = ctk.CTkCheckBox(row_frame, variable=var, text='', width=24, height=24,
                                 checkbox_width=20, checkbox_height=20, border_width=2,
                                 corner_radius=6, fg_color=COLOR_ACCENT,
                                 border_color=COLOR_TEXT_3, hover_color='#8FA6FF')
            cb.pack(side='left', padx=(4, 10), pady=4)

            title_text = mod['title']
            if mod.get('admin_required'):
                title_text += '  [需管理员]'

            title_label = ctk.CTkLabel(row_frame, text=title_text,
                                       font=ctk.CTkFont(size=13, weight='bold'),
                                       text_color=COLOR_TEXT if not mod.get('admin_required') else COLOR_WARN)
            title_label.pack(side='left')

            desc_label = ctk.CTkLabel(row_frame, text=mod['desc'],
                                      font=ctk.CTkFont(size=12),
                                      text_color=COLOR_TEXT_3, wraplength=mod.get('configurable') and 280 or 360,
                                      justify='left')
            desc_label.pack(side='left', fill='x', expand=True, padx=(10, 8))

            if mod.get('configurable'):
                ctk.CTkButton(row_frame, text='配置', width=56, height=26, corner_radius=8,
                              fg_color=COLOR_SURFACE2, hover_color=COLOR_BORDER,
                              text_color=COLOR_TEXT_2,
                              font=ctk.CTkFont(size=12),
                              command=self._open_bloat_config).pack(side='right')

    def _build_params_panel(self, parent, row, col, sticky, padx, pady):
        card = ctk.CTkFrame(parent, fg_color=COLOR_SURFACE, corner_radius=14,
                            border_width=1, border_color=COLOR_BORDER)
        card.grid(row=row, column=col, sticky=sticky, padx=padx, pady=pady)

        ctk.CTkLabel(card, text='参数与状态', font=ctk.CTkFont(size=13, weight='bold'),
                     text_color=COLOR_TEXT).pack(anchor='w', padx=16, pady=(14, 10))

        # 管理员状态
        self.admin_label = ctk.CTkLabel(card, text='—', font=ctk.CTkFont(size=12),
                                        text_color=COLOR_TEXT_2, wraplength=260, justify='left')
        self.admin_label.pack(anchor='w', padx=16, pady=(0, 12))

        sep1 = ctk.CTkFrame(card, height=1, fg_color=COLOR_BORDER)
        sep1.pack(fill='x', padx=16, pady=2)

        # 虚拟内存参数：两行紧凑布局，避免右边面板被撑爆
        ctk.CTkLabel(card, text='虚拟内存', font=ctk.CTkFont(size=12, weight='bold'),
                     text_color=COLOR_TEXT_2).pack(anchor='w', padx=16, pady=(12, 4))

        pf = ctk.CTkFrame(card, fg_color='transparent')
        pf.pack(fill='x', padx=16, pady=2)

        # 第一行：盘符 + 初始
        row1 = ctk.CTkFrame(pf, fg_color='transparent')
        row1.pack(fill='x', pady=2)
        ctk.CTkLabel(row1, text='盘符', font=ctk.CTkFont(size=12),
                     text_color=COLOR_TEXT_3).pack(side='left')
        ctk.CTkEntry(row1, textvariable=self._param_vars['pagefile_drive'], width=46, height=28,
                     corner_radius=8).pack(side='left', padx=(6, 20))
        ctk.CTkLabel(row1, text='初始 MB', font=ctk.CTkFont(size=12),
                     text_color=COLOR_TEXT_3).pack(side='left')
        ctk.CTkEntry(row1, textvariable=self._param_vars['pagefile_initial'], width=70, height=28,
                     corner_radius=8).pack(side='left', padx=(6, 0))

        # 第二行：最大
        row2 = ctk.CTkFrame(pf, fg_color='transparent')
        row2.pack(fill='x', pady=2)
        ctk.CTkLabel(row2, text='最大 MB', font=ctk.CTkFont(size=12),
                     text_color=COLOR_TEXT_3).pack(side='left')
        ctk.CTkEntry(row2, textvariable=self._param_vars['pagefile_max'], width=70, height=28,
                     corner_radius=8).pack(side='left', padx=(6, 0))

        sep2 = ctk.CTkFrame(card, height=1, fg_color=COLOR_BORDER)
        sep2.pack(fill='x', padx=16, pady=12)

        # 迁移目录参数
        ctk.CTkLabel(card, text='用户文件夹迁移', font=ctk.CTkFont(size=12, weight='bold'),
                     text_color=COLOR_TEXT_2).pack(anchor='w', padx=16, pady=(0, 4))
        ctk.CTkEntry(card, textvariable=self._param_vars['migrate_target'], height=30,
                     corner_radius=8).pack(fill='x', padx=16, pady=(0, 14))

        sep3 = ctk.CTkFrame(card, height=1, fg_color=COLOR_BORDER)
        sep3.pack(fill='x', padx=16, pady=4)

        # 执行按钮
        btn_box = ctk.CTkFrame(card, fg_color='transparent')
        btn_box.pack(fill='x', padx=16, pady=(14, 14))

        self.run_btn = ctk.CTkButton(
            btn_box, text='一键执行', height=36, corner_radius=10,
            fg_color=COLOR_ACCENT, hover_color='#8FA6FF', text_color='#14161B',
            font=ctk.CTkFont(size=13, weight='bold'), command=self._on_run)
        self.run_btn.pack(fill='x', pady=(0, 8))

        self.run_silent_btn = ctk.CTkButton(
            btn_box, text='用管理员权限启动', height=30, corner_radius=10,
            fg_color='transparent', hover_color=COLOR_SURFACE2,
            text_color=COLOR_TEXT_2, font=ctk.CTkFont(size=12),
            command=self._on_elevate)
        self.run_silent_btn.pack(fill='x')

    def _build_log_panel(self, parent, row, col, colspan, sticky, padx, pady):
        card = ctk.CTkFrame(parent, fg_color=COLOR_SURFACE, corner_radius=14,
                            border_width=1, border_color=COLOR_BORDER)
        card.grid(row=row, column=col, columnspan=colspan, sticky=sticky,
                  padx=padx, pady=pady)

        header = ctk.CTkFrame(card, fg_color='transparent')
        header.pack(fill='x', padx=16, pady=(12, 6))
        ctk.CTkLabel(header, text='执行日志', font=ctk.CTkFont(size=13, weight='bold'),
                     text_color=COLOR_TEXT).pack(side='left')

        ctk.CTkButton(header, text='清空', width=48, height=26, corner_radius=8,
                      fg_color='transparent', hover_color=COLOR_SURFACE2,
                      text_color=COLOR_TEXT_2, font=ctk.CTkFont(size=12),
                      command=self._clear_log).pack(side='right')

        self.logbox = ctk.CTkTextbox(card, height=180, corner_radius=10,
                                     fg_color='#101217', border_width=1, border_color=COLOR_BORDER,
                                     text_color='#D8DBE3', font=ctk.CTkFont(family='Consolas', size=12))
        self.logbox.pack(fill='both', expand=True, padx=14, pady=(0, 14))
        self.logbox.configure(state='disabled')

    # ------------------------------------------------------ 交互

    def _select_all(self):
        for var in self._selected.values():
            var.set(True)

    def _select_none(self):
        for var in self._selected.values():
            var.set(False)

    def _update_admin_badge(self):
        ok = optimizer.is_admin()
        self.admin_label.configure(text=ADMIN_BADGE_OK if ok else ADMIN_BADGE_NO,
                                   text_color=COLOR_OK if ok else COLOR_WARN)

    def _on_elevate(self):
        import ctypes as _c
        try:
            _c.windll.shell32.ShellExecuteW(
                None, 'runas', sys.executable,
                ' '.join([f'"{a}"' for a in sys.argv]), None, 1)
            self.destroy()
        except Exception as exc:
            self._log('fail', f'提权启动失败：{exc}')

    # ------------------------------------------------------ 预装推广配置弹窗

    def _open_bloat_config(self):
        """弹出预装推广应用勾选弹窗"""
        dialog = ctk.CTkToplevel(self)
        dialog.title('预装推广应用 · 选择卸载项')
        dialog.geometry('560x580')
        dialog.minsize(480, 480)
        dialog.configure(fg_color=COLOR_BG)
        dialog.transient(self)
        dialog.grab_set()
        # 居中
        self.update_idletasks()
        dx = self.winfo_rootx() + (self.winfo_width() - 560) // 2
        dy = self.winfo_rooty() + (self.winfo_height() - 580) // 2
        dialog.geometry(f'+{max(dx, 40)}+{max(dy, 40)}')

        # 标题栏
        ctk.CTkLabel(dialog, text='选择要卸载的推广应用',
                     font=ctk.CTkFont(size=14, weight='bold'),
                     text_color=COLOR_TEXT).pack(anchor='w', padx=20, pady=(16, 4))
        ctk.CTkLabel(dialog,
                     text='勾选的项会卸载 Appx 包；有 winget ID 的会同时尝试 winget 卸载',
                     font=ctk.CTkFont(size=12),
                     text_color=COLOR_TEXT_3, wraplength=500, justify='left').pack(anchor='w', padx=20)

        # 操作按钮行
        op = ctk.CTkFrame(dialog, fg_color='transparent')
        op.pack(fill='x', padx=20, pady=(12, 0))
        ctk.CTkButton(op, text='全选', width=60, height=28, corner_radius=8,
                      fg_color='transparent', hover_color=COLOR_SURFACE2,
                      text_color=COLOR_TEXT_2,
                      font=ctk.CTkFont(size=12),
                      command=lambda: [v.set(True) for v in self._bloat_vars.values()]).pack(side='left')
        ctk.CTkButton(op, text='反选', width=60, height=28, corner_radius=8,
                      fg_color='transparent', hover_color=COLOR_SURFACE2,
                      text_color=COLOR_TEXT_2,
                      font=ctk.CTkFont(size=12),
                      command=lambda: [v.set(not v.get()) for v in self._bloat_vars.values()]).pack(side='left', padx=8)
        ctk.CTkButton(op, text='全不选', width=66, height=28, corner_radius=8,
                      fg_color='transparent', hover_color=COLOR_SURFACE2,
                      text_color=COLOR_TEXT_2,
                      font=ctk.CTkFont(size=12),
                      command=lambda: [v.set(False) for v in self._bloat_vars.values()]).pack(side='left')

        # 滚动区列清单
        scroll = ctk.CTkScrollableFrame(dialog, fg_color='transparent', corner_radius=0,
                                        border_width=0, scrollbar_button_color=COLOR_BORDER)
        scroll.pack(fill='both', expand=True, padx=14, pady=(12, 12))

        self._bloat_vars = {}
        for item in optimizer.BLOATWARE_CATALOG:
            v = ctk.BooleanVar(value=item['id'] in self._bloat_selection)
            self._bloat_vars[item['id']] = v

            row = ctk.CTkFrame(scroll, fg_color='transparent')
            row.pack(fill='x', padx=6, pady=2)

            cb = ctk.CTkCheckBox(row, variable=v, text='', width=24, height=24,
                                  checkbox_width=18, checkbox_height=18, border_width=2,
                                  corner_radius=5, fg_color=COLOR_ACCENT,
                                  border_color=COLOR_TEXT_3, hover_color='#8FA6FF')
            cb.pack(side='left', padx=(2, 8), pady=3)

            winget_tag = ' + winget' if item.get('winget') else ''
            ctk.CTkLabel(row, text=item['name'] + winget_tag,
                         font=ctk.CTkFont(size=13),
                         text_color=COLOR_TEXT).pack(side='left')

        # 底部按钮
        footer = ctk.CTkFrame(dialog, fg_color='transparent')
        footer.pack(fill='x', padx=20, pady=(0, 16))
        ctk.CTkButton(footer, text='取消', width=80, height=34, corner_radius=10,
                      fg_color='transparent', hover_color=COLOR_SURFACE2,
                      text_color=COLOR_TEXT_2,
                      font=ctk.CTkFont(size=12),
                      command=dialog.destroy).pack(side='right', padx=(8, 0))
        ctk.CTkButton(footer, text='保存', width=80, height=34, corner_radius=10,
                      fg_color=COLOR_ACCENT, hover_color='#8FA6FF',
                      text_color='#14161B',
                      font=ctk.CTkFont(size=12, weight='bold'),
                      command=lambda: self._save_bloat_config(dialog)).pack(side='right')

    def _save_bloat_config(self, dialog):
        """保存弹窗勾选结果"""
        self._bloat_selection = [
            item_id for item_id, var in self._bloat_vars.items() if var.get()
        ]
        dialog.destroy()
        count = len(self._bloat_selection)
        total = len(optimizer.BLOATWARE_CATALOG)
        self._log('info', f'预装推广已配置：{count}/{total} 项待卸载')

    def _on_run(self):
        if self._running:
            return
        mod_ids = [mid for mid, var in self._selected.items() if var.get()]
        if not mod_ids:
            self._log('warn', '没有勾选任何模块')
            return

        # ----- 危险模块二次确认 -----
        from tkinter import messagebox

        if 'migrate_user_dirs' in mod_ids:
            ok = messagebox.askokcancel(
                '⚠ 危险操作 · 用户文件夹迁移',
                '你勾选了「迁移桌面/文档/下载」模块。\n\n'
                '此操作会：\n'
                '  1. 用 robocopy 把 C 盘用户文件夹复制到目标路径\n'
                '  2. 直接修改 User Shell Folders 注册表\n'
                '  3. 重启资源管理器\n\n'
                '风险：\n'
                '  • 若目标盘有同名旧文件会被跳过（robocopy /XO）\n'
                '  • 只改了 User Shell Folders，没改 KnownFolders\n'
                '  • OneDrive 用户文件夹绑定可能丢失\n'
                '  • 没有自动回滚机制\n\n'
                '更安全的替代方案：\n'
                '右键文件夹 → 属性 → 位置 → 移动\n'
                '（Windows 自带，自动处理软链接/KnownFolders/OneDrive）\n\n'
                '确定还要继续吗？',
                icon='warning', parent=self)
            if not ok:
                self._log('info', '已取消执行')
                return

        if 'uninstall' in mod_ids and self._bloat_selection:
            count = len(self._bloat_selection)
            ok = messagebox.askyesno(
                '卸载预装推广',
                f'将卸载 {count} 个预装推广应用（Appx + winget）。\n\n'
                '卸载后无法通过常规"应用和功能"重新安装，\n'
                '需要到 Microsoft Store 或 winget 找回来。\n\n'
                '继续？',
                icon='warning', parent=self)
            if not ok:
                self._log('info', '已取消执行')
                return

        # ----- 危险模块确认结束 -----

        param_overrides: dict[str, dict] = {}
        # pagefile 覆盖
        pf_drive = self._param_vars['pagefile_drive'].get().strip().rstrip(':') or 'D'
        try:
            pf_init = int(self._param_vars['pagefile_initial'].get())
        except ValueError:
            pf_init = 4096
        try:
            pf_max = int(self._param_vars['pagefile_max'].get())
        except ValueError:
            pf_max = 8192
        param_overrides['pagefile'] = {'drive': pf_drive, 'initial_mb': pf_init, 'max_mb': pf_max}
        param_overrides['migrate_user_dirs'] = {'target_root': self._param_vars['migrate_target'].get().strip() or r'D:\用户文件夹'}
        param_overrides['uninstall'] = {'selection': list(self._bloat_selection)}

        self._running = True
        self.run_btn.configure(text='执行中…', state='disabled', fg_color=COLOR_TEXT_3)
        self._log('info', f'开始执行 {len(mod_ids)} 个模块：{", ".join(mod_ids)}')

        # 后台线程执行，防止 UI 冻结
        threading.Thread(target=self._run_job, args=(mod_ids, param_overrides), daemon=True).start()

    def _run_job(self, mod_ids, param_overrides):
        try:
            logger = optimizer.Logger(callback=self._log_threadsafe)
            results = optimizer.run_modules(mod_ids, logger, param_overrides)
            ok_count = sum(1 for v in results.values() if v)
            self._log('info', f'执行完成：{ok_count}/{len(results)} 成功')
        finally:
            # 切回主线程恢复按钮
            self.after(0, self._reset_run_btn)

    def _reset_run_btn(self):
        self._running = False
        self.run_btn.configure(text='一键执行', state='normal', fg_color=COLOR_ACCENT)

    # ------------------------------------------------------ 日志

    def _log_threadsafe(self, level, msg):
        self.after(0, lambda: self._log(level, msg))

    def _log(self, level, msg):
        now = datetime.datetime.now().strftime('%H:%M:%S')
        prefix_map = {'info': '  ', 'ok': '✔ ', 'warn': '⚠ ', 'fail': '✗ '}
        color_map = {'info': '#D8DBE3', 'ok': COLOR_OK, 'warn': COLOR_WARN, 'fail': COLOR_FAIL}

        prefix = prefix_map.get(level, '  ')
        color = color_map.get(level, '#D8DBE3')
        line = f'[{now}] {prefix}{msg}\n'

        self.logbox.configure(state='normal')
        self.logbox.insert('end', line)
        # 简单高亮：用 tag 区分颜色
        last_line_start = self.logbox.index('end-1c linestart')
        last_line_end = self.logbox.index('end-1c')
        tag_name = f'c_{level}'
        self.logbox.tag_config(tag_name, foreground=color)
        self.logbox.tag_add(tag_name, last_line_start, last_line_end)
        self.logbox.see('end')
        self.logbox.configure(state='disabled')

    def _clear_log(self):
        self.logbox.configure(state='normal')
        self.logbox.delete('1.0', 'end')
        self.logbox.configure(state='disabled')


def run_ui():
    app = OptimizeApp()
    app.mainloop()
