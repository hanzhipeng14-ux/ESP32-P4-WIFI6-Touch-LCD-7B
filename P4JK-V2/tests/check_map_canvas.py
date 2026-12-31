"""Geometry reference and wiring checks only. Does not execute ESP-IDF."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1] / "firmware/components"


class Canvas(unittest.TestCase):
    def test_pan_overlap_and_worker_lifetime(self):
        for zoom in (3, 13, 18):
            world = 256 << zoom
            for centre in (0, 511, world-15):
                for d in (-1024,-333,-1,0,1,255,512,1024):
                    goal=(centre+d)%world
                    a=-((centre-512)%256)
                    b=-((goal-512)%256)
                    offset=(goal-centre+b-a+world//2)%world-world//2
                    self.assertEqual(offset%256,0)
                    for x in range(0,1280,256):
                        if 0<=x+offset<1280:
                            self.assertEqual((goal+b+x)%world,(centre+a+x+offset)%world)
        for offset in range(256):
            height=((556+offset+255)//256)*256
            crop=max(0,min(offset-138,height-832))
            self.assertLessEqual(crop,offset)
            self.assertGreaterEqual(crop+min(832,height),556+offset)
            self.assertLessEqual(crop+min(832,height),height)
        source=(ROOT/'v2_map_render/track_render.cpp').read_text('utf8')
        self.assertLess(source.index("while (p.busy.load())"),source.index("vTaskDeleteWithCaps"))
        self.assertLess(source.index("vTaskDeleteWithCaps"),source.index("drop(p.pixels"))
        self.assertNotIn("lv_",source.split("static void work(",1)[1].split("bool begin(",1)[0])
        nav=(ROOT/'v2_map_app/navigation.hpp').read_text('utf8')
        self.assertLess(nav.index("consume(target)"),nav.index("target=preview"))

    def test_north_up_grid(self):
        for x in range(256):
            for y in (0, 1, 211, 212, 213, 255):
                cols = (1024+x+255)//256
                rows = (556+y+255)//256
                self.assertLessEqual(cols*rows, 20)
                offset = ((rows*256-1)*1280+cols*256)*3
                self.assertLessEqual(offset, 1280*1024*3)
                self.assertGreaterEqual(rows*256-y, 556)
                self.assertGreaterEqual(cols*256-x, 1024)

    def test_wrapped_overlap(self):
        for z in (3, 13, 18):
            world = 256 << z
            for old in (-512, 0, world-512):
                for new in (-512, 0, world-512):
                    previous = {(old+k*256)%world for k in range(5)}
                    for j in range(5):
                        x = new+j*256
                        self.assertEqual((x-old)%world+256<=1280, x%world in previous)

    def test_exposed_strips(self):
        for x in (-1279, -256, -1, 0, 1, 512, 1023):
            for y in (-1023, -468, -1, 0, 1, 555):
                left, right = max(0,x), min(1024,x+1280)
                top, bottom = max(0,y), min(556,y+1024)
                strips = 1024*(top+556-bottom)+(bottom-top)*(left+1024-right)
                self.assertEqual(strips+(right-left)*(bottom-top),1024*556)

    def test_pinch_range_and_hysteresis(self):
        def level(base, z, ratio):
            while z < 18 and ratio >= 1.4 * 1.55**(z-base):
                z += 1
            while z > 3 and ratio <= .71 * 1.55**(z-base):
                z -= 1
            return z
        self.assertEqual(level(13,13,8.2),18)
        self.assertEqual(level(18,18,.12),13)
        self.assertEqual(level(13,14,1.38),14)
        self.assertEqual(level(13,18,1),13)
        self.assertEqual(level(4,4,.05),3)
        nav=(ROOT/'v2_map_app/navigation.hpp').read_text('utf8')
        self.assertIn("while (z<18 && ratio>=1.40",nav)
        self.assertIn("while (z>3 && ratio<=0.71",nav)

    def test_rotated_rgb_stripes(self):
        import math
        rows=[y for start in range(0,604,8) for y in range(start,min(start+8,604))]
        self.assertEqual(rows,list(range(604)))
        for deg in range(360):
            cs,sn=math.cos(math.radians(deg)),math.sin(math.radians(deg))
            a,b=round(cs*65536),round(sn*65536)
            for x in [-536,0,535]:
                for y in [-302,0,301]:
                    u,v=(x*a-y*b)/65536,(y*a+x*b)/65536
                    self.assertLess(abs(u-(x*cs-y*sn)),.007)
                    self.assertLess(abs(v-(y*cs+x*sn)),.007)
                    self.assertLess(math.hypot(u,v)+1,620)

    def test_parallel_lifetime(self):
        source=(ROOT/'v2_map_render/parallel.cpp').read_text('utf8')
        worker=source.split("void paint(",1)[1].split("bool begin(",1)[0]
        self.assertNotIn("lv_",worker)
        self.assertIn("row.fetch_add(8)",worker)
        self.assertLess(source.index("while (p.busy.load())"),source.index("vTaskDeleteWithCaps(task)"))
        self.assertLess(source.index("vTaskDeleteWithCaps(task)"),source.index("drop(p.front"))
        self.assertIn("drop(p.back",source)
        self.assertIn("tskNO_AFFINITY",source)

    def test_handoff(self):
        cache = (ROOT/"v2_map_cache/cache.cpp").read_text("utf8")
        render = (ROOT/"v2_map_render/render.cpp").read_text("utf8")
        app = (ROOT/"v2_map_app/app.cpp").read_text("utf8")
        self.assertLess(cache.index("stage_base(c,c.slots[at])"),cache.index("c.ready=at+1"))
        self.assertIn("if (++m.filled==c.count) m.published=true",cache)
        self.assertIn("if (!c.mosaic.published && c.mosaic.dst)",cache)
        self.assertLess(render.index("c.mosaic.copy(s)"),render.index("c.handoff=-1"))
        self.assertIn("if (!c.done || !spare) return",render)
        self.assertIn("c.memory.drop(spare,canvas_bytes)",render)
        self.assertIn("(!staged && !c.done)",render)
        self.assertIn("m.dst=spare",render)
        self.assertIn("!zooming && c.count && !c.cancel && !c.done && !s.force",app)
        self.assertLess(app.index("s.view.stage(c)"),app.index("start(c,goal,s.force)"))


if __name__ == "__main__":
    unittest.main()
