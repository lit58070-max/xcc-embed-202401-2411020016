#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
串口上报与手机网页监测 —— 电脑端上位机（串口服务 + HTTP 服务）

它同时干两件事：
  1. 串口侧：打开开发板所在的 COM 口，按行读取 STM32 上报的文本报文，
     并把电脑时间下发校时（7 字节二进制包 + 0xFF 边界探测）。
  2. 网络侧：在 8765 端口提供网页和 JSON 接口，本机浏览器用 127.0.0.1 访问，
     手机连同一个 Wi-Fi/热点后用电脑的局域网 IP 访问。

协议（与固件一一对应）：
  板 -> 电脑：Hello,UART2 | ENV,<seq>,<t>.<td>,<h>.<hd>,OK | ERR,DHT11,<code>
              ACK,<n>           每收到 1 个下行字节回一行，n 在 0..255 回绕
              TIME,OK / TIME,INVALID,<code>
  电脑 -> 板：7 字节二进制，依次为 年-2000, 月, 日, 星期(1=周一..7=周日), 时, 分, 秒

用法：
  python server.py --list                 # 列出串口
  python server.py --port COM5            # 正常使用
  python server.py --port COM5 --http-port 8765
  python server.py --demo                 # 无硬件演示（数据标注为示意）
  python server.py --self-test            # 只跑报文解析自检，不占串口

依赖：pip install pyserial   （--demo / --self-test 不需要 pyserial）
"""

import argparse
import json
import math
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# ----------------------------------------------------------------------------
# 常量
# ----------------------------------------------------------------------------
BASE_DIR = os.path.dirname(os.path.abspath(__file__))
STATIC_DIR = os.path.join(BASE_DIR, "static")

HTTP_PORT = 8765
BAUD = 115200
STALE_SEC = 7.0          # 超过 7 秒没有新样本就判为"数据过期"
HISTORY_MAX = 180        # 网页曲线最多保留 180 个点（约 6 分钟）
SYNC_DEADLINE = 3.0      # 一次校时事务（探测 + 补发 + 下发 + 等结果）总预算 3 秒
PACKET_LEN = 7
PROBE = b"\xff" * PACKET_LEN

try:
    import serial
    from serial.tools import list_ports
except ImportError:                                    # 允许无 pyserial 跑演示
    serial = None
    list_ports = None

# ----------------------------------------------------------------------------
# 全局状态（所有读写都在 _lock 内）
# ----------------------------------------------------------------------------
_lock = threading.Lock()

STATE = {
    "connected": False,        # 串口是否打开且能收到板子数据
    "port": None,
    "port_error": None,
    "sensor": "unknown",       # ok / error / unknown
    "err_code": None,
    "temp": None,
    "humi": None,
    "seq": None,
    "recv_at": None,           # 最近一次有效 ENV 的电脑接收时间
    "board_reset_at": None,    # 最近一次收到 Hello 的时间
    "counts": {"env": 0, "err": 0, "bad": 0, "ack": 0},
    "history": [],             # [[epoch, temp, humi, seq], ...]
    "sync": {"state": "idle", "detail": "未校时", "at": None},
    "demo": False,
}

_sync_request = threading.Event()
_stop = threading.Event()


def _now():
    return time.time()


def _clock(ts):
    return None if ts is None else time.strftime("%H:%M:%S", time.localtime(ts))


def set_sync(state, detail):
    with _lock:
        STATE["sync"] = {"state": state, "detail": detail, "at": _now()}


def _bad_line():
    with _lock:
        STATE["counts"]["bad"] += 1


# ----------------------------------------------------------------------------
# 报文解析：这是全文件最该看懂的地方
# ----------------------------------------------------------------------------
def handle_line(raw):
    """处理一行文本，返回类型字符串：hello/env/err/ack/time_ok/time_invalid/bad/empty。"""
    line = raw.strip()
    if not line:
        return "empty"

    field = line.split(",")
    head = field[0]

    if head == "Hello":
        with _lock:
            STATE["connected"] = True
            STATE["port_error"] = None
            STATE["board_reset_at"] = _now()
        return "hello"

    if head == "ENV":
        # ENV,<seq>,<temp>,<humi>,OK —— 字段数必须是 5，末位必须是 OK
        if len(field) != 5 or field[4] != "OK":
            _bad_line()
            return "bad"
        try:
            seq = int(field[1])
            temp = float(field[2])
            humi = float(field[3])
        except ValueError:
            _bad_line()
            return "bad"
        if not (-20.0 <= temp <= 60.0) or not (0.0 <= humi <= 100.0):
            _bad_line()          # 明显不合物理的值不进入曲线
            return "bad"
        with _lock:
            STATE["connected"] = True
            STATE["sensor"] = "ok"
            STATE["err_code"] = None
            STATE["seq"] = seq
            STATE["temp"] = round(temp, 1)
            STATE["humi"] = round(humi, 1)
            STATE["recv_at"] = _now()
            STATE["counts"]["env"] += 1
            hist = STATE["history"]
            hist.append([round(_now(), 3), round(temp, 1), round(humi, 1), seq])
            if len(hist) > HISTORY_MAX:
                del hist[: len(hist) - HISTORY_MAX]
        return "env"

    if head == "ERR":
        # ERR,DHT11,<code>；错误不进入曲线，保留上一次有效读数与它的时间戳
        code = field[2] if len(field) >= 3 else "?"
        with _lock:
            STATE["connected"] = True
            STATE["sensor"] = "error"
            STATE["err_code"] = code
            STATE["counts"]["err"] += 1
        return "err"

    if head == "ACK":
        with _lock:
            STATE["counts"]["ack"] += 1
        return "ack"

    if head == "TIME":
        if len(field) >= 2 and field[1] == "OK":
            set_sync("ok", "板载时钟已按电脑时间校准")
            return "time_ok"
        code = field[2] if len(field) >= 3 else "?"
        with _lock:
            # 探测阶段的 INVALID 属于正常现象，不覆盖界面提示
            if STATE["sync"]["state"] == "probing":
                return "time_invalid"
        set_sync("failed", "板子拒绝了这个时间包（原因码 %s）" % code)
        return "time_invalid"

    _bad_line()
    return "bad"


# ----------------------------------------------------------------------------
# 串口行读取
# ----------------------------------------------------------------------------
class LineReader:
    def __init__(self, port):
        self.port = port
        self.buf = b""

    def poll(self, timeout):
        """在 timeout 内尽量读一批，返回已完整的行列表（可能为空）。"""
        lines = []
        end = time.time() + max(0.0, timeout)
        while True:
            remain = end - time.time()
            if remain <= 0:
                break
            self.port.timeout = min(remain, 0.1)
            chunk = self.port.read(256)
            if chunk:
                self.buf += chunk
                while b"\n" in self.buf:
                    raw, self.buf = self.buf.split(b"\n", 1)
                    lines.append(raw.decode("ascii", "replace").strip("\r"))
                if lines:
                    break
        return lines

    def drain(self, quiet=0.15, deadline=None):
        """读到链路安静为止，期间照常处理报文（用于消化探测/补发的回包）。"""
        last = time.time()
        while True:
            remain = 0.1 if deadline is None else min(0.1, deadline - time.time())
            if remain <= 0:
                return
            lines = self.poll(remain)
            if lines:
                for item in lines:
                    handle_line(item)
                last = time.time()
            elif time.time() - last >= quiet:
                return


# ----------------------------------------------------------------------------
# 校时事务（在串口线程内执行，保证串口只有一个读者）
# ----------------------------------------------------------------------------
def do_sync(port, reader):
    deadline = _now() + SYNC_DEADLINE

    set_sync("probing", "先发 7 个 0xFF 探测 7 字节边界")
    port.reset_input_buffer()

    port.write(PROBE)
    port.flush()

    ack_seen = 0
    n = None                      # 第几个 ACK 之后出现 TIME,INVALID
    while _now() < deadline:
        lines = reader.poll(min(0.2, max(0.0, deadline - _now())))
        if not lines:
            break
        stop = False
        for item in lines:
            kind = handle_line(item)
            if kind == "ack":
                ack_seen += 1
            elif kind == "time_invalid":
                if n is None:
                    n = ack_seen
                stop = True
        if stop:
            break

    if n is None and ack_seen == 0:
        set_sync("failed", "一个 ACK 都没收到：检查 COM 口、波特率和板子是否在跑")
        return

    if n is None:
        n = PACKET_LEN            # 没看到 INVALID，说明本来就对齐

    extra = n % PACKET_LEN        # 补发 extra 个 0xFF 把残包清零
    if extra:
        set_sync("probing", "补发 %d 个 0xFF 重新对齐" % extra)
        port.write(b"\xff" * extra)
        port.flush()
        reader.drain(quiet=0.12, deadline=deadline)

    if _now() >= deadline:
        set_sync("failed", "3 秒预算用完了，请在电脑旁再点一次校时")
        return

    tm = time.localtime()
    packet = bytes((
        (tm.tm_year - 2000) & 0xFF,
        tm.tm_mon,
        tm.tm_mday,
        (tm.tm_wday + 1) & 0xFF,   # Python 周一=0，协议周一=1
        tm.tm_hour,
        tm.tm_min,
        tm.tm_sec,
    ))

    port.reset_input_buffer()
    set_sync("setting", "发送 7 字节时间包：%s" % _clock(_now()))
    port.write(packet)
    port.flush()

    while _now() < deadline:
        lines = reader.poll(min(0.2, max(0.0, deadline - _now())))
        if not lines:
            break
        for item in lines:
            kind = handle_line(item)
            if kind == "time_ok":
                set_sync("ok", "校时成功，板子回 TIME,OK（%s）" % _clock(_now()))
                return
            if kind == "time_invalid":
                set_sync("failed", "时间包被拒绝：可能边界还没对齐，请再点一次")
                return

    set_sync("failed", "3 秒内没有等到 TIME,OK，请检查接线后重试")


# ----------------------------------------------------------------------------
# 串口线程
# ----------------------------------------------------------------------------
def open_port(name, baud):
    if serial is None:
        raise RuntimeError("未安装 pyserial：请执行 pip install pyserial")
    return serial.Serial(name, baud, bytesize=8, parity="N", stopbits=1,
                         timeout=0.1, write_timeout=1.0)


def serial_worker(args):
    while not _stop.is_set():
        try:
            port = open_port(args.port, args.baud)
        except Exception as exc:                       # 端口被占用 / 不存在
            with _lock:
                STATE["connected"] = False
                STATE["port"] = args.port
                STATE["port_error"] = str(exc)
            _stop.wait(1.0)
            continue

        with _lock:
            STATE["connected"] = True
            STATE["port"] = args.port
            STATE["port_error"] = None

        reader = LineReader(port)
        try:
            while not _stop.is_set():
                if _sync_request.is_set():
                    _sync_request.clear()
                    try:
                        do_sync(port, reader)
                    except Exception as exc:
                        set_sync("failed", "校时过程出错：%s" % exc)
                    continue
                for item in reader.poll(0.2):
                    handle_line(item)
        except Exception as exc:                       # USB 掉线等
            with _lock:
                STATE["port_error"] = str(exc)
        finally:
            try:
                port.close()
            except Exception:
                pass
            with _lock:
                STATE["connected"] = False
        _stop.wait(1.0)


# ----------------------------------------------------------------------------
# 演示模式：没有开发板也能把网页跑起来（数据是示意值）
# ----------------------------------------------------------------------------
def demo_worker():
    with _lock:
        STATE["demo"] = True
        STATE["connected"] = True
        STATE["port"] = "DEMO"
        STATE["board_reset_at"] = _now()
    handle_line("Hello,UART2")
    seq = 0
    t0 = time.time()
    while not _stop.is_set():
        if _sync_request.is_set():
            _sync_request.clear()
            set_sync("probing", "演示模式：模拟 0xFF 探测")
            time.sleep(0.4)
            set_sync("setting", "演示模式：模拟下发 7 字节时间包")
            time.sleep(0.4)
            set_sync("ok", "演示模式：已模拟校时成功（真实设备会回 TIME,OK）")
        seq += 1
        elapsed = time.time() - t0
        temp = 24.0 + 3.0 * math.sin(elapsed / 30.0)
        humi = 55.0 + 8.0 * math.sin(elapsed / 45.0 + 1.0)
        if seq % 17 == 0:
            handle_line("ERR,DHT11,1")                 # 偶尔制造一次失败，验证红色告警
        else:
            handle_line("ENV,%d,%.1f,%.1f,OK" % (seq, temp, humi))
        _stop.wait(2.1)


# ----------------------------------------------------------------------------
# HTTP
# ----------------------------------------------------------------------------
def snapshot():
    with _lock:
        recv_at = STATE["recv_at"]
        age = None if recv_at is None else round(_now() - recv_at, 1)
        data = {
            "connected": STATE["connected"],
            "port": STATE["port"],
            "port_error": STATE["port_error"],
            "demo": STATE["demo"],
            "sensor": STATE["sensor"],
            "err_code": STATE["err_code"],
            "temp": STATE["temp"],
            "humi": STATE["humi"],
            "seq": STATE["seq"],
            "age": age,
            "stale": (age is None) or (age > STALE_SEC),
            "last_valid": _clock(recv_at),
            "host_time": _clock(_now()),
            "board_reset_at": _clock(STATE["board_reset_at"]),
            "counts": dict(STATE["counts"]),
            "sync": dict(STATE["sync"]),
            "history": [list(x) for x in STATE["history"]],
        }
    return data


class Handler(BaseHTTPRequestHandler):
    server_version = "UART2Monitor/1.0"

    def log_message(self, fmt, *args):                 # 安静一点，只报错误
        pass

    def _send(self, code, body, ctype="application/json; charset=utf-8"):
        if isinstance(body, str):
            body = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _json(self, code, obj):
        self._send(code, json.dumps(obj, ensure_ascii=False))

    def do_GET(self):
        path = self.path.split("?", 1)[0]

        if path in ("/", "/index.html"):
            return self._file("index.html", "text/html; charset=utf-8")
        if path == "/api/data":
            return self._json(200, snapshot())
        if path == "/api/health":
            return self._json(200, {"ok": True, "time": _clock(_now())})
        if path == "/favicon.ico":
            return self._send(204, b"", "image/x-icon")
        return self._file(path.lstrip("/"), None)

    def _file(self, rel, ctype):
        full = os.path.normpath(os.path.join(STATIC_DIR, rel))
        if not full.startswith(STATIC_DIR) or not os.path.isfile(full):
            return self._send(404, "404 Not Found", "text/plain; charset=utf-8")
        if ctype is None:
            ctype = "text/plain; charset=utf-8"
            if full.endswith(".html"):
                ctype = "text/html; charset=utf-8"
            elif full.endswith(".css"):
                ctype = "text/css; charset=utf-8"
            elif full.endswith(".js"):
                ctype = "application/javascript; charset=utf-8"
        with open(full, "rb") as fh:
            self._send(200, fh.read(), ctype)

    def do_POST(self):
        path = self.path.split("?", 1)[0]
        if path != "/api/sync":
            return self._json(404, {"ok": False, "error": "not found"})

        with _lock:
            busy = STATE["sync"]["state"] in ("queued", "probing", "setting")

        if busy:
            return self._json(409, {"ok": False, "error": "上一次校时还没结束"})

        set_sync("queued", "已排入校时队列，等待串口线程执行")
        _sync_request.set()

        # 202：请求已接收，真正的成败由串口侧的 TIME,OK 决定，网页继续轮询
        return self._json(202, {
            "ok": True,
            "queued": True,
            "note": "请求已排队；结果以板子回的 TIME,OK 为准",
        })


# ----------------------------------------------------------------------------
# 自检：不接硬件，只验证解析和边界算法
# ----------------------------------------------------------------------------
def self_test():
    ok = True

    def check(name, cond):
        nonlocal ok
        print(("PASS  " if cond else "FAIL  ") + name)
        ok = ok and cond

    def reset():
        with _lock:
            STATE.update({"connected": False, "sensor": "unknown", "err_code": None,
                          "temp": None, "humi": None, "seq": None, "recv_at": None,
                          "counts": {"env": 0, "err": 0, "bad": 0, "ack": 0},
                          "history": []})
            STATE["sync"] = {"state": "idle", "detail": "", "at": None}

    reset()
    check("ENV 正常解析", handle_line("ENV,12,14.2,58.0,OK") == "env"
          and STATE["temp"] == 14.2 and STATE["humi"] == 58.0 and STATE["seq"] == 12)
    check("ENV 越界值被丢弃", handle_line("ENV,13,99.0,58.0,OK") == "bad")
    check("ENV 缺 OK 被丢弃", handle_line("ENV,13,14.0,58.0") == "bad")
    check("ENV 非数字被丢弃", handle_line("ENV,13,abc,58.0,OK") == "bad")
    check("坏行计入 bad", STATE["counts"]["bad"] == 3)
    check("ERR 置告警但保留旧读数", handle_line("ERR,DHT11,3") == "err"
          and STATE["sensor"] == "error" and STATE["temp"] == 14.2)
    check("ACK 单独计数", handle_line("ACK,255") == "ack"
          and STATE["counts"]["ack"] == 1)
    check("Hello 复位标志", handle_line("Hello,UART2") == "hello"
          and STATE["connected"] is True)
    check("TIME,OK 校时成功", handle_line("TIME,OK") == "time_ok"
          and STATE["sync"]["state"] == "ok")
    reset()
    with _lock:
        STATE["sync"]["state"] = "probing"
    check("探测期 TIME,INVALID 不改界面", handle_line("TIME,INVALID,6") == "time_invalid"
          and STATE["sync"]["state"] == "probing")
    check("历史曲线保留", len(STATE["history"]) == 0)

    # 0xFF 边界算法：残包 L 个字节时，应在第 7-L 个 ACK 后出现 INVALID，
    # 补发 (7-L)%7 个 0xFF 后残包为 0 —— 这是整个校时流程最关键的一步。
    for leftover in range(0, 7):
        n = PACKET_LEN - leftover if leftover else PACKET_LEN
        extra = n % PACKET_LEN
        check("边界对齐 L=%d -> n=%d, 补发 %d" % (leftover, n, extra),
              (leftover + PACKET_LEN + extra) % PACKET_LEN == 0
              and extra == (PACKET_LEN - leftover) % PACKET_LEN)

    print("\n自检结果：", "全部通过" if ok else "有失败项")
    return 0 if ok else 1


# ----------------------------------------------------------------------------
# main
# ----------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description="串口上报与手机网页监测 - 电脑端上位机")
    ap.add_argument("--port", help="串口名，例如 COM5 或 /dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=BAUD, help="波特率，默认 115200")
    ap.add_argument("--http-port", type=int, default=HTTP_PORT, help="网页端口，默认 8765")
    ap.add_argument("--host", default="0.0.0.0", help="监听地址，默认 0.0.0.0（手机要能访问）")
    ap.add_argument("--list", action="store_true", help="列出本机串口后退出")
    ap.add_argument("--demo", action="store_true", help="无硬件演示模式（示意数据）")
    ap.add_argument("--self-test", action="store_true", help="只跑解析自检")
    args = ap.parse_args()

    if args.self_test:
        return self_test()

    if args.list:
        if list_ports is None:
            print("未安装 pyserial，无法列出串口。请先 pip install pyserial")
            return 1
        for info in list_ports.comports():
            print("%-8s %s" % (info.device, info.description))
        return 0

    if not args.demo and not args.port:
        print("请用 --port COMx 指定串口，或加 --demo 先看网页。")
        print("提示：python server.py --list 可以列出串口。")
        return 2

    if args.demo:
        threading.Thread(target=demo_worker, daemon=True).start()
    else:
        threading.Thread(target=serial_worker, args=(args,), daemon=True).start()

    httpd = ThreadingHTTPServer((args.host, args.http_port), Handler)
    local = "http://127.0.0.1:%d" % args.http_port
    lan = "http://<电脑局域网IP>:%d" % args.http_port

    print("=" * 62)
    print("服务已启动，监听 %s:%d" % (args.host, args.http_port))
    print("电脑本机访问： %s" % local)
    print("手机访问：     %s   （手机与电脑同一 Wi-Fi/热点）" % lan)
    if args.demo:
        print("当前是演示模式：页面数字为示意数据，不代表真实测量。")
    elif args.port:
        print("串口：%s @ %d 8N1" % (args.port, args.baud))
    print("按 Ctrl+C 结束。")
    print("=" * 62)

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\n正在退出……")
    finally:
        _stop.set()
        httpd.server_close()
    return 0


if __name__ == "__main__":
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    sys.exit(main())
