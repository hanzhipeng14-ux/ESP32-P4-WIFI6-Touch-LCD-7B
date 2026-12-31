"""Host-side trajectory contract and reference model, no COM or TF access."""
from pathlib import Path
import json
import re
import struct
import unittest

ROOT=Path(__file__).resolve().parents[1]
T=ROOT/'firmware/components/v2_track'


class Track(unittest.TestCase):
    def test_memory(self):
        # RV32, 64-bit timestamp alignment.
        point=struct.Struct('<qIIii4fHBB4x')
        self.assertEqual(point.size,48)
        self.assertLessEqual(point.size*(1024+320+16)+56,65536)
        header=(T/'track.hpp').read_text()
        self.assertIn('capacity=1024, batch=320, chunk=16',header)
        self.assertIn('static_assert(sizeof(Point)<=48)',header)

    def test_disjoint_holes(self):
        ids=set(range(5001,5321))
        missing={i for i in ids if i%5==1 or i==5320}
        mask=''.join('1' if i in missing else '0' for i in sorted(ids))
        cursor=0
        out=[]
        while cursor<len(mask):
            batch=[]
            while cursor<len(mask) and len(batch)<16:
                if mask[cursor]=='1':batch.append(5001+cursor)
                cursor+=1
            out.extend(batch)
        self.assertEqual(out,sorted(missing))

    def test_wifi_sync_contract(self):
        net=(T/'upload.cpp').read_text()
        page=(T.parent/'v2_hardware/wifi_page.cpp').read_text()
        radio=(T.parent/'v2_wifi/wifi.cpp').read_text()
        self.assertIn("saved_match && !n ? Action::reconnect",page)
        self.assertIn("known[i].auth == auth && !strcmp(name,known[i].name)",radio)
        self.assertIn('{"profile","profile1","profile2","profile3"',radio)
        self.assertIn("if (slot==limit || (seen & (1u<<slot))) continue",radio)
        self.assertIn("selection.order[selection.cursor++]",radio)
        self.assertIn("choose_map && !online",radio)
        self.assertIn("wifi::Demand::Mode::map",(T.parent/"v2_map_cache/cache.cpp").read_text())
        self.assertIn("profiles_full",page)
        self.assertIn("matches_saved(network)",radio)
        self.assertIn("wifi::hold_online(lease)",net)
        self.assertIn("if (held) wifi::release(lease)",net)
        self.assertNotIn("wifi::acquire(",net)
        self.assertIn("s.contact=0; backoff=0",net)
        self.assertIn("live?2000:5000",net)
        self.assertIn("heap_caps_free(a);",net)
        self.assertIn("reset();sync_now=true;",net)

    def test_config(self):
        config=json.loads((ROOT/'tools/track.example.json').read_text())
        self.assertEqual(set(config),{'device_id','url','token'})
        self.assertFalse(config['token'])
        source=(T/'upload.cpp').read_text()
        self.assertIn('cfg.disable_auto_redirect=true',source)
        self.assertIn('cfg.crt_bundle_attach=esp_crt_bundle_attach',source)
        self.assertIn('memcmp(a.reply,a.body,a.used)',source)

    def test_wiring(self):
        src=(T/'store.cpp').read_text()
        self.assertLess(src.index('fsync('),src.index('rename(temp,path)'))
        self.assertIn('h.header_crc==header_crc(h)',src)
        self.assertIn('h.crc==sum(b)',src)
        self.assertIn('s.out=begin+h.count',src)
        self.assertIn('track::sample',(ROOT/'firmware/main/main.cpp').read_text())
        names=(ROOT/'monitor/operations.py').read_text('utf8')
        for path in list(T.glob('*.cpp'))+[T.parent/'v2_map_render/track_render.cpp']:
            for key in re.findall(r'"(trk_[a-z_]+)"',path.read_text('utf8')):
                if key!='trk_io':self.assertIn(key+'=',names)


if __name__=='__main__':
    unittest.main()
