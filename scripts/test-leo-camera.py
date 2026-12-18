#!/usr/bin/env python3
"""Exercise the driver's RAW10 conversion with known VGA rows, no camera required."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "src/msm8905-cam/msm8905-cam.c").read_text()
plugin = (Path(__file__).resolve().parents[1] / "src/dwm-plugins/camera_plugin.cpp").read_text()
assert "GC030A_CHIP_ID" in source and "BF20A1_CHIP_ID" in source
assert "if (cam->chip_id == GC030A_CHIP_ID || cam->chip_id == BF20A1_CHIP_ID)" in source
assert "y * 480U / CAM_OUT_HEIGHT" in source
assert "x * 640U / CAM_OUT_WIDTH" in source
assert "fmt.fmt.pix.width == 640 && fmt.fmt.pix.height == 480" in plugin
convert = source[source.index("static void leo_vga_rgb"):source.index("static int msm8905_cam_capture_rgb")]
defines = "\n".join(line for line in source.splitlines()
                    if line.startswith(("#define CAM_OUT_", "#define VGA_STRIDE")))
harness = """
#include <assert.h>
#include <string.h>
typedef unsigned char u8;
struct msm8905_cam_dev {
    const u8 *raw_dma_buf;
    u8 row_buf[2][VGA_STRIDE];
    int rotate_180;
};
""" + convert + """
int main(void) {
    static u8 raw[480*VGA_STRIDE], rgb[CAM_OUT_FRAME_BYTES];
    struct msm8905_cam_dev cam = {.raw_dma_buf = raw};
    for (unsigned y=0; y<480; y++)
        for (unsigned x=0; x<640; x++)
            raw[y*VGA_STRIDE+x/4*5+x%4] = (y%2 ? (x%2 ? 130 : 80) : (x%2 ? 60 : 10)) + (x>=320) + 2*(y>=240);
    for (int flip=0; flip<2; flip++) {
        cam.rotate_180 = flip;
        leo_vga_rgb(&cam,rgb);
        for (unsigned y=0; y<600; y++)
            for (unsigned x=0; x<800; x++) {
                unsigned i = 3*(800*y+x);
                int delta = ((x>=400)^flip) + 2*((y>=300)^flip);
                assert(rgb[i]==130+delta && rgb[i+1]==70+delta && rgb[i+2]==10+delta);
            }
    }
}
"""
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "vga"
    subprocess.run(["cc", "-std=c99", "-O2", "-Wall", "-Werror", "-x", "c", "-", "-o", binary],
                   input=defines + harness, text=True, check=True)
    subprocess.run([binary], check=True)
print("[ok] RAW10 VGA -> RGB24, with and without 180-degree rotation")
