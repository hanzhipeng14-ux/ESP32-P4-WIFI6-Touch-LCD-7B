"""Geometry reference and wiring checks only. Does not execute ESP-IDF."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1] / "firmware/components"


class Canvas(unittest.TestCase):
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
