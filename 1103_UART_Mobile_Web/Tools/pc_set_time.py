#!/usr/bin/env python3
"""把电脑当前时间通过串口写入开发板，并检查开发板返回的累计计数字节。

协议：固定 7 字节，无帧头、无长度、无校验
    年(0-99 表示 2000-2099) 月 日 星期(1-7) 时 分 秒

用法（在 UART2 目录下执行）：
    py Tools/pc_set_time.py --list                      列出本机串口
    py Tools/pc_set_time.py --dry-run                   只显示将要发送的 HEX
    py Tools/pc_set_time.py --port COM5                 发送一次并检查 7 个应答字节
    py Tools/pc_set_time.py --port COM5 --repeat 40 --interval 0.2   对应验收 T8

说明：
  * 开发板每收到 1 个字节就返回 1 个累计计数字节（1,2,...,255,0,1,...），
    所以 7 字节数据必然对应 7 个应答字节；应答不是"校时成功"的确认，
    屏幕日期时间是否变化才是数据组生效的证据。
  * 运行前请关闭串口助手，否则端口被占用。
"""
import argparse
import datetime
import sys
import time

WEEKDAY_CN = ('周一', '周二', '周三', '周四', '周五', '周六', '周日')
WEEKDAY_EN = ('Monday', 'Tuesday', 'Wednesday', 'Thursday',
              'Friday', 'Saturday', 'Sunday')


def make_packet(now):
    """按协议打包 7 字节，年份以 2000 为基准。"""
    if not 2000 <= now.year <= 2099:
        raise ValueError('协议仅支持 2000 年至 2099 年')
    return bytes((now.year - 2000, now.month, now.day,
                  now.isoweekday(), now.hour, now.minute, now.second))


def describe(packet, now):
    """打印这包数据在开发板 LCD 上应出现的样子，便于对比验收。"""
    year = 2000 + packet[0]
    print('  发送时间：{} {}'.format(now.isoformat(timespec='seconds'),
                                    WEEKDAY_CN[packet[3] - 1]))
    print('  LCD 应显示：{:02d}:{:02d}:{:02d}'.format(packet[4], packet[5], packet[6]))
    print('              {}-{:02d}-{:02d}  {:<9s}'.format(
        year, packet[1], packet[2], WEEKDAY_EN[packet[3] - 1]))


def pick_port(list_ports):
    """未指定 --port 时，若本机只有一个串口就直接用它。"""
    ports = list(list_ports.comports())
    if len(ports) == 1:
        print('使用唯一串口：{} {}'.format(ports[0].device, ports[0].description))
        return ports[0].device
    print('检测到多个串口，请用 --port 指定：', file=sys.stderr)
    for port in ports:
        print('  {}  {}'.format(port.device, port.description), file=sys.stderr)
    return None


def main():
    parser = argparse.ArgumentParser(
        description='STM32 七字节串口校时，默认发送一次')
    parser.add_argument('--port', help='Windows 示例 COM5，macOS 示例 /dev/cu.usbmodem...')
    parser.add_argument('--list', action='store_true', help='列出串口')
    parser.add_argument('--dry-run', action='store_true', help='只显示数据，不打开串口')
    parser.add_argument('--repeat', type=int, default=1, help='发送次数，1-100')
    parser.add_argument('--interval', type=float, default=.2, help='两次发送间隔，至少 0.05 秒')
    args = parser.parse_args()

    if not 1 <= args.repeat <= 100 or args.interval < .05:
        parser.error('repeat 须为 1 至 100，interval 须至少 0.05 秒')

    if args.dry_run:
        now = datetime.datetime.now()
        packet = make_packet(now)
        print('HEX:', packet.hex(' ').upper())
        describe(packet, now)
        return 0

    try:
        import serial
        from serial.tools import list_ports
    except ImportError:
        print('请先安装：py -m pip install pyserial', file=sys.stderr)
        return 2

    if args.list:
        for port in list_ports.comports():
            print(port.device, port.description)
        return 0

    if not args.port:
        args.port = pick_port(list_ports)
        if not args.port:
            return 2

    last_ack = None
    try:
        with serial.Serial(args.port, 115200, timeout=1, write_timeout=2) as ser:
            ser.reset_input_buffer()
            for i in range(args.repeat):
                now = datetime.datetime.now()
                packet = make_packet(now)
                ser.write(packet)
                ser.flush()

                ack = ser.read(7)
                if len(ack) != 7:
                    raise RuntimeError(
                        '只收到 {} 个应答字节，期望 7 个。'
                        '检查固件是否在运行、端口是否正确、分组是否对齐，'
                        '必要时复位开发板后重试'.format(len(ack)))
                for byte in ack:
                    if last_ack is not None and byte != (last_ack + 1) & 255:
                        raise RuntimeError('应答计数不连续，'
                                           '请确认没有其他程序同时打开该串口')
                    last_ack = byte

                print('{:>3d}: TX={}  ACK={}'.format(
                    i + 1, packet.hex(' ').upper(), ack.hex(' ').upper()))
                if i + 1 < args.repeat:
                    time.sleep(args.interval)
    except (serial.SerialException, OSError, RuntimeError, ValueError) as exc:
        print('校时未完成：{}'.format(exc), file=sys.stderr)
        return 1

    print('字节应答检查通过（共 {} 个应答字节，末值 0x{:02X}）。'.format(
        args.repeat * 7, last_ack))
    print('请观察 LCD：日期时间应整体变为上面显示的值，秒继续递增，温湿度照常刷新。')
    return 0


if __name__ == '__main__':
    sys.exit(main())
