"""Use a temporary database and loopback WSS only. No connections to a board."""
from pathlib import Path
import json
import ssl
import subprocess
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
from check_operations import History, line
import live
from websockets.sync.server import serve


def sample(seq=1, image="1"*16, boot="0"*15+"1"):
    return dict(v=1,type="sample",device="000000000001",boot=boot,
                firmware="test",image=image,seq=seq,uptime=30000000+seq*1000000,
                rssi=-45,cpu=[230,420],ram=[10000,20000,9000],dma=[2000,4000,1100],
                psram=[3000,10000,6000],flash=[2000000,4194304,33554432],cursor=1)


class FastCancel(threading.Event):
    def wait(self, timeout=None):
        return super().wait(.05 if timeout == 5 else timeout)


class Live(unittest.TestCase):
    def test_baseline_and_resume(self):
        history = History(":memory:")
        self.addCleanup(history.db.close)
        store = live.Store(history)
        for i in range(1,11):
            store.save(sample(i),[json.loads(line())],3)
        store.save(sample(1,"2"*16,"2"*16),[],3)
        versions = list(store.versions("000000000001"))
        self.assertEqual(len(versions),2)
        self.assertEqual(versions[0][4],[None]*6)
        self.assertEqual(versions[1][4],[23,42,10000,2000,3000,2000000])
        self.assertEqual(store.cursor("000000000001","0"*15+"1"),1)
        self.assertEqual(len(history.sessions()),1)
        self.assertEqual(history.sessions()[0]["total"],1)

    def test_discovery_and_identity(self):
        records = []
        listener = live.Discovery(lambda *args: records.append(args))
        class Service:
            port = 8443
            def get_service_info(self, *args, **kwargs):
                return self
            def parsed_addresses(self, version):
                return ["192.168.1.225"]
        service = Service()
        listener.add_service(service, live.TYPE, "p4jk-test")
        self.assertEqual(records, [("found", ("p4jk-test", "192.168.1.225"))])
        service.port = 9000
        listener.add_service(service, live.TYPE, "p4jk-other")
        self.assertEqual(len(records), 1)
        listener.remove_service(service,live.TYPE,"p4jk-test")
        self.assertEqual(records[-1],("gone","p4jk-test"))
        history = History(":memory:")
        self.addCleanup(history.db.close)
        store = live.Store(history)
        with self.assertRaises(ValueError):
            store.save(sample(),[json.loads(line(boot="2"*16))],5)
        self.assertFalse(history.sessions())

    def test_legacy_startup(self):
        history = History(":memory:")
        self.addCleanup(history.db.close)
        store = live.Store(history)
        self.assertIsNone(store.last_peer())
        history.db.execute("INSERT INTO peers VALUES('a',NULL,'one')")
        self.assertEqual(tuple(store.last_peer()),("a","one"))
        history.db.execute("INSERT INTO peers VALUES('b',NULL,'two')")
        self.assertIsNone(store.last_peer())
        history.db.execute("INSERT INTO monitor_settings VALUES('last_pin','b')")
        self.assertEqual(tuple(store.last_peer()),("b","two"))

    def test_malformed(self):
        for bad in (dict(ram=[10,2,0]),dict(cpu=[1010,0]),dict(password="redacted"),dict(boot="x")):
            with self.assertRaises(ValueError):
                live.check_sample({**sample(),**bad})

    def test_pair_and_reconnect(self):
        with tempfile.TemporaryDirectory() as folder:
            cert = Path(folder)/"cert.pem"
            key = Path(folder)/"key.pem"
            openssl = Path("C:/Program Files/Git/usr/bin/openssl.exe")
            if not openssl.exists():
                self.skipTest("Git OpenSSL needed for ephemeral test cert")
            subprocess.run([str(openssl),"req","-new","-x509","-newkey","ec","-pkeyopt","ec_paramgen_curve:P-256",
                            "-nodes","-subj","/CN=P4-test","-days","1","-keyout",str(key),"-out",str(cert)],
                           capture_output=True, check=True)
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(cert,key)
            pin = live.hashlib.sha256(ssl.PEM_cert_to_DER_cert(cert.read_text())).hexdigest()
            expected = []
            def handler(ws):
                data = ws.recv(timeout=4)
                token,boot,cursor = data.split()
                expected.append(live.code_for(pin,token))
                if len(expected)==1:
                    ws.send("PAIR")
                    ws.recv(timeout=4)
                ws.send(line())
                ws.send(json.dumps(sample(len(expected))))
                if len(expected)>1:
                    for _ in ws:
                        pass
            client = live.Client(Path(folder)/"test.sqlite3",History)
            with serve(handler,"127.0.0.1",0,ssl=ctx,compression=None) as server:
                client.port = server.socket.getsockname()[1]
                thread = threading.Thread(target=server.serve_forever,daemon=True)
                thread.start()
                client.cancel = FastCancel()
                client.start("127.0.0.1")
                received = 0
                try:
                    until = time.monotonic()+18
                    while time.monotonic()<until and received<2:
                        kind,value = client.notifications.get(timeout=9)
                        if kind=="confirm":
                            self.assertEqual(expected[0],value)
                            client.trust.set()
                        if kind=="sample":
                            received += 1
                        if kind=="stopped":
                            break
                    self.assertEqual(received,2)
                    self.assertEqual(expected,[expected[0]]*2)
                    client.cancel.set()
                    client.worker.join(timeout=6)
                    self.assertFalse(client.worker.is_alive())
                    history = History(client.path)
                    remembered = live.Store(history).last_peer()
                    history.db.close()
                    self.assertEqual(remembered[0],pin)
                    restarted = live.Client(client.path,History)
                    restarted.port = client.port
                    client = restarted
                    client.devices = {"p4jk-000000000001."+live.TYPE:"127.0.0.1"}
                    client.cancel = FastCancel()
                    original = live.connect
                    def offline_old_ip(url, **kwargs):
                        if "127.0.0.2:" in url:
                            raise ConnectionRefusedError()
                        return original(url, **kwargs)
                    with patch.object(live,"connect",offline_old_ip):
                        client.start("127.0.0.2",remembered)
                        for _ in range(8):
                            kind,value = client.notifications.get(timeout=10)
                            self.assertNotIn(kind,("pair","confirm","stopped"))
                            if kind=="address":
                                self.assertEqual(value,"127.0.0.1")
                                break
                        else:
                            self.fail("address not recovered")
                    self.assertEqual(expected,[expected[0]]*3)
                finally:
                    client.cancel.set()
                    client.worker.join(timeout=6)
                    server.shutdown()
                    thread.join(timeout=2)


if __name__=="__main__":
    unittest.main()
