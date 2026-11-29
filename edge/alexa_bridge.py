"""Alexa ↔ MQTT bridge (local WeMo/Belkin emulation, same idea as fauxmo/Espalexa).

Echo discovers these virtual switches on the LAN via SSDP (UDP 1900) — no Amazon developer
account, no cloud skill. "Alexa, turn on car alarm" → SOAP SetBinaryState → MQTT cmd.

  python edge/alexa_bridge.py                 # then: "Alexa, discover devices"
  python edge/alexa_bridge.py --selftest      # simulate an Echo request locally (no Echo needed)

The PC must be on the same Wi-Fi/LAN as the Echo and Windows firewall must allow UDP 1900 + TCP 52000-52010.
Fallback if your Echo generation ignores WeMo devices: Sinric Pro / Node-RED (see docs/rapport, Alexa section).
"""
import json, re, socket, struct, threading, uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from common import Bus, base_args

# name spoken to Alexa  ->  (on cmd, off cmd)
DEVICES = {
    "car alarm":   (("arm", None), ("disarm", None)),
    "car fan":     (("fan", True), ("fan", False)),
    "car lights":  (("lights", True), ("lights", False)),
    "car locator": (("locate", None), ("buzzer", False)),
    "car buzzer":  (("buzzer", 1500), ("buzzer", False)),
}
BASE_PORT = 52000

SETUP_XML = """<?xml version="1.0"?><root><device><deviceType>urn:Belkin:device:controllee:1</deviceType>
<friendlyName>{name}</friendlyName><manufacturer>Belkin International Inc.</manufacturer><modelName>Socket</modelName>
<modelNumber>3.1415</modelNumber><UDN>uuid:Socket-1_0-{serial}</UDN><serialNumber>{serial}</serialNumber><binaryState>0</binaryState>
<serviceList><service><serviceType>urn:Belkin:service:basicevent:1</serviceType><serviceId>urn:Belkin:serviceId:basicevent1</serviceId>
<controlURL>/upnp/control/basicevent1</controlURL><eventSubURL>/upnp/event/basicevent1</eventSubURL><SCPDURL>/eventservice.xml</SCPDURL>
</service></serviceList></device></root>"""
SOAP_RESP = """<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" s:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body>
<u:{action}Response xmlns:u="urn:Belkin:service:basicevent:1"><BinaryState>{state}</BinaryState></u:{action}Response></s:Body></s:Envelope>"""


def local_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80)); return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


class VDevice:
    def __init__(self, name, port, bus):
        self.name, self.port, self.bus, self.state = name, port, bus, 0
        self.serial = uuid.uuid5(uuid.NAMESPACE_DNS, name).hex[:14]
        dev = self

        class H(BaseHTTPRequestHandler):
            def log_message(self, *a): pass

            def _send(self, body, ctype="text/xml"):
                b = body.encode(); self.send_response(200)
                self.send_header("Content-Type", ctype); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)

            def do_GET(self):
                if self.path.startswith("/setup.xml"):
                    self._send(SETUP_XML.format(name=dev.name, serial=dev.serial))
                else:
                    self.send_response(404); self.end_headers()

            def do_POST(self):
                body = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode(errors="ignore")
                if "SetBinaryState" in body:
                    m = re.search(r"<BinaryState>(\d)</BinaryState>", body)
                    dev.set(int(m.group(1)) if m else 0)
                    self._send(SOAP_RESP.format(action="SetBinaryState", state=dev.state))
                elif "GetBinaryState" in body:
                    self._send(SOAP_RESP.format(action="GetBinaryState", state=dev.state))
                else:
                    self.send_response(400); self.end_headers()

        self.httpd = ThreadingHTTPServer(("0.0.0.0", port), H)
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def set(self, on):
        self.state = 1 if on else 0
        action, value = DEVICES[self.name][0 if on else 1]
        self.bus.pub("cmd", {"req_id": "alexa", "action": action, "value": value}, qos=1)
        print(f"[alexa] '{self.name}' -> {'ON' if on else 'OFF'} => cmd {action}={value}")


def ssdp_responder(devices, ip):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("", 1900))
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, struct.pack("4s4s", socket.inet_aton("239.255.255.250"), socket.inet_aton(ip)))
    print(f"[alexa] SSDP listening on {ip}:1900")
    while True:
        data, addr = sock.recvfrom(1024)
        msg = data.decode(errors="ignore")
        if "M-SEARCH" in msg and ("urn:Belkin:device:**" in msg or "ssdp:all" in msg or "upnp:rootdevice" in msg):
            for d in devices:
                resp = (f"HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=86400\r\nEXT:\r\nLOCATION: http://{ip}:{d.port}/setup.xml\r\n"
                        f"OPT: \"http://schemas.upnp.org/upnp/1/0/\"; ns=01\r\nSERVER: Unspecified, UPnP/1.0, Unspecified\r\n"
                        f"ST: urn:Belkin:device:**\r\nUSN: uuid:Socket-1_0-{d.serial}::urn:Belkin:device:**\r\n\r\n")
                sock.sendto(resp.encode(), addr)


if __name__ == "__main__":
    p = base_args("Alexa WeMo-emulation bridge")
    p.add_argument("--selftest", action="store_true")
    a = p.parse_args()
    bus = Bus(a.broker, a.port, a.device, "alexa", user=a.user, password=a.password); bus.start()
    devs = [VDevice(n, BASE_PORT + i, bus) for i, n in enumerate(DEVICES)]
    ip = local_ip()
    if a.selftest:
        import urllib.request, time
        time.sleep(0.5)
        print(urllib.request.urlopen(f"http://127.0.0.1:{BASE_PORT}/setup.xml").read()[:120])
        body = '<?xml version="1.0"?><s:Envelope><s:Body><u:SetBinaryState><BinaryState>1</BinaryState></u:SetBinaryState></s:Body></s:Envelope>'
        req = urllib.request.Request(f"http://127.0.0.1:{BASE_PORT + 1}/upnp/control/basicevent1", body.encode(),
                                     {"Content-Type": 'text/xml; charset="utf-8"', "SOAPACTION": '"urn:Belkin:service:basicevent:1#SetBinaryState"'})
        print(urllib.request.urlopen(req).read()[:200]); time.sleep(0.5)
    else:
        print("[alexa] devices:", ", ".join(f"'{n}'" for n in DEVICES))
        ssdp_responder(devs, ip)
