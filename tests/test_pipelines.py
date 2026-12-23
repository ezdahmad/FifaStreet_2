"""The shipped pipeline list fits the renderer and holds no compiled game shaders."""
import re
import struct
import tempfile
import unittest
from pathlib import Path

from scripts import pipelines as p

ROOT = Path(__file__).resolve().parent.parent


class PipelineListTests(unittest.TestCase):
    def test_shipped_list(self):
        layout, records = p.read(p.LIST)
        sizes = {kind: {len(body) for k, body in records if k == kind} for kind in (p.VERTEX, p.PIXEL, p.PIPELINE)}
        self.assertEqual({kind for kind, _ in records}, set(sizes))
        self.assertTrue(all(len(s) == 1 for s in sizes.values()))
        source = (ROOT / 'sdk/runtime/gpu/pipeline_builder.inc').read_text(encoding='utf-8')
        version = int(re.search(r'kRecipeVersion = (\d+);', source).group(1))
        self.assertEqual(struct.unpack('<4H', layout), (version, *(s.copy().pop() for s in sizes.values())))
        # nothing damaged, nothing twice, and the merge of it is itself
        self.assertEqual(p.write(layout, records), p.LIST.read_bytes())
        self.assertEqual(p.merge([p.LIST])[0], p.LIST.read_bytes())

    def test_merge(self):
        with tempfile.TemporaryDirectory() as folder:
            a, b, c = (Path(folder) / n for n in 'abc')
            a.write_bytes(p.write(b'layout-1', [(p.VERTEX, b'v'), (p.PIPELINE, b'x'), (4, b'bytecode')]))
            b.write_bytes(p.write(b'layout-1', [(p.PIXEL, b'p'), (p.VERTEX, b'v')]) + b'damage behind it....')
            c.write_bytes(p.write(b'layout-2', []))
            data, counts = p.merge([a, b])
            self.assertEqual(counts, {p.VERTEX: 1, p.PIXEL: 1, p.PIPELINE: 1})
            self.assertNotIn(b'bytecode', data)
            with self.assertRaises(ValueError):
                p.merge([a, c])
            with self.assertRaises(ValueError):
                p.merge([])


if __name__ == '__main__':
    unittest.main()
