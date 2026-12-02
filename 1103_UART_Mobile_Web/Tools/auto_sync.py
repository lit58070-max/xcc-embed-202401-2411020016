#!/usr/bin/env python3
"""开发板上电后自动对齐电脑时间的守护进程（在电脑上运行）。

为什么需要它：
    开发板使用 TIM6 软件计时，没有 RTC 备用电源，一断电时间就回到
    2026-01-01 00:00:00。板子自己无法知道"现在几点"，必须由电脑再推一次。
    本程序盯着串口，板子一上电（USB 重新枚举）就自动发送当前时间。

行为：
    1. 等待开发板串口出现（按 VID:PID = C251:F001 识别，避免误选蓝牙串口）；
    2. 等 boot_delay 秒让板子启动完成，发送一包时间并校验 7 个应答字节；
    3. keepalive > 0 时保持连接并定期重发，顺带修正晶振漂移；
    4. 串口消失（拔线/断电）则回到第 1 步，重新上电后自动再对齐。

注意：
    程序运行期间独占串口，串口调试助手需关闭，否则本程序只能等待。

用法：
    py Tools/auto_sync.py                      # 自动识别端口，上电即对齐，每 30 秒复查
    py Tools/auto_sync.py --keepalive 0        # 只在每次上电时对齐一次
    py Tools/auto_sync.py --port COM22         # 指定端口
    py Tools/auto_sync.py --boot-delay 1.5     # 板子启动较慢时加长等待
"""
import argparse
import datetime
import sys
import time

import serial
from serial.tools import list_ports

# 板载 DAPLink 复合设备的 USB 标识，用来精确锁定"开发板那个串口"
BOARD_VID = 0xC251
BOARD_PID = 0xF001

WEEKDAY_EN = ('Monday', 'Tuesday', 'Wednesday', 'Thursday',
              'Friday', 'Saturday', 'Sunday')


def stamp():
    return datetime.datetime.now().strftime('%H:%M:%S')


def is_bluetooth(port):
    text = (port.description or '') + (port.hwid or '')
    return ('蓝牙' in text) or ('Bluetooth' in text)


def find_board_port(explicit):
    """优先按 VID:PID 匹配；没有匹配时退回"唯一的非蓝牙串口"。"""
    if explicit:
        return explicit

    ports = list(list_ports.comports())

    for port in ports:
        if port.vid == BOARD_VID and port.pid == BOARD_PID:
            return port.device

    others = [p for p in ports if not is_bluetooth(p)]
    if len(others) == 1:
        return others[0].device
    return None


def make_packet(now):
    return bytes((now.year - 2000, now.month, now.day,
                  now.isoweekday(), now.hour, now.minute, now.second))


def sync_once(ser):
    """发送一包并校验应答；返回 (是否成功, 说明)。"""
    # 等到秒边界附近再发，减少 1 秒级抖动
    while datetime.datetime.now().microsecond > 60000:
        time.sleep(0.005)

    now = datetime.datetime.now()
    packet = make_packet(now)
    ser.reset_input_buffer()
    ser.write(packet)
    ser.flush()

    ack = ser.read(7)
    if len(ack) != 7:
        return False, '只收到 {} 个应答字节'.format(len(ack))

    for i in range(1, 7):
        if ack[i] != (ack[i - 1] + 1) & 0xFF:
            return False, '应答计数不连续：{}'.format(ack.hex(' ').upper())

    return True, 'PC {}  →  LCD 应为 {}  {}'.format(
        now.strftime('%Y-%m-%d %H:%M:%S'),
        now.strftime('%H:%M:%S'),
        '{:04d}-{:02d}-{:02d}  {:<9s}'.format(
            now.year, now.month, now.day, WEEKDAY_EN[now.isoweekday() - 1]))


def main():
    parser = argparse.ArgumentParser(
        description='开发板上电后自动对齐电脑时间')
    parser.add_argument('--port', help='指定端口，如 COM22；省略则自动识别')
    parser.add_argument('--boot-delay', type=float, default=1.0,
                        help='检测到端口后等待多少秒再发送，默认 1.0')
    parser.add_argument('--keepalive', type=int, default=30,
                        help='保持连接并每 N 秒重发一次；0 表示只在上电时发一次')
    parser.add_argument('--poll', type=float, default=1.0,
                        help='端口轮询间隔，默认 1 秒')
    args = parser.parse_args()

    print('自动校时守护进程已启动（Ctrl+C 退出）')
    print('  端口      : {}'.format(args.port or '自动识别 C251:F001'))
    print('  上电延时  : {} 秒'.format(args.boot_delay))
    print('  复查周期  : {}'.format('每 %d 秒' % args.keepalive if args.keepalive > 0 else '仅上电时一次'))
    print('-' * 60)

    ser = None
    device = None
    waiting_reported = False

    try:
        while True:
            # ---------- 等待端口 ----------
            if ser is None:
                device = find_board_port(args.port)
                if device is None:
                    if not waiting_reported:
                        print('[{}] 等待开发板上电…'.format(stamp()))
                        waiting_reported = True
                    time.sleep(args.poll)
                    continue

                if not waiting_reported:
                    print('[{}] 发现 {}，准备校时'.format(stamp(), device))
                waiting_reported = False

                try:
                    ser = serial.Serial(device, 115200, timeout=1.5,
                                        write_timeout=1.5)
                except Exception as exc:
                    print('[{}] {} 打不开（{}），稍后重试'.format(
                        stamp(), device, exc.__class__.__name__))
                    ser = None
                    time.sleep(2)
                    continue

                print('[{}] 已连接 {}，等待 {} 秒让板子启动'.format(
                    stamp(), device, args.boot_delay))
                time.sleep(args.boot_delay)

            # ---------- 发送 ----------
            try:
                ok, info = sync_once(ser)
            except Exception as exc:
                print('[{}] 通信中断（{}），等待重新上电'.format(
                    stamp(), exc.__class__.__name__))
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                waiting_reported = False
                time.sleep(0.5)
                continue

            if ok:
                print('[{}] 已对齐  {}'.format(stamp(), info))
            else:
                print('[{}] 校验失败  {}'.format(stamp(), info))

            # ---------- 等待下一次 ----------
            if args.keepalive > 0:
                time.sleep(args.keepalive)
            else:
                # 只发一次：盯着端口是否消失，消失就回到等待状态
                while True:
                    time.sleep(args.poll)
                    present = any(p.device == device for p in list_ports.comports())
                    if not present:
                        print('[{}] {} 已断开（断电或拔线）'.format(stamp(), device))
                        try:
                            ser.close()
                        except Exception:
                            pass
                        ser = None
                        waiting_reported = False
                        break
    except KeyboardInterrupt:
        print('\n已退出')
    finally:
        if ser is not None:
            try:
                ser.close()
            except Exception:
                pass


if __name__ == '__main__':
    sys.exit(main())
