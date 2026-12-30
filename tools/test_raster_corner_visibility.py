from pathlib import Path
import subprocess
import tempfile
import unittest


class RasterCornerVisibility(unittest.TestCase):
    def test_corner_mask(self):
        root = Path(__file__).resolve().parents[1]
        shader = (root / "ue-renderer/Shaders/Private/McRasterDeferredComposite.usf").read_text()
        helper = shader[shader.index("bool OpenCornerEdge"):shader.index("uint ReadCornerOcc")]
        cpp = r"""
    #include <cassert>
    #include <random>
    #include <initializer_list>
    using uint = unsigned;
    """ + helper + r"""
    // Reference follows the three cyclic paths in the original pixel shader,
    // including the asymmetric glass rule at the final sample.
    bool path(const uint* cells, uint anchor, std::initializer_list<uint> axes) {
        uint from = 0;
        for (uint axis : axes) {
            uint sign = (anchor >> axis) & 1;
            uint next = from | (1u << axis);
            uint exit = 1u << (axis * 2 + sign);
            uint entry = 1u << (axis * 2 + 1 - sign);
            if (!(cells[from] & 128) && (cells[from] & exit)) return false;
            if (!(cells[next] & 128) && (cells[next] & (64 | entry))) return false;
            from = next;
        }
        return true;
    }
    int main() {
        std::mt19937 rng(12030);
        for (uint anchor=0; anchor<8; ++anchor) {
            for (uint n=0; n<65536; ++n) {
                uint c[8];
                for (uint i=0; i<8; ++i)
                    c[i] = (n < 256) ? (((n >> i) & 1) * 64) : (rng() & 255);
                bool open[] = {
                    true, path(c,anchor,{0}), path(c,anchor,{1}),
                    path(c,anchor,{0,1}) || path(c,anchor,{1,0}), path(c,anchor,{2}),
                    path(c,anchor,{0,2}) || path(c,anchor,{2,0}),
                    path(c,anchor,{1,2}) || path(c,anchor,{2,1}),
                    path(c,anchor,{0,1,2}) || path(c,anchor,{1,2,0}) || path(c,anchor,{2,0,1})
                };
                for (bool bounce : {false,true}) {
                    uint bits = VisibleCornerMask(c[0],c[1],c[2],c[3],c[4],c[5],c[6],c[7],anchor,bounce);
                    for (uint i=0; i<8; ++i) {
                        bool sample = !(c[i]&64) || (bounce && (c[i]&128));
                        assert(bool(bits & (1u<<i)) == (sample && open[i]));
                    }
                }
            }
        }
    }
    """
        with tempfile.TemporaryDirectory() as tmp:
            binary = str(Path(tmp) / "corner-test")
            subprocess.run(
                ["c++", "-O2", "-std=c++17", "-x", "c++", "-", "-o", binary],
                input=cpp, text=True, check=True,
            )
            subprocess.run([binary], check=True)


if __name__ == '__main__':
    unittest.main()
