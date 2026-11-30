#!/usr/bin/env python3
"""生成 DeviceScope 架构与时序图（SVG + PNG）。

用法：python3 assets/diagrams/generate.py
依赖：matplotlib、中文字体 Droid Sans Fallback。
"""
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager
from matplotlib.patches import FancyBboxPatch, Rectangle

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "assets" / "images"

FONT_PATH = "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf"
font_manager.fontManager.addfont(FONT_PATH)
# Matplotlib 3.6+ 支持按字形回退：拉丁/箭头用 DejaVu，中文用 Droid Sans Fallback
plt.rcParams["font.family"] = ["DejaVu Sans", "Droid Sans Fallback"]
plt.rcParams["axes.unicode_minus"] = False

C = {
    "ui": ("#e8f1fb", "#3f6fa8"),
    "net": ("#e7f5ee", "#2f7d5d"),
    "store": ("#fff2e0", "#b87322"),
    "sim": ("#f2ecf9", "#6f54a0"),
    "queue": ("#fff7d1", "#a68b18"),
    "db": ("#eceff1", "#566d75"),
    "white": ("#ffffff", "#37474f"),
    "text": "#243342",
    "muted": "#4c6072",
}


def box(ax, x, y, w, h, title, lines=(), fc="#ffffff", ec="#37474f",
        title_size=9.5, line_size=8.0, z=4):
    ax.add_patch(FancyBboxPatch(
        (x, y), w, h, boxstyle="round,pad=0.22,rounding_size=0.55",
        facecolor=fc, edgecolor=ec, linewidth=1.2, zorder=z))
    ax.text(x + w / 2, y + h - 0.75, title, ha="center", va="top",
            fontsize=title_size, fontweight="bold", color=C["text"], zorder=z + 1)
    for i, line in enumerate(lines):
        ax.text(x + w / 2, y + h - 1.95 - i * 1.30, line, ha="center", va="top",
                fontsize=line_size, color=C["muted"], zorder=z + 1)


def group(ax, x, y, w, h, label, fc, ec, z=1):
    ax.add_patch(Rectangle((x, y), w, h, facecolor=fc, edgecolor=ec,
                           linewidth=1.3, zorder=z))
    ax.text(x + 0.6, y + h - 0.55, label, ha="left", va="top",
            fontsize=10.5, fontweight="bold", color=ec, zorder=z + 1)


def arrow(ax, a, b, label=None, color="#37474f", style="-|>", lw=1.25,
          ls="-", rad=0.0, lx=None, ly=None, fs=7.4, ha="center", z=2):
    ax.annotate("", xy=b, xytext=a, zorder=z,
                arrowprops=dict(arrowstyle=style, color=color, linewidth=lw,
                                linestyle=ls, shrinkA=1, shrinkB=1,
                                connectionstyle=f"arc3,rad={rad}"))
    if label:
        mx = lx if lx is not None else (a[0] + b[0]) / 2
        my = ly if ly is not None else (a[1] + b[1]) / 2
        ax.text(mx, my, label, ha=ha, va="center", fontsize=fs, color=color,
                zorder=z + 3,
                bbox=dict(boxstyle="round,pad=0.16", facecolor="white",
                          edgecolor="none", alpha=0.92))


def note(ax, x, y, w, h, text, fs=7.6, fc="#fffde7", ec="#b0a04a", ha="center"):
    ax.add_patch(FancyBboxPatch(
        (x, y), w, h, boxstyle="round,pad=0.18,rounding_size=0.4",
        facecolor=fc, edgecolor=ec, linewidth=0.9, zorder=6))
    ax.text(x + w / 2 if ha == "center" else x + 0.5, y + h / 2, text,
            ha=ha, va="center", fontsize=fs, color="#5b4a12", zorder=7,
            linespacing=1.35)


def save(fig, name):
    OUT.mkdir(parents=True, exist_ok=True)
    for ext in ("svg", "png"):
        fig.savefig(OUT / f"{name}.{ext}", bbox_inches="tight",
                    facecolor="white", dpi=170)
    plt.close(fig)
    print(f"wrote {OUT / name}.svg / .png")


def draw_architecture():
    fig, ax = plt.subplots(figsize=(16, 13.2))
    ax.set_xlim(0, 100)
    ax.set_ylim(-8, 74)
    ax.axis("off")

    ui_fc, ui_ec = C["ui"]
    net_fc, net_ec = C["net"]
    st_fc, st_ec = C["store"]
    sim_fc, sim_ec = C["sim"]
    q_fc, q_ec = C["queue"]

    # 进程边界
    group(ax, 0.5, 0.5, 63.5, 72.5, "客户端进程  devicescope-client", "#fbfcfe", "#2c3e50")
    group(ax, 67, 0.5, 32.5, 72.5, "模拟器进程  devicescope-simulator", "#faf8fd", "#4b3a6b")

    # 线程边界
    group(ax, 2.5, 38, 59, 33, "主线程（UI）", ui_fc, ui_ec)
    group(ax, 2.5, 19, 59, 17, "网络线程（QThread）", net_fc, net_ec)
    group(ax, 2.5, 1, 59, 16, "存储线程（QThread）", st_fc, st_ec)

    # UI 线程
    box(ax, 4.5, 41, 22, 26.5, "MainWindow",
        ["连接栏｜实时监控｜报警", "历史｜日志", "状态栏：连接/收包/丢弃",
         "每 50 ms 批量刷新", "表格保留最近 200 条", "控制：启动 / 停止 / 复位",
         "报警：活动 / 历史", "历史：分页 + CSV 导出", "日志：级别 / 文本过滤"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 29, 58, 14, 9.5, "NetworkClient", ["UI 门面", "持有 2 个有界队列", "请求/信号转发"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 45, 58, 14, 9.5, "HistoryRepository", ["UI 线程只读连接", "分页查询 / CSV"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 45, 42, 14, 8, "UI 遥测队列", ["容量 4096", "满时丢最旧并计数"],
        **dict(zip(("fc", "ec"), (q_fc, q_ec))))

    # 网络线程
    box(ax, 4.5, 22, 24, 11, "ConnectionWorker",
        ["QTcpSocket 收发 · StreamDecoder", "心跳 2 s · 6 s 假死检测",
         "命令 3 s 超时 · requestId 匹配", "指数退避重连（1–30 s）"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 45, 23, 14, 8, "存储遥测队列", ["容量 8192", "满时丢最旧并计数"],
        **dict(zip(("fc", "ec"), (q_fc, q_ec))))

    # 存储线程与数据库
    box(ax, 4.5, 4, 24, 11, "StorageWorker",
        ["批量 drain 遥测", "500 行或 1 s 单事务", "SQLite WAL · 7 天保留"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 45, 4, 14, 11, "SQLite", ["devicescope.db", "telemetry / alarms", "commands"],
        **dict(zip(("fc", "ec"), (C["db"][0], C["db"][1]))))

    # 模拟器
    box(ax, 69, 59, 28, 10.5, "SimulatorServer", ["QTcpServer", "监听 127.0.0.1:9000", "每连接创建一个 Session"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 69, 34, 28, 21, "SimulatorSession",
        ["StreamDecoder 解包", "HELLO / 心跳 / 命令 / ERROR", "遥测定时器（1–1000 Hz）",
         "命令：START / STOP / RESET", "COMMAND_ACK / ALARM", "握手后按配置注入故障"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 71, 20.5, 24, 9, "DeviceModel", ["正弦 + 噪声遥测", "40 / 30 ℃ 滞回报警"],
        **dict(zip(("fc", "ec"), (C["white"]))))
    box(ax, 71, 5, 24, 9, "FaultConfig（--fault）", ["delay / split / crc / drop", "disconnect / oversize / alarm"],
        **dict(zip(("fc", "ec"), (C["white"]))))

    # 线程间数据流
    arrow(ax, (26.5, 63.5), (29, 63.5), "连接 / 命令", rad=0)
    arrow(ax, (29, 60.5), (26.5, 60.5), "状态 / ACK / 报警", rad=0)
    arrow(ax, (36, 58), (36, 33), "跨线程信号（队列连接）", rad=0, ly=40.5)
    arrow(ax, (28.5, 30), (45, 45), rad=-0.15)
    arrow(ax, (28.5, 26), (45, 27), "入队（QMutex）", rad=0)
    arrow(ax, (45, 45.5), (26.5, 45.5), "每 50 ms 批量取数", rad=0)
    arrow(ax, (45, 24), (28.5, 13), "批量 drain", rad=0.12)
    arrow(ax, (28.5, 9.5), (45, 9.5), "事务提交", rad=0)

    # HistoryRepository 只读查询沿右侧绕行到数据库
    ax.plot([59, 61.5, 61.5], [60, 60, 9.5], color=C["db"][1],
            lw=1.15, ls=(0, (4, 3)), zorder=2)
    arrow(ax, (61.5, 9.5), (59, 9.5), color=C["db"][1], ls=(0, (4, 3)))
    ax.text(62.2, 35, "只读 SQL", rotation=90, va="center", ha="center",
            fontsize=7.4, color=C["db"][1])

    # TCP 链路：从 worker 右侧出发，绕到存储队列下方，再沿进程间空隙上行
    ax.plot([28.5, 43, 43, 65.5, 65.5], [25, 25, 21, 21, 45],
            color="#8e3b46", lw=1.25, zorder=2)
    arrow(ax, (31, 25), (28.5, 25), color="#8e3b46")
    arrow(ax, (65.5, 45), (69, 45), color="#8e3b46")
    ax.text(55, 20.9, "TCP 双向 · 22 B 头 + CRC32 帧", ha="center", va="center",
            fontsize=7.4, color="#8e3b46", zorder=7,
            bbox=dict(boxstyle="round,pad=0.16", facecolor="white",
                      edgecolor="none", alpha=0.92))

    # 模拟器内部
    arrow(ax, (83, 59), (83, 55), "新连接", rad=0)
    arrow(ax, (83, 34), (83, 29.5), "sample()", rad=0)
    # 故障配置绕左侧进入 Session
    ax.plot([71, 69.6, 69.6], [9.5, 9.5, 44], color="#8a6a2f",
            lw=1.05, ls=(0, (3, 3)), zorder=2)
    arrow(ax, (69.6, 44), (69, 44), color="#8a6a2f", ls=(0, (3, 3)))
    ax.text(69.0, 27, "注入", rotation=90, va="center", ha="center",
            fontsize=7.0, color="#8a6a2f")

    note(ax, 2.5, -6.8, 61, 5.3,
         "线程规则：UI 不直接持有 socket；socket/定时器在 worker 线程创建；\n"
         "跨线程只传值类型；遥测可丢弃，报警与命令不经过可丢弃队列。",
         fs=7.8, ha="left")
    note(ax, 67, -6.8, 32.5, 5.3,
         "协议：HELLO / HEARTBEAT / TELEMETRY\nCOMMAND / COMMAND_ACK / ALARM / ERROR",
         fs=7.6)

    save(fig, "architecture")


def lifeline(ax, x, top, bottom, title, fc, ec):
    ax.add_patch(FancyBboxPatch((x - 6, top), 12, 4.6,
                                boxstyle="round,pad=0.18,rounding_size=0.4",
                                facecolor=fc, edgecolor=ec, lw=1.2, zorder=5))
    ax.text(x, top + 2.3, title, ha="center", va="center", fontsize=9,
            fontweight="bold", color=C["text"], zorder=6)
    ax.plot([x, x], [top, bottom], color="#90a4ae", lw=1.0, ls=(0, (5, 3)), zorder=1)


def draw_sequence_connect():
    fig, ax = plt.subplots(figsize=(16, 10))
    ax.set_xlim(0, 100)
    ax.set_ylim(2, 64)
    ax.axis("off")

    xs = {"ui": 10, "facade": 29, "worker": 48, "sim": 69, "store": 88}
    lifeline(ax, xs["ui"], 57, 8, "MainWindow\n(UI 线程)", *C["ui"])
    lifeline(ax, xs["facade"], 57, 8, "NetworkClient", *C["ui"])
    lifeline(ax, xs["worker"], 57, 8, "ConnectionWorker\n(网络线程)", *C["net"])
    lifeline(ax, xs["sim"], 57, 8, "Device Simulator", *C["sim"])
    lifeline(ax, xs["store"], 57, 8, "StorageWorker\n(存储线程)", *C["store"])

    # 连接与握手
    arrow(ax, (10, 52), (29, 52), "connectToHost(host, port)")
    arrow(ax, (29, 49), (48, 49), "connectRequested（跨线程）")
    arrow(ax, (48, 46), (69, 46), "TCP 连接")
    arrow(ax, (48, 43), (69, 43), "HELLO(requestId)")
    arrow(ax, (69, 40), (48, 40), "HELLO 响应：deviceId / deviceName")
    arrow(ax, (48, 37), (10, 37), "handshakeSucceeded / Connected")
    arrow(ax, (29, 34), (10, 34), "状态栏更新")

    # 遥测循环
    ax.add_patch(Rectangle((6, 12.5), 89, 19, fill=False, edgecolor="#7e57c2",
                           lw=1.1, ls=(0, (5, 3)), zorder=2))
    ax.text(6.8, 29.9, "loop  每个遥测周期（--rate，默认 10 Hz）", fontsize=8,
            color="#5e35b1", ha="left", va="bottom", zorder=3)

    arrow(ax, (69, 28), (48, 28), "TELEMETRY 帧")
    note(ax, 49, 22.7, 17, 3.3, "StreamDecoder 解帧\nhandleTelemetry", fs=7.2)
    arrow(ax, (48, 21.5), (29, 21.5), "UI 队列 push（4096）")
    arrow(ax, (29, 18.5), (10, 18.5), "每 50 ms drain ≤200 条")
    arrow(ax, (48, 16), (88, 16), "存储队列 push（8192）")
    arrow(ax, (88, 13.8), (88, 11.2), "批量 drain", rad=0,
          lx=92.5, ly=12.5, ha="left")
    note(ax, 90.5, 8.2, 8.5, 2.6, "SQLite\n500 行 / 1 s", fs=6.9)

    note(ax, 6, 3.2, 89, 3.2,
         "心跳：客户端每 2 s 发送 HEARTBEAT；6 s 未收到任何报文判定假死并进入重连。"
         "报警帧（ALARM）走同一链路，直接产生信号，不进入遥测队列。",
         fs=7.6, ha="left")

    save(fig, "sequence-connect")


def draw_sequence_command():
    fig, ax = plt.subplots(figsize=(16, 9.2))
    ax.set_xlim(0, 100)
    ax.set_ylim(2, 58)
    ax.axis("off")

    xs = {"ui": 14, "facade": 36, "worker": 58, "sim": 80}
    lifeline(ax, xs["ui"], 52, 7, "MainWindow\n(UI 线程)", *C["ui"])
    lifeline(ax, xs["facade"], 52, 7, "NetworkClient", *C["ui"])
    lifeline(ax, xs["worker"], 52, 7, "ConnectionWorker\n(网络线程)", *C["net"])
    lifeline(ax, xs["sim"], 52, 7, "Device Simulator", *C["sim"])

    arrow(ax, (14, 47), (36, 47), "sendCommand(Start)")
    arrow(ax, (36, 44), (58, 44), "commandRequested")
    note(ax, 46, 38.6, 24, 3.5, "分配 requestId（从 1 开始）\n写入 pending 表", fs=7.2)
    arrow(ax, (58, 37), (80, 37), "COMMAND(requestId)")

    ax.add_patch(Rectangle((8, 12), 88, 21, fill=False, edgecolor="#7e57c2",
                           lw=1.1, ls=(0, (5, 3)), zorder=2))
    ax.text(8.8, 31.4, "alt  3 秒内收到 ACK / 超时", fontsize=8, color="#5e35b1",
            ha="left", va="bottom", zorder=3)

    arrow(ax, (80, 29), (58, 29), "COMMAND_ACK(Ok, latency)", color="#2f7d5d")
    arrow(ax, (58, 26), (14, 26), "commandAcknowledged → 成功", color="#2f7d5d")

    ax.plot([8, 96], [23.5, 23.5], color="#b0bec5", lw=0.9, ls=(0, (3, 3)), zorder=2)
    ax.text(8.5, 22.9, "else 超时", fontsize=7.4, color="#8d6e63", ha="left", va="top")

    note(ax, 46, 18.6, 24, 3.2, "100 ms 扫描 pending：\n超过 3 s 未 ACK → commandTimedOut", fs=7.2)
    arrow(ax, (58, 17), (14, 17), "commandTimedOut → 超时，允许重试", color="#b87322")
    arrow(ax, (80, 13.8), (58, 13.8), "迟到的 ACK → 无匹配请求，忽略",
          color="#8e3b46", ls=(0, (4, 3)))

    note(ax, 8, 3.2, 88, 3.5,
         "命令状态完全由 requestId 驱动；手动断开或重连时，未完成命令统一标记失败；"
         "按钮在发送期间禁用，防止重复请求。", fs=7.6, ha="left")

    save(fig, "sequence-command")


if __name__ == "__main__":
    draw_architecture()
    draw_sequence_connect()
    draw_sequence_command()